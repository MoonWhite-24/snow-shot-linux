// SPDX-License-Identifier: GPL-3.0-or-later
// User-level acceptance for the lazily loaded media module: open the real trim
// dialog on a recording produced through the app's encoder, click Export, and
// wait for the UI to report success.
#include "../src/presentation/recording/recordingtrimdialog.h"
#include "snow_shot/media/mediamodule.h"
#include "snow_shot/presentation/recording/recordingtrimjob.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>

namespace {

void require(bool condition, const char* message) {
    if (condition)
        return;
    std::cerr << "FAIL: " << message << std::endl;
    std::exit(1);
}

bool waitFor(const std::function<bool()>& predicate, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return predicate();
}

} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    using namespace snow_shot::presentation::recording;

    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory is available");
    const QString source = directory.filePath(QStringLiteral("recording.mp4"));

    {
        std::unique_ptr<ScreenRecordingEncoder> encoder = createScreenRecordingEncoder(&app);
        require(encoder != nullptr, "media module provides the encoder");
        bool finished = false;
        bool failed = false;
        encoder->finished = [&finished](const QString&) { finished = true; };
        encoder->failed = [&failed](const QString&) { failed = true; };
        QString error;
        require(encoder->start(source, QSize(320, 240), 30, &error, 28, 0, 0, 1, false,
                               QStringLiteral("ultrafast")),
                "encoder starts");
        for (int frame = 0; frame < 12; ++frame) {
            QImage image(320, 240, QImage::Format_RGB32);
            image.fill(frame % 2 == 0 ? Qt::darkBlue : Qt::darkGreen);
            encoder->submitFrame(image, frame * 33'333);
        }
        encoder->finish();
        require(waitFor([&] { return finished || failed; }, 15'000), "encoder finishes");
        require(!failed, "encoder succeeds");
    }
    require(QFileInfo(source).size() > 0, "recording exists before trimming");

    RecordingTrimDialog dialog;
    dialog.setSourceFile(source);

    auto* status = dialog.findChild<QLabel*>(QStringLiteral("trimStatus"));
    require(status != nullptr, "trim dialog exposes its status");
    require(!status->text().contains(QStringLiteral("Unable to read")),
            "trim dialog reads the recording");

    auto* destination = dialog.findChild<QLineEdit*>(QStringLiteral("trimDestination"));
    require(destination != nullptr && !destination->text().isEmpty(),
            "trim dialog suggests an output file");
    auto* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("trimExport"));
    require(exportButton != nullptr && exportButton->isEnabled(), "trim dialog can export");

    exportButton->click();
    require(waitFor(
                [&] {
                    return status->text().contains(QStringLiteral("Export complete")) ||
                           status->text().contains(QStringLiteral("Export failed")) ||
                           status->text().contains(QStringLiteral("Export unavailable"));
                },
                60'000),
            "trim export finishes");
    if (!status->text().contains(QStringLiteral("Export complete")))
        std::cerr << "trim status: " << status->text().toStdString() << std::endl;
    require(status->text().contains(QStringLiteral("Export complete")), "trim export succeeds");

    const QString output = QDir::fromNativeSeparators(destination->text());
    require(QFileInfo(output).size() > 0, "trimmed recording is written");
    require(recordingTrimDurationMs(output) > 0, "trimmed recording is readable");
    QFile::remove(output);

    std::cout << "recording trim dialog tests passed" << std::endl;
    return 0;
}
