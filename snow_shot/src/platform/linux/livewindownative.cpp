// SPDX-License-Identifier: GPL-3.0-or-later
// Live (continuously updating) window capture has no Wayland-native equivalent
// that an ordinary application can use: KWin exposes no per-window screen-cast
// stream to unprivileged clients without a PipeWire portal session, and the
// xdg-desktop-portal ScreenCast API cannot target a single already-mapped
// window. Report the feature as unavailable; callers treat a null target or a
// null native adapter as "not supported" and keep the static capture path.
#include "../../presentation/pinned/livewindownative_p.h"

namespace snow_shot::presentation {

std::optional<LiveWindowTarget> liveWindowTargetAtPoint(const QPoint& nativeDesktopPoint,
                                                        const QVector<quintptr>& excluded) {
    Q_UNUSED(nativeDesktopPoint);
    Q_UNUSED(excluded);
    return std::nullopt;
}

namespace live_window_detail {

std::unique_ptr<NativeWindowCapture>
createNativeWindowCapture(const LiveWindowTarget& target) {
    Q_UNUSED(target);
    return nullptr;
}

std::unique_ptr<NativeWindowMonitor>
createNativeWindowMonitor(const LiveWindowTarget& target) {
    Q_UNUSED(target);
    return nullptr;
}

std::unique_ptr<NativeWindowPresentation>
createNativeWindowPresentation(const LiveWindowTarget& target) {
    Q_UNUSED(target);
    return nullptr;
}

} // namespace live_window_detail

} // namespace snow_shot::presentation
