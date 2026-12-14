// SPDX-License-Identifier: GPL-3.0-or-later
// Exercises the XGrabKey backend under a private Xvfb display: registration,
// conflict reporting, activation through real XTEST key events and ungrab.
#include "x11globalshortcutbackend_p.h"
#include "globalshortcutbackend_p.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QTimer>

#include <X11/Xlib.h>
#include <X11/keysym.h>

#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <functional>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

using XTestFakeKeyEventFn = int (*)(Display*, unsigned int, Bool, unsigned long);

void waitUntil(const std::function<bool()>& condition, int timeoutMs, const char* failure) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            std::fprintf(stderr, "%s\n", failure);
            std::exit(1);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    require(QGuiApplication::platformName() == QLatin1String("xcb"),
            "the test runs on the xcb platform");

    using namespace snow_shot::presentation;
    require(x11GlobalShortcutsSupported(), "X11 shortcuts are available");
    auto backend = createX11GlobalShortcutBackend();
    require(backend != nullptr, "the X11 backend starts");

    int activated = -1;
    backend->setActivationHandler([&](int registrationId) { activated = registrationId; });

    const snow_shot::shortcuts::ShortcutBinding binding(QStringLiteral("Ctrl+Alt+T"));
    require(backend->validateShortcut(binding).supported, "a convertible shortcut validates");

    const GlobalShortcutBackendResult registered = backend->registerShortcut(7, binding);
    require(registered.registered, "the shortcut grab succeeds");

    const GlobalShortcutBackendResult duplicate = backend->registerShortcut(8, binding);
    require(!duplicate.registered &&
                duplicate.failureReason == GlobalShortcutFailureReason::AlreadyInUse,
            "the same shortcut cannot be grabbed twice");

    void* xtst = dlopen("libXtst.so.6", RTLD_NOW | RTLD_LOCAL);
    require(xtst != nullptr, "libXtst is available for event injection");
    const auto fakeKey = reinterpret_cast<XTestFakeKeyEventFn>(dlsym(xtst, "XTestFakeKeyEvent"));
    require(fakeKey != nullptr, "XTestFakeKeyEvent resolves");

    Display* display = XOpenDisplay(nullptr);
    require(display != nullptr, "the test opens its own display connection");
    const KeyCode control = XKeysymToKeycode(display, XK_Control_L);
    const KeyCode alt = XKeysymToKeycode(display, XK_Alt_L);
    const KeyCode key = XKeysymToKeycode(display, XStringToKeysym("t"));
    require(control != 0 && alt != 0 && key != 0, "the X keycodes resolve");

    const auto press = [&](KeyCode code, bool down) {
        fakeKey(display, code, down ? True : False, CurrentTime);
        XFlush(display);
    };
    press(control, true);
    press(alt, true);
    press(key, true);
    press(key, false);
    press(alt, false);
    press(control, false);

    waitUntil([&] { return activated == 7; }, 3000, "the XTEST key press reaches the grab");
    require(activated == 7, "the activation carries the registration id");

    backend->unregisterShortcut(7);
    activated = -1;
    press(control, true);
    press(alt, true);
    press(key, true);
    press(key, false);
    press(alt, false);
    press(control, false);
    QElapsedTimer quiet;
    quiet.start();
    while (quiet.elapsed() < 500)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    require(activated == -1, "an unregistered shortcut no longer activates");

    backend.reset();
    XCloseDisplay(display);
    dlclose(xtst);
    std::printf("x11 global shortcut tests passed\n");
    return 0;
}
