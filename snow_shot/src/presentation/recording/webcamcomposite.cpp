// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/recording/webcamcapture.h"

#include <QPainter>
#include <QPainterPath>
#include <QTransform>

namespace snow_shot::presentation::recording {

QImage compositeWebcam(QImage frame, const QImage& webcam, int sizePx, const QString& shape,
                       int offsetLeft, int offsetBottom, int rotationDegrees) {
    if (frame.isNull() || webcam.isNull() || sizePx <= 0)
        return frame;
    const int maximum = qMax(16, qMin(frame.width(), frame.height()) - 8);
    const int target = qBound(50, sizePx, qMin(500, maximum));
    QImage camera = webcam;
    if (rotationDegrees % 360 != 0) {
        camera = camera.transformed(QTransform().rotate(rotationDegrees), Qt::SmoothTransformation);
    }
    // Scale up to cover the square, then crop the center.
    camera =
        camera.scaled(target, target, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const QRect crop((camera.width() - target) / 2, (camera.height() - target) / 2, target, target);
    camera = camera.copy(crop);

    const int x = qBound(0, offsetLeft, qMax(0, frame.width() - target));
    const int y =
        qBound(0, frame.height() - offsetBottom - target, qMax(0, frame.height() - target));
    QImage result = frame.convertToFormat(QImage::Format_ARGB32);
    result.detach();
    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    QPainterPath clip;
    if (shape == QStringLiteral("circle")) {
        clip.addEllipse(QRectF(x, y, target, target));
    } else {
        const qreal radius = target * 0.18;
        clip.addRoundedRect(QRectF(x, y, target, target), radius, radius);
    }
    painter.setClipPath(clip);
    painter.drawImage(x, y, camera);
    painter.setClipping(false);
    painter.setPen(QPen(QColor(255, 255, 255, 200), qMax(2, target / 70)));
    painter.setBrush(Qt::NoBrush);
    if (shape == QStringLiteral("circle"))
        painter.drawEllipse(QRectF(x, y, target, target).adjusted(1, 1, -1, -1));
    else
        painter.drawRoundedRect(QRectF(x, y, target, target).adjusted(1, 1, -1, -1), target * 0.18,
                                target * 0.18);
    painter.end();
    return result;
}

} // namespace snow_shot::presentation::recording
