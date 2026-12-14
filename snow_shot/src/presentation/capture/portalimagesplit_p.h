// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_CAPTURE_PORTALIMAGESPLIT_P_H
#define SNOW_SHOT_PRESENTATION_CAPTURE_PORTALIMAGESPLIT_P_H

#include <QPoint>
#include <QRect>
#include <QSize>
#include <QtMath>

namespace snow_shot::presentation {

// Maps a rectangle in the compositor's logical desktop onto the single image
// returned by the Screenshot portal. Portals return one image covering the
// whole desktop; the mapping is proportional, which is exact whenever the
// compositor renders every output at the same scale (including uniformly
// scaled HiDPI desktops). Empty input yields an empty rectangle.
inline QRect portalImageRect(const QRect& desktopLogical, const QSize& imageSize,
                             const QRect& logicalRect) {
    if (desktopLogical.isEmpty() || imageSize.isEmpty() || logicalRect.isEmpty())
        return {};
    const qreal scaleX = imageSize.width() / qreal(desktopLogical.width());
    const qreal scaleY = imageSize.height() / qreal(desktopLogical.height());
    const QRect relative = logicalRect.translated(-desktopLogical.topLeft());
    const QRect mapped(qRound(relative.x() * scaleX), qRound(relative.y() * scaleY),
                       qRound(relative.width() * scaleX), qRound(relative.height() * scaleY));
    return mapped.intersected(QRect(QPoint(0, 0), imageSize));
}

// Physical pixels per logical pixel for a mapped rectangle.
inline qreal portalImageScale(const QRect& imageRect, int logicalWidth) {
    if (logicalWidth <= 0)
        return 1.0;
    return imageRect.width() / qreal(logicalWidth);
}

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PRESENTATION_CAPTURE_PORTALIMAGESPLIT_P_H
