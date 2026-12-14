// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/portalscreencast.h"

#include "portalrequest_p.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusUnixFileDescriptor>
#include <QDebug>
#include <QEventLoop>
#include <QTimer>
#include <QUuid>
#include <QVariantMap>

#include <atomic>
#include <mutex>
#include <thread>
#include <unistd.h>

extern "C" {
#include <pipewire/pipewire.h>
#include <spa/param/buffers.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
}

namespace snow_shot::platform::linux {
namespace {
constexpr auto kPortalService = "org.freedesktop.portal.Desktop";
constexpr auto kPortalPath = "/org/freedesktop/portal/desktop";
constexpr auto kScreenCastInterface = "org.freedesktop.portal.ScreenCast";

QImage::Format qtFormat(spa_video_format format) {
    switch (format) {
    case SPA_VIDEO_FORMAT_BGRA:
        return QImage::Format_ARGB32;
    case SPA_VIDEO_FORMAT_RGBA:
        return QImage::Format_RGBA8888;
    case SPA_VIDEO_FORMAT_RGBx:
        return QImage::Format_RGBX8888;
    case SPA_VIDEO_FORMAT_BGRx:
    default:
        return QImage::Format_RGB32;
    }
}

QPoint parsePoint(const QVariant& value) {
    if (!value.canConvert<QDBusArgument>())
        return {};
    QPoint point;
    QDBusArgument argument = value.value<QDBusArgument>();
    argument >> point;
    return point;
}

QSize parseSize(const QVariant& value) {
    if (!value.canConvert<QDBusArgument>())
        return {};
    QSize size;
    QDBusArgument argument = value.value<QDBusArgument>();
    argument >> size;
    return size;
}
} // namespace

struct PortalScreenCast::Impl {
    explicit Impl(PortalScreenCast& owner) : q(owner) {}

    bool portalRequest(const QString& method, QVariantList args, QVariantMap* results,
                       QString* error, int timeoutMs) {
        const QString token =
            QStringLiteral("snow") + QUuid::createUuid().toString(QUuid::Id128).left(10);
        for (auto& argument : args) {
            if (argument.typeId() == QMetaType::QVariantMap) {
                QVariantMap options = argument.toMap();
                options.insert(QStringLiteral("handle_token"), token);
                argument = options;
            }
        }
        QDBusConnection bus = QDBusConnection::sessionBus();
        const QString sender = bus.baseService().mid(1).replace(QLatin1Char('.'), QLatin1Char('_'));
        const QString path =
            QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
        PortalRequestReceiver receiver;
        QEventLoop loop;
        bool done = false;
        uint code = 2;
        QVariantMap response;
        receiver.callback = [&](uint responseCode, const QVariantMap& responseResults) {
            code = responseCode;
            response = responseResults;
            done = true;
            loop.quit();
        };
        bus.connect(QString::fromLatin1(kPortalService), path,
                    QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
                    &receiver, SLOT(response(uint, QVariantMap)));
        QDBusMessage message = QDBusMessage::createMethodCall(
            QString::fromLatin1(kPortalService), QString::fromLatin1(kPortalPath),
            QString::fromLatin1(kScreenCastInterface), method);
        message.setArguments(args);
        const QDBusMessage reply = bus.call(message, QDBus::Block, 10000);
        if (reply.type() == QDBusMessage::ErrorMessage) {
            *error = reply.errorMessage();
            return false;
        }
        if (!done) {
            QTimer timer;
            timer.setSingleShot(true);
            QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
            timer.start(timeoutMs);
            loop.exec();
        }
        bus.disconnect(QString::fromLatin1(kPortalService), path,
                       QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Response"),
                       &receiver, SLOT(response(uint, QVariantMap)));
        if (!done) {
            *error = QStringLiteral("The screen sharing portal did not respond");
            return false;
        }
        if (code != 0) {
            *error = code == 1 ? QStringLiteral("Screen sharing was canceled")
                               : QStringLiteral("The screen sharing portal rejected the request");
            return false;
        }
        *results = response;
        return true;
    }

    static void onStateChanged(void* data, pw_stream_state, pw_stream_state state,
                               const char* errorMessage) {
        auto* impl = static_cast<Impl*>(data);
        if (state == PW_STREAM_STATE_ERROR) {
            impl->streamError = errorMessage ? QString::fromUtf8(errorMessage)
                                             : QStringLiteral("PipeWire stream error");
            impl->failed.store(true);
            if (impl->startedOk.load()) {
                const QString message = impl->streamError;
                QMetaObject::invokeMethod(
                    &impl->q, [owner = &impl->q, message] { emit owner->failed(message); },
                    Qt::QueuedConnection);
            }
            if (impl->loop != nullptr)
                pw_main_loop_quit(impl->loop);
        }
    }

    static void onParamChanged(void* data, uint32_t id, const spa_pod* param) {
        auto* impl = static_cast<Impl*>(data);
        if (param == nullptr || id != SPA_PARAM_Format)
            return;
        spa_video_info_raw info;
        if (spa_format_video_raw_parse(param, &info) < 0)
            return;
        impl->frameWidth = static_cast<int>(info.size.width);
        impl->frameHeight = static_cast<int>(info.size.height);
        impl->frameFormat = info.format;
    }

    static void onProcess(void* data) {
        auto* impl = static_cast<Impl*>(data);
        pw_buffer* buffer = pw_stream_dequeue_buffer(impl->stream);
        if (buffer == nullptr)
            return;
        spa_buffer* spaBuffer = buffer->buffer;
        if (spaBuffer->datas[0].data != nullptr && impl->frameWidth > 0 && impl->frameHeight > 0) {
            const int stride = spaBuffer->datas[0].chunk->stride > 0
                                   ? spaBuffer->datas[0].chunk->stride
                                   : impl->frameWidth * 4;
            const auto* pixels = static_cast<const uchar*>(spaBuffer->datas[0].data) +
                                 spaBuffer->datas[0].chunk->offset;
            QImage image(pixels, impl->frameWidth, impl->frameHeight, stride,
                         qtFormat(impl->frameFormat));
            const QImage copy = image.copy();
            const QPoint position = impl->streamPosition;
            const QSize size = impl->streamSize;
            QMetaObject::invokeMethod(
                &impl->q,
                [owner = &impl->q, copy, position, size] {
                    emit owner->frameReady(copy, position, size);
                },
                Qt::QueuedConnection);
            impl->firstFrame.store(true);
        }
        pw_stream_queue_buffer(impl->stream, buffer);
    }

    static const pw_stream_events& streamEvents() {
        static const pw_stream_events events = [] {
            pw_stream_events value{};
            value.version = PW_VERSION_STREAM_EVENTS;
            value.state_changed = onStateChanged;
            value.param_changed = onParamChanged;
            value.process = onProcess;
            return value;
        }();
        return events;
    }

    void closeSession() {
        if (sessionPath.isEmpty())
            return;
        QDBusMessage message = QDBusMessage::createMethodCall(
            QString::fromLatin1(kPortalService), sessionPath,
            QStringLiteral("org.freedesktop.portal.Session"), QStringLiteral("Close"));
        QDBusConnection::sessionBus().send(message);
        sessionPath.clear();
    }

    // PipeWire objects must be destroyed on the thread that runs the loop.
    void destroyPipeWireLocked() {
        if (stream != nullptr) {
            pw_stream_destroy(stream);
            stream = nullptr;
        }
        if (core != nullptr) {
            pw_core_disconnect(core);
            core = nullptr;
        }
        if (context != nullptr) {
            pw_context_destroy(context);
            context = nullptr;
        }
        if (loop != nullptr) {
            pw_main_loop_destroy(loop);
            loop = nullptr;
        }
    }

    void teardown() {
        startedOk.store(false);
        {
            std::lock_guard<std::mutex> lock(teardownMutex);
            if (loop != nullptr)
                pw_main_loop_quit(loop);
        }
        if (thread.joinable())
            thread.join();
        {
            std::lock_guard<std::mutex> lock(teardownMutex);
            destroyPipeWireLocked();
        }
        closeSession();
        running.store(false);
        firstFrame.store(false);
        failed.store(false);
        streaming.store(false);
    }

    PortalScreenCast& q;
    QString sessionPath;
    QString streamError;
    pw_main_loop* loop = nullptr;
    pw_context* context = nullptr;
    pw_core* core = nullptr;
    pw_stream* stream = nullptr;
    spa_hook listener{};
    std::thread thread;
    std::mutex teardownMutex;
    std::atomic<bool> running{false};
    std::atomic<bool> streaming{false};
    std::atomic<bool> firstFrame{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> startedOk{false};
    int frameWidth = 0;
    int frameHeight = 0;
    spa_video_format frameFormat = SPA_VIDEO_FORMAT_UNKNOWN;
    QPoint streamPosition;
    QSize streamSize;
};

PortalScreenCast::PortalScreenCast(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this)) {}

PortalScreenCast::~PortalScreenCast() {
    stop();
}

bool PortalScreenCast::available() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;
    const QDBusReply<bool> registered =
        bus.interface()->isServiceRegistered(QString::fromLatin1(kPortalService));
    if (!registered.isValid() || !registered.value())
        return false;
    QDBusMessage message = QDBusMessage::createMethodCall(
        QString::fromLatin1(kPortalService), QString::fromLatin1(kPortalPath),
        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    message << QString::fromLatin1(kScreenCastInterface) << QStringLiteral("version");
    const QDBusMessage reply = bus.call(message, QDBus::Block, 3000);
    return reply.type() == QDBusMessage::ReplyMessage;
}

bool PortalScreenCast::start(QString* error, int timeoutMs, bool includeCursor,
                             SourceType sourceType) {
    auto& impl = *m_impl;
    if (impl.running.load())
        return false;
    static std::once_flag pipewireInit;
    std::call_once(pipewireInit, [] { pw_init(nullptr, nullptr); });

    QVariantMap results;
    if (!impl.portalRequest(
            QStringLiteral("CreateSession"),
            {QVariantMap{{QStringLiteral("session_handle_token"), QStringLiteral("snowshot")}}},
            &results, error, timeoutMs)) {
        return false;
    }
    impl.sessionPath = results.value(QStringLiteral("session_handle")).toString();
    const bool windowSource = sourceType == SourceType::Window;
    if (impl.sessionPath.isEmpty() ||
        !impl.portalRequest(
            QStringLiteral("SelectSources"),
            {QVariant::fromValue(QDBusObjectPath(impl.sessionPath)),
             QVariantMap{{QStringLiteral("types"), uint(sourceType)},
                         {QStringLiteral("multiple"), !windowSource},
                         {QStringLiteral("cursor_mode"), uint(includeCursor ? 2 : 1)}}},
            &results, error, timeoutMs)) {
        if (impl.sessionPath.isEmpty() && error->isEmpty())
            *error = QStringLiteral("The screen sharing portal returned no session");
        impl.closeSession();
        return false;
    }
    results.clear();
    if (!impl.portalRequest(
            QStringLiteral("Start"),
            {QVariant::fromValue(QDBusObjectPath(impl.sessionPath)), QString(), QVariantMap{}},
            &results, error, timeoutMs)) {
        impl.closeSession();
        return false;
    }

    uint nodeId = 0;
    const QDBusArgument streams = results.value(QStringLiteral("streams")).value<QDBusArgument>();
    streams.beginArray();
    while (!streams.atEnd()) {
        uint candidate = 0;
        QVariantMap properties;
        streams.beginStructure();
        streams >> candidate >> properties;
        streams.endStructure();
        if (nodeId == 0) {
            nodeId = candidate;
            impl.streamPosition = parsePoint(properties.value(QStringLiteral("position")));
            impl.streamSize = parseSize(properties.value(QStringLiteral("size")));
        }
    }
    streams.endArray();
    if (nodeId == 0) {
        *error = QStringLiteral("The screen sharing portal returned no stream");
        impl.closeSession();
        return false;
    }

    QDBusMessage remoteMessage = QDBusMessage::createMethodCall(
        QString::fromLatin1(kPortalService), QString::fromLatin1(kPortalPath),
        QString::fromLatin1(kScreenCastInterface), QStringLiteral("OpenPipeWireRemote"));
    remoteMessage << QVariant::fromValue(QDBusObjectPath(impl.sessionPath)) << QVariantMap{};
    const QDBusMessage remoteReply =
        QDBusConnection::sessionBus().call(remoteMessage, QDBus::Block, 10000);
    if (remoteReply.type() == QDBusMessage::ErrorMessage) {
        *error = remoteReply.errorMessage();
        impl.closeSession();
        return false;
    }
    const QDBusUnixFileDescriptor descriptor =
        remoteReply.arguments().value(0).value<QDBusUnixFileDescriptor>();
    if (!descriptor.isValid()) {
        *error = QStringLiteral("The portal did not provide a PipeWire descriptor");
        impl.closeSession();
        return false;
    }

    impl.loop = pw_main_loop_new(nullptr);
    impl.context = pw_context_new(pw_main_loop_get_loop(impl.loop), nullptr, 0);
    impl.core = pw_context_connect_fd(impl.context, ::dup(descriptor.fileDescriptor()), nullptr, 0);
    if (impl.core == nullptr) {
        *error = QStringLiteral("Unable to connect to PipeWire");
        impl.teardown();
        return false;
    }
    const QByteArray target = QByteArray::number(nodeId);
    pw_properties* properties = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY,
                                                  "Capture", PW_KEY_MEDIA_ROLE, "Screen", nullptr);
    // node.target is deprecated in newer PipeWire releases but still understood,
    // while target.object needs a different object reference on some versions.
    pw_properties_set(properties, "node.target", target.constData());
    impl.stream = pw_stream_new(impl.core, "snow-shot-portal", properties);
    if (impl.stream == nullptr) {
        *error = QStringLiteral("Unable to create the PipeWire stream");
        impl.teardown();
        return false;
    }
    pw_stream_add_listener(impl.stream, &impl.listener, &Impl::streamEvents(), &impl);

    uint8_t podBuffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(podBuffer, sizeof podBuffer);
    const spa_rectangle minSize{1, 1};
    const spa_rectangle maxSize{8192, 8192};
    const spa_rectangle defaultSize{static_cast<uint32_t>(qMax(1, impl.streamSize.width())),
                                    static_cast<uint32_t>(qMax(1, impl.streamSize.height()))};
    const spa_fraction minRate{0, 1};
    const spa_fraction defaultRate{15, 1};
    const spa_fraction maxRate{240, 1};
    spa_pod_frame formatFrame;
    spa_pod_builder_push_object(&builder, &formatFrame, SPA_TYPE_OBJECT_Format,
                                SPA_PARAM_EnumFormat);
    spa_pod_builder_add(
        &builder, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
        SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
        SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                               SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA),
        SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&defaultSize, &minSize, &maxSize),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&defaultRate, &minRate, &maxRate),
        0);
    const spa_pod* params[2];
    params[0] = static_cast<const spa_pod*>(spa_pod_builder_pop(&builder, &formatFrame));
    spa_pod_frame bufferFrame;
    spa_pod_builder_push_object(&builder, &bufferFrame, SPA_TYPE_OBJECT_ParamBuffers,
                                SPA_PARAM_Buffers);
    spa_pod_builder_add(&builder, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 16),
                        SPA_PARAM_BUFFERS_dataType,
                        SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)),
                        0);
    params[1] = static_cast<const spa_pod*>(spa_pod_builder_pop(&builder, &bufferFrame));
    pw_stream_connect(impl.stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                      pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS),
                      params, 2);
    impl.running.store(true);
    impl.thread = std::thread([&impl] {
        pw_main_loop_run(impl.loop);
        std::lock_guard<std::mutex> lock(impl.teardownMutex);
        impl.destroyPipeWireLocked();
        impl.streaming.store(false);
    });

    QEventLoop waitLoop;
    QTimer poll;
    poll.setInterval(50);
    QObject::connect(&poll, &QTimer::timeout, &waitLoop, [&] {
        if (impl.firstFrame.load() || impl.failed.load())
            waitLoop.quit();
    });
    poll.start();
    QTimer::singleShot(qMax(1000, qMin(timeoutMs, 20000)), &waitLoop, &QEventLoop::quit);
    waitLoop.exec();
    poll.stop();
    if (impl.failed.load()) {
        *error = impl.streamError.isEmpty() ? QStringLiteral("The PipeWire stream failed")
                                            : impl.streamError;
        impl.teardown();
        return false;
    }
    if (!impl.firstFrame.load()) {
        *error = QStringLiteral("The screen sharing stream produced no frames");
        impl.teardown();
        return false;
    }
    impl.startedOk.store(true);
    return true;
}

void PortalScreenCast::stop() {
    m_impl->teardown();
}

bool PortalScreenCast::running() const {
    return m_impl->running.load();
}

} // namespace snow_shot::platform::linux
