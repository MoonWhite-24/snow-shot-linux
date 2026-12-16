// SPDX-License-Identifier: GPL-3.0-or-later
// Helpers for presenting auxiliary top-level windows above the capture overlay.
#ifndef SNOW_SHOT_PLATFORM_LINUX_LAYERSHELLOVERLAY_H
#define SNOW_SHOT_PLATFORM_LINUX_LAYERSHELLOVERLAY_H

#include <QString>

class QWidget;

namespace snow_shot::platform::linux {

// Keyboard focus policy of a promoted window.
enum class LayerOverlayKeyboard {
    // Pointer-only surface: never takes keyboard focus (previews, HUDs).
    None,
    // Takes keyboard focus when the user interacts with it (result surfaces, popovers).
    OnDemand,
    // Owns the keyboard while mapped (modal dialogs).
    Exclusive,
};

// The capture overlay is a layer-shell surface on LayerTop. Regular top-level
// windows (dialogs, popovers, result surfaces) live on the compositor's normal
// layer, which is *below* LayerTop, so they would be completely covered by the
// frozen full-screen screenshot. Convert such a window into a layer-shell
// surface on LayerOverlay (above the overlay) and position it from its widget
// geometry. Margins are re-synced whenever the widget moves or resizes.
// Returns true when the window was configured.
//
// Must be called before the widget is first shown.
bool prepareLayerOverlay(QWidget* widget, const QString& scope, LayerOverlayKeyboard keyboard);

// True when the widget's native surface is a layer-shell overlay configured by
// prepareLayerOverlay. The compositor positions such surfaces, so Qt reports
// their QWindow position as (0, 0) instead of the requested geometry.
bool isLayerOverlay(const QWidget* widget);

// Layer-shell surfaces ignore client-side window positions after being shown;
// call this whenever the widget's position changes so its margins stay in sync.
void syncLayerOverlayMargins(QWidget* widget);

// Marks the full-screen capture overlay so other windows can tell whether the
// frozen screenshot currently covers the screen.
void markCaptureOverlay(QWidget* overlay);

// True while a capture overlay marked with markCaptureOverlay() is on screen.
// Windows shown while it is visible must be presented above it.
bool captureOverlayVisible();

// Centers `dialog` on its owner's screen and presents it above the capture
// overlay with exclusive keyboard focus. Returns false (leaving the dialog
// untouched) when no capture overlay is visible or layer-shell is unavailable,
// in which case the dialog should be shown as a regular window.
bool prepareDialogAboveCaptureOverlay(QWidget* dialog, QWidget* owner, const QString& scope);

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_LAYERSHELLOVERLAY_H