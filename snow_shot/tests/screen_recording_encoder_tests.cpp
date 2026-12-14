#include "../src/presentation/recording/screenrecordingencoderworker_p.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>

extern "C" {
#include <libavformat/avformat.h>
}

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

struct VideoInfo {
    QString codec;
    QSize size;
    int frames = 0;
};

VideoInfo probeVideo(const QString& path) {
    VideoInfo info;
    AVFormatContext* context = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&context, encodedPath.constData(), nullptr, nullptr) < 0)
        return info;
    if (avformat_find_stream_info(context, nullptr) >= 0) {
        const int streamIndex = av_find_best_stream(context, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (streamIndex >= 0) {
            const AVStream* stream = context->streams[streamIndex];
            info.codec = QString::fromUtf8(avcodec_get_name(stream->codecpar->codec_id));
            info.size = QSize(stream->codecpar->width, stream->codecpar->height);
            info.frames = stream->nb_frames > 0 ? static_cast<int>(stream->nb_frames) : 0;
        }
    }
    avformat_close_input(&context);
    return info;
}

struct AudioInfo {
    QString codec;
    int sampleRate = 0;
    int channels = 0;
};

AudioInfo probeAudio(const QString& path) {
    AudioInfo info;
    AVFormatContext* context = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&context, encodedPath.constData(), nullptr, nullptr) < 0)
        return info;
    if (avformat_find_stream_info(context, nullptr) >= 0) {
        const int streamIndex = av_find_best_stream(context, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (streamIndex >= 0) {
            const AVStream* stream = context->streams[streamIndex];
            info.codec = QString::fromUtf8(avcodec_get_name(stream->codecpar->codec_id));
            info.sampleRate = stream->codecpar->sample_rate;
            info.channels = stream->codecpar->ch_layout.nb_channels;
        }
    }
    avformat_close_input(&context);
    return info;
}

int countStreams(const QString& path, AVMediaType type) {
    int count = 0;
    AVFormatContext* context = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&context, encodedPath.constData(), nullptr, nullptr) < 0)
        return 0;
    if (avformat_find_stream_info(context, nullptr) >= 0) {
        for (unsigned index = 0; index < context->nb_streams; ++index) {
            if (context->streams[index]->codecpar->codec_type == type)
                ++count;
        }
    }
    avformat_close_input(&context);
    return count;
}

QByteArray tone(int samples, double frequency) {
    QByteArray pcm(samples * 4, Qt::Uninitialized);
    auto* values = reinterpret_cast<qint16*>(pcm.data());
    for (int sample = 0; sample < samples; ++sample) {
        const double value =
            8000.0 * std::sin(2.0 * 3.141592653589793 * frequency * sample / 48000.0);
        values[sample * 2] = static_cast<qint16>(value);
        values[sample * 2 + 1] = static_cast<qint16>(value);
    }
    return pcm;
}

void encodeFrames(const QString& path, const QSize& frameSize, int frameCount, int crf = 23,
                  int maxHeight = 0, int audioBitrate = 0) {
    using namespace snow_shot::presentation::recording;
    ScreenRecordingEncoderWorker encoder;
    bool finished = false;
    bool failed = false;
    QString failure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString& finishedPath) { finished = finishedPath == path; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) {
                         failed = true;
                         failure = message;
                     });

    QString error;
    require(encoder.start(path, frameSize, 15, &error, crf, maxHeight, audioBitrate),
            "encoder starts");
    require(error.isEmpty(), "successful start reports no error");
    for (int index = 0; index < frameCount; ++index) {
        QImage frame(frameSize, QImage::Format_ARGB32);
        frame.fill(QColor::fromHsv((index * 23) % 360, 190, 210));
        encoder.submitFrame(frame, index * 66000);
        require(!failed, "frame submission does not fail");
        if (audioBitrate > 0) {
            // 66 ms of a 440 Hz tone in interleaved s16le stereo.
            constexpr int sampleRate = 48000;
            const int samples = sampleRate * 66 / 1000;
            QByteArray pcm(samples * 4, Qt::Uninitialized);
            auto* values = reinterpret_cast<qint16*>(pcm.data());
            for (int sample = 0; sample < samples; ++sample) {
                const double value =
                    8000.0 * std::sin(2.0 * 3.141592653589793 * 440.0 * sample / sampleRate);
                values[sample * 2] = static_cast<qint16>(value);
                values[sample * 2 + 1] = static_cast<qint16>(value);
            }
            encoder.submitAudio(pcm);
            require(!failed, "audio submission does not fail");
        }
    }
    encoder.finish();
    if (failed) {
        std::fprintf(stderr, "encoder failed: %s\n", failure.toUtf8().constData());
        std::exit(1);
    }
    require(finished, "finish emits the finished signal");
}

void validRecording(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("recording.mp4"));
    encodeFrames(path, QSize(320, 240), 12);

    const QFileInfo info(path);
    require(info.exists(), "MP4 file exists");
    require(info.size() > 1024, "MP4 file contains encoded data");
    const QByteArray contents = readFile(path);
    require(contents.size() >= 12, "MP4 file is not truncated");
    require(contents.mid(4, 4) == QByteArrayLiteral("ftyp"), "MP4 starts with an ftyp box");
    require(contents.contains(QByteArrayLiteral("moov")), "MP4 trailer was written");
    require(contents.contains(QByteArrayLiteral("avc1")), "MP4 carries an H.264 video track");
    const VideoInfo video = probeVideo(path);
    require(video.codec == QStringLiteral("h264") && video.size == QSize(320, 240) &&
                video.frames == 12,
            "MP4 stream is H.264 at the captured resolution and frame count");
    require(probeAudio(path).codec.isEmpty(),
            "silent recordings do not add an empty audio track");
}

void clarityScaling(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("scaled.mp4"));
    // 640x360 capped to 240 lines keeps the aspect ratio and even dimensions.
    encodeFrames(path, QSize(640, 360), 4, 19, 240);
    const VideoInfo video = probeVideo(path);
    require(video.codec == QStringLiteral("h264") && video.size == QSize(426, 240),
            "the clarity cap downscales the encoded resolution");
}

void oddDimensions(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("odd.mp4"));
    // yuv420p needs even dimensions; the encoder crops one row/column.
    encodeFrames(path, QSize(321, 241), 4);
    require(QFileInfo(path).size() > 512, "odd-sized recording is written");
}

void audioTrack(const QTemporaryDir& directory) {
    const QString path = directory.filePath(QStringLiteral("with-audio.mp4"));
    encodeFrames(path, QSize(320, 240), 15, 23, 0, 192000);
    const QByteArray contents = readFile(path);
    require(contents.contains(QByteArrayLiteral("mp4a")), "MP4 carries an AAC audio track");
    const AudioInfo audio = probeAudio(path);
    require(audio.codec == QStringLiteral("aac") && audio.sampleRate == 48000 &&
                audio.channels == 2,
            "MP4 audio stream is 48 kHz stereo AAC");
    require(probeVideo(path).frames == 15, "video frames survive audio muxing");
}

void separateAudioTracks(const QTemporaryDir& directory) {
    using namespace snow_shot::presentation::recording;
    const QString path = directory.filePath(QStringLiteral("separate.mp4"));
    ScreenRecordingEncoderWorker encoder;
    bool finished = false;
    QString failure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString&) { finished = true; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) { failure = message; });
    QString error;
    require(encoder.start(path, QSize(320, 240), 15, &error, 23, 0, 128000, 2),
            "two-track encoder starts");
    for (int index = 0; index < 12; ++index) {
        QImage frame(QSize(320, 240), QImage::Format_ARGB32);
        frame.fill(QColor::fromHsv((index * 31) % 360, 180, 210));
        encoder.submitFrame(frame, index * 66000);
        encoder.submitAudio(tone(3168, 440.0), 0);
        encoder.submitAudio(tone(3168, 880.0), 1);
    }
    encoder.finish();
    if (!failure.isEmpty())
        std::fprintf(stderr, "two-track encoder failed: %s\n", failure.toUtf8().constData());
    require(failure.isEmpty() && finished, "two-track recording finishes");
    require(countStreams(path, AVMEDIA_TYPE_AUDIO) == 2,
            "separate audio mode writes two AAC tracks");
    require(countStreams(path, AVMEDIA_TYPE_VIDEO) == 1, "separate audio keeps one video track");
}

void audioOnlyM4a(const QTemporaryDir& directory) {
    using namespace snow_shot::presentation::recording;
    const QString path = directory.filePath(QStringLiteral("audio.m4a"));
    ScreenRecordingEncoderWorker encoder;
    bool finished = false;
    QString failure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString&) { finished = true; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) { failure = message; });
    QString error;
    require(encoder.start(path, QSize(), 0, &error, 23, 0, 192000, 1, true),
            "audio-only encoder starts without a video size");
    for (int index = 0; index < 50; ++index)
        encoder.submitAudio(tone(960, 440.0), 0);
    encoder.finish();
    if (!failure.isEmpty())
        std::fprintf(stderr, "audio-only encoder failed: %s\n", failure.toUtf8().constData());
    require(failure.isEmpty() && finished, "audio-only recording finishes");
    require(countStreams(path, AVMEDIA_TYPE_VIDEO) == 0,
            "audio-only M4A has no video stream");
    const AudioInfo audio = probeAudio(path);
    require(audio.codec == QStringLiteral("aac") && audio.sampleRate == 48000,
            "audio-only M4A carries 48 kHz AAC audio");
}

void resizedWindowFrames(const QTemporaryDir& directory) {
    using namespace snow_shot::presentation::recording;
    const QString path = directory.filePath(QStringLiteral("resized.mp4"));
    ScreenRecordingEncoderWorker encoder;
    bool finished = false;
    QString failure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString&) { finished = true; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) { failure = message; });
    QString error;
    require(encoder.start(path, QSize(320, 240), 15, &error), "resizable encoder starts");
    for (int index = 0; index < 5; ++index) {
        const QSize size = index < 3 ? QSize(320, 240) : QSize(480, 300);
        QImage frame(size, QImage::Format_ARGB32);
        frame.fill(QColor::fromHsv((index * 47) % 360, 180, 210));
        encoder.submitFrame(frame, index * 66000);
    }
    encoder.finish();
    if (!failure.isEmpty())
        std::fprintf(stderr, "resizable encoder failed: %s\n", failure.toUtf8().constData());
    require(failure.isEmpty() && finished, "resized window frames finish without failure");
    const VideoInfo video = probeVideo(path);
    require(video.size == QSize(320, 240) && video.frames == 5,
            "resized window frames are letterboxed onto the initial size");
}

void fourKThroughput(const QTemporaryDir& directory) {
    using namespace snow_shot::presentation::recording;
    const QString path = directory.filePath(QStringLiteral("4k.mp4"));
    ScreenRecordingEncoderWorker encoder;
    bool finished = false;
    QString failure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString&) { finished = true; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) { failure = message; });
    QString error;
    require(encoder.start(path, QSize(3840, 2160), 15, &error, 23, 1080),
            "4K encoder starts with the 1080p clarity cap");
    QElapsedTimer timer;
    timer.start();
    constexpr int frameCount = 10;
    for (int index = 0; index < frameCount; ++index) {
        QImage frame(QSize(3840, 2160), QImage::Format_ARGB32);
        frame.fill(QColor::fromHsv((index * 19) % 360, 170, 200));
        encoder.submitFrame(frame, index * 66000);
    }
    encoder.finish();
    const qint64 elapsedMs = timer.elapsed();
    if (!failure.isEmpty())
        std::fprintf(stderr, "4K encoder failed: %s\n", failure.toUtf8().constData());
    require(failure.isEmpty() && finished, "4K recording finishes");
    const VideoInfo video = probeVideo(path);
    require(video.size == QSize(1920, 1080) && video.frames == frameCount,
            "4K frames are downscaled to the 1080p clarity cap");
    // Debug builds are slow; this is a sanity bound against pathological stalls,
    // not a performance target.
    require(elapsedMs < frameCount * 500, "4K frame encoding keeps up with capture");
    std::fprintf(stderr, "4K test: %d frames in %lld ms (%.1f fps, %.1f MB/s input)\n",
                 frameCount, static_cast<long long>(elapsedMs),
                 frameCount * 1000.0 / qMax<qint64>(1, elapsedMs),
                 frameCount * 3840.0 * 2160.0 * 4.0 / qMax<qint64>(1, elapsedMs) / 1000.0);
}

void rejectsInvalidParameters(const QTemporaryDir& directory) {
    using namespace snow_shot::presentation::recording;
    ScreenRecordingEncoderWorker encoder;
    QString error;
    require(!encoder.start(directory.filePath(QStringLiteral("missing/recording.mp4")),
                           QSize(320, 240), 15, &error),
            "missing output directory is rejected");
    require(!error.isEmpty(), "rejection reports an error message");
    error.clear();
    require(!encoder.start(directory.filePath(QStringLiteral("recording.mp4")), QSize(), 15,
                           &error),
            "empty frame size is rejected");
    require(!error.isEmpty(), "empty frame size reports an error message");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory is available");
    validRecording(directory);
    clarityScaling(directory);
    oddDimensions(directory);
    audioTrack(directory);
    separateAudioTracks(directory);
    audioOnlyM4a(directory);
    resizedWindowFrames(directory);
    fourKThroughput(directory);
    rejectsInvalidParameters(directory);
    std::puts("screen recording encoder tests passed");
    return 0;
}
