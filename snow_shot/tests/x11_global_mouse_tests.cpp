// SPDX-License-Identifier: GPL-3.0-or-later
// Xvfb acceptance for the X11 global-mouse gesture fallback. Passive button
// grabs on the root window must turn the configured chord into Begin/Update/
// Finish drag events, and Escape must cancel an active drag.
#include "snow_shot/presentation/globalmousemanager.h"

#include "x11globalmousebackend_p.h"

// Qt headers must precede Xlib: Xlib's Status/Bool/None macros otherwise
// rewrite declarations in Qt headers that have not been included yet.
#include <QEventLoop>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QPointF>
#include <QThread>

#include "x11input_p.h"

// Xlib defines these as macros, which would rewrite scoped C++ names such as
// GlobalMousePermissionState::Status.
#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

namespace {

using snow_shot::presentation::GlobalMouseBackend;
using snow_shot::presentation::GlobalMouseConfiguration;
using snow_shot::presentation::GlobalMouseCoordinateSpace;
using snow_shot::presentation::GlobalMouseDragEvent;
using snow_shot::presentation::GlobalMouseModifier;
using snow_shot::presentation::GlobalMouseModifiers;
using snow_shot::presentation::GlobalMousePermissionState;
using snow_shot::presentation::GlobalMouseBinding;
using snow_shot::presentation::createX11GlobalMouseBackend;
using snow_shot::presentation::settings::SettingsGlobalMouseAction;

struct DisplayCloser {
    void operator()(Display* display) const {
        if (display != nullptr)
            XCloseDisplay(display);
    }
};
using DisplayPtr = std::unique_ptr<Display, DisplayCloser>;

[[noreturn]] void fail(const char* message) {
    std::cerr << message << '\n';
    std::exit(1);
}

void require(bool condition, const char* message) {
    if (!condition)
        fail(message);
}

template <typename Predicate> bool waitFor(Predicate ready, int timeoutMilliseconds = 5000) {
    QElapsedTimer deadline;
    deadline.start();
    while (!ready() && deadline.elapsed() < timeoutMilliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(2);
    }
    return ready();
}

void injectModifier(Display* display, KeySym symbol, bool pressed) {
    snow_shot::platform::linux::x11::xtstApi()->testFakeKeyEvent(
        display, XKeysymToKeycode(display, symbol), pressed ? True : False, 0);
    XFlush(display);
}

void injectButton(Display* display, int button, bool pressed) {
    snow_shot::platform::linux::x11::xtstApi()->testFakeButtonEvent(display, button,
                                                                    pressed ? True : False, 0);
    XFlush(display);
}

void injectMotion(Display* display, int x, int y) {
    snow_shot::platform::linux::x11::xtstApi()->testFakeMotionEvent(
        display, DefaultScreen(display), x, y, 0);
    XFlush(display);
}

bool hasKind(const std::vector<GlobalMouseDragEvent>& events, GlobalMouseDragEvent::Kind kind) {
    for (const auto& event : events)
        if (event.kind == kind)
            return true;
    return false;
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    if (!QGuiApplication::platformName().startsWith(QStringLiteral("xcb")))
        return 77;
    if (snow_shot::platform::linux::x11::xtstApi() == nullptr) {
        std::cerr << "libXtst is unavailable\n";
        return 77;
    }
    DisplayPtr display(XOpenDisplay(nullptr));
    require(display != nullptr, "could not open the X11 display");

    auto backend = createX11GlobalMouseBackend();
    require(backend != nullptr, "the X11 global mouse backend must be created");
    GlobalMouseConfiguration configuration;
    configuration.captureAvailable = true;
    configuration.bindings.push_back(
        GlobalMouseBinding{SettingsGlobalMouseAction::ScreenshotCopy, GlobalMouseModifier::Control,
                           Qt::RightButton});
    backend->configure(configuration);

    std::vector<GlobalMouseDragEvent> events;
    backend->start([&events](GlobalMouseDragEvent event) { events.push_back(std::move(event)); },
                   [](quint32) { fail("the X11 backend must not fail to start under Xvfb"); });
    require(waitFor([&backend] {
                return backend->permissionState().status ==
                       GlobalMousePermissionState::Status::Ready;
            }),
            "the X11 backend must become ready");
    // Grab requests are posted to the worker; give it a poll cycle to apply them.
    QThread::msleep(200);

    injectModifier(display.get(), XK_Control_L, true);
    injectMotion(display.get(), 180, 160);
    QThread::msleep(40);
    injectButton(display.get(), 3, true);
    require(waitFor([&events] { return hasKind(events, GlobalMouseDragEvent::Kind::Begin); }),
            "Ctrl+Right must begin a global mouse drag");

    const quint64 firstId = events.front().id;
    require(firstId != 0, "drag events must carry a nonzero id");
    require(events.front().action == SettingsGlobalMouseAction::ScreenshotCopy,
            "drag events must carry the configured action");
    require(events.front().coordinateSpace == GlobalMouseCoordinateSpace::DesktopPoints,
            "X11 drag events must use desktop point coordinates");
    require(qAbs(events.front().position.x() - 180) <= 1 &&
                qAbs(events.front().position.y() - 160) <= 1,
            "the begin event must use the X11 root position");

    injectMotion(display.get(), 230, 200);
    QThread::msleep(40);
    injectMotion(display.get(), 260, 240);
    require(waitFor([&events] { return hasKind(events, GlobalMouseDragEvent::Kind::Update); }),
            "dragging must produce update events");
    for (const auto& event : events) {
        if (event.kind == GlobalMouseDragEvent::Kind::Update)
            require(event.id == firstId, "all drag events must share one id");
    }

    injectButton(display.get(), 3, false);
    require(waitFor([&events] { return hasKind(events, GlobalMouseDragEvent::Kind::Finish); }),
            "releasing the button must finish the drag");
    injectModifier(display.get(), XK_Control_L, false);

    const std::size_t beforeCancel = events.size();
    injectModifier(display.get(), XK_Control_L, true);
    injectMotion(display.get(), 300, 260);
    QThread::msleep(40);
    injectButton(display.get(), 3, true);
    require(waitFor([&events, beforeCancel] {
                return events.size() > beforeCancel &&
                       events.back().kind == GlobalMouseDragEvent::Kind::Begin;
            }),
            "a second Ctrl+Right drag must begin");
    injectModifier(display.get(), XK_Escape, true);
    injectModifier(display.get(), XK_Escape, false);
    require(waitFor([&events] { return hasKind(events, GlobalMouseDragEvent::Kind::Cancel); }),
            "Escape must cancel an active X11 drag");
    injectButton(display.get(), 3, false);
    injectModifier(display.get(), XK_Control_L, false);

    backend->stop();
    std::cout << "x11 global mouse tests passed\n";
    return 0;
}
