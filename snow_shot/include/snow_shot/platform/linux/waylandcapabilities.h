// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime capabilities of the active Wayland compositor.
#ifndef SNOW_SHOT_PLATFORM_LINUX_WAYLANDCAPABILITIES_H
#define SNOW_SHOT_PLATFORM_LINUX_WAYLANDCAPABILITIES_H

namespace snow_shot::platform::linux {

// True when running on Wayland and the compositor advertises
// zwlr_layer_shell_v1. KWin, Sway, Hyprland and other wlroots compositors do;
// GNOME/Mutter does not, and there the overlay windows fall back to ordinary
// fullscreen xdg_toplevel windows. The probe opens a short-lived second
// connection to the session compositor, so it never disturbs Qt's own display.
[[nodiscard]] bool waylandLayerShellAvailable();

// True when the current Qt platform is Wayland.
[[nodiscard]] bool runningOnWayland();

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_WAYLANDCAPABILITIES_H
