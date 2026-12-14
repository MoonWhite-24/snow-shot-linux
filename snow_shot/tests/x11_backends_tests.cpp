// SPDX-License-Identifier: GPL-3.0-or-later
// Xvfb acceptance for the adaptive X11 backends: root-window capture, the
// ShapeInput scrolling hole, XTest wheel injection and the RECORD-based input
// monitor used by recording effects when the KWin plugin is absent.
#include "snow_shot/platform/linux/x11screenshot.h"
#include "snow_shot/platform/screenshotnative.h"

// Qt headers must precede Xlib: Xlib's Status/Bool/None macros otherwise
// rewrite declarations in Qt headers that have not been included yet.
#include <QApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QPointF>
#include <QRegion>
#include <QThread>
#include <QWidget>

#include "x11input_p.h"

// Xlib defines these as macros, which would rewrite scoped C++ names such as
// GlobalMousePermissionState::Status in later Qt headers.
#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif

#include "x11inputmonitor_p.h"
#include "x11windowshape_p.h"

#include <X11/Xlib.h>
#include <X11/extensions/shape.h>
#include <X11/keysym.h>

#include <dlfcn.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

namespace {

using snow_shot::platform::linux::X11InputMonitor;
using snow_shot::platform::linux::x11::xextApi;
using snow_shot::platform::linux::x11::xtstApi;

struct DisplayCloser {
    void operator()(Display* display) const {
        if (display != nullptr)
            XCloseDisplay(display);
    }
};
using DisplayPtr = std::unique_ptr<Display, DisplayCloser>;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool onX11() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("xcb"));
}

template <typename Predicate> bool waitFor(Predicate ready, int timeoutMilliseconds = 4000) {
    QElapsedTimer deadline;
    deadline.start();
    while (!ready() && deadline.elapsed() < timeoutMilliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QThread::msleep(2);
    }
    return ready();
}

void shapeRegionScalesForHidpi() {
    using snow_shot::platform::linux::x11WindowInputRegion;
    require(x11WindowInputRegion(QRegion(QRect(12, 14, 60, 40)), 2.0) ==
                QRegion(QRect(24, 28, 120, 80)),
            "ShapeInput regions must scale by the device pixel ratio");
    require(x11WindowInputRegion(QRegion(QRect(10, 20, 30, 40)), 1.25) ==
                QRegion(QRect(13, 25, 38, 50)),
            "fractional device pixel ratios must round each edge");
    const QRegion logical = QRegion(QRect(0, 0, 100, 50)) - QRegion(QRect(20, 10, 30, 20));
    const QRegion scaled = x11WindowInputRegion(logical, 2.0);
    require(scaled.contains(QPoint(10, 10)) && !scaled.contains(QPoint(50, 20)),
            "holes in the input region must survive scaling");
}

void captureRootRectUsesX11Pixels() {
    require(snow_shot::platform::linux::X11Screenshot::available(),
            "X11 screenshot backend must be available on xcb");
    const QRect root = snow_shot::platform::linux::X11Screenshot::rootGeometry();
    require(!root.isEmpty(), "X11 root geometry must not be empty");

    DisplayPtr display(XOpenDisplay(nullptr));
    require(display != nullptr, "could not open the X11 display");
    const int screen = DefaultScreen(display.get());
    const Window window = XCreateSimpleWindow(display.get(), RootWindow(display.get(), screen), 30,
                                              40, 200, 150, 0, 0, 0x3366cc);
    require(window != 0, "could not create the X11 fixture window");
    XSetWindowBackground(display.get(), window, 0x3366cc);
    XMapWindow(display.get(), window);
    XClearWindow(display.get(), window);
    XSync(display.get(), False);
    QThread::msleep(80);

    const QRect requested(45, 55, 100, 70);
    auto result = snow_shot::platform::linux::X11Screenshot::captureRootRect(requested);
    require(result.ok(), "capturing a root rectangle must succeed");
    require(result.rootRect == requested, "captureRootRect must report the requested rectangle");
    require(result.image.size() == requested.size(), "captured image must keep the requested size");
    const QColor sampled = result.image.pixelColor(50, 35);
    require(sampled == QColor(0x33, 0x66, 0xcc),
            "captured pixels must match the X11 window contents");

    auto clamped = snow_shot::platform::linux::X11Screenshot::captureRootRect(
        QRect(root.width() - 20, root.height() - 10, 100, 100));
    require(clamped.ok(), "a partially visible rectangle must still capture");
    require(clamped.rootRect == QRect(root.width() - 20, root.height() - 10, 20, 10),
            "captureRootRect must clamp to the root window");

    auto outside = snow_shot::platform::linux::X11Screenshot::captureRootRect(
        QRect(root.width() + 10, 0, 20, 20));
    require(!outside.ok(), "a fully outside rectangle must fail");
    require(!outside.error.isEmpty(), "a failed capture must carry an error message");

    XDestroyWindow(display.get(), window);
    XSync(display.get(), False);
}

void shapeInputRegionPunchesScrollingHole() {
    require(xextApi() != nullptr, "the X11 SHAPE extension is required");
    QWidget widget;
    widget.setGeometry(40, 50, 160, 120);
    widget.show();
    require(waitFor([&widget] { return widget.winId() != 0; }, 2000),
            "widget must get a native X11 window");
    QCoreApplication::processEvents();
    QThread::msleep(50);

    const QRegion hole(QRect(12, 14, 60, 40));
    require(snow_shot::platform::linux::setWindowInputRegion(&widget, hole),
            "setting the ShapeInput region must succeed on X11");

    using GetRectangles = XRectangle* (*)(Display*, Window, int, int*, int*);
    void* library = dlopen("libXext.so.6", RTLD_NOW | RTLD_LOCAL);
    require(library != nullptr, "libXext must be loadable");
    const auto query = reinterpret_cast<GetRectangles>(dlsym(library, "XShapeGetRectangles"));
    require(query != nullptr, "XShapeGetRectangles must be exported");

    DisplayPtr display(XOpenDisplay(nullptr));
    require(display != nullptr, "could not open the X11 display");
    XSync(display.get(), False);
    int count = 0;
    int ordering = 0;
    XRectangle* rectangles =
        query(display.get(), static_cast<Window>(widget.winId()), ShapeInput, &count, &ordering);
    require(rectangles != nullptr && count == 1,
            "the input shape must consist of the punched hole only");
    require(rectangles[0].x == 12 && rectangles[0].y == 14 && rectangles[0].width == 60 &&
                rectangles[0].height == 40,
            "the input shape must match the requested scrolling hole");
    XFree(rectangles);

    snow_shot::platform::linux::clearWindowInputRegion(&widget);
    XSync(display.get(), False);
    QThread::msleep(50);
    count = 0;
    rectangles =
        query(display.get(), static_cast<Window>(widget.winId()), ShapeInput, &count, &ordering);
    require(rectangles != nullptr && count == 1 && rectangles[0].x == 0 && rectangles[0].y == 0 &&
                rectangles[0].width == 160 && rectangles[0].height == 120,
            "clearing must restore the full-window input region");
    XFree(rectangles);
    dlclose(library);
    widget.hide();
}

void xTestScrollInjectionPostsWheelEvents() {
    require(snow_shot::platform::screenshotScrollPermission(),
            "XTest wheel injection must be available under Xvfb");
    DisplayPtr display(XOpenDisplay(nullptr));
    require(display != nullptr, "could not open the X11 display");
    const Window root = DefaultRootWindow(display.get());
    Window rootReturn = 0;
    Window childReturn = 0;
    int rootX = 0;
    int rootY = 0;
    int windowX = 0;
    int windowY = 0;
    unsigned int mask = 0;
    require(XQueryPointer(display.get(), root, &rootReturn, &childReturn, &rootX, &rootY, &windowX,
                          &windowY, &mask) != 0,
            "could not read the pointer position");

    const QRect selection(200, 150, 120, 90);
    const auto posted = snow_shot::platform::sendScreenshotScroll(selection, QPoint(0, -1));
    require(posted.status == snow_shot::platform::ScrollInputResult::Status::Posted,
            "XTest wheel injection must report Posted");
    XSync(display.get(), False);
    QThread::msleep(30);
    int restoredX = 0;
    int restoredY = 0;
    require(XQueryPointer(display.get(), root, &rootReturn, &childReturn, &restoredX, &restoredY,
                          &windowX, &windowY, &mask) != 0,
            "could not read the pointer position after injection");
    require(restoredX == rootX && restoredY == rootY,
            "auto-scroll must restore the pointer after warping it");

    const auto invalid = snow_shot::platform::sendScreenshotScroll(QRect(), QPoint(0, -1));
    require(invalid.status == snow_shot::platform::ScrollInputResult::Status::InvalidRequest,
            "an empty selection must be rejected");
    const auto unsupportedType =
        snow_shot::platform::sendScreenshotScroll(selection, QPoint(0, 0));
    require(unsupportedType.status ==
                snow_shot::platform::ScrollInputResult::Status::InvalidRequest,
            "a zero wheel delta must be rejected");
}

void recordMonitorReportsDeviceEvents() {
    require(xtstApi() != nullptr, "libXtst is required for RECORD input monitoring");
    const auto* api = xtstApi();
    DisplayPtr display(XOpenDisplay(nullptr));
    require(display != nullptr, "could not open the X11 display");
    int eventBase = 0;
    int errorBase = 0;
    int major = 0;
    int minor = 0;
    if (api->testQueryExtension(display.get(), &eventBase, &errorBase, &major, &minor) == 0)
        return; // XTest is optional under some minimal X servers.

    struct InputEvent {
        int kind = 0;
        QPointF position;
        int button = 0;
        int key = 0;
        int modifiers = 0;
        bool pressed = false;
    };
    std::vector<InputEvent> events;
    X11InputMonitor monitor;
    QObject::connect(
        &monitor, &X11InputMonitor::inputEvent, &monitor,
        [&events](int kind, QPointF position, int button, int key, int modifiers, bool pressed) {
            events.push_back({kind, position, button, key, modifiers, pressed});
        });

    QString error;
    require(monitor.start(&error), "the X11 RECORD monitor must start");
    require(monitor.running(), "the X11 RECORD monitor must report running");

    // Give the worker time to install the async context before waking it.
    QThread::msleep(100);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    api->testFakeMotionEvent(display.get(), DefaultScreen(display.get()), 11, 12, 0);
    XFlush(display.get());
    require(waitFor([&events] { return !events.empty(); }, 4000),
            "the RECORD monitor must report injected pointer motion");
    require(events.front().kind == 0, "the first event must be pointer motion");

    bool sawPosition = false;
    QElapsedTimer positionDeadline;
    positionDeadline.start();
    int positionAttempt = 0;
    while (!sawPosition && positionDeadline.elapsed() < 4000) {
        const int x = (positionAttempt++ % 2 == 0) ? 321 : 320;
        api->testFakeMotionEvent(display.get(), DefaultScreen(display.get()), x, 234, 0);
        XFlush(display.get());
        sawPosition = waitFor(
            [&events] {
                for (const InputEvent& event : events)
                    if (event.kind == 0 && event.position == QPointF(321, 234))
                        return true;
                return false;
            },
            500);
    }
    require(sawPosition, "RECORD pointer positions must use root-window coordinates");

    // XTest key events only become device events when a client has focus.
    const Window focusWindow =
        XCreateSimpleWindow(display.get(), DefaultRootWindow(display.get()), 0, 0, 10, 10, 0, 0, 0);
    require(focusWindow != 0, "could not create the key focus window");
    XSelectInput(display.get(), focusWindow, KeyPressMask | KeyReleaseMask);
    XMapWindow(display.get(), focusWindow);
    XSetInputFocus(display.get(), focusWindow, RevertToParent, CurrentTime);
    XSync(display.get(), False);

    const int controlKey = XKeysymToKeycode(display.get(), XK_Control_L);
    const int aKey = XKeysymToKeycode(display.get(), XK_A);
    require(controlKey != 0 && aKey != 0, "the X11 keymap must define Ctrl and A");
    require(api->testFakeKeyEvent(display.get(), controlKey, True, 0) != 0,
            "XTest must inject the Ctrl press");
    require(api->testFakeKeyEvent(display.get(), aKey, True, 0) != 0,
            "XTest must inject the A press");
    require(api->testFakeKeyEvent(display.get(), aKey, False, 0) != 0,
            "XTest must inject the A release");
    require(api->testFakeKeyEvent(display.get(), controlKey, False, 0) != 0,
            "XTest must inject the Ctrl release");
    XSync(display.get(), False);
    require(waitFor(
                [&events] {
                    for (const InputEvent& event : events)
                        if (event.kind == 2 && event.key == Qt::Key_A && event.pressed)
                            return true;
                    return false;
                },
                4000),
            "the RECORD monitor must report injected key presses");
    bool sawControlAPress = false;
    for (const InputEvent& event : events) {
        if (event.kind == 2 && event.key == Qt::Key_A && event.pressed) {
            sawControlAPress = true;
            require((event.modifiers & Qt::ControlModifier) != 0,
                    "key events must carry the active modifier state");
        }
    }
    require(sawControlAPress, "Ctrl+A press must be observed");
    XSetInputFocus(display.get(), PointerRoot, RevertToPointerRoot, CurrentTime);
    XDestroyWindow(display.get(), focusWindow);
    XSync(display.get(), False);

    api->testFakeMotionEvent(display.get(), DefaultScreen(display.get()), 120, 90, 0);
    api->testFakeButtonEvent(display.get(), 1, True, 0);
    api->testFakeButtonEvent(display.get(), 1, False, 0);
    XSync(display.get(), False);
    require(waitFor(
                [&events] {
                    bool pressed = false;
                    bool released = false;
                    for (const InputEvent& event : events) {
                        if (event.kind == 1 && event.button == 1 && event.pressed)
                            pressed = true;
                        if (event.kind == 1 && event.button == 1 && !event.pressed)
                            released = true;
                    }
                    return pressed && released;
                },
                4000),
            "the RECORD monitor must report injected button presses");

    monitor.stop();
    require(!monitor.running(), "stopping the RECORD monitor must clear the running state");
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    if (!onX11()) {
        std::cerr << "xcb platform required\n";
        return 77;
    }
    shapeRegionScalesForHidpi();
    captureRootRectUsesX11Pixels();
    shapeInputRegionPunchesScrollingHole();
    xTestScrollInjectionPostsWheelEvents();
    recordMonitorReportsDeviceEvents();
    std::cout << "x11 backend tests passed\n";
    return 0;
}
