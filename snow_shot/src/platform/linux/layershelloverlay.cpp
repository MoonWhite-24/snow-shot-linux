// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/layershelloverlay.h"

#include "snow_shot/platform/linux/waylandcapabilities.h"

#include <QApplication>
#include <QEvent>
#include <QGuiApplication>
#include <QMargins>
#include <QPoint>
#include <QRect>
#include <QScreen>
#include <QSize>
#include <QWidget>
#include <QWindow>

#include <LayerShellQt/window.h>

namespace snow_shot::platform::linux {
namespace {

constexpr auto kCaptureOverlayProperty = "snowShotCaptureOverlay";
constexpr auto kLayerOverlayProperty = "snowShotLayerOverlay";
constexpr auto kMarginWatcherProperty = "snowShotLayerOverlayMarginWatcher";
constexpr auto kOriginProperty = "snowShotLayerOverlayOrigin";

bool layerOverlayOrigin(const QWidget* widget, QPoint* origin) {
    const QVariant value = widget->property(kOriginProperty);
    if (!value.isValid())
        return false;
    *origin = value.toPoint();
    return true;
}

void applyLayerOverlayMargins(QWidget* widget, const QPoint& origin) {
    QWindow* handle = widget->windowHandle();
    if (handle == nullptr)
        return;
    LayerShellQt::Window* layer = LayerShellQt::Window::get(handle);
    if (layer == nullptr)
        return;
    QPoint position = origin;
    if (QScreen* screen = widget->screen())
        position -= screen->geometry().topLeft();
    layer->setMargins(QMargins(position.x(), position.y(), 0, 0));
}

// Layer-shell surfaces ignore client-side window positions, so every move or
// resize must be translated into margins. Widgets change geometry from many
// places (dialogs adjusting themselves after show, preview drags, layout
// updates), hence a watcher instead of sprinkling sync calls over call sites.
class LayerOverlayMarginWatcher final : public QObject {
  public:
    explicit LayerOverlayMarginWatcher(QWidget* widget) : QObject(widget), m_widget(widget) {
        widget->installEventFilter(this);
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == m_widget) {
            switch (event->type()) {
            case QEvent::Move: {
                const QPoint position = m_widget->pos();
                QPoint origin;
                if (m_widget->isVisible() && position == QPoint(0, 0) &&
                    layerOverlayOrigin(m_widget, &origin) && origin != QPoint(0, 0)) {
                    // Qt resets the client-side position to (0, 0) when a Wayland
                    // layer-shell surface is mapped. The compositor places the
                    // surface from its margins, so keep the requested origin.
                    applyLayerOverlayMargins(m_widget, origin);
                    break;
                }
                syncLayerOverlayMargins(m_widget);
                break;
            }
            case QEvent::Resize: {
                QPoint origin;
                if (layerOverlayOrigin(m_widget, &origin))
                    applyLayerOverlayMargins(m_widget, origin);
                else
                    syncLayerOverlayMargins(m_widget);
                break;
            }
            case QEvent::Show: {
                QPoint origin;
                if (m_widget->pos() != QPoint(0, 0) || !layerOverlayOrigin(m_widget, &origin))
                    syncLayerOverlayMargins(m_widget);
                else
                    applyLayerOverlayMargins(m_widget, origin);
                break;
            }
            default:
                break;
            }
        }
        return QObject::eventFilter(watched, event);
    }

  private:
    QWidget* m_widget;
};

} // namespace

bool prepareLayerOverlay(QWidget* widget, const QString& scope, LayerOverlayKeyboard keyboard) {
    if (widget == nullptr)
        return false;
    if (!runningOnWayland() || !waylandLayerShellAvailable())
        return false;
    if (widget->windowHandle() == nullptr)
        static_cast<void>(widget->winId());
    QWindow* handle = widget->windowHandle();
    if (handle == nullptr)
        return false;
    LayerShellQt::Window* layer = LayerShellQt::Window::get(handle);
    if (layer == nullptr)
        return false;
    // The capture overlay itself is LayerTop; stay one layer above it so the
    // window remains visible over the frozen screenshot.
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorTop) |
                      LayerShellQt::Window::AnchorLeft);
    layer->setExclusiveZone(-1);
    LayerShellQt::Window::KeyboardInteractivity interactivity =
        LayerShellQt::Window::KeyboardInteractivityOnDemand;
    if (keyboard == LayerOverlayKeyboard::None)
        interactivity = LayerShellQt::Window::KeyboardInteractivityNone;
    else if (keyboard == LayerOverlayKeyboard::Exclusive)
        interactivity = LayerShellQt::Window::KeyboardInteractivityExclusive;
    layer->setKeyboardInteractivity(interactivity);
    layer->setScope(scope);
    widget->setProperty(kLayerOverlayProperty, true);
    if (!widget->property(kMarginWatcherProperty).toBool()) {
        widget->setProperty(kMarginWatcherProperty, true);
        new LayerOverlayMarginWatcher(widget);
    }
    syncLayerOverlayMargins(widget);
    return true;
}

bool isLayerOverlay(const QWidget* widget) {
    return widget != nullptr && widget->property(kLayerOverlayProperty).toBool();
}

void syncLayerOverlayMargins(QWidget* widget) {
    if (widget == nullptr || widget->windowHandle() == nullptr)
        return;
    const QPoint origin = widget->pos();
    widget->setProperty(kOriginProperty, origin);
    applyLayerOverlayMargins(widget, origin);
}

void markCaptureOverlay(QWidget* overlay) {
    if (overlay == nullptr)
        return;
    overlay->setProperty(kCaptureOverlayProperty, true);
}

bool captureOverlayVisible() {
    const QWidgetList widgets = QApplication::topLevelWidgets();
    for (QWidget* widget : widgets) {
        if (widget != nullptr && widget->isVisible() && widget->windowHandle() != nullptr &&
            widget->property(kCaptureOverlayProperty).toBool()) {
            return true;
        }
    }
    return false;
}

bool prepareDialogAboveCaptureOverlay(QWidget* dialog, QWidget* owner, const QString& scope) {
    if (dialog == nullptr || !captureOverlayVisible())
        return false;
    if (!prepareLayerOverlay(dialog, scope, LayerOverlayKeyboard::Exclusive))
        return false;
    // Layer-shell ignores client-side positions: center the dialog on the
    // owner's screen before the native surface is created.
    const QWidget* anchor = owner != nullptr ? owner->window() : nullptr;
    QScreen* screen = anchor != nullptr ? anchor->screen() : dialog->screen();
    if (screen == nullptr)
        screen = QGuiApplication::primaryScreen();
    if (screen != nullptr) {
        dialog->adjustSize();
        const QRect available = screen->availableGeometry();
        QSize size = dialog->size();
        if (size.width() > available.width() - 32 || size.height() > available.height() - 32) {
            size = size.boundedTo(
                QSize(qMax(1, available.width() - 32), qMax(1, available.height() - 32)));
            dialog->resize(size);
        }
        const QPoint topLeft(available.x() + (available.width() - size.width()) / 2,
                             available.y() + (available.height() - size.height()) / 2);
        dialog->move(topLeft);
    }
    syncLayerOverlayMargins(dialog);
    return true;
}

} // namespace snow_shot::platform::linux