#include "screenrecordingencoderworker_p.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"

#include <QFileInfo>
#include <QMetaObject>
#include <QPainter>
#include <QThread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <atomic>
#include <memory>

namespace snow_shot::presentation::recording {
namespace {
constexpr int kAudioSampleRate = 48000;
constexpr int kAudioChannels = 2;

QString ffmpegError(int error) {
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(error, buffer, sizeof(buffer));
    return QString::fromUtf8(buffer);
}

QSize scaledOutputSize(const QSize& source, int maxHeight) {
    int width = source.width();
    int height = source.height();
    if (maxHeight > 0 && height > maxHeight) {
        height = maxHeight;
        width = qRound(source.width() * static_cast<double>(maxHeight) / source.height());
    }
    return QSize(qMax(2, width & ~1), qMax(2, height & ~1));
}

AVPixelFormat sourcePixelFormat(QImage::Format format) {
    switch (format) {
    case QImage::Format_RGB32:
    case QImage::Format_ARGB32:
    case QImage::Format_ARGB32_Premultiplied:
        // Qt stores 0xAARRGGBB words; in memory that is BGRA on little endian.
        return AV_PIX_FMT_BGRA;
    case QImage::Format_RGBA8888:
    case QImage::Format_RGBA8888_Premultiplied:
        return AV_PIX_FMT_RGBA;
    default:
        return AV_PIX_FMT_NONE;
    }
}
} // namespace

struct ScreenRecordingEncoderWorker::Impl {
    QString path;
    AVFormatContext* formatContext = nullptr;
    AVCodecContext* codecContext = nullptr;
    AVStream* stream = nullptr;
    SwsContext* scaler = nullptr;
    AVPixelFormat scalerSourceFormat = AV_PIX_FMT_NONE;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    QSize sourceSize;
    QSize outputSize;
    int maxHeight = 0;
    int crf = 23;
    qint64 lastPresentationTimeUs = -1;
    bool running = false;
    bool failed = false;
    bool completed = false;
    bool videoEnabled = true;
    QSize baseFrameSize;

    struct AudioTrack {
        AVCodecContext* codec = nullptr;
        AVStream* stream = nullptr;
        AVAudioFifo* fifo = nullptr;
        AVFrame* frame = nullptr;
        int frameSize = 0;
        qint64 samplesEncoded = 0;
        bool started = false;
    };
    AudioTrack audio[2];
    int audioTrackCount = 0;

    bool writeAvailablePackets(AVCodecContext* context, AVStream* target) {
        while (true) {
            const int result = avcodec_receive_packet(context, packet);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
                return true;
            if (result < 0)
                return false;
            av_packet_rescale_ts(packet, context->time_base, target->time_base);
            packet->stream_index = target->index;
            const int writeResult = av_interleaved_write_frame(formatContext, packet);
            av_packet_unref(packet);
            if (writeResult < 0)
                return false;
        }
    }

    bool encodePendingAudio(AudioTrack& track) {
        if (!track.started || track.frameSize <= 0)
            return true;
        while (av_audio_fifo_size(track.fifo) >= track.frameSize) {
            if (av_frame_make_writable(track.frame) < 0)
                return false;
            if (av_audio_fifo_read(track.fifo, reinterpret_cast<void**>(track.frame->data),
                                   track.frameSize) < track.frameSize)
                return false;
            track.frame->pts = track.samplesEncoded;
            track.samplesEncoded += track.frameSize;
            if (avcodec_send_frame(track.codec, track.frame) < 0)
                return false;
            if (!writeAvailablePackets(track.codec, track.stream))
                return false;
        }
        return true;
    }

    bool flushAudio(AudioTrack& track) {
        if (!track.started)
            return true;
        while (av_audio_fifo_size(track.fifo) > 0) {
            if (av_frame_make_writable(track.frame) < 0)
                return false;
            if (av_samples_set_silence(track.frame->data, 0, track.frameSize, kAudioChannels,
                                       AV_SAMPLE_FMT_FLTP) < 0)
                return false;
            const int available = av_audio_fifo_size(track.fifo);
            const int samples = qMin(available, track.frameSize);
            if (av_audio_fifo_read(track.fifo, reinterpret_cast<void**>(track.frame->data),
                                   samples) < samples)
                return false;
            track.frame->pts = track.samplesEncoded;
            track.samplesEncoded += samples;
            if (avcodec_send_frame(track.codec, track.frame) < 0)
                return false;
            if (!writeAvailablePackets(track.codec, track.stream))
                return false;
        }
        avcodec_send_frame(track.codec, nullptr);
        return writeAvailablePackets(track.codec, track.stream);
    }
};

ScreenRecordingEncoderWorker::ScreenRecordingEncoderWorker(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>()) {}

ScreenRecordingEncoderWorker::~ScreenRecordingEncoderWorker() {
    close();
}

bool ScreenRecordingEncoderWorker::start(const QString& path, const QSize& frameSize, int fps,
                                         QString* error, int crf, int maxHeight, int audioBitrate,
                                         int audioTrackCount, bool audioOnly,
                                         const QString& preset) {
    close();
    m_impl->path = path;
    m_impl->failed = false;
    m_impl->completed = false;
    m_impl->lastPresentationTimeUs = -1;
    m_impl->videoEnabled = !audioOnly;
    m_impl->baseFrameSize = frameSize;
    m_impl->audioTrackCount = 0;
    for (auto& track : m_impl->audio)
        track = Impl::AudioTrack{};
    const int requestedAudioTracks = audioBitrate > 0 ? qBound(0, audioTrackCount, 2) : 0;
    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("Invalid recording encoder parameters");
        return false;
    }
    if (!audioOnly && (frameSize.isEmpty() || fps <= 0)) {
        if (error)
            *error = QStringLiteral("Invalid recording encoder parameters");
        return false;
    }
    if (audioOnly && requestedAudioTracks == 0) {
        if (error)
            *error = QStringLiteral("Audio-only recording needs an audio track");
        return false;
    }
    m_impl->maxHeight = qMax(0, maxHeight);
    m_impl->crf = qBound(15, crf, 35);
    if (m_impl->videoEnabled) {
        // yuv420p requires even dimensions. Screens are normally even-sized; crop
        // a stray row/column rather than failing the whole recording. Large
        // screens are downscaled to the configured clarity cap.
        m_impl->outputSize = scaledOutputSize(frameSize, m_impl->maxHeight);
    }
    const QString parentDirectory = QFileInfo(path).absolutePath();
    if (!QFileInfo(parentDirectory).isDir()) {
        if (error)
            *error = QStringLiteral("Recording directory does not exist: %1").arg(parentDirectory);
        return false;
    }

    if (m_impl->videoEnabled) {
        const AVCodec* codec = avcodec_find_encoder_by_name("libx264");
        if (codec == nullptr)
            codec = avcodec_find_encoder(AV_CODEC_ID_H264);
        if (codec == nullptr) {
            if (error)
                *error = QStringLiteral("No H.264 encoder is available");
            return false;
        }
        m_impl->codecContext = avcodec_alloc_context3(codec);
        if (m_impl->codecContext == nullptr) {
            if (error)
                *error = QStringLiteral("Unable to allocate the H.264 encoder");
            return false;
        }
        AVCodecContext* codecContext = m_impl->codecContext;
        codecContext->width = m_impl->outputSize.width();
        codecContext->height = m_impl->outputSize.height();
        codecContext->pix_fmt = AV_PIX_FMT_YUV420P;
        codecContext->time_base = AVRational{1, 1000000};
        codecContext->framerate = AVRational{fps, 1};
        codecContext->gop_size = qMax(1, fps * 2);
        codecContext->max_b_frames = 0;
        codecContext->thread_count = 0;
        codecContext->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        static const QStringList allowedPresets{
            QStringLiteral("ultrafast"), QStringLiteral("veryfast"), QStringLiteral("medium"),
            QStringLiteral("veryslow"), QStringLiteral("placebo")};
        const QByteArray presetValue =
            allowedPresets.contains(preset) ? preset.toUtf8() : QByteArrayLiteral("ultrafast");
        av_opt_set(codecContext->priv_data, "preset", presetValue.constData(), 0);
        if (presetValue == QByteArrayLiteral("ultrafast"))
            av_opt_set(codecContext->priv_data, "tune", "zerolatency", 0);
        const QByteArray crfValue = QByteArray::number(m_impl->crf);
        av_opt_set(codecContext->priv_data, "crf", crfValue.constData(), 0);

        int result = avcodec_open2(codecContext, codec, nullptr);
        if (result < 0) {
            if (error)
                *error =
                    QStringLiteral("Unable to open the H.264 encoder: %1").arg(ffmpegError(result));
            close();
            return false;
        }
    }

    const QByteArray encodedPath = path.toUtf8();
    int result = avformat_alloc_output_context2(&m_impl->formatContext, nullptr, nullptr,
                                                encodedPath.constData());
    if (result < 0 || m_impl->formatContext == nullptr) {
        if (error)
            *error =
                QStringLiteral("Unable to create the recording muxer: %1").arg(ffmpegError(result));
        close();
        return false;
    }
    if (m_impl->videoEnabled) {
        m_impl->stream = avformat_new_stream(m_impl->formatContext, nullptr);
        if (m_impl->stream == nullptr) {
            if (error)
                *error = QStringLiteral("Unable to create the video stream");
            close();
            return false;
        }
        result = avcodec_parameters_from_context(m_impl->stream->codecpar, m_impl->codecContext);
        if (result < 0) {
            if (error)
                *error = QStringLiteral("Unable to copy encoder parameters: %1")
                             .arg(ffmpegError(result));
            close();
            return false;
        }
        m_impl->stream->time_base = m_impl->codecContext->time_base;
    }

    for (int index = 0; index < requestedAudioTracks; ++index) {
        Impl::AudioTrack& track = m_impl->audio[index];
        const AVCodec* audioCodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
        if (audioCodec == nullptr) {
            if (error)
                *error = QStringLiteral("No AAC encoder is available");
            close();
            return false;
        }
        track.codec = avcodec_alloc_context3(audioCodec);
        if (track.codec == nullptr) {
            if (error)
                *error = QStringLiteral("Unable to allocate the AAC encoder");
            close();
            return false;
        }
        track.codec->sample_fmt = AV_SAMPLE_FMT_FLTP;
        track.codec->sample_rate = kAudioSampleRate;
        AVChannelLayout stereoLayout = AV_CHANNEL_LAYOUT_STEREO;
        av_channel_layout_copy(&track.codec->ch_layout, &stereoLayout);
        track.codec->bit_rate = audioBitrate;
        track.codec->time_base = AVRational{1, kAudioSampleRate};
        track.codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        result = avcodec_open2(track.codec, audioCodec, nullptr);
        if (result < 0) {
            if (error)
                *error =
                    QStringLiteral("Unable to open the AAC encoder: %1").arg(ffmpegError(result));
            close();
            return false;
        }
        track.stream = avformat_new_stream(m_impl->formatContext, nullptr);
        if (track.stream == nullptr) {
            if (error)
                *error = QStringLiteral("Unable to create the audio stream");
            close();
            return false;
        }
        result = avcodec_parameters_from_context(track.stream->codecpar, track.codec);
        if (result < 0) {
            if (error)
                *error = QStringLiteral("Unable to copy audio encoder parameters: %1")
                             .arg(ffmpegError(result));
            close();
            return false;
        }
        track.stream->time_base = track.codec->time_base;
        const char* role =
            requestedAudioTracks == 2 ? (index == 0 ? "System audio" : "Microphone") : "Audio";
        av_dict_set(&track.stream->metadata, "title", role, 0);
        av_dict_set(&track.stream->metadata, "handler_name", role, 0);
        track.frameSize = track.codec->frame_size > 0 ? track.codec->frame_size : 1024;
        track.fifo = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, kAudioChannels, track.frameSize);
        track.frame = av_frame_alloc();
        if (track.fifo == nullptr || track.frame == nullptr) {
            if (error)
                *error = QStringLiteral("Unable to allocate audio encoding buffers");
            close();
            return false;
        }
        track.frame->format = track.codec->sample_fmt;
        track.frame->sample_rate = track.codec->sample_rate;
        track.frame->nb_samples = track.frameSize;
        av_channel_layout_copy(&track.frame->ch_layout, &track.codec->ch_layout);
        result = av_frame_get_buffer(track.frame, 0);
        if (result < 0) {
            if (error)
                *error = QStringLiteral("Unable to allocate the audio frame: %1")
                             .arg(ffmpegError(result));
            close();
            return false;
        }
        track.started = true;
    }
    m_impl->audioTrackCount = requestedAudioTracks;
    if ((m_impl->formatContext->oformat->flags & AVFMT_NOFILE) == 0) {
        result = avio_open2(&m_impl->formatContext->pb, path.toUtf8().constData(), AVIO_FLAG_WRITE,
                            nullptr, nullptr);
        if (result < 0) {
            if (error)
                *error = QStringLiteral("Unable to open the recording file: %1")
                             .arg(ffmpegError(result));
            close();
            return false;
        }
    }
    result = avformat_write_header(m_impl->formatContext, nullptr);
    if (result < 0) {
        if (error)
            *error = QStringLiteral("Unable to write the MP4 header: %1").arg(ffmpegError(result));
        close();
        return false;
    }
    m_impl->packet = av_packet_alloc();
    if (m_impl->packet == nullptr) {
        if (error)
            *error = QStringLiteral("Unable to allocate encoding buffers");
        close();
        return false;
    }
    if (m_impl->videoEnabled) {
        m_impl->frame = av_frame_alloc();
        if (m_impl->frame == nullptr) {
            if (error)
                *error = QStringLiteral("Unable to allocate encoding buffers");
            close();
            return false;
        }
        m_impl->frame->format = m_impl->codecContext->pix_fmt;
        m_impl->frame->width = m_impl->codecContext->width;
        m_impl->frame->height = m_impl->codecContext->height;
        result = av_frame_get_buffer(m_impl->frame, 32);
        if (result < 0) {
            if (error)
                *error = QStringLiteral("Unable to allocate the video frame: %1")
                             .arg(ffmpegError(result));
            close();
            return false;
        }
    }
    m_impl->running = true;
    return true;
}

void ScreenRecordingEncoderWorker::submitFrame(const QImage& frame, qint64 presentationTimeUs) {
    if (!m_impl->running || !m_impl->videoEnabled || frame.isNull())
        return;
    // Window capture can change dimensions when the user resizes the window.
    // Keep the encoded stream at the initial size and letterbox new frames.
    QImage source = frame;
    if (frame.size() != m_impl->baseFrameSize) {
        QImage canvas(m_impl->baseFrameSize, QImage::Format_ARGB32);
        canvas.fill(Qt::black);
        const QImage scaled =
            frame.scaled(m_impl->baseFrameSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QPainter painter(&canvas);
        painter.drawImage((canvas.width() - scaled.width()) / 2,
                          (canvas.height() - scaled.height()) / 2, scaled);
        painter.end();
        source = canvas;
    }
    const AVPixelFormat sourceFormat = sourcePixelFormat(source.format());
    if (sourceFormat == AV_PIX_FMT_NONE) {
        reportFailure(QStringLiteral("Unsupported screenshot pixel format"));
        return;
    }
    if (m_impl->scaler == nullptr || m_impl->scalerSourceFormat != sourceFormat ||
        m_impl->sourceSize != source.size()) {
        sws_freeContext(m_impl->scaler);
        m_impl->sourceSize = source.size();
        m_impl->scaler =
            sws_getContext(source.width(), source.height(), sourceFormat,
                           m_impl->outputSize.width(), m_impl->outputSize.height(),
                           AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        m_impl->scalerSourceFormat = sourceFormat;
        if (m_impl->scaler == nullptr) {
            reportFailure(QStringLiteral("Unable to create the pixel format converter"));
            return;
        }
    }
    int result = av_frame_make_writable(m_impl->frame);
    if (result < 0) {
        reportFailure(
            QStringLiteral("Unable to prepare the video frame: %1").arg(ffmpegError(result)));
        return;
    }
    const uint8_t* sourceData[4] = {source.constBits(), nullptr, nullptr, nullptr};
    const int sourceLines[4] = {static_cast<int>(source.bytesPerLine()), 0, 0, 0};
    sws_scale(m_impl->scaler, sourceData, sourceLines, 0, source.height(), m_impl->frame->data,
              m_impl->frame->linesize);
    qint64 pts = qMax<qint64>(0, presentationTimeUs);
    if (pts <= m_impl->lastPresentationTimeUs)
        pts = m_impl->lastPresentationTimeUs + 1;
    m_impl->lastPresentationTimeUs = pts;
    m_impl->frame->pts = pts;

    result = avcodec_send_frame(m_impl->codecContext, m_impl->frame);
    if (result < 0) {
        reportFailure(
            QStringLiteral("Unable to encode a video frame: %1").arg(ffmpegError(result)));
        return;
    }
    while (true) {
        result = avcodec_receive_packet(m_impl->codecContext, m_impl->packet);
        if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
            return;
        if (result < 0) {
            reportFailure(
                QStringLiteral("Unable to read an encoded packet: %1").arg(ffmpegError(result)));
            return;
        }
        av_packet_rescale_ts(m_impl->packet, m_impl->codecContext->time_base,
                             m_impl->stream->time_base);
        m_impl->packet->stream_index = m_impl->stream->index;
        result = av_interleaved_write_frame(m_impl->formatContext, m_impl->packet);
        av_packet_unref(m_impl->packet);
        if (result < 0) {
            reportFailure(
                QStringLiteral("Unable to write an encoded packet: %1").arg(ffmpegError(result)));
            return;
        }
    }
}

void ScreenRecordingEncoderWorker::submitAudio(const QByteArray& pcm, int trackIndex) {
    if (!m_impl->running || pcm.isEmpty() || trackIndex < 0 ||
        trackIndex >= m_impl->audioTrackCount) {
        return;
    }
    Impl::AudioTrack& track = m_impl->audio[trackIndex];
    if (!track.started)
        return;
    const int frameBytes = kAudioChannels * static_cast<int>(sizeof(qint16));
    const int samples = static_cast<int>(pcm.size()) / frameBytes;
    if (samples <= 0)
        return;
    // AAC consumes planar float samples; convert the interleaved PCM first.
    QByteArray planar(samples * kAudioChannels * static_cast<int>(sizeof(float)),
                      Qt::Uninitialized);
    auto* planes = reinterpret_cast<float*>(planar.data());
    float* left = planes;
    float* right = planes + samples;
    const auto* interleaved = reinterpret_cast<const qint16*>(pcm.constData());
    for (int index = 0; index < samples; ++index) {
        left[index] = static_cast<float>(interleaved[index * 2]) / 32768.0f;
        right[index] = static_cast<float>(interleaved[index * 2 + 1]) / 32768.0f;
    }
    void* sources[2] = {left, right};
    if (av_audio_fifo_write(track.fifo, sources, samples) < samples) {
        reportFailure(QStringLiteral("Unable to buffer audio samples"));
        return;
    }
    if (!m_impl->encodePendingAudio(track))
        reportFailure(QStringLiteral("Unable to encode an audio frame"));
}

void ScreenRecordingEncoderWorker::finish() {
    if (m_impl->completed)
        return;
    if (m_impl->failed) {
        close();
        return;
    }
    if (!m_impl->running) {
        m_impl->completed = true;
        emit finished(m_impl->path);
        return;
    }
    for (auto& track : m_impl->audio) {
        if (!track.started)
            continue;
        const bool flushed = m_impl->flushAudio(track);
        track.started = false;
        if (!flushed) {
            reportFailure(QStringLiteral("Unable to finalize the audio track"));
            return;
        }
    }
    if (!m_impl->videoEnabled) {
        const int trailerResult = av_write_trailer(m_impl->formatContext);
        const QString path = m_impl->path;
        const bool failed = trailerResult < 0;
        if (trailerResult < 0)
            reportFailure(QStringLiteral("Unable to write the recording trailer: %1")
                              .arg(ffmpegError(trailerResult)));
        close();
        if (!failed) {
            m_impl->completed = true;
            emit finished(path);
        }
        return;
    }
    int result = avcodec_send_frame(m_impl->codecContext, nullptr);
    if (result >= 0 || result == AVERROR_EOF) {
        while (true) {
            result = avcodec_receive_packet(m_impl->codecContext, m_impl->packet);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
                break;
            if (result < 0)
                break;
            av_packet_rescale_ts(m_impl->packet, m_impl->codecContext->time_base,
                                 m_impl->stream->time_base);
            m_impl->packet->stream_index = m_impl->stream->index;
            const int writeResult =
                av_interleaved_write_frame(m_impl->formatContext, m_impl->packet);
            av_packet_unref(m_impl->packet);
            if (writeResult < 0) {
                reportFailure(QStringLiteral("Unable to finalize the recording: %1")
                                  .arg(ffmpegError(writeResult)));
                return;
            }
        }
    }
    const int trailerResult = av_write_trailer(m_impl->formatContext);
    const QString path = m_impl->path;
    const bool failed = m_impl->failed || trailerResult < 0;
    if (trailerResult < 0)
        reportFailure(
            QStringLiteral("Unable to write the MP4 trailer: %1").arg(ffmpegError(trailerResult)));
    close();
    if (!failed) {
        m_impl->completed = true;
        emit finished(path);
    }
}

void ScreenRecordingEncoderWorker::close() {
    m_impl->running = false;
    m_impl->videoEnabled = true;
    for (auto& track : m_impl->audio) {
        track.started = false;
        if (track.frame != nullptr)
            av_frame_free(&track.frame);
        if (track.fifo != nullptr)
            av_audio_fifo_free(track.fifo);
        track.fifo = nullptr;
        track.frameSize = 0;
        track.samplesEncoded = 0;
        if (track.codec != nullptr)
            avcodec_free_context(&track.codec);
        track.stream = nullptr;
    }
    m_impl->audioTrackCount = 0;
    if (m_impl->frame != nullptr)
        av_frame_free(&m_impl->frame);
    if (m_impl->packet != nullptr)
        av_packet_free(&m_impl->packet);
    if (m_impl->scaler != nullptr) {
        sws_freeContext(m_impl->scaler);
        m_impl->scaler = nullptr;
    }
    m_impl->scalerSourceFormat = AV_PIX_FMT_NONE;
    if (m_impl->codecContext != nullptr)
        avcodec_free_context(&m_impl->codecContext);
    if (m_impl->formatContext != nullptr) {
        if ((m_impl->formatContext->oformat->flags & AVFMT_NOFILE) == 0 &&
            m_impl->formatContext->pb != nullptr) {
            avio_closep(&m_impl->formatContext->pb);
        }
        avformat_free_context(m_impl->formatContext);
        m_impl->formatContext = nullptr;
    }
    m_impl->stream = nullptr;
}

void ScreenRecordingEncoderWorker::reportFailure(const QString& message) {
    if (m_impl->failed)
        return;
    m_impl->failed = true;
    close();
    emit failed(message);
}

} // namespace snow_shot::presentation::recording

namespace snow_shot::presentation::recording {
namespace {

class EncoderAdapter final : public ScreenRecordingEncoder {
  public:
    explicit EncoderAdapter(QObject* callbackContext)
        : m_alive(std::make_shared<std::atomic_bool>(true)) {
        QObject* receiver = callbackContext;
        if (receiver == nullptr) {
            m_relay = new QObject;
            receiver = m_relay;
        }
        m_thread = new QThread;
        m_worker = new ScreenRecordingEncoderWorker;
        m_worker->moveToThread(m_thread);
        QObject::connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

        const std::shared_ptr<std::atomic_bool> alive = m_alive;
        QObject::connect(
            m_worker, &ScreenRecordingEncoderWorker::finished, receiver,
            [this, alive](const QString& path) {
                if (!alive->load(std::memory_order_acquire))
                    return;
                if (finished)
                    finished(path);
            },
            Qt::QueuedConnection);
        QObject::connect(
            m_worker, &ScreenRecordingEncoderWorker::failed, receiver,
            [this, alive](const QString& message) {
                if (!alive->load(std::memory_order_acquire))
                    return;
                if (failed)
                    failed(message);
            },
            Qt::QueuedConnection);
        m_thread->start();
    }

    ~EncoderAdapter() override {
        m_alive->store(false, std::memory_order_release);
        if (m_thread->isRunning() && m_worker != nullptr) {
            QMetaObject::invokeMethod(
                m_worker, [worker = m_worker] { worker->finish(); }, Qt::BlockingQueuedConnection);
            m_thread->quit();
            m_thread->wait();
        }
        delete m_thread;
        m_thread = nullptr;
        m_worker = nullptr;
        delete m_relay;
        m_relay = nullptr;
    }

    bool start(const QString& path, const QSize& frameSize, int fps, QString* error, int crf,
               int maxHeight, int audioBitrate, int audioTrackCount, bool audioOnly,
               const QString& preset) override {
        bool ok = false;
        QString message;
        QMetaObject::invokeMethod(
            m_worker,
            [worker = m_worker, path, frameSize, fps, crf, maxHeight, audioBitrate, audioTrackCount,
             audioOnly, preset, &ok, &message] {
                ok = worker->start(path, frameSize, fps, &message, crf, maxHeight, audioBitrate,
                                   audioTrackCount, audioOnly, preset);
            },
            Qt::BlockingQueuedConnection);
        if (error != nullptr)
            *error = message;
        return ok;
    }

    void submitFrame(const QImage& frame, qint64 presentationTimeUs) override {
        QImage copy = frame;
        QMetaObject::invokeMethod(
            m_worker,
            [worker = m_worker, copy = std::move(copy), presentationTimeUs] {
                worker->submitFrame(copy, presentationTimeUs);
            },
            Qt::QueuedConnection);
    }

    void submitAudio(const QByteArray& pcm, int track) override {
        QByteArray copy = pcm;
        QMetaObject::invokeMethod(
            m_worker,
            [worker = m_worker, copy = std::move(copy), track] {
                worker->submitAudio(copy, track);
            },
            Qt::QueuedConnection);
    }

    void finish() override {
        QMetaObject::invokeMethod(
            m_worker, [worker = m_worker] { worker->finish(); }, Qt::QueuedConnection);
    }

  private:
    QThread* m_thread = nullptr;
    ScreenRecordingEncoderWorker* m_worker = nullptr;
    QObject* m_relay = nullptr;
    std::shared_ptr<std::atomic_bool> m_alive;
};

} // namespace

namespace detail {
std::unique_ptr<ScreenRecordingEncoder> createScreenRecordingEncoderImpl(QObject* callbackContext) {
    return std::make_unique<EncoderAdapter>(callbackContext);
}
} // namespace detail

} // namespace snow_shot::presentation::recording
