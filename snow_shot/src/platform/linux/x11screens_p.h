// SPDX-License-Identifier: GPL-3.0-or-later
// Small coordinate helpers shared by the X11 fallback backends. They mirror
// ScreenshotGeometryMapper's Linux path without pulling the full presentation
// geometry library into standalone backends and tests.
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11SCREENS_P_H
#define SNOW_SHOT_PLATFORM_LINUX_X11SCREENS_P_H

#include <QGuiApplication>
#include <QPointF>
#include <QRect>
#include <QScreen>
#include <QtMath>

namespace snow_shot::platform::linux {

inline QRect x11PhysicalRectForScreen(const QScreen& screen) {
    const QRect logical = screen.geometry();
    const qreal dpr = screen.devicePixelRatio();
    if (dpr <= 0.0)
        return logical;
    return QRect(logical.left(), logical.top(), qRound(logical.width() * dpr),
                 qRound(logical.height() * dpr));
}

inline QPointF x11LogicalPointFromRoot(const QPointF& rootPosition) {
    const QPoint point = rootPosition.toPoint();
    for (QScreen* screen : QGuiApplication::screens()) {
        const QRect physical = x11PhysicalRectForScreen(*screen);
        if (!physical.contains(point))
            continue;
        const qreal dpr = screen->devicePixelRatio();
        if (dpr <= 0.0)
            return rootPosition;
        const QRect logical = screen->geometry();
        return QPointF(logical.topLeft()) +
               (rootPosition - QPointF(physical.topLeft())) / dpr;
    }
    return rootPosition;
}

} // namespace snow_shot::platform::linux

#endif
