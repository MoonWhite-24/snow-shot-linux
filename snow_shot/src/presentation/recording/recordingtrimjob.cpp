// SPDX-License-Identifier: GPL-3.0-or-later
#include "recordingtrimjobworker_p.h"

#include "screenrecordingencoderworker_p.h"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMetaObject>
#include <QObject>
#include <QThread>

#include <atomic>
#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace snow_shot::presentation::recording {
namespace {
QString ffmpegError(int error) {
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(error, buffer, sizeof(buffer));
    return QString::fromUtf8(buffer);
}

qint64 frameTimeUs(const AVFrame* frame, const AVStream* stream) {
    qint64 timestamp = frame->best_effort_timestamp;
    if (timestamp == AV_NOPTS_VALUE)
        timestamp = frame->pts;
    if (timestamp == AV_NOPTS_VALUE)
        return -1;
    return av_rescale_q(timestamp, stream->time_base, AVRational{1, 1000000});
}

struct Decoder {
    AVCodecContext* context = nullptr;
    AVStream* stream = nullptr;
    SwsContext* scaler = nullptr;
    SwrContext* resampler = nullptr;
    int scalerFormat = AV_PIX_FMT_NONE;
    QSize scalerSize;

    ~Decoder() {
        if (scaler != nullptr)
            sws_freeContext(scaler);
        if (resampler != nullptr)
            swr_free(&resampler);
        if (context != nullptr)
            avcodec_free_context(&context);
    }
};

bool openDecoder(AVFormatContext* input, int streamIndex, Decoder& decoder, QString* error) {
    if (streamIndex < 0)
        return true;
    decoder.stream = input->streams[streamIndex];
    const AVCodec* codec = avcodec_find_decoder(decoder.stream->codecpar->codec_id);
    if (codec == nullptr) {
        *error = QStringLiteral("No decoder is available for stream %1").arg(streamIndex);
        return false;
    }
    decoder.context = avcodec_alloc_context3(codec);
    if (decoder.context == nullptr ||
        avcodec_parameters_to_context(decoder.context, decoder.stream->codecpar) < 0 ||
        avcodec_open2(decoder.context, codec, nullptr) < 0) {
        *error = QStringLiteral("Unable to open the source decoder");
        return false;
    }
    return true;
}

bool seekTo(AVFormatContext* input, int streamIndex, qint64 timeUs) {
    if (streamIndex < 0)
        return false;
    const AVStream* stream = input->streams[streamIndex];
    const qint64 timestamp = av_rescale_q(timeUs, AVRational{1, 1000000}, stream->time_base);
    return av_seek_frame(input, streamIndex, timestamp, AVSEEK_FLAG_BACKWARD) >= 0;
}

bool transcode(const RecordingTrimRequest& request, std::atomic<bool>& canceled,
               std::atomic<int>& progress, QString* error) {
    AVFormatContext* input = nullptr;
    const QByteArray sourcePath = request.source.toUtf8();
    int result = avformat_open_input(&input, sourcePath.constData(), nullptr, nullptr);
    if (result < 0) {
        *error = QStringLiteral("Unable to open the recording: %1").arg(ffmpegError(result));
        return false;
    }
    if (avformat_find_stream_info(input, nullptr) < 0) {
        *error = QStringLiteral("Unable to read the recording streams");
        avformat_close_input(&input);
        return false;
    }
    const int videoIndex = av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int audioIndex = av_find_best_stream(input, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (!request.audioOnly && videoIndex < 0) {
        *error = QStringLiteral("The recording has no video stream");
        avformat_close_input(&input);
        return false;
    }
    if (request.audioOnly && audioIndex < 0) {
        *error = QStringLiteral("The recording has no audio stream");
        avformat_close_input(&input);
        return false;
    }
    const qint64 sourceDurationMs = input->duration > 0 ? input->duration * 1000 / AV_TIME_BASE : 0;
    const qint64 startMs =
        qBound<qint64>(0LL, request.startMs, qMax<qint64>(0LL, sourceDurationMs));
    qint64 endMs = request.endMs > 0 ? request.endMs : sourceDurationMs;
    if (sourceDurationMs > 0)
        endMs = qMin(endMs, sourceDurationMs);
    if (endMs <= startMs) {
        *error = QStringLiteral("The selected trim range is empty");
        avformat_close_input(&input);
        return false;
    }
    const qint64 startUs = startMs * 1000;
    const qint64 endUs = endMs * 1000;

    Decoder video;
    Decoder audio;
    QString decoderError;
    if ((videoIndex >= 0 && !openDecoder(input, videoIndex, video, &decoderError)) ||
        (audioIndex >= 0 && !openDecoder(input, audioIndex, audio, &decoderError))) {
        *error = decoderError;
        avformat_close_input(&input);
        return false;
    }

    int fps = 30;
    QSize frameSize;
    if (videoIndex >= 0) {
        const AVStream* stream = input->streams[videoIndex];
        frameSize = QSize(stream->codecpar->width, stream->codecpar->height);
        if (stream->avg_frame_rate.num > 0 && stream->avg_frame_rate.den > 0) {
            fps = qBound(1, qRound(av_q2d(stream->avg_frame_rate)), 120);
        }
    }

    ScreenRecordingEncoderWorker encoder;
    bool encoderFinished = false;
    QString encoderFailure;
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::finished, &encoder,
                     [&](const QString&) { encoderFinished = true; });
    QObject::connect(&encoder, &ScreenRecordingEncoderWorker::failed, &encoder,
                     [&](const QString& message) { encoderFailure = message; });
    QString encoderError;
    const bool hasAudio = audioIndex >= 0;
    if (!encoder.start(request.destination, frameSize, fps, &encoderError, request.crf, 0,
                       hasAudio ? 192000 : 0, hasAudio ? 1 : 0, request.audioOnly,
                       request.preset)) {
        *error = encoderError;
        avformat_close_input(&input);
        return false;
    }

    if (startUs > 0) {
        const int seekIndex = videoIndex >= 0 ? videoIndex : audioIndex;
        if (seekTo(input, seekIndex, startUs)) {
            if (video.context != nullptr)
                avcodec_flush_buffers(video.context);
            if (audio.context != nullptr)
                avcodec_flush_buffers(audio.context);
        }
    }

    bool videoDone = videoIndex < 0;
    bool audioDone = audioIndex < 0;
    auto handleVideoFrame = [&](AVFrame* frame) -> bool {
        const qint64 timestampUs = frameTimeUs(frame, video.stream);
        if (timestampUs < 0)
            return true;
        if (timestampUs < startUs)
            return true;
        if (timestampUs >= endUs) {
            videoDone = true;
            return true;
        }
        if (request.audioOnly)
            return true;
        if (video.scaler == nullptr || video.scalerFormat != frame->format ||
            video.scalerSize != QSize(frame->width, frame->height)) {
            if (video.scaler != nullptr)
                sws_freeContext(video.scaler);
            video.scaler = sws_getContext(frame->width, frame->height,
                                          static_cast<AVPixelFormat>(frame->format), frame->width,
                                          frame->height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr,
                                          nullptr, nullptr);
            video.scalerFormat = frame->format;
            video.scalerSize = QSize(frame->width, frame->height);
            if (video.scaler == nullptr)
                return true;
        }
        QImage image(frame->width, frame->height, QImage::Format_ARGB32);
        uint8_t* destination[4] = {image.bits(), nullptr, nullptr, nullptr};
        const int lines[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
        sws_scale(video.scaler, frame->data, frame->linesize, 0, frame->height, destination, lines);
        encoder.submitFrame(image, timestampUs - startUs);
        const qint64 spanUs = qMax<qint64>(1, endUs - startUs);
        progress.store(
            static_cast<int>(qBound<qint64>(0LL, timestampUs - startUs, spanUs) * 100 / spanUs));
        return true;
    };

    auto handleAudioFrame = [&](AVFrame* frame) -> void {
        if (audio.resampler == nullptr) {
            AVChannelLayout inputLayout = frame->ch_layout;
            if (inputLayout.nb_channels <= 0)
                av_channel_layout_default(&inputLayout, 2);
            AVChannelLayout outputLayout = AV_CHANNEL_LAYOUT_STEREO;
            if (swr_alloc_set_opts2(&audio.resampler, &outputLayout, AV_SAMPLE_FMT_S16, 48000,
                                    &inputLayout, static_cast<AVSampleFormat>(frame->format),
                                    frame->sample_rate, 0, nullptr) < 0 ||
                swr_init(audio.resampler) < 0) {
                return;
            }
        }
        const int outputSamples = swr_get_out_samples(audio.resampler, frame->nb_samples);
        if (outputSamples <= 0)
            return;
        QByteArray pcm(outputSamples * 2 * static_cast<int>(sizeof(qint16)), Qt::Uninitialized);
        uint8_t* output[1] = {reinterpret_cast<uint8_t*>(pcm.data())};
        const int converted = swr_convert(
            audio.resampler, output, outputSamples,
            const_cast<const uint8_t**>(reinterpret_cast<uint8_t**>(frame->extended_data)),
            frame->nb_samples);
        if (converted <= 0)
            return;
        qint64 timestampUs = frameTimeUs(frame, audio.stream);
        if (timestampUs < 0)
            timestampUs = startUs;
        qint64 samplesToSkip = 0;
        if (timestampUs < startUs)
            samplesToSkip = av_rescale(startUs - timestampUs, 48000, 1000000);
        const qint64 frameEndUs = timestampUs + converted * 1000000LL / 48000;
        if (timestampUs >= endUs) {
            audioDone = true;
            return;
        }
        const qint64 samplesUntilEnd =
            frameEndUs > endUs ? av_rescale(endUs - timestampUs, 48000, 1000000) : converted;
        const qint64 firstSample = qBound<qint64>(0LL, samplesToSkip, converted);
        const qint64 lastSample = qBound<qint64>(firstSample, samplesUntilEnd, converted);
        if (lastSample <= firstSample)
            return;
        const int bytesPerSample = 2 * static_cast<int>(sizeof(qint16));
        encoder.submitAudio(pcm.mid(static_cast<int>(firstSample) * bytesPerSample,
                                    static_cast<int>(lastSample - firstSample) * bytesPerSample),
                            0);
        const qint64 spanUs = qMax<qint64>(1, endUs - startUs);
        progress.store(
            static_cast<int>(qBound<qint64>(0LL, timestampUs - startUs, spanUs) * 100 / spanUs));
    };

    AVPacket* packet = av_packet_alloc();
    AVFrame* decoded = av_frame_alloc();
    bool canceledFlag = false;
    while (packet != nullptr && decoded != nullptr && !canceled.load() &&
           !(videoDone && audioDone) && av_read_frame(input, packet) >= 0) {
        Decoder* decoder = nullptr;
        if (packet->stream_index == videoIndex)
            decoder = &video;
        else if (packet->stream_index == audioIndex)
            decoder = &audio;
        if (decoder == nullptr || decoder->context == nullptr) {
            av_packet_unref(packet);
            continue;
        }
        if (avcodec_send_packet(decoder->context, packet) >= 0) {
            while (avcodec_receive_frame(decoder->context, decoded) == 0) {
                if (decoder == &video)
                    handleVideoFrame(decoded);
                else
                    handleAudioFrame(decoded);
            }
        }
        av_packet_unref(packet);
    }
    canceledFlag = canceled.load();
    // Flush both decoders.
    for (Decoder* decoder : {&video, &audio}) {
        if (decoder->context == nullptr)
            continue;
        avcodec_send_packet(decoder->context, nullptr);
        while (avcodec_receive_frame(decoder->context, decoded) == 0) {
            if (decoder == &video)
                handleVideoFrame(decoded);
            else
                handleAudioFrame(decoded);
        }
    }
    av_packet_free(&packet);
    av_frame_free(&decoded);
    avformat_close_input(&input);

    if (canceledFlag) {
        *error = QStringLiteral("Export canceled");
        return false;
    }
    encoder.finish();
    if (!encoderFailure.isEmpty()) {
        *error = encoderFailure;
        return false;
    }
    if (!encoderFinished) {
        *error = QStringLiteral("The export did not finish");
        return false;
    }
    progress.store(100);
    return true;
}
} // namespace

struct TrimJobWorker::Impl {
    explicit Impl(TrimJobWorker& owner) : q(owner) {}

    TrimJobWorker& q;
    std::atomic<bool> canceled{false};
    std::atomic<bool> running{false};
    std::atomic<int> progress{0};
    QThread* thread = nullptr;
};

TrimJobWorker::TrimJobWorker(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this)) {}

TrimJobWorker::~TrimJobWorker() {
    cancel();
    if (m_impl->thread != nullptr) {
        m_impl->thread->wait();
        delete m_impl->thread;
        m_impl->thread = nullptr;
    }
}

qint64 TrimJobWorker::durationMs(const QString& path) {
    AVFormatContext* input = nullptr;
    const QByteArray encoded = path.toUtf8();
    if (avformat_open_input(&input, encoded.constData(), nullptr, nullptr) < 0)
        return -1;
    qint64 duration = -1;
    if (avformat_find_stream_info(input, nullptr) >= 0 && input->duration > 0)
        duration = input->duration * 1000 / AV_TIME_BASE;
    avformat_close_input(&input);
    return duration;
}

bool TrimJobWorker::hasVideoStream(const QString& path) {
    AVFormatContext* input = nullptr;
    const QByteArray encoded = path.toUtf8();
    if (avformat_open_input(&input, encoded.constData(), nullptr, nullptr) < 0)
        return false;
    const bool present = avformat_find_stream_info(input, nullptr) >= 0 &&
                         av_find_best_stream(input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0) >= 0;
    avformat_close_input(&input);
    return present;
}

bool TrimJobWorker::hasAudioStream(const QString& path) {
    AVFormatContext* input = nullptr;
    const QByteArray encoded = path.toUtf8();
    if (avformat_open_input(&input, encoded.constData(), nullptr, nullptr) < 0)
        return false;
    const bool present = avformat_find_stream_info(input, nullptr) >= 0 &&
                         av_find_best_stream(input, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0) >= 0;
    avformat_close_input(&input);
    return present;
}

void TrimJobWorker::start(const RecordingTrimRequest& request) {
    auto& impl = *m_impl;
    if (impl.running.load())
        return;
    impl.canceled.store(false);
    impl.progress.store(0);
    impl.running.store(true);
    impl.thread = QThread::create([this, request] {
        QString error;
        const bool ok = transcode(request, m_impl->canceled, m_impl->progress, &error);
        const QString path = request.destination;
        if (!ok)
            QFile::remove(path);
        QMetaObject::invokeMethod(
            this,
            [this, ok, error, path] {
                m_impl->running.store(false);
                emit finished(ok, error, path);
            },
            Qt::QueuedConnection);
    });
    impl.thread->start();
}

void TrimJobWorker::cancel() {
    m_impl->canceled.store(true);
}

bool TrimJobWorker::running() const {
    return m_impl->running.load();
}

int TrimJobWorker::progressPercent() const {
    return m_impl->progress.load();
}

} // namespace snow_shot::presentation::recording

namespace snow_shot::presentation::recording {
namespace {

class TrimJobAdapter final : public RecordingTrimJob {
  public:
    explicit TrimJobAdapter(QObject* callbackContext)
        : m_alive(std::make_shared<std::atomic_bool>(true)) {
        QObject* receiver = callbackContext;
        if (receiver == nullptr) {
            m_relay = new QObject;
            receiver = m_relay;
        }
        m_worker = new TrimJobWorker;
        const std::shared_ptr<std::atomic_bool> alive = m_alive;
        QObject::connect(
            m_worker, &TrimJobWorker::finished, receiver,
            [this, alive](bool success, const QString& message, const QString& path) {
                if (!alive->load(std::memory_order_acquire))
                    return;
                if (finished)
                    finished(success, message, path);
            },
            Qt::QueuedConnection);
    }

    ~TrimJobAdapter() override {
        m_alive->store(false, std::memory_order_release);
        delete m_worker;
        m_worker = nullptr;
        delete m_relay;
        m_relay = nullptr;
    }

    void start(const RecordingTrimRequest& request) override {
        m_worker->start(request);
    }
    void cancel() override {
        m_worker->cancel();
    }
    [[nodiscard]] bool running() const override {
        return m_worker->running();
    }
    [[nodiscard]] int progressPercent() const override {
        return m_worker->progressPercent();
    }

  private:
    TrimJobWorker* m_worker = nullptr;
    QObject* m_relay = nullptr;
    std::shared_ptr<std::atomic_bool> m_alive;
};

} // namespace

namespace detail {
std::unique_ptr<RecordingTrimJob> createRecordingTrimJobImpl(QObject* callbackContext) {
    return std::make_unique<TrimJobAdapter>(callbackContext);
}
qint64 recordingTrimDurationMsImpl(const QString& path) {
    return TrimJobWorker::durationMs(path);
}
bool recordingTrimHasVideoStreamImpl(const QString& path) {
    return TrimJobWorker::hasVideoStream(path);
}
bool recordingTrimHasAudioStreamImpl(const QString& path) {
    return TrimJobWorker::hasAudioStream(path);
}
} // namespace detail

#if !defined(Q_OS_LINUX)
std::unique_ptr<RecordingTrimJob> createRecordingTrimJob(QObject* callbackContext) {
    return detail::createRecordingTrimJobImpl(callbackContext);
}
qint64 recordingTrimDurationMs(const QString& path) {
    return detail::recordingTrimDurationMsImpl(path);
}
bool recordingTrimHasVideoStream(const QString& path) {
    return detail::recordingTrimHasVideoStreamImpl(path);
}
bool recordingTrimHasAudioStream(const QString& path) {
    return detail::recordingTrimHasAudioStreamImpl(path);
}
#endif

} // namespace snow_shot::presentation::recording
