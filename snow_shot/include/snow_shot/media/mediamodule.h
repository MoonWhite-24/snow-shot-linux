// SPDX-License-Identifier: GPL-3.0-or-later
// Lazy loading of the optional Linux media modules. The main process links
// neither FFmpeg nor OpenCV; the encoder/trim/webcam/QR implementations live in
// libsnow_shot_media.so and libsnow_shot_qr.so, which are dlopen'ed the first
// time the corresponding feature is used.
#ifndef SNOW_SHOT_MEDIA_MEDIAMODULE_H
#define SNOW_SHOT_MEDIA_MEDIAMODULE_H

#include <QString>

#include <functional>
#include <memory>

class QObject;
class ScreenshotQrRecognitionPort;

namespace snow_shot::presentation::recording {
class RecordingTrimJob;
class ScreenRecordingEncoder;
class WebcamCapture;
} // namespace snow_shot::presentation::recording

namespace snow_shot::media {

// Installed by the media module as soon as libsnow_shot_media.so is loaded, so
// FFmpeg log messages reach the diagnostics service even though the main
// process no longer links libavutil. Both calls are safe before any load.
void installFfmpegDiagnostics();
void stopFfmpegDiagnostics();

// Test-only injection: lets test binaries compile the implementations directly
// instead of loading the shared modules. Empty functions fall back to the
// normal module loading path.
struct Factories {
    std::function<std::unique_ptr<presentation::recording::ScreenRecordingEncoder>(QObject*)>
        encoder;
    std::function<std::unique_ptr<presentation::recording::WebcamCapture>()> webcam;
    std::function<std::unique_ptr<presentation::recording::RecordingTrimJob>(QObject*)> trimJob;
    std::function<qint64(const QString&)> trimDurationMs;
    std::function<bool(const QString&)> trimHasVideoStream;
    std::function<bool(const QString&)> trimHasAudioStream;
    std::function<std::unique_ptr<ScreenshotQrRecognitionPort>(QObject*, const QString&, int)>
        qrRecognition;
};

void setFactoriesForTesting(Factories factories);

} // namespace snow_shot::media

#endif // SNOW_SHOT_MEDIA_MEDIAMODULE_H
