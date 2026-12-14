// SPDX-License-Identifier: GPL-3.0-or-later
// X11 fallback for global mouse gestures. Passive button grabs on the root
// window let the configured chords be consumed and reported without a
// compositor plugin. It is selected only on X11 sessions where the KWin
// gesture service is not registered.
#include "x11globalmousebackend_p.h"

#include "snow_shot/presentation/globalmousemanager.h"
#include <QCursor>
#include <QGuiApplication>
#include <QPointer>
#include <QScreen>
#include <QTimer>

#include "x11input_p.h"
#include "x11screens_p.h"

#include <X11/XKBlib.h>
#include <X11/keysym.h>

// Xlib defines these as macros, which would rewrite scoped C++ names such as
// GlobalMousePermissionState::Status and ScrollInputResult::Status.
#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif

#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace snow_shot::presentation {
namespace {

using snow_shot::presentation::settings::SettingsGlobalMouseAction;

constexpr quint64 kPreviewIdBit = quint64(1) << 63;

unsigned x11Modifiers(GlobalMouseModifiers modifiers) {
    unsigned mask = 0;
    if (modifiers.testFlag(GlobalMouseModifier::Control))
        mask |= ControlMask;
    if (modifiers.testFlag(GlobalMouseModifier::Alt))
        mask |= Mod1Mask;
    if (modifiers.testFlag(GlobalMouseModifier::Shift))
        mask |= ShiftMask;
    if (modifiers.testFlag(GlobalMouseModifier::Super))
        mask |= Mod4Mask;
    return mask;
}

GlobalMouseModifiers ownModifiers(unsigned state) {
    GlobalMouseModifiers modifiers;
    if (state & ControlMask)
        modifiers |= GlobalMouseModifier::Control;
    if (state & Mod1Mask)
        modifiers |= GlobalMouseModifier::Alt;
    if (state & ShiftMask)
        modifiers |= GlobalMouseModifier::Shift;
    if (state & Mod4Mask)
        modifiers |= GlobalMouseModifier::Super;
    return modifiers;
}

int xButton(Qt::MouseButton button) {
    switch (button) {
    case Qt::LeftButton:
        return 1;
    case Qt::MiddleButton:
        return 2;
    case Qt::RightButton:
        return 3;
    case Qt::BackButton:
        return 8;
    case Qt::ForwardButton:
        return 9;
    default:
        return 0;
    }
}

struct GrabSpec {
    int button = 0;
    unsigned modifiers = 0;
    int action = 0;
};

QPointF logicalPointFromRoot(const QPointF& rootPosition) {
    return snow_shot::platform::linux::x11LogicalPointFromRoot(rootPosition);
}

class X11GestureBridge final : public QObject {
    Q_OBJECT

  public:
    using Handler = GlobalMouseBackend::Handler;
    Handler handler;

  signals:
    void gestureEvent(int kind, quint64 id, int action, QPointF rootPosition, bool preview,
                      int modifiers);

  public:
    void deliver(int kind, quint64 id, int action, QPointF rootPosition, bool preview,
                 int modifiers) {
        emit gestureEvent(kind, id, action, rootPosition, preview, modifiers);
    }
};

} // namespace

class X11GlobalMouseBackend final : public QObject, public GlobalMouseBackend {
    Q_OBJECT

  public:
    X11GlobalMouseBackend() {
        m_bridge = new X11GestureBridge;
        connect(m_bridge, &X11GestureBridge::gestureEvent, this,
                [this](int kind, quint64 id, int action, QPointF rootPosition, bool preview,
                       int modifiers) {
                    if (!m_started || !m_handler || id == 0)
                        return;
                    GlobalMouseDragEvent event;
                    switch (kind) {
                    case 0:
                        event.kind = GlobalMouseDragEvent::Kind::Begin;
                        break;
                    case 1:
                        event.kind = GlobalMouseDragEvent::Kind::Update;
                        break;
                    case 2:
                        event.kind = GlobalMouseDragEvent::Kind::Finish;
                        break;
                    default:
                        event.kind = GlobalMouseDragEvent::Kind::Cancel;
                        break;
                    }
                    event.id = id;
                    event.action = static_cast<SettingsGlobalMouseAction>(action);
                    event.position = logicalPointFromRoot(rootPosition);
                    event.coordinateSpace = GlobalMouseCoordinateSpace::DesktopPoints;
                    event.fromSettingsButton = preview;
                    if (event.kind == GlobalMouseDragEvent::Kind::Begin) {
                        beginActivationHold(GlobalMouseModifiers::fromInt(modifiers));
                    } else if (event.kind == GlobalMouseDragEvent::Kind::Cancel) {
                        beginActivationHold({});
                    } else {
                        retainActivationHold(GlobalMouseModifiers::fromInt(modifiers));
                    }
                    m_handler(event);
                });
        m_previewTimer.setInterval(16);
        m_previewTimer.setTimerType(Qt::PreciseTimer);
        connect(&m_previewTimer, &QTimer::timeout, this, [this] {
            if (!m_started || m_previewId == 0)
                return;
            if (!QGuiApplication::mouseButtons().testFlag(Qt::LeftButton)) {
                m_bridge->deliver(2, m_previewId, m_previewAction, QCursor::pos(), true, 0);
                m_previewId = 0;
                m_previewTimer.stop();
                return;
            }
            m_bridge->deliver(1, m_previewId, m_previewAction, QCursor::pos(), true, 0);
        });
    }

    ~X11GlobalMouseBackend() override {
        stop();
        delete m_bridge;
        m_bridge = nullptr;
    }

    void start(Handler handler, FailureHandler failure) override {
        m_handler = std::move(handler);
        m_failure = std::move(failure);
        m_started = true;
        ensureWorker();
        pushGrabs();
        if (m_stateHandler)
            m_stateHandler(permissionState());
    }

    void stop() override {
        m_started = false;
        m_previewTimer.stop();
        m_previewId = 0;
        pushGrabs();
        stopWorker();
        m_handler = {};
    }

    void configure(const GlobalMouseConfiguration& configuration) override {
        m_configuration = configuration;
        pushGrabs();
    }

    void cancel(quint64 id) override {
        if (id == 0)
            return;
        if (id == m_previewId) {
            m_bridge->deliver(3, id, m_previewAction, QCursor::pos(), true, 0);
            m_previewId = 0;
            m_previewTimer.stop();
            return;
        }
        postTask([this, id](Display* display, Window root) {
            if (m_workerActiveId.load() != id)
                return;
            m_workerActiveId.store(0);
            m_bridge->deliver(3, id, m_workerActiveAction, m_workerActiveRoot, false, 0);
            if (display != nullptr) {
                XUngrabPointer(display, CurrentTime);
                XUngrabKeyboard(display, CurrentTime);
            }
        });
    }

    void beginButtonDrag(SettingsGlobalMouseAction action) override {
        if (!m_started || !m_configuration.allows(action) ||
            !QGuiApplication::mouseButtons().testFlag(Qt::LeftButton))
            return;
        m_previewId = (++m_nextId) | kPreviewIdBit;
        m_previewAction = static_cast<int>(action);
        m_bridge->deliver(0, m_previewId, m_previewAction, QCursor::pos(), true, 0);
        m_previewTimer.start();
    }

    GlobalMousePermissionState permissionState() const override {
        if (m_workerReady.load()) {
            GlobalMousePermissionState state;
            state.status = GlobalMousePermissionState::Status::Ready;
            state.listenGranted = true;
            state.accessibilityGranted = true;
            return state;
        }
        return {GlobalMousePermissionState::Status::Unavailable};
    }

    void setStateHandler(StateHandler handler) override { m_stateHandler = std::move(handler); }

    void refreshPermission() override {
        if (m_stateHandler)
            m_stateHandler(permissionState());
    }

  private:
    using Task = std::function<void(Display*, Window)>;

    void ensureWorker() {
        if (m_workerThread.joinable())
            return;
        if (snow_shot::platform::linux::x11::xtstApi() == nullptr) {
            if (m_failure)
                m_failure(0);
            return;
        }
        m_workerRunning.store(true);
        m_workerThread = std::thread([this] { workerRun(); });
    }

    void stopWorker() {
        if (!m_workerThread.joinable())
            return;
        m_workerRunning.store(false);
        wakeWorker();
        m_workerThread.join();
    }

    void pushGrabs() {
        std::vector<GrabSpec> grabs;
        if (m_started) {
            for (const auto& binding : m_configuration.bindings) {
                if (!m_configuration.allows(binding.action))
                    continue;
                const int button = xButton(binding.button);
                if (button == 0)
                    continue;
                grabs.push_back(
                    {button, x11Modifiers(binding.modifiers), static_cast<int>(binding.action)});
            }
        }
        postTask([grabs = std::move(grabs)](Display* display, Window root) {
            if (display == nullptr)
                return;
            XUngrabButton(display, AnyButton, AnyModifier, root);
            const unsigned lockMasks[] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
            for (const GrabSpec& grab : grabs) {
                for (unsigned extra : lockMasks) {
                    XGrabButton(display, grab.button, grab.modifiers | extra, root, False,
                                ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                                GrabModeAsync, GrabModeAsync, None, None);
                }
            }
            XFlush(display);
        });
    }

    void postTask(Task task) {
        if (!m_workerThread.joinable())
            return;
        {
            std::lock_guard<std::mutex> lock(m_taskMutex);
            m_tasks.push_back(std::move(task));
        }
        wakeWorker();
    }

    void wakeWorker() {
        if (m_wakePipe[1] >= 0) {
            const char byte = 1;
            static_cast<void>(write(m_wakePipe[1], &byte, 1));
        }
    }

    void workerRun() {
        if (pipe(m_wakePipe) != 0) {
            m_wakePipe[0] = m_wakePipe[1] = -1;
            m_workerRunning.store(false);
            return;
        }
        Display* display = XOpenDisplay(nullptr);
        if (display == nullptr) {
            close(m_wakePipe[0]);
            close(m_wakePipe[1]);
            m_wakePipe[0] = m_wakePipe[1] = -1;
            m_workerRunning.store(false);
            return;
        }
        const Window root = DefaultRootWindow(display);
        m_workerReady.store(true);
        if (m_stateHandler)
            QMetaObject::invokeMethod(this, [this] { refreshPermission(); }, Qt::QueuedConnection);

        while (m_workerRunning.load()) {
            while (XPending(display) > 0) {
                XEvent event{};
                XNextEvent(display, &event);
                handleEvent(display, event);
            }
            pollfd fds[2] = {{ConnectionNumber(display), POLLIN, 0}, {m_wakePipe[0], POLLIN, 0}};
            if (poll(fds, 2, 50) > 0 && (fds[1].revents & POLLIN)) {
                // One read is enough: the pipe is level-triggered, so any
                // remaining wake bytes make the next poll return immediately.
                // Reading until EOF would block because the write end stays open.
                char buffer[64];
                static_cast<void>(read(m_wakePipe[0], buffer, sizeof(buffer)));
            }
            std::vector<Task> tasks;
            {
                std::lock_guard<std::mutex> lock(m_taskMutex);
                tasks.swap(m_tasks);
            }
            for (auto& task : tasks)
                task(display, root);
            if ((fds[0].revents & (POLLERR | POLLHUP)) != 0)
                break;
        }
        if (display != nullptr)
            XCloseDisplay(display);
        close(m_wakePipe[0]);
        close(m_wakePipe[1]);
        m_wakePipe[0] = m_wakePipe[1] = -1;
        m_workerReady.store(false);
    }

    void handleEvent(Display* display, const XEvent& event) {
        const unsigned relevantMask = ControlMask | ShiftMask | Mod1Mask | Mod4Mask;
        switch (event.type) {
        case ButtonPress: {
            if (m_workerActiveId != 0)
                return;
            const unsigned modifiers = event.xbutton.state & relevantMask;
            for (const auto& binding : m_configuration.bindings) {
                if (event.xbutton.button != xButton(binding.button) ||
                    modifiers != x11Modifiers(binding.modifiers))
                    continue;
                m_workerActiveId.store(++m_nextId);
                m_workerActiveAction = static_cast<int>(binding.action);
                m_workerActiveButton = event.xbutton.button;
                m_workerActiveRoot = QPointF(event.xbutton.x_root, event.xbutton.y_root);
                // Grab the keyboard for the duration of the drag so Escape can
                // cancel it. Button grabs alone do not deliver key events.
                XGrabKeyboard(display, event.xbutton.root, False, GrabModeAsync, GrabModeAsync,
                              CurrentTime);
                m_bridge->deliver(0, m_workerActiveId, m_workerActiveAction,
                                  QPointF(event.xbutton.x_root, event.xbutton.y_root), false,
                                  static_cast<int>(ownModifiers(event.xbutton.state)));
                return;
            }
            break;
        }
        case MotionNotify:
            if (m_workerActiveId.load() != 0) {
                m_workerActiveRoot = QPointF(event.xmotion.x_root, event.xmotion.y_root);
                m_bridge->deliver(1, m_workerActiveId, m_workerActiveAction,
                                  QPointF(event.xmotion.x_root, event.xmotion.y_root), false,
                                  static_cast<int>(ownModifiers(event.xmotion.state)));
            }
            break;
        case ButtonRelease:
            if (m_workerActiveId != 0 && event.xbutton.button == m_workerActiveButton) {
                m_bridge->deliver(2, m_workerActiveId, m_workerActiveAction,
                                  QPointF(event.xbutton.x_root, event.xbutton.y_root), false,
                                  static_cast<int>(ownModifiers(event.xbutton.state)));
                m_workerActiveId.store(0);
                XUngrabKeyboard(display, CurrentTime);
            }
            break;
        case KeyPress:
            if (m_workerActiveId.load() != 0 &&
                event.xkey.keycode == XKeysymToKeycode(display, XK_Escape)) {
                m_bridge->deliver(3, m_workerActiveId, m_workerActiveAction,
                                  m_workerActiveRoot, false, 0);
                m_workerActiveId.store(0);
                XUngrabPointer(display, CurrentTime);
                XUngrabKeyboard(display, CurrentTime);
            }
            break;
        default:
            break;
        }
    }

    X11GestureBridge* m_bridge = nullptr;
    Handler m_handler;
    FailureHandler m_failure;
    StateHandler m_stateHandler;
    GlobalMouseConfiguration m_configuration;
    bool m_started = false;
    QTimer m_previewTimer;
    std::atomic<quint64> m_nextId{0};
    quint64 m_previewId = 0;
    int m_previewAction = 0;

    std::thread m_workerThread;
    std::atomic_bool m_workerRunning{false};
    std::atomic_bool m_workerReady{false};
    std::atomic<quint64> m_workerActiveId{0};
    int m_workerActiveAction = 0;
    int m_workerActiveButton = 0;
    QPointF m_workerActiveRoot;
    std::mutex m_taskMutex;
    std::vector<Task> m_tasks;
    int m_wakePipe[2] = {-1, -1};
};

std::unique_ptr<GlobalMouseBackend> createX11GlobalMouseBackend() {
    return std::make_unique<X11GlobalMouseBackend>();
}

} // namespace snow_shot::presentation

#include "x11globalmousebackend.moc"
