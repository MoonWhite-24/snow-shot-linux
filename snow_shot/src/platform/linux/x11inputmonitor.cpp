// SPDX-License-Identifier: GPL-3.0-or-later
#include "x11inputmonitor_p.h"

#include <QGuiApplication>

#include "x11input_p.h"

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

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace snow_shot::platform::linux {
namespace {

using Api = x11::XtstApi;

// RECORD delivers raw X11 protocol events, not the larger client-side XEvent
// structure. Device events share this 32-byte wire layout; casting the data to
// XEvent would read the wrong offsets for buttons, keys and root coordinates.
struct WireDeviceEvent {
    std::uint8_t type;
    std::uint8_t detail;
    std::uint16_t sequence;
    std::uint32_t time;
    std::uint32_t root;
    std::uint32_t event;
    std::uint32_t child;
    std::int16_t rootX;
    std::int16_t rootY;
    std::int16_t eventX;
    std::int16_t eventY;
    std::uint16_t state;
    std::uint8_t sameScreen;
    std::uint8_t padding;
} __attribute__((packed));
static_assert(sizeof(WireDeviceEvent) == 32);

int qtModifiers(unsigned state) {
    int modifiers = 0;
    if (state & ControlMask)
        modifiers |= Qt::ControlModifier;
    if (state & ShiftMask)
        modifiers |= Qt::ShiftModifier;
    if (state & Mod1Mask)
        modifiers |= Qt::AltModifier;
    if (state & Mod4Mask)
        modifiers |= Qt::MetaModifier;
    return modifiers;
}

int qtKeyFromKeysym(KeySym sym) {
    if (sym >= XK_a && sym <= XK_z)
        return Qt::Key_A + static_cast<int>(sym - XK_a);
    if (sym >= XK_A && sym <= XK_Z)
        return Qt::Key_A + static_cast<int>(sym - XK_A);
    if (sym >= XK_0 && sym <= XK_9)
        return Qt::Key_0 + static_cast<int>(sym - XK_0);
    switch (sym) {
    case XK_space:
        return Qt::Key_Space;
    case XK_Return:
        return Qt::Key_Return;
    case XK_KP_Enter:
        return Qt::Key_Enter;
    case XK_BackSpace:
        return Qt::Key_Backspace;
    case XK_Tab:
        return Qt::Key_Tab;
    case XK_Escape:
        return Qt::Key_Escape;
    case XK_Delete:
        return Qt::Key_Delete;
    case XK_Insert:
        return Qt::Key_Insert;
    case XK_Home:
        return Qt::Key_Home;
    case XK_End:
        return Qt::Key_End;
    case XK_Page_Up:
        return Qt::Key_PageUp;
    case XK_Page_Down:
        return Qt::Key_PageDown;
    case XK_Left:
        return Qt::Key_Left;
    case XK_Right:
        return Qt::Key_Right;
    case XK_Up:
        return Qt::Key_Up;
    case XK_Down:
        return Qt::Key_Down;
    case XK_Control_L:
    case XK_Control_R:
        return Qt::Key_Control;
    case XK_Shift_L:
    case XK_Shift_R:
        return Qt::Key_Shift;
    case XK_Alt_L:
    case XK_Alt_R:
        return Qt::Key_Alt;
    case XK_Super_L:
    case XK_Super_R:
        return Qt::Key_Meta;
    case XK_Caps_Lock:
        return Qt::Key_CapsLock;
    case XK_Num_Lock:
        return Qt::Key_NumLock;
    case XK_Scroll_Lock:
        return Qt::Key_ScrollLock;
    case XK_Print:
        return Qt::Key_Print;
    case XK_Pause:
        return Qt::Key_Pause;
    case XK_Menu:
        return Qt::Key_Menu;
    default:
        break;
    }
    if (sym >= XK_F1 && sym <= XK_F24)
        return Qt::Key_F1 + static_cast<int>(sym - XK_F1);
    if (sym >= 0x20 && sym <= 0x7e)
        return static_cast<int>(sym);
    return 0;
}

} // namespace

struct X11InputMonitor::Impl {
    Display* display = nullptr;
    Display* controlDisplay = nullptr;
    XRecordContext context = 0;
    std::thread recordThread;
    std::thread pumpThread;
    std::atomic_bool running{false};
    std::mutex startMutex;
    std::condition_variable startCondition;
    bool started = false;
    // Keycode -> Qt key, built before RECORD starts. Calling
    // XkbKeycodeToKeysym from inside the callback can issue Xlib requests while
    // libXtst is still decoding a multi-event reply, which truncates the reply.
    std::array<int, 256> keyMap{};

    static void intercept(XPointer closure, XRecordInterceptData* data) {
        auto* self = reinterpret_cast<Impl*>(closure);
        if (self == nullptr || data == nullptr)
            return;
        if (data->category == XRecordStartOfData) {
            {
                std::lock_guard<std::mutex> lock(self->startMutex);
                self->started = true;
            }
            self->startCondition.notify_all();
        }
        if (self->running.load(std::memory_order_relaxed) &&
            (data->category == XRecordFromServer || data->category == XRecordFromClient) &&
            data->data != nullptr) {
            const auto* event = reinterpret_cast<const WireDeviceEvent*>(data->data);
            switch (event->type) {
            case MotionNotify:
                self->emitInput(0, event->rootX, event->rootY, 0, 0,
                                qtModifiers(event->state), false);
                break;
            case ButtonPress:
            case ButtonRelease:
                self->emitInput(1, event->rootX, event->rootY, event->detail, 0,
                                qtModifiers(event->state), event->type == ButtonPress);
                break;
            case KeyPress:
            case KeyRelease:
                self->emitInput(2, event->rootX, event->rootY, 0, self->keyMap[event->detail],
                                qtModifiers(event->state), event->type == KeyPress);
                break;
            default:
                break;
            }
        }
        if (const Api* api = x11::xtstApi())
            api->recordFreeData(data);
    }

    void finishStart() {
        {
            std::lock_guard<std::mutex> lock(startMutex);
            started = true;
        }
        startCondition.notify_all();
    }

    void runRecorder() {
        const Api* api = x11::xtstApi();
        if (api == nullptr) {
            finishStart();
            return;
        }
        for (int keycode = 8; keycode < 256; ++keycode)
            keyMap[keycode] =
                qtKeyFromKeysym(XkbKeycodeToKeysym(display, static_cast<KeyCode>(keycode), 0, 0));
        // The RECORD context belongs to this connection, so it is enabled here.
        // Blocking mode reads replies continuously and never drops bursts.
        // stop() disables the context from the control connection to unblock it.
        api->recordEnableContext(display, context, &Impl::intercept,
                                 reinterpret_cast<XPointer>(this));
        // A spontaneous end (server shutdown) must not close the control
        // connection while the pump thread is still using it. stop() owns that
        // connection and closes it after both threads have joined.
        running.store(false, std::memory_order_release);
        finishStart();
        api->recordFreeContext(display, context);
        context = 0;
        XCloseDisplay(display);
        display = nullptr;
    }

    void runPump() {
        // X servers can hold RECORD data until another client completes a round
        // trip. This connection is only used by this thread until stop().
        auto lastPump = std::chrono::steady_clock::now();
        while (running.load(std::memory_order_relaxed)) {
            const auto now = std::chrono::steady_clock::now();
            if (now - lastPump >= std::chrono::milliseconds(8)) {
                XSync(controlDisplay, False);
                lastPump = now;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    void emitInput(int kind, int x, int y, int button, int key, int modifiers, bool pressed) {
        emit q->inputEvent(kind, QPointF(x, y), button, key, modifiers, pressed);
    }

    X11InputMonitor* q = nullptr;
};

X11InputMonitor::X11InputMonitor(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>()) {
    m_impl->q = this;
}

X11InputMonitor::~X11InputMonitor() {
    stop();
}

bool X11InputMonitor::start(QString* error) {
    if (running())
        return true;
    if (m_impl->recordThread.joinable() || m_impl->pumpThread.joinable()) {
        if (!m_impl->running.load()) {
            if (m_impl->recordThread.joinable())
                m_impl->recordThread.join();
            if (m_impl->pumpThread.joinable())
                m_impl->pumpThread.join();
        } else if (error != nullptr) {
            *error = QStringLiteral("The X11 input monitor is still stopping");
            return false;
        }
    }
    const Api* api = x11::xtstApi();
    if (api == nullptr) {
        if (error != nullptr)
            *error = QStringLiteral("The X11 RECORD extension is unavailable");
        return false;
    }
    // RECORD contexts belong to the client connection that created them; a
    // second connection cannot enable them (XRecordBadContext). Create and
    // enable on one worker-owned connection, and use the control connection
    // only to disable, which the server accepts from another client.
    m_impl->display = XOpenDisplay(nullptr);
    m_impl->controlDisplay = XOpenDisplay(nullptr);
    if (m_impl->display == nullptr || m_impl->controlDisplay == nullptr) {
        if (m_impl->display != nullptr)
            XCloseDisplay(m_impl->display);
        if (m_impl->controlDisplay != nullptr)
            XCloseDisplay(m_impl->controlDisplay);
        m_impl->display = nullptr;
        m_impl->controlDisplay = nullptr;
        if (error != nullptr)
            *error = QStringLiteral("Could not open the X11 display for input monitoring");
        return false;
    }
    XRecordRange* range = api->recordAllocRange();
    if (range == nullptr) {
        XCloseDisplay(m_impl->display);
        XCloseDisplay(m_impl->controlDisplay);
        m_impl->display = nullptr;
        m_impl->controlDisplay = nullptr;
        if (error != nullptr)
            *error = QStringLiteral("Could not allocate the X11 RECORD range");
        return false;
    }
    range->device_events.first = KeyPress;
    range->device_events.last = MotionNotify;
    XRecordClientSpec clients = XRecordAllClients;
    m_impl->context = api->recordCreateContext(m_impl->display, 0, &clients, 1, &range, 1);
    XFree(range);
    if (m_impl->context == 0) {
        XCloseDisplay(m_impl->display);
        XCloseDisplay(m_impl->controlDisplay);
        m_impl->display = nullptr;
        m_impl->controlDisplay = nullptr;
        if (error != nullptr)
            *error = QStringLiteral("Could not create the X11 RECORD context");
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_impl->startMutex);
        m_impl->started = false;
    }
    m_impl->running.store(true, std::memory_order_release);
    Impl* impl = m_impl.get();
    impl->pumpThread = std::thread([impl] { impl->runPump(); });
    impl->recordThread = std::thread([impl] { impl->runRecorder(); });
    return true;
}

void X11InputMonitor::stop() {
    if (!m_impl)
        return;
    m_impl->running.store(false, std::memory_order_release);
    if (m_impl->pumpThread.joinable())
        m_impl->pumpThread.join();
    if (!m_impl->recordThread.joinable())
        return;
    {
        std::unique_lock<std::mutex> lock(m_impl->startMutex);
        m_impl->startCondition.wait_for(lock, std::chrono::seconds(2),
                                        [this] { return m_impl->started; });
    }
    const Api* api = x11::xtstApi();
    if (m_impl->context != 0 && m_impl->controlDisplay != nullptr && api != nullptr) {
        api->recordDisableContext(m_impl->controlDisplay, m_impl->context);
        XSync(m_impl->controlDisplay, False);
    }
    m_impl->recordThread.join();
    if (m_impl->controlDisplay != nullptr) {
        XCloseDisplay(m_impl->controlDisplay);
        m_impl->controlDisplay = nullptr;
    }
}

bool X11InputMonitor::running() const {
    return m_impl && m_impl->running.load(std::memory_order_acquire);
}

} // namespace snow_shot::platform::linux
