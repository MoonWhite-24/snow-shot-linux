// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/recording/webcamcapture.h"

#include <QDebug>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPainterPath>
#include <QThread>
#include <QTransform>

#include <atomic>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace snow_shot::presentation::recording {
namespace {
QString ffmpegError(int error) {
    char buffer[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(error, buffer, sizeof(buffer));
    return QString::fromUtf8(buffer);
}

bool openDevice(AVFormatContext** context, const QString& source, QString* error) {
    avdevice_register_all();
    if (!source.isEmpty() && !source.startsWith(QStringLiteral("/dev/video"))) {
        const int result =
            avformat_open_input(context, source.toUtf8().constData(), nullptr, nullptr);
        if (result >= 0)
            return true;
        if (error)
            *error = QStringLiteral("Unable to open %1: %2").arg(source, ffmpegError(result));
        return false;
    }
    AVDictionary* options = nullptr;
    av_dict_set(&options, "video_size", "640x480", 0);
    av_dict_set(&options, "framerate", "15", 0);
    av_dict_set(&options, "input_format", "mjpeg", 0);
    const QStringList candidates =
        source.isEmpty() ? QStringList{QStringLiteral("/dev/video0"), QStringLiteral("/dev/video1"),
                                       QStringLiteral("/dev/video2")}
                         : QStringList{source};
    for (const QString& candidate : candidates) {
        if (!QFileInfo::exists(candidate))
            continue;
        const AVInputFormat* format = av_find_input_format("v4l2");
        AVDictionary* localOptions = nullptr;
        av_dict_copy(&localOptions, options, 0);
        int result =
            avformat_open_input(context, candidate.toUtf8().constData(), format, &localOptions);
        av_dict_free(&localOptions);
        if (result < 0) {
            // Many cameras only expose YUYV; retry with the driver default format.
            *context = nullptr;
            result = avformat_open_input(context, candidate.toUtf8().constData(), format, nullptr);
        }
        if (result >= 0) {
            av_dict_free(&options);
            return true;
        }
        if (error && error->isEmpty())
            *error = QStringLiteral("Unable to open %1: %2").arg(candidate, ffmpegError(result));
    }
    av_dict_free(&options);
    if (error && error->isEmpty()) {
        *error = source.isEmpty() ? QStringLiteral("No /dev/video capture device is available")
                                  : QStringLiteral("Webcam source does not exist: %1").arg(source);
    }
    return false;
}
} // namespace

class WebcamCaptureImpl final : public WebcamCapture {
  public:
    WebcamCaptureImpl();
    ~WebcamCaptureImpl() override;

    bool start(const QString& source, QString* error) override;
    void stop() override;
    [[nodiscard]] QImage latestFrame() const override;
    [[nodiscard]] bool running() const override;

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

struct WebcamCaptureImpl::Impl {

    void run() {
        running.store(true);
        AVFormatContext* formatContext = nullptr;
        QString openError;
        if (!openDevice(&formatContext, source, &openError)) {
            if (formatContext != nullptr)
                avformat_close_input(&formatContext);
            qWarning().noquote() << "Webcam capture:" << openError;
            running.store(false);
            return;
        }
        QString lastError;
        if (avformat_find_stream_info(formatContext, nullptr) < 0) {
            lastError = QStringLiteral("Unable to read webcam stream information");
        }
        int streamIndex = -1;
        const AVCodec* codec = nullptr;
        if (lastError.isEmpty()) {
            streamIndex = av_find_best_stream(formatContext, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
            if (streamIndex < 0 || codec == nullptr)
                lastError = QStringLiteral("No webcam video stream is available");
        }
        AVCodecContext* codecContext = nullptr;
        SwsContext* scaler = nullptr;
        AVPacket* packet = nullptr;
        AVFrame* frame = nullptr;
        if (lastError.isEmpty()) {
            codecContext = avcodec_alloc_context3(codec);
            if (codecContext == nullptr ||
                avcodec_parameters_to_context(codecContext,
                                              formatContext->streams[streamIndex]->codecpar) < 0 ||
                avcodec_open2(codecContext, codec, nullptr) < 0) {
                lastError = QStringLiteral("Unable to open the webcam decoder");
            }
        }
        if (lastError.isEmpty()) {
            packet = av_packet_alloc();
            frame = av_frame_alloc();
            if (packet == nullptr || frame == nullptr)
                lastError = QStringLiteral("Unable to allocate webcam buffers");
        }
        if (!lastError.isEmpty()) {
            if (codecContext != nullptr)
                avcodec_free_context(&codecContext);
            if (packet != nullptr)
                av_packet_free(&packet);
            if (frame != nullptr)
                av_frame_free(&frame);
            avformat_close_input(&formatContext);
            qWarning().noquote() << "Webcam capture:" << lastError;
            running.store(false);
            return;
        }

        while (!stopRequested.load()) {
            const int readResult = av_read_frame(formatContext, packet);
            if (readResult < 0) {
                if (readResult == AVERROR_EOF)
                    break;
                if (readResult == AVERROR(EAGAIN)) {
                    QThread::msleep(5);
                    continue;
                }
                break;
            }
            if (packet->stream_index != streamIndex) {
                av_packet_unref(packet);
                continue;
            }
            if (avcodec_send_packet(codecContext, packet) < 0) {
                av_packet_unref(packet);
                continue;
            }
            av_packet_unref(packet);
            while (avcodec_receive_frame(codecContext, frame) == 0) {
                if (frame->width <= 0 || frame->height <= 0)
                    continue;
                if (scaler == nullptr || scalerFormat != frame->format ||
                    scalerSize != QSize(frame->width, frame->height)) {
                    sws_freeContext(scaler);
                    scaler = sws_getContext(frame->width, frame->height,
                                            static_cast<AVPixelFormat>(frame->format), frame->width,
                                            frame->height, AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr,
                                            nullptr, nullptr);
                    scalerFormat = frame->format;
                    scalerSize = QSize(frame->width, frame->height);
                    if (scaler == nullptr)
                        continue;
                }
                QImage image(frame->width, frame->height, QImage::Format_ARGB32);
                uint8_t* destination[4] = {image.bits(), nullptr, nullptr, nullptr};
                const int destinationLines[4] = {static_cast<int>(image.bytesPerLine()), 0, 0, 0};
                sws_scale(scaler, frame->data, frame->linesize, 0, frame->height, destination,
                          destinationLines);
                {
                    QMutexLocker locker(&mutex);
                    latest = image;
                    hasFrame.store(true);
                }
            }
        }
        sws_freeContext(scaler);
        avcodec_free_context(&codecContext);
        av_packet_free(&packet);
        av_frame_free(&frame);
        avformat_close_input(&formatContext);
        running.store(false);
    }

    QString source;
    QThread* thread = nullptr;
    mutable QMutex mutex;
    QImage latest;
    std::atomic<bool> hasFrame{false};
    std::atomic<bool> running{false};
    std::atomic<bool> stopRequested{false};
    int scalerFormat = AV_PIX_FMT_NONE;
    QSize scalerSize;
};

WebcamCaptureImpl::WebcamCaptureImpl() : m_impl(std::make_unique<Impl>()) {}

WebcamCaptureImpl::~WebcamCaptureImpl() {
    stop();
}

bool WebcamCaptureImpl::start(const QString& source, QString* error) {
    auto& impl = *m_impl;
    if (impl.thread != nullptr && impl.thread->isRunning())
        return false;
    const QString configured =
        source.isEmpty() ? qEnvironmentVariable("SNOW_SHOT_WEBCAM_SOURCE") : source;
    impl.source = configured;
    impl.stopRequested.store(false);
    impl.hasFrame.store(false);
    {
        QMutexLocker locker(&impl.mutex);
        impl.latest = QImage();
    }
    impl.thread = QThread::create([&impl] { impl.run(); });
    impl.thread->start();
    // Wait briefly for the device to open so callers can report a missing camera.
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (impl.hasFrame.load() || (!impl.running.load() && attempt > 5))
            break;
        QThread::msleep(10);
    }
    if (!impl.hasFrame.load() && !impl.running.load()) {
        if (error)
            *error = QStringLiteral("The webcam could not be opened");
        impl.thread->wait(1000);
        delete impl.thread;
        impl.thread = nullptr;
        return false;
    }
    return true;
}

void WebcamCaptureImpl::stop() {
    auto& impl = *m_impl;
    impl.stopRequested.store(true);
    if (impl.thread != nullptr) {
        if (!impl.thread->wait(3000)) {
            impl.thread->requestInterruption();
            impl.thread->terminate();
            impl.thread->wait(1000);
        }
        delete impl.thread;
        impl.thread = nullptr;
    }
    impl.running.store(false);
}

QImage WebcamCaptureImpl::latestFrame() const {
    QMutexLocker locker(&m_impl->mutex);
    return m_impl->hasFrame.load() ? m_impl->latest : QImage();
}

bool WebcamCaptureImpl::running() const {
    return m_impl->running.load();
}

} // namespace snow_shot::presentation::recording

namespace snow_shot::presentation::recording::detail {
std::unique_ptr<WebcamCapture> createWebcamCaptureImpl() {
    return std::make_unique<WebcamCaptureImpl>();
}
} // namespace snow_shot::presentation::recording::detail
