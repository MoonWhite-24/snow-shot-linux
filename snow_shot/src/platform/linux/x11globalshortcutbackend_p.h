// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11GLOBALSHORTCUTBACKEND_P_H
#define SNOW_SHOT_PLATFORM_LINUX_X11GLOBALSHORTCUTBACKEND_P_H

#include <memory>

namespace snow_shot::presentation {

class GlobalShortcutBackend;

// True when Qt runs on X11 (xcb) and a display connection can be opened.
[[nodiscard]] bool x11GlobalShortcutsSupported();

// XGrabKey based backend used when neither KGlobalAccel nor the
// GlobalShortcuts portal is available (Xfce, i3, bare X sessions, ...).
[[nodiscard]] std::unique_ptr<GlobalShortcutBackend> createX11GlobalShortcutBackend();

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PLATFORM_LINUX_X11GLOBALSHORTCUTBACKEND_P_H
