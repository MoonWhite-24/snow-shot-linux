// SPDX-License-Identifier: GPL-3.0-or-later
// X11 global shortcuts through XGrabKey. Used when KGlobalAccel and the
// xdg-desktop-portal GlobalShortcuts interface are both unavailable.
//
// All Xlib calls run on one dedicated thread with a private Display. The GUI
// thread talks to it through a task queue woken by a pipe, so neither Xlib's
// per-display thread affinity nor XNextEvent blocking affects the UI.
#include "x11globalshortcutbackend_p.h"
#include "../../presentation/services/globalshortcutbackend_p.h"
#include "shortcutkeynames_p.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeySequence>
#include <QMetaObject>
#include <QString>

#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>

// Xlib defines None as a macro, which would corrupt
// GlobalShortcutFailureReason::None below.
#undef None

#include <atomic>
#include <cerrno>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <poll.h>
#include <set>
#include <thread>
#include <unistd.h>
#include <utility>

namespace snow_shot::presentation {
namespace {

// XGrabKey reports conflicts asynchronously through the X error handler. Only
// our private display uses Xlib in this process, so a minimal handler that
// records BadAccess (and swallows the rest) is safe.
std::atomic<int> g_lastX11Error{0};

int x11GrabErrorHandler(Display* display, XErrorEvent* event) {
    Q_UNUSED(display);
    if (event != nullptr)
        g_lastX11Error.store(event->error_code, std::memory_order_relaxed);
    return 0;
}

constexpr unsigned kShortcutModifierMask = ControlMask | ShiftMask | Mod1Mask | Mod4Mask;

struct ParsedShortcut {
    QString keyName;
    unsigned modifiers = 0;
    bool valid = false;
};

ParsedShortcut parseShortcut(const shortcuts::ShortcutBinding& binding) {
    const QKeySequence sequence(binding.portableText);
    if (sequence.isEmpty())
        return {};
    const QKeyCombination combination = sequence[0];
    ParsedShortcut parsed;
    parsed.keyName = platform::linux::xkbKeyNameForQtKey(combination.key());
    if (parsed.keyName.isEmpty())
        return {};
    const Qt::KeyboardModifiers modifiers = combination.keyboardModifiers();
    if (modifiers.testFlag(Qt::ControlModifier))
        parsed.modifiers |= ControlMask;
    if (modifiers.testFlag(Qt::ShiftModifier))
        parsed.modifiers |= ShiftMask;
    if (modifiers.testFlag(Qt::AltModifier))
        parsed.modifiers |= Mod1Mask;
    if (modifiers.testFlag(Qt::MetaModifier))
        parsed.modifiers |= Mod4Mask;
    parsed.valid = true;
    return parsed;
}

// CapsLock and NumLock must not prevent a grab from matching.
const unsigned* modifierVariants(unsigned modifiers, std::size_t& count) {
    static thread_local unsigned variants[4];
    variants[0] = modifiers;
    variants[1] = modifiers | LockMask;
    variants[2] = modifiers | Mod2Mask;
    variants[3] = modifiers | LockMask | Mod2Mask;
    count = 4;
    return variants;
}

struct GrabSignature {
    int keycode = 0;
    unsigned modifiers = 0;
    bool operator<(const GrabSignature& other) const {
        return keycode < other.keycode || (keycode == other.keycode && modifiers < other.modifiers);
    }
};

} // namespace

class X11GlobalShortcutBackend final : public GlobalShortcutBackend {
  public:
    X11GlobalShortcutBackend();
    ~X11GlobalShortcutBackend() override;

    void setActivationHandler(ActivationHandler handler) override;
    [[nodiscard]] GlobalShortcutValidationResult
    validateShortcut(const shortcuts::ShortcutBinding& binding) const override;
    [[nodiscard]] GlobalShortcutBackendResult
    registerShortcut(int registrationId, const shortcuts::ShortcutBinding& binding) override;
    void unregisterShortcut(int registrationId) override;
    [[nodiscard]] bool available() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

struct X11GlobalShortcutBackend::Impl {
    ~Impl() {
        stop();
    }

    bool m_ready = false;

    bool start() {
        int fds[2] = {-1, -1};
        if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0)
            return false;
        m_wakeRead = fds[0];
        m_wakeWrite = fds[1];

        std::promise<bool> ready;
        std::future<bool> readyFuture = ready.get_future();
        m_thread =
            std::thread([this, ready = std::move(ready)]() mutable { run(std::move(ready)); });
        m_ready = readyFuture.get();
        if (!m_ready)
            stop();
        return m_ready;
    }

    void stop() {
        if (m_thread.joinable()) {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_stopping.store(true, std::memory_order_release);
            }
            wake();
            m_thread.join();
        }
        m_alivePtr->store(false, std::memory_order_release);
        if (m_wakeRead >= 0) {
            ::close(m_wakeRead);
            m_wakeRead = -1;
        }
        if (m_wakeWrite >= 0) {
            ::close(m_wakeWrite);
            m_wakeWrite = -1;
        }
    }

    void run(std::promise<bool> ready) {
        Display* display = XOpenDisplay(nullptr);
        if (display == nullptr) {
            ready.set_value(false);
            return;
        }
        m_display = display;
        XSetErrorHandler(x11GrabErrorHandler);
        // Repeated presses must not retrigger a shortcut until the key is
        // released; the server then reports one KeyPress per physical press.
        XkbSetDetectableAutoRepeat(display, True, nullptr);
        // Passive key grabs only activate when the grab window is the focus
        // window or one of its ancestors. The root window is an ancestor of
        // every toplevel, so grabbing there gives compositor-independent global
        // shortcuts; selecting KeyPress here receives the grabbed key events.
        m_window = DefaultRootWindow(display);
        XSelectInput(display, m_window, KeyPressMask | KeyReleaseMask);
        XSync(display, False);
        ready.set_value(true);

        const int x11Fd = ConnectionNumber(display);
        while (!m_stopping.load(std::memory_order_acquire)) {
            runTasks();
            pollfd fds[2] = {{x11Fd, POLLIN, 0}, {m_wakeRead, POLLIN, 0}};
            const int result = ::poll(fds, 2, -1);
            if (result < 0 && errno != EINTR)
                break;
            if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL) ||
                fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
                break;
            }
            if (fds[1].revents & POLLIN) {
                char buffer[64];
                while (::read(m_wakeRead, buffer, sizeof(buffer)) > 0) {
                }
            }
            if (fds[0].revents & POLLIN) {
                while (XPending(display) > 0) {
                    XEvent event{};
                    XNextEvent(display, &event);
                    handleEvent(event);
                }
            }
            runTasks();
        }

        for (const auto& entry : m_grabs) {
            std::size_t count = 0;
            const unsigned* variants = modifierVariants(entry.first.modifiers, count);
            for (std::size_t index = 0; index < count; ++index)
                XUngrabKey(display, entry.first.keycode, variants[index], m_window);
        }
        m_grabs.clear();
        m_window = 0;
        XCloseDisplay(display);
        m_display = nullptr;
    }

    void handleEvent(const XEvent& event) {
        if (event.type != KeyPress && event.type != KeyRelease)
            return;
        const XKeyEvent& key = event.xkey;
        const GrabSignature signature{key.keycode, key.state & kShortcutModifierMask};
        if (event.type == KeyPress) {
            const auto found = m_grabs.find(signature);
            if (found == m_grabs.end())
                return;
            if (m_pressed.insert(signature).second)
                activate(found->second);
        } else {
            m_pressed.erase(signature);
        }
    }

    void activate(int registrationId) {
        ActivationHandler handler;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            handler = m_handler;
        }
        QCoreApplication* app = QCoreApplication::instance();
        if (!handler || app == nullptr)
            return;
        const std::shared_ptr<std::atomic_bool> alive = m_alivePtr;
        QMetaObject::invokeMethod(
            app,
            [alive, handler = std::move(handler), registrationId] {
                if (alive->load(std::memory_order_acquire) && handler)
                    handler(registrationId);
            },
            Qt::QueuedConnection);
    }

    void wake() {
        if (m_wakeWrite >= 0) {
            const char byte = 1;
            const ssize_t ignored = ::write(m_wakeWrite, &byte, 1);
            Q_UNUSED(ignored);
        }
    }

    void post(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_tasks.push_back(std::move(task));
        }
        wake();
    }

    void runTasks() {
        for (;;) {
            std::function<void()> task;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_tasks.empty())
                    return;
                task = std::move(m_tasks.front());
                m_tasks.pop_front();
            }
            task();
        }
    }

    void invokeSync(const std::function<void()>& task) {
        if (!m_thread.joinable() || std::this_thread::get_id() == m_thread.get_id()) {
            task();
            return;
        }
        auto promise = std::make_shared<std::promise<void>>();
        std::future<void> future = promise->get_future();
        post([task, promise] {
            task();
            promise->set_value();
        });
        future.wait();
    }

    GlobalShortcutBackendResult registerOnWorker(int registrationId,
                                                 const shortcuts::ShortcutBinding& binding) {
        unregisterOnWorker(registrationId);
        const ParsedShortcut parsed = parseShortcut(binding);
        if (!parsed.valid || m_display == nullptr)
            return {false, GlobalShortcutFailureReason::InvalidShortcut, 0};
        const KeySym keysym = XStringToKeysym(parsed.keyName.toLatin1().constData());
        if (keysym == NoSymbol)
            return {false, GlobalShortcutFailureReason::InvalidShortcut, 0};
        const KeyCode keycode = XKeysymToKeycode(m_display, keysym);
        if (keycode == 0)
            return {false, GlobalShortcutFailureReason::InvalidShortcut, 0};

        const GrabSignature signature{keycode, parsed.modifiers};
        for (const auto& entry : m_grabs) {
            if (entry.first.keycode == keycode && entry.first.modifiers == parsed.modifiers)
                return {false, GlobalShortcutFailureReason::AlreadyInUse, 0};
        }

        std::size_t count = 0;
        const unsigned* variants = modifierVariants(parsed.modifiers, count);
        g_lastX11Error.store(0, std::memory_order_relaxed);
        for (std::size_t index = 0; index < count; ++index) {
            XGrabKey(m_display, keycode, variants[index], m_window, False, GrabModeAsync,
                     GrabModeAsync);
        }
        XSync(m_display, False);
        const int grabError = g_lastX11Error.load(std::memory_order_relaxed);
        if (grabError != 0) {
            for (std::size_t index = 0; index < count; ++index)
                XUngrabKey(m_display, keycode, variants[index], m_window);
            XSync(m_display, False);
            return {false,
                    grabError == BadAccess ? GlobalShortcutFailureReason::AlreadyInUse
                                           : GlobalShortcutFailureReason::SystemError,
                    grabError};
        }
        m_grabs[signature] = registrationId;
        return {true, GlobalShortcutFailureReason::None, 0};
    }

    void unregisterOnWorker(int registrationId) {
        if (m_display == nullptr)
            return;
        for (auto it = m_grabs.begin(); it != m_grabs.end();) {
            if (it->second != registrationId) {
                ++it;
                continue;
            }
            std::size_t count = 0;
            const unsigned* variants = modifierVariants(it->first.modifiers, count);
            for (std::size_t index = 0; index < count; ++index)
                XUngrabKey(m_display, it->first.keycode, variants[index], m_window);
            m_pressed.erase(it->first);
            it = m_grabs.erase(it);
        }
        XSync(m_display, False);
    }

    GlobalShortcutValidationResult
    validateOnWorker(const shortcuts::ShortcutBinding& binding) const {
        GlobalShortcutValidationResult result;
        result.binding = binding;
        result.shortcut = binding.portableText;
        const ParsedShortcut parsed = parseShortcut(binding);
        if (!parsed.valid || m_display == nullptr) {
            result.failureReason = GlobalShortcutFailureReason::InvalidShortcut;
            return result;
        }
        const KeySym keysym = XStringToKeysym(parsed.keyName.toLatin1().constData());
        if (keysym == NoSymbol || XKeysymToKeycode(m_display, keysym) == 0) {
            result.failureReason = GlobalShortcutFailureReason::InvalidShortcut;
            return result;
        }
        result.supported = true;
        result.failureReason = GlobalShortcutFailureReason::None;
        return result;
    }

    std::thread m_thread;
    mutable std::mutex m_mutex;
    std::deque<std::function<void()>> m_tasks;
    std::atomic_bool m_stopping{false};
    std::shared_ptr<std::atomic_bool> m_alivePtr = std::make_shared<std::atomic_bool>(true);
    Display* m_display = nullptr;
    Window m_window = 0;
    int m_wakeRead = -1;
    int m_wakeWrite = -1;
    std::map<GrabSignature, int> m_grabs;
    std::set<GrabSignature> m_pressed;
    ActivationHandler m_handler;
};

X11GlobalShortcutBackend::X11GlobalShortcutBackend() : m_impl(std::make_unique<Impl>()) {
    m_impl->start();
}

bool X11GlobalShortcutBackend::available() const {
    return m_impl->m_ready;
}

X11GlobalShortcutBackend::~X11GlobalShortcutBackend() = default;

void X11GlobalShortcutBackend::setActivationHandler(ActivationHandler handler) {
    std::lock_guard<std::mutex> lock(m_impl->m_mutex);
    m_impl->m_handler = std::move(handler);
}

GlobalShortcutValidationResult
X11GlobalShortcutBackend::validateShortcut(const shortcuts::ShortcutBinding& binding) const {
    GlobalShortcutValidationResult result;
    m_impl->invokeSync([this, &binding, &result] { result = m_impl->validateOnWorker(binding); });
    return result;
}

GlobalShortcutBackendResult
X11GlobalShortcutBackend::registerShortcut(int registrationId,
                                           const shortcuts::ShortcutBinding& binding) {
    GlobalShortcutBackendResult result;
    m_impl->invokeSync([this, registrationId, &binding, &result] {
        result = m_impl->registerOnWorker(registrationId, binding);
    });
    return result;
}

void X11GlobalShortcutBackend::unregisterShortcut(int registrationId) {
    m_impl->invokeSync([this, registrationId] { m_impl->unregisterOnWorker(registrationId); });
}

bool x11GlobalShortcutsSupported() {
    if (QGuiApplication::platformName() != QLatin1String("xcb"))
        return false;
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr)
        return false;
    XCloseDisplay(display);
    return true;
}

std::unique_ptr<GlobalShortcutBackend> createX11GlobalShortcutBackend() {
    auto backend = std::make_unique<X11GlobalShortcutBackend>();
    if (!backend->available())
        return nullptr;
    return backend;
}

} // namespace snow_shot::presentation
