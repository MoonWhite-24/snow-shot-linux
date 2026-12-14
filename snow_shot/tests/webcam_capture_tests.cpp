// SPDX-License-Identifier: GPL-3.0-or-later
// Tests the webcam frame source and the picture-in-picture compositor without
// touching a real camera: a PNG is decoded through the same FFmpeg path.
#include "snow_shot/presentation/recording/webcamcapture.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>
#include <cstdlib>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

bool isRed(const QColor& color) {
    return color.red() > 200 && color.green() < 60 && color.blue() < 60;
}

bool isGreen(const QColor& color) {
    return color.green() > 180 && color.red() < 80 && color.blue() < 80;
}

void compositePlacement() {
    using namespace snow_shot::presentation::recording;
    QImage base(640, 480, QImage::Format_ARGB32);
    base.fill(Qt::black);
    QImage camera(100, 100, QImage::Format_ARGB32);
    camera.fill(Qt::red);

    const QImage square = compositeWebcam(base, camera, 150, QStringLiteral("square"), 48, 48, 0);
    require(square.size() == base.size(), "compositing keeps the frame size");
    require(isRed(square.pixelColor(48 + 75, 480 - 48 - 75)),
            "webcam is drawn at the bottom-left offset");
    require(!isRed(square.pixelColor(320, 240)), "webcam does not cover the frame center");

    const QImage circle = compositeWebcam(base, camera, 150, QStringLiteral("circle"), 48, 48, 0);
    require(isRed(circle.pixelColor(48 + 75, 480 - 48 - 75)),
            "circular webcam keeps its center");
    require(!isRed(circle.pixelColor(48 + 4, 480 - 48 - 4)),
            "circular webcam masks the square corners");

    const QImage disabled = compositeWebcam(base, QImage(), 150, QStringLiteral("square"), 48, 48, 0);
    require(!isRed(disabled.pixelColor(48 + 75, 480 - 48 - 75)),
            "an empty camera frame leaves the recording unchanged");
}

void decodesCameraFile(const QTemporaryDir& directory) {
    using namespace snow_shot::presentation::recording;
    const QString path = directory.filePath(QStringLiteral("camera.png"));
    QImage source(320, 240, QImage::Format_ARGB32);
    source.fill(Qt::green);
    require(source.save(path), "camera fixture is written");

    auto capture = detail::createWebcamCaptureImpl();
    require(capture != nullptr, "webcam capture implementation is available");
    QString error;
    require(capture->start(path, &error), "webcam capture opens a video source");
    QImage frame;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000 && frame.isNull()) {
        frame = capture->latestFrame();
        if (frame.isNull())
            QThread::msleep(20);
    }
    capture->stop();
    require(!frame.isNull(), "webcam capture delivers a frame");
    require(frame.size() == QSize(320, 240), "webcam frame keeps its source size");
    require(isGreen(frame.pixelColor(160, 120)), "webcam frame contains the decoded pixels");

    auto missing = detail::createWebcamCaptureImpl();
    require(missing != nullptr, "webcam capture implementation is available");
    error.clear();
    require(!missing->start(directory.filePath(QStringLiteral("missing.mp4")), &error),
            "a missing webcam source is rejected");
    require(!error.isEmpty(), "a missing webcam source reports an error");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory is available");
    compositePlacement();
    decodesCameraFile(directory);
    std::puts("webcam capture tests passed");
    return 0;
}
