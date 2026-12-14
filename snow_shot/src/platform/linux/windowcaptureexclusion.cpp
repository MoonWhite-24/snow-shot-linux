// SPDX-License-Identifier: GPL-3.0-or-later
// Linux/Wayland has no per-window "exclude from capture" API. KWin only honors
// the excludefromcapture window rule, which is a persistent user configuration
// rather than something an application can toggle at runtime. Keep the
// cross-platform interface available but report that exclusion is unavailable;
// callers already treat false as "feature not supported on this platform".
#include "snow_shot/platform/windowcaptureexclusion.h"

namespace snow_shot::platform {

bool setWindowExcludedFromCapture(QWidget* window, bool excluded) {
    Q_UNUSED(window);
    Q_UNUSED(excluded);
    return false;
}

std::optional<std::uint32_t> captureWindowId(QWidget* window) {
    Q_UNUSED(window);
    return std::nullopt;
}

} // namespace snow_shot::platform
