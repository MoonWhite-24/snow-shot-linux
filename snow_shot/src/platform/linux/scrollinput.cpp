// SPDX-License-Identifier: GPL-3.0-or-later
// Adaptive scrolling-capture wheel input. On X11 the XTEST extension injects
// wheel button events at the selection center; on Wayland this reports
// Unsupported and the overlay relies on its input region hole instead.
#include "snow_shot/platform/screenshotnative.h"

#include <QGuiApplication>
#include <QMutex>
#include <QMutexLocker>

#include "x11input_p.h"

#include <X11/Xlib.h>

// Xlib defines these as macros, which would rewrite scoped C++ names such as
// GlobalMousePermissionState::Status and ScrollInputResult::Status.
#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif

namespace snow_shot::platform {
namespace {

struct ScrollDisplay {
    QMutex mutex;
    Display* display = nullptr;
    bool testAvailable = false;
    bool queried = false;
};

ScrollDisplay& scrollDisplayState() {
    static ScrollDisplay state;
    return state;
}

Display* ensureDisplay(ScrollDisplay& state) {
    if (state.display == nullptr) {
        state.display = XOpenDisplay(nullptr);
        state.queried = false;
    }
    if (state.display != nullptr && !state.queried) {
        int eventBase = 0;
        int errorBase = 0;
        int major = 0;
        int minor = 0;
        const snow_shot::platform::linux::x11::XtstApi* api = snow_shot::platform::linux::x11::xtstApi();
        state.testAvailable =
            api != nullptr &&
            api->testQueryExtension(state.display, &eventBase, &errorBase, &major, &minor) != 0;
        state.queried = true;
    }
    return state.display;
}

bool isX11Session() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("xcb"));
}

} // namespace

bool screenshotScrollPermission() {
    if (!isX11Session())
        return false;
    ScrollDisplay& state = scrollDisplayState();
    QMutexLocker lock(&state.mutex);
    return ensureDisplay(state) != nullptr && state.testAvailable;
}

ScrollInputResult sendScreenshotScroll(const QRect& desktopSelection, const QPoint& delta) {
    if (desktopSelection.isEmpty() || delta.isNull() || !isX11Session())
        return {windows::ScrollInputResult::Status::InvalidRequest, 0};
    ScrollDisplay& state = scrollDisplayState();
    QMutexLocker lock(&state.mutex);
    Display* display = ensureDisplay(state);
    const snow_shot::platform::linux::x11::XtstApi* api = snow_shot::platform::linux::x11::xtstApi();
    if (display == nullptr || api == nullptr || !state.testAvailable)
        return {windows::ScrollInputResult::Status::Unsupported, 0};

    const int button = delta.x() != 0 ? (delta.x() > 0 ? 7 : 6) : (delta.y() < 0 ? 5 : 4);
    const QPoint center = desktopSelection.center();

    Window root = DefaultRootWindow(display);
    Window rootReturn = 0;
    Window childReturn = 0;
    int rootX = 0;
    int rootY = 0;
    int winX = 0;
    int winY = 0;
    unsigned int mask = 0;
    if (XQueryPointer(display, root, &rootReturn, &childReturn, &rootX, &rootY, &winX, &winY,
                      &mask) == 0)
        return {windows::ScrollInputResult::Status::CoordinateFailure, 0};

    const bool warp = !desktopSelection.contains(QPoint(rootX, rootY));
    if (warp && api->testFakeMotionEvent(display, DefaultScreen(display), center.x(), center.y(),
                                         CurrentTime) == 0)
        return {windows::ScrollInputResult::Status::PostFailed, 0};

    const bool pressed = api->testFakeButtonEvent(display, button, True, CurrentTime) != 0;
    const bool released =
        pressed && api->testFakeButtonEvent(display, button, False, CurrentTime) != 0;
    if (warp)
        api->testFakeMotionEvent(display, DefaultScreen(display), rootX, rootY, CurrentTime);
    XFlush(display);
    if (!released)
        return {windows::ScrollInputResult::Status::PostFailed, 0};
    return {windows::ScrollInputResult::Status::Posted, 0};
}

} // namespace snow_shot::platform
