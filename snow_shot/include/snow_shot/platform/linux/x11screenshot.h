// SPDX-License-Identifier: GPL-3.0-or-later
// Direct X11 root-window capture used when neither KWin ScreenShot2 nor the
// xdg-desktop-portal Screenshot interface is available (Xfce, i3, ...).
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11SCREENSHOT_H
#define SNOW_SHOT_PLATFORM_LINUX_X11SCREENSHOT_H

#include <QImage>
#include <QString>

namespace snow_shot::platform::linux {

class X11Screenshot final {
  public:
    struct Result {
        QImage image;
        // Physical X11 root-window coordinates covered by the capture.
        QRect rootRect;
        // For captureActiveWindow(): the window's physical root coordinates.
        QRect windowRect;
        QString error;
        [[nodiscard]] bool ok() const {
            return error.isEmpty() && !image.isNull();
        }
    };

    [[nodiscard]] static bool available();

    // Captures the whole X root window in physical pixels. The caller maps the
    // logical desktop layout onto this image (see portalImageRect).
    [[nodiscard]] static Result captureRoot();

    // Physical extent of the X root window, or an empty rectangle when X11 is
    // unavailable.
    [[nodiscard]] static QRect rootGeometry();

    // Captures one rectangle of the X root window in physical pixels. The
    // returned rootRect is clamped to the root geometry. Used by scrolling
    // capture, which polls a fixed viewport on a worker thread.
    [[nodiscard]] static Result captureRootRect(const QRect& rect);

    // Captures the _NET_ACTIVE_WINDOW (or input focus as a fallback) together
    // with its physical root-window rectangle.
    [[nodiscard]] static Result captureActiveWindow();
};

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_X11SCREENSHOT_H
