// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11WINDOWSHAPE_P_H
#define SNOW_SHOT_PLATFORM_LINUX_X11WINDOWSHAPE_P_H

#include <QRegion>
#include <QtMath>

class QWidget;

namespace snow_shot::platform::linux {

// QWidget geometry is logical while the native X11 window is in device pixels.
// Scale each rectangle before handing it to XShapeCombineRegion.
inline QRegion x11WindowInputRegion(const QRegion& logicalRegion, qreal devicePixelRatio) {
    if (devicePixelRatio <= 0.0 || qFuzzyCompare(devicePixelRatio, 1.0))
        return logicalRegion;
    QRegion deviceRegion;
    for (const QRect& rect : logicalRegion) {
        deviceRegion += QRect(qRound(rect.x() * devicePixelRatio),
                              qRound(rect.y() * devicePixelRatio),
                              qRound(rect.width() * devicePixelRatio),
                              qRound(rect.height() * devicePixelRatio));
    }
    return deviceRegion;
}

// Sets the X11 ShapeInput region without changing the visible window shape.
// Returns false when the session is not X11 or the SHAPE extension is missing.
bool setWindowInputRegion(QWidget* widget, const QRegion& region);
void clearWindowInputRegion(QWidget* widget);

} // namespace snow_shot::platform::linux

#endif
