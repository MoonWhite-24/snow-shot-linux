// SPDX-License-Identifier: GPL-3.0-or-later
// Wayland keep-above support for KDE: xdg_toplevel has no client-side stacking
// request, so pinned windows are raised through the compositor's KWin scripting
// interface.
#ifndef SNOW_SHOT_PLATFORM_LINUX_KWINWINDOWSTACKING_H
#define SNOW_SHOT_PLATFORM_LINUX_KWINWINDOWSTACKING_H

class QPoint;
class QWidget;

namespace snow_shot::platform::linux {

// Marks the window as a pinned Snow Shot surface and asks the bundled KWin
// script to move it into (or out of) the keep-above band. No-op away from KDE
// Wayland or when KWin scripting is unavailable.
void applyWindowKeepAbove(QWidget* window, bool keepAbove);

// Asks the bundled KWin script to move the pinned window to a global logical
// position. xdg_toplevel has no client-side position request, but the
// compositor itself can place the surface. No-op away from KDE Wayland.
void applyWindowPosition(QWidget* window, const QPoint& globalLogicalTopLeft);

// True when the running compositor offers the KWin scripting interface this
// helper depends on. Used by diagnostics only.
[[nodiscard]] bool kwinScriptingAvailable();

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_KWINWINDOWSTACKING_H
