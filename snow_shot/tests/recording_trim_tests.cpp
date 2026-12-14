// SPDX-License-Identifier: GPL-3.0-or-later
// Verifies the trim/export pipeline: a generated MP4 is cut to a sub-range and
// re-encoded, including audio, using the same encoder as live recording.
#include "snow_shot/presentation/recording/recordingtrimjob.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"
#include "../src/presentation/recording/screenrecordingencoderworker_p.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

extern "C" {
#include <libavformat/avformat.h>
}

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace snow_shot::presentation::recording;

void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

QByteArray tone(int samples, double frequency) {
    QByteArray pcm(samples * 4, Qt::Uninitialized);
    auto* values = reinterpret_cast<qint16*>(pcm.data());
    for (int sample = 0; sample < samples; ++sample) {
        const double value =
            7000.0 * std::sin(2.0 * 3.141592653589793 * frequency * sample / 48000.0);
        values[sample * 2] = static_cast<qint16>(value);
        values[sample * 2 + 1] = static_cast<qint16>(value);
    }
    return pcm;
}

qint64 probeDurationMs(const QString& path) {
    AVFormatContext* context = nullptr;
    const QByteArray encoded = path.toUtf8();
    if (avformat_open_input(&context, encoded.constData(), nullptr, nullptr) < 0)
        return -1;
    qint64 duration = -1;
    if (avformat_find_stream_info(context, nullptr) >= 0 && context->duration > 0)
        duration = context->duration * 1000 / AV_TIME_BASE;
    avformat_close_input(&context);
    return duration;
}

int countStreams(const QString& path, AVMediaType type) {
    AVFormatContext* context = nullptr;
    const QByteArray encoded = path.toUtf8();
    if (avformat_open_input(&context, encoded.constData(), nullptr, nullptr) < 0)
        return 0;
    int count = 0;
    if (avformat_find_stream_info(context, nullptr) >= 0) {
        for (unsigned index = 0; index < context->nb_streams; ++index) {
            if (context->streams[index]->codecpar->codec_type == type)
                ++count;
        }
    }
    avformat_close_input(&context);
    return count;
}

QString makeRecording(const QString& path, int seconds) {
    ScreenRecordingEncoderWorker encoder;
    bool finished = false;
    QString failure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString&) { finished = true; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) { failure = message; });
    QString error;
    require(encoder.start(path, QSize(320, 240), 15, &error, 23, 0, 128000, 1),
            "fixture encoder starts");
    const int frames = seconds * 15;
    for (int index = 0; index < frames; ++index) {
        QImage frame(QSize(320, 240), QImage::Format_ARGB32);
        frame.fill(QColor::fromHsv((index * 13) % 360, 170, 210));
        encoder.submitFrame(frame, index * 66000);
        encoder.submitAudio(tone(3168, 440.0), 0);
    }
    encoder.finish();
    require(failure.isEmpty() && finished, "fixture recording finishes");
    return path;
}

void trimVideo(const QTemporaryDir& directory) {
    const QString source = makeRecording(directory.filePath(QStringLiteral("source.mp4")), 3);
    const QString output = directory.filePath(QStringLiteral("trimmed.mp4"));
    require(detail::recordingTrimDurationMsImpl(source) >= 2900,
            "fixture recording has the expected duration");
    QObject context;
    auto job = detail::createRecordingTrimJobImpl(&context);
    require(job != nullptr, "trim job implementation is available");
    bool done = false;
    bool success = false;
    QString message;
    job->finished = [&](bool ok, const QString& error, const QString&) {
        done = true;
        success = ok;
        message = error;
    };
    RecordingTrimRequest request;
    request.source = source;
    request.destination = output;
    request.startMs = 1000;
    request.endMs = 2000;
    request.preset = QStringLiteral("ultrafast");
    request.crf = 23;
    job->start(request);
    QElapsedTimer timer;
    timer.start();
    while (!done && timer.elapsed() < 30000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    require(done, "trim job finishes");
    if (!success)
        std::fprintf(stderr, "trim failed: %s\n", message.toUtf8().constData());
    require(success, "trim job succeeds");
    const qint64 duration = probeDurationMs(output);
    require(duration >= 700 && duration <= 1400,
            "trimmed recording keeps roughly the selected second");
    require(countStreams(output, AVMEDIA_TYPE_VIDEO) == 1, "trimmed MP4 keeps video");
    require(countStreams(output, AVMEDIA_TYPE_AUDIO) == 1, "trimmed MP4 keeps audio");

    const QString audioOutput = directory.filePath(QStringLiteral("trimmed.m4a"));
    auto audioJob = detail::createRecordingTrimJobImpl(&context);
    require(audioJob != nullptr, "audio trim job implementation is available");
    bool audioDone = false;
    bool audioSuccess = false;
    QString audioMessage;
    audioJob->finished = [&](bool ok, const QString& error, const QString&) {
        audioDone = true;
        audioSuccess = ok;
        audioMessage = error;
    };
    request.destination = audioOutput;
    request.audioOnly = true;
    audioJob->start(request);
    timer.restart();
    while (!audioDone && timer.elapsed() < 30000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    if (!audioSuccess)
        std::fprintf(stderr, "audio trim failed: %s\n", audioMessage.toUtf8().constData());
    require(audioDone && audioSuccess, "audio-only trim succeeds");
    require(countStreams(audioOutput, AVMEDIA_TYPE_VIDEO) == 0 &&
                countStreams(audioOutput, AVMEDIA_TYPE_AUDIO) == 1,
            "audio-only trim writes an M4A audio track");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory is available");
    trimVideo(directory);
    std::puts("recording trim tests passed");
    return 0;
}
