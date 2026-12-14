#include "snow_shot/presentation/capture/nativecapturefailure.h"
#include "screenshotscrollingpipeline.h"
#include "screenshotscrollingdiagnostics.h"
#include "snow_capture.h"

#ifdef Q_OS_LINUX
#include "portalimagesplit_p.h"
#include "snow_shot/platform/linux/kwinscreenshotbackend.h"
#include "snow_shot/platform/linux/x11screenshot.h"
#include "../../platform/linux/x11screens_p.h"
#include <QDateTime>
#include <QGuiApplication>
#include <QScreen>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QTimer>
#include <QWaitCondition>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#endif

#include <QColorSpace>
#include <limits>

namespace snow_shot::capture_detail {
namespace {
class NativeScrollingSource final : public ScrollingFrameSource {
  public:
    explicit NativeScrollingSource(SnowCaptureStream* stream, quint64 generation)
        : m_stream(stream), m_generation(generation) {}
    ~NativeScrollingSource() override {
        stop();
        if (m_stream)
            snow_capture_stream_destroy(m_stream);
    }
    ScrollingSourceEvent receive(int timeoutMilliseconds) override {
        SnowCaptureStreamEvent event{};
        ScrollingSourceEvent result;
        if (snow_capture_stream_receive(m_stream, static_cast<std::uint32_t>(timeoutMilliseconds),
                                        &event) == 0) {
            result.kind = ScrollingSourceEvent::Kind::Error;
            result.failure = lastCaptureFailure();
            return result;
        }
        switch (event.kind) {
        case SNOW_CAPTURE_STREAM_EVENT_FRAME: {
            SnowCaptureStreamFrameInfo info{};
            if (!event.frame || snow_capture_stream_frame_info(event.frame, &info) == 0 ||
                !info.rgba_bytes || info.width == 0 || info.height == 0 ||
                info.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max() / 4) ||
                info.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
                info.stride_bytes != info.width * 4 ||
                info.rgba_len < static_cast<std::size_t>(info.stride_bytes) * info.height) {
                if (event.frame)
                    snow_capture_stream_frame_release(event.frame);
                result.kind = ScrollingSourceEvent::Kind::Error;
                result.failure = QStringLiteral("capture stream returned an invalid frame");
                return result;
            }
            if (m_backend != info.backend_kind) {
                m_backend = info.backend_kind;
                logScrollingEvent("scrolling.backend_selected", m_generation,
                                  {{QStringLiteral("backend"), m_backend},
                                   {QStringLiteral("width"), static_cast<qint64>(info.width)},
                                   {QStringLiteral("height"), static_cast<qint64>(info.height)}});
            }
            result.kind = ScrollingSourceEvent::Kind::Frame;
            result.frame.duplicate = info.is_duplicate != 0;
            result.frame.image = QImage(
                info.rgba_bytes, static_cast<int>(info.width), static_cast<int>(info.height),
                static_cast<int>(info.stride_bytes), QImage::Format_RGBA8888,
                [](void* frame) {
                    snow_capture_stream_frame_release(static_cast<SnowCaptureStreamFrame*>(frame));
                },
                event.frame);
            result.frame.image.setColorSpace(QColorSpace::SRgb);
            break;
        }
#ifdef Q_OS_MACOS
        case SNOW_CAPTURE_STREAM_EVENT_RESOLUTION_CHANGED:
            result.kind = ScrollingSourceEvent::Kind::Error;
            result.failure =
                QStringLiteral("display reconfiguration invalidated the scrolling viewport");
            break;
#endif
        case SNOW_CAPTURE_STREAM_EVENT_FRAMES_DROPPED:
            result.kind = ScrollingSourceEvent::Kind::Dropped;
            break;
        case SNOW_CAPTURE_STREAM_EVENT_ERROR:
            result.kind = ScrollingSourceEvent::Kind::Error;
            result.failure = lastCaptureFailure();
            break;
        case SNOW_CAPTURE_STREAM_EVENT_ENDED:
            result.kind = ScrollingSourceEvent::Kind::Ended;
            break;
        default:
            break;
        }
        return result;
    }
    void setTargetFps(int fps) override {
        if (m_stream && fps != m_targetFps &&
            snow_capture_stream_set_target_fps(m_stream, static_cast<std::uint32_t>(fps)) != 0) {
            m_targetFps = fps;
        }
    }
    ScrollingSourceStats stats() const override {
        SnowCaptureStreamStats stats{};
        if (!m_stream || snow_capture_stream_stats(m_stream, &stats) == 0)
            return {};
        return {stats.capture_latency_ns, stats.buffer_fill, stats.frames_dropped};
    }
    void stop() override {
        if (m_stream)
            static_cast<void>(snow_capture_stream_stop(m_stream));
    }

  private:
    SnowCaptureStream* m_stream;
    int m_targetFps = 30;
    int m_backend = -1;
    quint64 m_generation;
};
} // namespace

#ifdef Q_OS_LINUX
namespace {
struct KWinScrollingStats {
    std::atomic<qint64> latencyNs{0};
    std::atomic<quint64> dropped{0};
    std::atomic<int> buffered{0};
};

// KWin ScreenShot2 has no streaming capture API, so scrolling capture polls
// CaptureArea on its own Qt thread and hands frames to the stitching consumer.
class KWinScrollingWorker final : public QObject {
  public:
    KWinScrollingWorker(QRect area, std::shared_ptr<KWinScrollingStats> stats,
                        std::function<void(QImage)> onFrame,
                        std::function<void(const QString&)> onError, QObject* parent = nullptr)
        : QObject(parent), m_area(std::move(area)), m_stats(std::move(stats)),
          m_onFrame(std::move(onFrame)), m_onError(std::move(onError)) {
        m_backend = new snow_shot::platform::linux::KWinScreenshotBackend;
    }
    ~KWinScrollingWorker() override {
        m_stopped.store(true);
        delete m_backend;
        m_backend = nullptr;
    }
    void start() {
        QTimer::singleShot(0, this, [this]() { capture(); });
    }
    void setTargetFps(int fps) {
        m_targetFps.store(qBound(1, fps, 60));
    }
    void stopCapture() {
        m_stopped.store(true);
    }

  private:
    void capture() {
        if (m_stopped.load() || m_backend == nullptr)
            return;
        snow_shot::platform::linux::KWinCaptureRequest request;
        request.mode = snow_shot::platform::linux::KWinCaptureMode::Area;
        request.area = m_area;
        request.includeCursor = false;
        request.nativeResolution = true;
        request.timeoutMs = 3000;
        const qint64 started = QDateTime::currentMSecsSinceEpoch();
        const QPointer<KWinScrollingWorker> self(this);
        m_backend->capture(request,
                           [self, this, started](snow_shot::platform::linux::KWinCaptureResult result) {
            if (self.isNull() || m_stopped.load())
                return;
            const qint64 elapsedMs = QDateTime::currentMSecsSinceEpoch() - started;
            m_stats->latencyNs.store(elapsedMs * 1000000);
            if (!result.ok()) {
                if (m_onError)
                    m_onError(result.error.isEmpty() ? QStringLiteral("KWin scrolling capture failed")
                                                     : result.error);
                return;
            }
            if (m_onFrame) {
                QImage frame = result.image;
                // KWin rounds an Area grab down to whole native pixels (for
                // example 401 points at 1.25 -> 501 px), while the scrolling
                // viewport uses ceil(401 * 1.25) = 502. Normalize to the
                // viewport extent so the stitching pipeline accepts the frame.
                const qreal scale = result.devicePixelRatio > 0.0 ? result.devicePixelRatio : 1.0;
                const QSize expected(static_cast<int>(std::ceil(m_area.width() * scale)),
                                     static_cast<int>(std::ceil(m_area.height() * scale)));
                if (!expected.isEmpty() && frame.size() != expected) {
                    frame = frame.scaled(expected, Qt::IgnoreAspectRatio,
                                         Qt::SmoothTransformation);
                }
                frame = frame.convertToFormat(QImage::Format_RGBA8888);
                if (!frame.isNull())
                    m_onFrame(std::move(frame));
            }
            if (m_stopped.load())
                return;
            const qint64 intervalMs = 1000 / qMax(1, m_targetFps.load());
            QTimer::singleShot(static_cast<int>(qMax<qint64>(0, intervalMs - elapsedMs)), this,
                               [this]() { capture(); });
        });
    }

    QRect m_area;
    std::shared_ptr<KWinScrollingStats> m_stats;
    std::function<void(QImage)> m_onFrame;
    std::function<void(const QString&)> m_onError;
    snow_shot::platform::linux::KWinScreenshotBackend* m_backend = nullptr;
    std::atomic_bool m_stopped{false};
    std::atomic_int m_targetFps{30};
};

class KWinScrollingSource final : public ScrollingFrameSource {
  public:
    KWinScrollingSource(QRect area, quint64 generation)
        : m_generation(generation), m_stats(std::make_shared<KWinScrollingStats>()) {
        logScrollingEvent("scrolling.native_create", m_generation,
                          {{QStringLiteral("logical_selection"), scrollingRect(area)},
                           {QStringLiteral("backend"), QStringLiteral("kwin-screenshot2")}});
        m_worker = new KWinScrollingWorker(
            std::move(area), m_stats, [this](QImage image) { pushFrame(std::move(image)); },
            [this](const QString& error) { pushError(error); });
        m_worker->start();
    }
    ~KWinScrollingSource() override {
        stop();
        delete m_worker;
        m_worker = nullptr;
    }
    ScrollingSourceEvent receive(int timeoutMilliseconds) override {
        QMutexLocker lock(&m_mutex);
        if (m_queue.isEmpty() && !m_failure.failed() && !m_stopped.load())
            m_wait.wait(&m_mutex, static_cast<unsigned long>(qMax(0, timeoutMilliseconds)));
        ScrollingSourceEvent event;
        if (!m_queue.isEmpty()) {
            event.kind = ScrollingSourceEvent::Kind::Frame;
            event.frame.image = std::move(m_queue.takeFirst());
            m_stats->buffered.store(m_queue.size());
            return event;
        }
        if (m_failure.failed()) {
            event.kind = ScrollingSourceEvent::Kind::Error;
            event.failure = m_failure;
            return event;
        }
        event.kind = ScrollingSourceEvent::Kind::Timeout;
        return event;
    }
    void setTargetFps(int fps) override {
        if (m_worker != nullptr)
            m_worker->setTargetFps(fps);
    }
    [[nodiscard]] ScrollingSourceStats stats() const override {
        ScrollingSourceStats result;
        result.captureLatencyNs =
            static_cast<std::uint64_t>(qMax<qint64>(0, m_stats->latencyNs.load()));
        result.droppedFrames = m_stats->dropped.load();
        {
            QMutexLocker lock(&m_mutex);
            result.bufferedFrames = static_cast<std::uint32_t>(m_queue.size());
        }
        return result;
    }
    void stop() override {
        if (m_stopped.exchange(true))
            return;
        if (m_worker != nullptr)
            m_worker->stopCapture();
        m_wait.wakeAll();
    }

  private:
    void pushFrame(QImage image) {
        QMutexLocker lock(&m_mutex);
        if (m_stopped.load())
            return;
        // Keep the consumer fed without unbounded latency growth.
        while (m_queue.size() >= 2) {
            m_queue.removeFirst();
            m_stats->dropped.fetch_add(1);
        }
        m_queue.append(std::move(image));
        m_stats->buffered.store(m_queue.size());
        m_wait.wakeOne();
    }
    void pushError(const QString& error) {
        QMutexLocker lock(&m_mutex);
        if (!m_failure.failed())
            m_failure = CaptureFailure(error);
        m_wait.wakeAll();
    }

    quint64 m_generation;
    std::shared_ptr<KWinScrollingStats> m_stats;
    KWinScrollingWorker* m_worker = nullptr;
    mutable QMutex m_mutex;
    QWaitCondition m_wait;
    QList<QImage> m_queue;
    CaptureFailure m_failure;
    std::atomic_bool m_stopped{false};
};
// X11 has no compositor ScreenShot2 service. Poll the selected root-window
// rectangle on a worker thread and feed the same stitching pipeline. Wheel
// events reach the target window through the overlay's ShapeInput hole (or
// through XTest for auto-scroll), so this works on Xfce, i3, bare X and any
// other X11 desktop.
class X11ScrollingSource final : public ScrollingFrameSource {
  public:
    X11ScrollingSource(QRect rootRect, QSize expectedSize, quint64 generation)
        : m_rootRect(std::move(rootRect)), m_expectedSize(std::move(expectedSize)),
          m_generation(generation) {
        logScrollingEvent("scrolling.native_create", m_generation,
                          {{QStringLiteral("logical_selection"), scrollingRect(m_rootRect)},
                           {QStringLiteral("backend"), QStringLiteral("x11-root")}});
        m_thread = std::thread([this] { run(); });
    }
    ~X11ScrollingSource() override {
        stop();
        if (m_thread.joinable())
            m_thread.join();
    }
    ScrollingSourceEvent receive(int timeoutMilliseconds) override {
        QMutexLocker lock(&m_mutex);
        if (m_queue.isEmpty() && !m_failure.failed() && !m_stopped.load())
            m_wait.wait(&m_mutex, static_cast<unsigned long>(qMax(0, timeoutMilliseconds)));
        ScrollingSourceEvent event;
        if (!m_queue.isEmpty()) {
            event.kind = ScrollingSourceEvent::Kind::Frame;
            event.frame.image = std::move(m_queue.takeFirst());
            m_buffered.store(m_queue.size());
            return event;
        }
        if (m_failure.failed()) {
            event.kind = ScrollingSourceEvent::Kind::Error;
            event.failure = m_failure;
            return event;
        }
        event.kind = ScrollingSourceEvent::Kind::Timeout;
        return event;
    }
    void setTargetFps(int fps) override { m_targetFps.store(qBound(1, fps, 60)); }
    [[nodiscard]] ScrollingSourceStats stats() const override {
        ScrollingSourceStats result;
        result.captureLatencyNs =
            static_cast<std::uint64_t>(qMax<qint64>(0, m_latencyNs.load()));
        result.bufferedFrames = static_cast<std::uint32_t>(m_buffered.load());
        return result;
    }
    void stop() override {
        if (m_stopped.exchange(true))
            return;
        m_wait.wakeAll();
    }

  private:
    void run() {
        while (!m_stopped.load()) {
            const auto started = ScrollClock::now();
            const auto captured = snow_shot::platform::linux::X11Screenshot::captureRootRect(
                m_rootRect);
            if (!captured.ok()) {
                pushError(captured.error.isEmpty()
                              ? QStringLiteral("X11 scrolling capture failed")
                              : captured.error);
                return;
            }
            QImage frame = captured.image.convertToFormat(QImage::Format_RGBA8888);
            if (!m_expectedSize.isEmpty() && frame.size() != m_expectedSize) {
                frame = frame.scaled(m_expectedSize, Qt::IgnoreAspectRatio,
                                     Qt::SmoothTransformation);
            }
            if (!frame.isNull())
                pushFrame(std::move(frame));
            const auto elapsed = ScrollClock::now() - started;
            m_latencyNs.store(
                std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
            const auto interval = std::chrono::milliseconds(1000 / qMax(1, m_targetFps.load()));
            if (elapsed < interval)
                std::this_thread::sleep_for(interval - elapsed);
        }
    }
    void pushFrame(QImage image) {
        QMutexLocker lock(&m_mutex);
        if (m_stopped.load())
            return;
        while (m_queue.size() >= 2)
            m_queue.removeFirst();
        m_queue.append(std::move(image));
        m_buffered.store(m_queue.size());
        m_wait.wakeOne();
    }
    void pushError(const QString& error) {
        QMutexLocker lock(&m_mutex);
        if (!m_failure.failed())
            m_failure = CaptureFailure(error);
        m_wait.wakeAll();
    }

    QRect m_rootRect;
    QSize m_expectedSize;
    quint64 m_generation;
    std::thread m_thread;
    std::atomic_bool m_stopped{false};
    std::atomic_int m_targetFps{30};
    std::atomic<qint64> m_latencyNs{0};
    std::atomic_int m_buffered{0};
    mutable QMutex m_mutex;
    QWaitCondition m_wait;
    QList<QImage> m_queue;
    CaptureFailure m_failure;
};
} // namespace
#endif

ScrollingSourceFactory nativeScrollingSource(QRect selection, bool restoreOriginalColors,
                                             const QVector<std::uint32_t>& excludedWindowIds,
                                             quint64 generation) {
#ifdef Q_OS_LINUX
    Q_UNUSED(restoreOriginalColors);
    Q_UNUSED(excludedWindowIds);
    return [selection, generation]() -> ScrollingSourceOpen {
        if (selection.isEmpty())
            return CaptureFailure(QStringLiteral("empty scrolling capture selection"));
        if (snow_shot::platform::linux::KWinScreenshotBackend::available())
            return std::make_unique<KWinScrollingSource>(selection, generation);
        if (snow_shot::platform::linux::X11Screenshot::available()) {
            const QRect rootRect = snow_shot::platform::linux::X11Screenshot::rootGeometry();
            if (rootRect.isEmpty())
                return CaptureFailure(QStringLiteral("The X11 root window is unavailable"));
            QRect physicalDesktop;
            for (QScreen* screen : QGuiApplication::screens()) {
                physicalDesktop |=
                    snow_shot::platform::linux::x11PhysicalRectForScreen(*screen);
            }
            QRect target = snow_shot::presentation::portalImageRect(
                physicalDesktop.isEmpty() ? rootRect : physicalDesktop, rootRect.size(),
                selection);
            if (target.isEmpty())
                target = selection.intersected(rootRect);
            if (target.isEmpty())
                return CaptureFailure(
                    QStringLiteral("The scrolling selection is outside the X11 desktop"));
            return std::make_unique<X11ScrollingSource>(target, selection.size(), generation);
        }
        return CaptureFailure(QStringLiteral(
            "Scrolling capture requires KWin ScreenShot2 or an X11 session"));
    };
#else
    return [selection, restoreOriginalColors, excludedWindowIds,
            generation]() -> ScrollingSourceOpen {
        if (selection.isEmpty())
            return CaptureFailure(QStringLiteral("empty scrolling capture selection"));
        SnowCaptureStreamConfig config{};
        config.version = SNOW_CAPTURE_STREAM_CONFIG_VERSION;
        config.struct_size = sizeof(config);
        config.x = selection.x();
        config.y = selection.y();
        config.width = static_cast<std::uint32_t>(selection.width());
        config.height = static_cast<std::uint32_t>(selection.height());
        config.target_fps = 30;
        config.min_fps = 1;
        config.buffer_depth = 3;
        config.max_consecutive_errors = 30;
        config.capture_retry_count = 1;
        config.wgc_update_mode = SNOW_CAPTURE_WGC_UPDATE_MODE_COMPLETE_ONLY;
        // Auto tries WGC first, then DXGI and GDI on eligible capture failures.
        config.capture_backend = SNOW_CAPTURE_BACKEND_AUTO;
        config.pixel_format = SNOW_CAPTURE_PIXEL_FORMAT_RGBA8;
        config.adaptive_fps = 1;
        config.include_cursor = 0;
        config.restore_original_colors = restoreOriginalColors ? 1 : 0;
        config.exclusions.windows = excludedWindowIds.constData();
        config.exclusions.window_count = static_cast<size_t>(excludedWindowIds.size());
        logScrollingEvent("scrolling.native_create", generation,
                          {{QStringLiteral("physical_selection"), scrollingRect(selection)},
                           {QStringLiteral("backend"), static_cast<int>(config.capture_backend)},
                           {QStringLiteral("mode"), static_cast<int>(config.wgc_update_mode)}});
        auto* stream = snow_capture_stream_create_region(&config);
        if (!stream)
            return lastCaptureFailure("could not initialize scrolling frame source");
        return std::make_unique<NativeScrollingSource>(stream, generation);
    };
#endif
}
} // namespace snow_shot::capture_detail
