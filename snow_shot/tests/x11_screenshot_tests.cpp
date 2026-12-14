// SPDX-License-Identifier: GPL-3.0-or-later
// Verifies direct X11 capture (root and active window) under Xvfb.
#include "snow_shot/platform/linux/x11screenshot.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QWindow>

#include <X11/Xlib.h>

#include <cstdio>
#include <cstdlib>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    require(QGuiApplication::platformName() == QLatin1String("xcb"),
            "the test runs on the xcb platform");

    using snow_shot::platform::linux::X11Screenshot;
    require(X11Screenshot::available(), "direct X11 capture is available");

    Display* display = XOpenDisplay(nullptr);
    require(display != nullptr, "the test opens its own display connection");
    const Window root = DefaultRootWindow(display);
    XWindowAttributes rootAttributes{};
    require(XGetWindowAttributes(display, root, &rootAttributes) != 0,
            "the root window geometry is readable");

    const X11Screenshot::Result rootCapture = X11Screenshot::captureRoot();
    require(rootCapture.ok(), "the root window captures");
    require(rootCapture.image.size() == QSize(rootAttributes.width, rootAttributes.height),
            "the root image covers the whole screen");
    require(rootCapture.rootRect == QRect(0, 0, rootAttributes.width, rootAttributes.height),
            "the root rectangle matches the screen");

    QWindow window;
    window.setGeometry(40, 30, 320, 200);
    window.show();
    require(window.winId() != 0, "the test window has a native X11 id");
    XSetInputFocus(display, static_cast<Window>(window.winId()), RevertToParent, CurrentTime);
    XFlush(display);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);

    const X11Screenshot::Result windowCapture = X11Screenshot::captureActiveWindow();
    require(windowCapture.ok(), "the active X11 window captures");
    require(windowCapture.image.size() == QSize(320, 200),
            "the window image keeps the window extent");
    require(windowCapture.windowRect.topLeft() == QPoint(40, 30),
            "the window rectangle is reported in root coordinates");
    require(windowCapture.rootRect.size() == rootCapture.rootRect.size(),
            "the active-window capture reports the root geometry");

    XCloseDisplay(display);
    std::printf("x11 screenshot tests passed\n");
    return 0;
}
