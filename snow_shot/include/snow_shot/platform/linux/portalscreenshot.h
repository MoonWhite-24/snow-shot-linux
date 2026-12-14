// SPDX-License-Identifier: GPL-3.0-or-later
// Generic still capture through org.freedesktop.portal.Screenshot. Used as the
// fallback when KWin ScreenShot2 is unavailable (GNOME, wlroots portals, ...).
#ifndef SNOW_SHOT_PLATFORM_LINUX_PORTALSCREENSHOT_H
#define SNOW_SHOT_PLATFORM_LINUX_PORTALSCREENSHOT_H

#include <QImage>
#include <QString>

namespace snow_shot::platform::linux {

class PortalScreenshot final {
  public:
    enum Target : unsigned {
        Screen = 1,
        Window = 2,
        Area = 4,
        ActiveWindow = 8,
    };

    struct Capabilities {
        bool available = false;
        int version = 0;
        unsigned targets = 0;
    };

    struct Result {
        QImage image;
        QString error;
        bool cancelled = false;
        [[nodiscard]] bool ok() const {
            return error.isEmpty() && !image.isNull();
        }
    };

    // Reads the portal interface version and the AvailableTargets bitmask.
    // On portals older than version 3 targets is 0 and only the two original
    // modes exist: plain capture or the compositor's interactive UI.
    [[nodiscard]] static Capabilities capabilities();

    // Captures one image. `target` is only sent when the portal advertises
    // version 3 and the requested target; otherwise the call falls back to a
    // plain capture (interactive == false) or the compositor picker.
    // The temporary file returned by the portal is removed after decoding.
    [[nodiscard]] static Result capture(bool interactive, unsigned target = 0,
                                        int timeoutMs = 60000);
};

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_PORTALSCREENSHOT_H
