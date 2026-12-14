// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_RECORDING_WEBCAMCAPTURE_H
#define SNOW_SHOT_PRESENTATION_RECORDING_WEBCAMCAPTURE_H

#include <QImage>
#include <QString>

#include <memory>

class QObject;

namespace snow_shot::presentation::recording {

// Decodes a V4L2 camera (or any FFmpeg-readable video file) on a worker thread
// and keeps only the newest frame. The decoder lives in libsnow_shot_media.so;
// this interface lets the recorder use it without linking FFmpeg.
class WebcamCapture {
  public:
    virtual ~WebcamCapture() = default;

    // An empty source selects the first working /dev/video* device.
    virtual bool start(const QString& source, QString* error) = 0;
    virtual void stop() = 0;
    [[nodiscard]] virtual QImage latestFrame() const = 0;
    [[nodiscard]] virtual bool running() const = 0;
};

// Draws `webcam` into the bottom-left corner of `frame` with the requested
// pixel size (50-500 px), shape ("square" or "circle") and padding. Returns the
// original image unchanged when the camera frame is empty.
QImage compositeWebcam(QImage frame, const QImage& webcam, int sizePx, const QString& shape,
                       int offsetLeft, int offsetBottom, int rotationDegrees);

std::unique_ptr<WebcamCapture> createWebcamCapture();

namespace detail {
std::unique_ptr<WebcamCapture> createWebcamCaptureImpl();
}

} // namespace snow_shot::presentation::recording

#endif
