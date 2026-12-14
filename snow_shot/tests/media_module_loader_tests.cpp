// SPDX-License-Identifier: GPL-3.0-or-later
// Verifies that the Linux app can reach the dlopen'ed media/QR modules through
// the lazy factories.
#include "snow_recording.h"
#include "snow_shot/media/mediamodule.h"
#include "snow_shot/presentation/recording/recordingtrimjob.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"
#include "snow_shot/presentation/recording/webcamcapture.h"
#include "snow_shot/presentation/screenshotqrrecognitionservice.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QString>
#include <QThread>

#include <cstdlib>
#include <iostream>

namespace {

void require(bool condition, const char* message) {
    if (condition)
        return;
    std::cerr << "FAIL: " << message << std::endl;
    std::exit(1);
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    using namespace snow_shot::presentation::recording;

    {
        std::unique_ptr<WebcamCapture> webcam = createWebcamCapture();
        require(webcam != nullptr, "webcam factory loads libsnow_shot_media.so");
    }
    {
        std::unique_ptr<ScreenRecordingEncoder> encoder = createScreenRecordingEncoder(&app);
        require(encoder != nullptr, "encoder factory loads libsnow_shot_media.so");

        const QString output = QDir::temp().filePath(QStringLiteral("snow-shot-module-loader.mp4"));
        QFile::remove(output);
        bool finished = false;
        bool failed = false;
        QString failure;
        encoder->finished = [&finished](const QString&) { finished = true; };
        encoder->failed = [&failed, &failure](const QString& message) {
            failed = true;
            failure = message;
        };
        QString error;
        require(encoder->start(output, QSize(320, 240), 30, &error, 30, 0, 0, 1, false,
                               QStringLiteral("ultrafast")),
                "loaded encoder starts");
        for (int frame = 0; frame < 6; ++frame) {
            QImage image(320, 240, QImage::Format_RGB32);
            image.fill(frame % 2 == 0 ? Qt::darkBlue : Qt::darkGreen);
            encoder->submitFrame(image, frame * 33'333);
        }
        encoder->finish();

        QElapsedTimer timer;
        timer.start();
        while (!finished && !failed && timer.elapsed() < 15'000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        require(!failed, "loaded encoder reports success");
        require(finished, "loaded encoder invokes its finished callback");
        require(QFileInfo(output).size() > 0, "loaded encoder writes the output file");

        // The Rust recording engine lives in libsnow_shot_recording.so and is
        // loaded by the first recording C API call. A pure sizing query proves
        // the module loaded and the proxy forwards arguments/results.
        uint32_t scaledWidth = 0;
        uint32_t scaledHeight = 0;
        require(snow_recording_output_dimensions(1920, 1080, 1280, 720,
                                                 SNOW_RECORDING_OUTPUT_FORMAT_MP4, &scaledWidth,
                                                 &scaledHeight) != 0,
                "recording module answers output sizing");
        require(scaledWidth == 1280 && scaledHeight == 720,
                "recording module returns the expected output size");
        SnowRecordingClip* missing =
            snow_recording_clip_open("/nonexistent/snow-shot-module-loader.mp4", nullptr);
        require(missing == nullptr, "recording module rejects a missing clip");
        const char* clipError = snow_recording_last_error_message();
        require(clipError != nullptr && *clipError != '\0',
                "recording module reports a clip error message");
        QFile::remove(output);
    }
    {
        std::unique_ptr<RecordingTrimJob> job = createRecordingTrimJob(nullptr);
        require(job != nullptr, "trim factory loads libsnow_shot_media.so");
    }
    require(recordingTrimDurationMs(QStringLiteral("/nonexistent/snow-shot-module-test.mp4")) <= 0,
            "trim probe reports a missing source without crashing");
    require(!recordingTrimHasVideoStream(QStringLiteral("/nonexistent/snow-shot-module-test.mp4")),
            "video probe reports a missing source without crashing");
    require(!recordingTrimHasAudioStream(QStringLiteral("/nonexistent/snow-shot-module-test.mp4")),
            "audio probe reports a missing source without crashing");

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    {
        std::unique_ptr<ScreenshotQrRecognitionPort> qr =
            createScreenshotQrRecognitionService(nullptr, {}, 20);
        require(qr != nullptr, "QR factory loads libsnow_shot_qr.so");
    }
#endif

    std::cout << "media module loader tests passed" << std::endl;
    return 0;
}
