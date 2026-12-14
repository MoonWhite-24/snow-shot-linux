// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_RECORDING_PORTALFRAMECROP_P_H
#define SNOW_SHOT_PRESENTATION_RECORDING_PORTALFRAMECROP_P_H

#include <QImage>
#include <QPoint>
#include <QRect>
#include <QSize>

#include <cmath>

namespace snow_shot::presentation::recording {

// Maps a desktop-logical recording region onto a portal ScreenCast frame.
// streamPosition/streamSize describe the logical extent covered by the stream
// (the image itself may be scaled, for example physical pixels on HiDPI).
inline QImage cropPortalFrame(const QImage& image, const QPoint& streamPosition,
                              const QSize& streamSize, const QRect& logicalRegion) {
    if (image.isNull() || logicalRegion.isEmpty() || streamSize.width() <= 0 ||
        streamSize.height() <= 0) {
        return image;
    }
    const qreal scaleX = image.width() / qreal(streamSize.width());
    const qreal scaleY = image.height() / qreal(streamSize.height());
    QRect crop(
        QPoint(qRound((logicalRegion.x() - streamPosition.x()) * scaleX),
               qRound((logicalRegion.y() - streamPosition.y()) * scaleY)),
        QSize(qRound(logicalRegion.width() * scaleX), qRound(logicalRegion.height() * scaleY)));
    crop = crop.intersected(image.rect());
    if (crop.width() <= 1 || crop.height() <= 1)
        return image;
    return image.copy(crop);
}

} // namespace snow_shot::presentation::recording

#endif
