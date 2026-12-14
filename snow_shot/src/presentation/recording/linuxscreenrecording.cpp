#include "snow_shot/presentation/recording/linuxscreenrecording.h"

#include "portalframecrop_p.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"
#include "snow_shot/presentation/recording/recordinputoverlay.h"
#include "snow_shot/presentation/recording/webcamcapture.h"
#include "snow_shot/platform/linux/kwinscreenshotbackend.h"
#include "snow_shot/platform/linux/kwinwindowstacking.h"
#include "snow_shot/platform/linux/portalscreencast.h"

#include <QCoreApplication>
#include <QCursor>
#include <QDebug>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QScreen>
#include <QTimer>

#include <atomic>
#include <cmath>
#include <functional>
#include <memory>

namespace snow_shot::presentation::recording {
namespace {
constexpr int kMaxQueuedFrames = 2;
constexpr int kMaxConsecutiveCaptureFailures = 5;
constexpr int kAudioRate = 48000;
constexpr int kAudioChannels = 2;
constexpr int kAudioFrameBytes = kAudioChannels * static_cast<int>(sizeof(qint16));

QString defaultMonitorSource() {
    QProcess pactl;
    pactl.start(QStringLiteral("pactl"), {QStringLiteral("get-default-sink")});
    if (pactl.waitForFinished(800) && pactl.exitStatus() == QProcess::NormalExit &&
        pactl.exitCode() == 0) {
        const QString sink = QString::fromUtf8(pactl.readAllStandardOutput()).trimmed();
        if (!sink.isEmpty())
            return sink + QStringLiteral(".monitor");
    }
    pactl.start(QStringLiteral("pactl"), {QStringLiteral("info")});
    if (pactl.waitForFinished(800) && pactl.exitStatus() == QProcess::NormalExit &&
        pactl.exitCode() == 0) {
        const QString output = QString::fromUtf8(pactl.readAllStandardOutput());
        for (const QString& line : output.split(QLatin1Char('\n'))) {
            if (line.startsWith(QStringLiteral("Default Sink:"))) {
                const QString sink = line.section(QLatin1Char(':'), 1).trimmed();
                if (!sink.isEmpty())
                    return sink + QStringLiteral(".monitor");
            }
        }
    }
    return QStringLiteral("@DEFAULT_MONITOR@");
}

double gainFactor(int gainDb) {
    return std::pow(10.0, static_cast<double>(gainDb) / 20.0);
}

void scalePcm(QByteArray& pcm, double gain) {
    if (qFuzzyCompare(gain, 1.0) || pcm.isEmpty())
        return;
    auto* samples = reinterpret_cast<qint16*>(pcm.data());
    const int count = static_cast<int>(pcm.size() / sizeof(qint16));
    for (int index = 0; index < count; ++index) {
        const double value = samples[index] * gain;
        samples[index] = static_cast<qint16>(qBound(-32768.0, value, 32767.0));
    }
}

QByteArray mixPcm(const QByteArray& first, const QByteArray& second, double firstGain,
                  double secondGain) {
    const int count = qMin(static_cast<int>(first.size()), static_cast<int>(second.size())) /
                      static_cast<int>(sizeof(qint16));
    QByteArray mixed(count * static_cast<int>(sizeof(qint16)), Qt::Uninitialized);
    const auto* a = reinterpret_cast<const qint16*>(first.constData());
    const auto* b = reinterpret_cast<const qint16*>(second.constData());
    auto* out = reinterpret_cast<qint16*>(mixed.data());
    for (int index = 0; index < count; ++index) {
        const double value = a[index] * firstGain + b[index] * secondGain;
        out[index] = static_cast<qint16>(qBound(-32768.0, value, 32767.0));
    }
    return mixed;
}

// Captures PulseAudio-compatible sources with parec. System audio comes from
// the default sink monitor; the microphone uses the default source. Both are
// mixed into one interleaved s16le/48 kHz stereo stream.
class PulseAudioCapture final {
  public:
    using Sink = std::function<void(const QByteArray&, int track)>;

    ~PulseAudioCapture() {
        stop();
    }

    bool start(bool systemAudio, bool microphone, int systemGainDb, int microphoneGainDb,
               bool separateTracks, Sink sink) {
        m_sink = std::move(sink);
        m_separate = separateTracks;
        if (systemAudio) {
            m_sources[0].gainDb = systemGainDb;
            m_sources[0].track = 0;
            startSource(0, defaultMonitorSource());
        }
        if (microphone) {
            m_sources[1].gainDb = microphoneGainDb;
            m_sources[1].track = systemAudio ? 1 : 0;
            startSource(1, QString());
        }
        if (!m_sources[0].active && !m_sources[1].active)
            return false;
        m_bothActive = m_sources[0].active && m_sources[1].active;
        if (!m_timerConnected) {
            QObject::connect(&m_timer, &QTimer::timeout, &m_timer, [this] { pump(); });
            m_timerConnected = true;
        }
        m_timer.setInterval(20);
        m_timer.setTimerType(Qt::PreciseTimer);
        m_timer.start();
        return true;
    }

    void setPaused(bool paused) {
        m_paused = paused;
        if (paused) {
            for (auto& source : m_sources)
                source.buffer.clear();
        }
    }

    void stop() {
        m_timer.stop();
        for (auto& source : m_sources) {
            if (source.process.state() != QProcess::NotRunning) {
                source.process.terminate();
                if (!source.process.waitForFinished(200))
                    source.process.kill();
            }
            if (source.process.isOpen())
                source.buffer += source.process.readAllStandardOutput();
            source.process.close();
        }
        if (m_paused) {
            for (auto& source : m_sources)
                source.buffer.clear();
        }
        m_paused = false;
        m_bothActive = false;
        pump();
        m_sink = {};
    }

  private:
    struct Source {
        QProcess process;
        QByteArray buffer;
        int gainDb = 0;
        int track = 0;
        bool active = false;
        int emptyTicks = 0;
    };

    void startSource(int index, const QString& device) {
        Source& source = m_sources[index];
        QStringList arguments{QStringLiteral("--format=s16le"), QStringLiteral("--rate=48000"),
                              QStringLiteral("--channels=2"), QStringLiteral("--latency-msec=50"),
                              QStringLiteral("--process-time-msec=20")};
        if (!device.isEmpty())
            arguments << QStringLiteral("-d") << device;
        QProcess* process = &source.process;
        QObject::connect(process, &QProcess::readyReadStandardOutput, process, [this, index] {
            Source& target = m_sources[index];
            target.buffer += target.process.readAllStandardOutput();
            target.emptyTicks = 0;
        });
        QObject::connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                         process, [this, index](int, QProcess::ExitStatus) {
                             Source& target = m_sources[index];
                             target.buffer += target.process.readAllStandardOutput();
                             target.active = false;
                         });
        process->start(QStringLiteral("parec"), arguments);
        source.active = process->waitForStarted(800);
        if (!source.active) {
            qWarning().noquote() << "Linux screen recording: unable to start parec for"
                                 << (device.isEmpty() ? QStringLiteral("microphone") : device);
        }
    }

    void pump() {
        if (m_paused) {
            for (auto& source : m_sources)
                source.buffer.clear();
            return;
        }
        Source& system = m_sources[0];
        Source& microphone = m_sources[1];
        if (m_separate) {
            for (auto& source : m_sources) {
                if (!source.active && source.buffer.isEmpty())
                    continue;
                const int size =
                    static_cast<int>(source.buffer.size()) / kAudioFrameBytes * kAudioFrameBytes;
                if (size <= 0)
                    continue;
                QByteArray chunk = source.buffer.left(size);
                source.buffer.remove(0, size);
                scalePcm(chunk, gainFactor(source.gainDb));
                if (m_sink)
                    m_sink(chunk, source.track);
            }
            return;
        }
        if (!m_bothActive) {
            for (auto& source : m_sources) {
                if (!source.active && source.buffer.isEmpty())
                    continue;
                int size =
                    static_cast<int>(source.buffer.size()) / kAudioFrameBytes * kAudioFrameBytes;
                if (size <= 0)
                    continue;
                QByteArray chunk = source.buffer.left(size);
                source.buffer.remove(0, size);
                scalePcm(chunk, gainFactor(source.gainDb));
                if (m_sink)
                    m_sink(chunk, 0);
            }
            return;
        }
        if (system.buffer.isEmpty() && system.active && ++system.emptyTicks > 50)
            system.active = false;
        if (microphone.buffer.isEmpty() && microphone.active && ++microphone.emptyTicks > 50)
            microphone.active = false;
        if (!system.active && !microphone.active) {
            m_bothActive = false;
            return;
        }
        if (!system.active || !microphone.active) {
            m_bothActive = false;
            return;
        }
        const int size = qMin(static_cast<int>(system.buffer.size()),
                              static_cast<int>(microphone.buffer.size())) /
                         kAudioFrameBytes * kAudioFrameBytes;
        if (size <= 0)
            return;
        const QByteArray first = system.buffer.left(size);
        const QByteArray second = microphone.buffer.left(size);
        system.buffer.remove(0, size);
        microphone.buffer.remove(0, size);
        if (m_sink) {
            m_sink(mixPcm(first, second, gainFactor(system.gainDb), gainFactor(microphone.gainDb)),
                   0);
        }
    }

    Source m_sources[2];
    QTimer m_timer;
    Sink m_sink;
    bool m_bothActive = false;
    bool m_separate = false;
    bool m_paused = false;
    bool m_timerConnected = false;
};
} // namespace

struct LinuxScreenRecorder::Impl {
    explicit Impl(LinuxScreenRecorder& owner) : q(owner) {}

    void requestFrame();
    void handleFrame(const platform::linux::KWinCaptureResult& result);
    void handleImage(QImage frame);
    void onPortalFrame(const QImage& image, const QPoint& streamPosition, const QSize& streamSize);
    void onPortalTick();
    void stopPortal(bool deferDeletion = true);
    void startAudio();
    void stopAudio();
    void startWebcam();
    void stopWebcam();
    void startInputOverlay();
    void stopInputOverlay();
    int audioTrackCount() const {
        const int sources =
            (options.captureSystemAudio ? 1 : 0) + (options.captureMicrophone ? 1 : 0);
        if (sources == 0)
            return 0;
        return options.separateAudioTracks ? sources : 1;
    }
    void queueEncoderFinish();
    void reset();

    LinuxScreenRecorder& q;
    platform::linux::KWinScreenshotBackend backend;
    std::unique_ptr<platform::linux::PortalScreenCast> portal;
    QTimer frameTimer;
    QTimer portalTimer;
    QTimer clockTimer;
    QElapsedTimer elapsed;
    std::unique_ptr<ScreenRecordingEncoder> encoder;
    std::unique_ptr<PulseAudioCapture> audio;
    std::unique_ptr<WebcamCapture> webcam;
    std::unique_ptr<RecordingInputOverlay> inputOverlay;
    QPointer<QScreen> screen;
    Options options;
    QString path;
    QImage portalFrame;
    QImage portalPendingFrame;
    QPointF captureOrigin;
    QSizeF captureLogicalSize;
    bool usingPortal = false;
    bool portalStarting = false;
    bool capturePending = false;
    bool stopping = false;
    bool encoderStarted = false;
    bool finishQueued = false;
    bool paused = false;
    qint64 pauseStartedUs = -1;
    qint64 pausedDurationUs = 0;
    int consecutiveFailures = 0;
    std::shared_ptr<std::atomic<int>> pendingFrames = std::make_shared<std::atomic<int>>(0);
};

LinuxScreenRecorder::LinuxScreenRecorder(QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this)) {
    auto& impl = *m_impl;
    // The encoder (and FFmpeg) lives in libsnow_shot_media.so and is loaded on
    // first use; callbacks arrive on this object's thread.
    impl.encoder = createScreenRecordingEncoder(this);
    if (impl.encoder) {
        impl.encoder->finished = [this](const QString& path) {
            if (!m_impl->encoderStarted)
                return;
            m_impl->encoderStarted = false;
            const QString finishedPath = path;
            m_impl->reset();
            emit stopped(finishedPath);
        };
        impl.encoder->failed = [this](const QString& message) {
            if (!m_impl->encoderStarted)
                return;
            m_impl->encoderStarted = false;
            m_impl->reset();
            emit failed(tr("Recording failed: %1").arg(message));
        };
    }
    connect(&impl.frameTimer, &QTimer::timeout, this, [this] { m_impl->requestFrame(); });
    connect(&impl.clockTimer, &QTimer::timeout, this, [this] {
        auto& state = *m_impl;
        const qint64 nowUs = state.elapsed.nsecsElapsed() / 1000;
        const qint64 currentPauseUs =
            state.paused && state.pauseStartedUs >= 0 ? nowUs - state.pauseStartedUs : 0;
        emit elapsedChanged(qMax<qint64>(0, nowUs - state.pausedDurationUs - currentPauseUs) /
                            1000);
    });
}

LinuxScreenRecorder::~LinuxScreenRecorder() {
    auto& impl = *m_impl;
    impl.frameTimer.stop();
    impl.clockTimer.stop();
    impl.stopAudio();
    impl.stopWebcam();
    impl.stopInputOverlay();
    impl.stopPortal(false);
    // The adapter finishes and joins its worker thread in its destructor.
    impl.encoder.reset();
}

bool LinuxScreenRecorder::recording() const {
    return m_impl->frameTimer.isActive() || m_impl->portalTimer.isActive() ||
           m_impl->capturePending || m_impl->encoderStarted ||
           (m_impl->portal != nullptr && m_impl->portal->running());
}

bool LinuxScreenRecorder::start(const Options& options) {
    auto& impl = *m_impl;
    if (recording())
        return false;
    if (options.outputPath.isEmpty())
        return false;
    if (!options.audioOnly && options.fps <= 0)
        return false;
    if (options.audioOnly && options.audioBitrate <= 0) {
        emit failed(tr("Audio recording needs an enabled microphone or system audio source"));
        return false;
    }
    impl.stopAudio();
    impl.stopWebcam();
    impl.stopPortal(false);
    if (!impl.encoder) {
        emit failed(tr("Recording failed: media components are unavailable"));
        return false;
    }
    const bool kwinAvailable = platform::linux::KWinScreenshotBackend::available();
    const bool forcePortal = qEnvironmentVariable("SNOW_SHOT_CAPTURE_BACKEND")
                                 .compare(QLatin1String("portal"), Qt::CaseInsensitive) == 0;
    const bool wantPortal = !options.audioOnly && (forcePortal || !kwinAvailable);
    if (!options.audioOnly && wantPortal && !platform::linux::PortalScreenCast::available()) {
        emit failed(tr("Screen capture is unavailable. Make sure xdg-desktop-portal is "
                       "installed and running."));
        return false;
    }
    QScreen* screen = nullptr;
    const QRect focusRect = !options.windowRect.isEmpty() ? options.windowRect : options.region;
    if (!focusRect.isEmpty())
        screen = QGuiApplication::screenAt(focusRect.center());
    if (screen == nullptr && !options.screenName.isEmpty()) {
        for (QScreen* candidate : QGuiApplication::screens()) {
            if (candidate->name() == options.screenName) {
                screen = candidate;
                break;
            }
        }
    }
    if (screen == nullptr)
        screen = QGuiApplication::screenAt(QCursor::pos());
    if (screen == nullptr)
        screen = QGuiApplication::primaryScreen();
    if (screen == nullptr && !options.audioOnly) {
        emit failed(tr("No screen is available for recording"));
        return false;
    }
    impl.options = options;
    impl.path = options.outputPath;
    impl.screen = screen;
    impl.capturePending = false;
    impl.stopping = false;
    impl.encoderStarted = false;
    impl.finishQueued = false;
    impl.paused = false;
    impl.pauseStartedUs = -1;
    impl.pausedDurationUs = 0;
    impl.consecutiveFailures = 0;
    impl.pendingFrames->store(0);
    impl.captureOrigin = {};
    impl.captureLogicalSize = {};
    impl.elapsed.start();
    impl.clockTimer.start(250);
    if (options.audioOnly) {
        QString startError;
        if (!impl.encoder->start(options.outputPath, QSize(), 0, &startError, options.crf,
                                 options.maxHeight, options.audioBitrate, impl.audioTrackCount(),
                                 true)) {
            impl.reset();
            emit failed(tr("Recording failed: %1").arg(startError));
            return false;
        }
        impl.encoderStarted = true;
        emit started(options.outputPath, screen);
        impl.startAudio();
        return true;
    }
    if (wantPortal) {
        impl.usingPortal = true;
        impl.portal = std::make_unique<platform::linux::PortalScreenCast>();
        impl.portalStarting = true;
        connect(impl.portal.get(), &platform::linux::PortalScreenCast::frameReady, this,
                [this](const QImage& image, const QPoint& position, const QSize& size) {
                    m_impl->onPortalFrame(image, position, size);
                });
        connect(impl.portal.get(), &platform::linux::PortalScreenCast::failed, this,
                [this](const QString& message) {
                    auto& state = *m_impl;
                    if (!state.usingPortal)
                        return;
                    state.stopPortal();
                    state.stopAudio();
                    const QString text = tr("Screen capture failed: %1").arg(message);
                    if (state.encoderStarted) {
                        state.stopping = true;
                        state.queueEncoderFinish();
                    } else {
                        state.reset();
                    }
                    emit failed(text);
                });
        connect(&impl.portalTimer, &QTimer::timeout, this, [this] { m_impl->onPortalTick(); });
        QString error;
        const auto sourceType = options.portalWindowSource
                                    ? platform::linux::PortalScreenCast::SourceType::Window
                                    : platform::linux::PortalScreenCast::SourceType::Monitor;
        if (!impl.portal->start(&error, 120000, options.includeCursor, sourceType)) {
            impl.stopPortal(false);
            impl.reset();
            emit failed(tr("Screen capture failed: %1").arg(error));
            return false;
        }
        impl.portalStarting = false;
        impl.portalTimer.setTimerType(Qt::PreciseTimer);
        impl.portalTimer.setInterval(qMax(1, 1000 / options.fps));
        impl.portalTimer.start();
        if (!impl.portalPendingFrame.isNull()) {
            QImage first = impl.portalPendingFrame;
            impl.portalPendingFrame = QImage();
            impl.handleImage(std::move(first));
        }
        return true;
    }
    impl.frameTimer.setTimerType(Qt::PreciseTimer);
    impl.frameTimer.setInterval(qMax(1, 1000 / options.fps));
    impl.frameTimer.start();
    impl.requestFrame();
    return true;
}

bool LinuxScreenRecorder::paused() const {
    return m_impl->paused;
}

void LinuxScreenRecorder::pause() {
    auto& impl = *m_impl;
    if (!recording() || impl.paused || impl.stopping)
        return;
    impl.paused = true;
    impl.pauseStartedUs = impl.elapsed.isValid() ? impl.elapsed.nsecsElapsed() / 1000 : 0;
    impl.frameTimer.stop();
    impl.portalTimer.stop();
    impl.clockTimer.stop();
    if (impl.audio)
        impl.audio->setPaused(true);
    emit pausedChanged(true);
}

void LinuxScreenRecorder::resume() {
    auto& impl = *m_impl;
    if (!impl.paused)
        return;
    const qint64 nowUs = impl.elapsed.isValid() ? impl.elapsed.nsecsElapsed() / 1000 : 0;
    if (impl.pauseStartedUs >= 0)
        impl.pausedDurationUs += qMax<qint64>(0, nowUs - impl.pauseStartedUs);
    impl.pauseStartedUs = -1;
    impl.paused = false;
    if (impl.audio)
        impl.audio->setPaused(false);
    if (!impl.stopping) {
        if (impl.usingPortal) {
            impl.portalTimer.start();
        } else if (!impl.options.audioOnly) {
            impl.frameTimer.start();
            impl.requestFrame();
        }
        impl.clockTimer.start(250);
    }
    emit pausedChanged(false);
}

void LinuxScreenRecorder::stop() {
    auto& impl = *m_impl;
    if (!recording())
        return;
    impl.stopping = true;
    impl.frameTimer.stop();
    impl.portalTimer.stop();
    impl.clockTimer.stop();
    impl.stopAudio();
    impl.stopWebcam();
    impl.stopInputOverlay();
    impl.stopPortal();
    if (!impl.encoderStarted) {
        if (!impl.capturePending) {
            impl.reset();
            emit failed(tr("No frames were captured"));
        }
        return;
    }
    if (!impl.capturePending)
        impl.queueEncoderFinish();
}

void LinuxScreenRecorder::Impl::requestFrame() {
    if (usingPortal || stopping || capturePending || screen.isNull())
        return;
    capturePending = true;
    platform::linux::KWinCaptureRequest request;
    if (!options.windowHandle.isEmpty()) {
        request.mode = platform::linux::KWinCaptureMode::Window;
        request.target = options.windowHandle;
    } else if (options.region.isEmpty()) {
        request.mode = platform::linux::KWinCaptureMode::Screen;
        request.target = screen->name();
    } else {
        request.mode = platform::linux::KWinCaptureMode::Area;
        request.area = options.region;
    }
    request.includeCursor = options.includeCursor;
    // On HiDPI outputs KWin would otherwise pipe physical pixels that we downscale
    // immediately. When the clarity cap is already met by the logical resolution,
    // capture logical pixels to cut memory bandwidth and copy cost.
    request.nativeResolution =
        options.maxHeight == 0 || !screen || screen->geometry().height() < options.maxHeight;
    QPointer<LinuxScreenRecorder> self(&q);
    backend.capture(request, [self](platform::linux::KWinCaptureResult result) {
        if (self.isNull())
            return;
        self->m_impl->handleFrame(result);
    });
}

void LinuxScreenRecorder::Impl::handleFrame(const platform::linux::KWinCaptureResult& result) {
    capturePending = false;
    if (screen.isNull()) {
        // The captured output disappeared (for example the monitor was
        // unplugged). Finish an in-flight encoder or fail a not-yet-started
        // session instead of leaving the frame timer running forever.
        frameTimer.stop();
        clockTimer.stop();
        stopAudio();
        if (encoderStarted) {
            stopping = true;
            queueEncoderFinish();
        } else {
            reset();
            emit q.failed(tr("No screen is available for recording"));
        }
        return;
    }
    if (!result.ok()) {
        ++consecutiveFailures;
        if (stopping && !encoderStarted) {
            reset();
            emit q.failed(tr("No frames were captured"));
            return;
        }
        if (consecutiveFailures >= kMaxConsecutiveCaptureFailures) {
            const QString message =
                result.error.isEmpty() ? tr("Screen capture failed") : result.error;
            stopAudio();
            if (encoderStarted) {
                queueEncoderFinish();
            } else {
                reset();
            }
            emit q.failed(message);
            return;
        }
        if (stopping && encoderStarted)
            queueEncoderFinish();
        return;
    }
    consecutiveFailures = 0;
    handleImage(result.image);
}

void LinuxScreenRecorder::Impl::handleImage(QImage frame) {
    if (frame.isNull())
        return;
    if (inputOverlay != nullptr) {
        QPointF origin;
        QSizeF logicalSize;
        if (usingPortal) {
            origin = captureOrigin;
            logicalSize = captureLogicalSize;
        } else if (options.windowHandle.isEmpty() && !screen.isNull()) {
            const QRect area = options.region.isEmpty() ? screen->geometry() : options.region;
            origin = area.topLeft();
            logicalSize = area.size();
        }
        if (logicalSize.width() > 0 && logicalSize.height() > 0)
            inputOverlay->render(frame, origin, logicalSize);
    }
    if (webcam != nullptr && !options.audioOnly) {
        const QImage camera = webcam->latestFrame();
        if (!camera.isNull()) {
            frame = compositeWebcam(frame, camera, options.webcamSize, options.webcamShape,
                                    options.webcamOffsetLeft, options.webcamOffsetBottom,
                                    options.webcamRotation);
        }
    }
    if (!encoderStarted) {
        int trackCount = 0;
        if (options.audioBitrate > 0)
            trackCount = audioTrackCount();
        QString startError;
        if (!encoder->start(path, frame.size(), options.fps, &startError, options.crf,
                            options.maxHeight, options.audioBitrate, trackCount, false)) {
            reset();
            emit q.failed(tr("Recording failed: %1").arg(startError));
            return;
        }
        encoderStarted = true;
        emit q.started(path, screen);
        startAudio();
        startWebcam();
        startInputOverlay();
    }
    const qint64 nowUs = elapsed.isValid() ? elapsed.nsecsElapsed() / 1000 : 0;
    const qint64 currentPauseUs = paused && pauseStartedUs >= 0 ? nowUs - pauseStartedUs : 0;
    const qint64 presentationTimeUs = qMax<qint64>(0, nowUs - pausedDurationUs - currentPauseUs);
    if (pendingFrames->load(std::memory_order_acquire) < kMaxQueuedFrames) {
        // submitFrame() copies the image and queues it on the encoder worker;
        // the adapter serializes access, so no extra invoke is needed here.
        pendingFrames->fetch_add(1, std::memory_order_acq_rel);
        encoder->submitFrame(frame, presentationTimeUs);
        pendingFrames->fetch_sub(1, std::memory_order_acq_rel);
    }
    if (stopping)
        queueEncoderFinish();
}

void LinuxScreenRecorder::Impl::onPortalFrame(const QImage& image, const QPoint& streamPosition,
                                              const QSize& streamSize) {
    if (stopping || image.isNull())
        return;
    QImage frame = image;
    QRect cropLogical;
    // A portal window stream already carries exactly the picked window; KWin
    // window bounds and monitor geometry do not apply to it.
    if (!options.region.isEmpty())
        cropLogical = options.region;
    else if (!options.portalWindowSource && !options.windowRect.isEmpty())
        cropLogical = options.windowRect;
    else if (!options.portalWindowSource && screen != nullptr && !streamSize.isEmpty() &&
             streamSize != screen->geometry().size())
        cropLogical = screen->geometry();
    QRectF logicalRect{QPointF(streamPosition), QSizeF(streamSize)};
    if (!cropLogical.isEmpty() && streamSize.width() > 0 && streamSize.height() > 0) {
        logicalRect = logicalRect.intersected(QRectF(cropLogical));
        frame = cropPortalFrame(frame, streamPosition, streamSize, cropLogical);
    }
    if (logicalRect.width() > 0 && logicalRect.height() > 0) {
        captureOrigin = logicalRect.topLeft();
        captureLogicalSize = logicalRect.size();
    }
    if (portalStarting) {
        portalPendingFrame = frame;
        return;
    }
    // Portal streams are damage driven: remember the newest frame and let the
    // fps timer submit it, so static screens still produce a continuous video.
    portalFrame = frame;
}

void LinuxScreenRecorder::Impl::onPortalTick() {
    if (!usingPortal || stopping || paused || portalFrame.isNull())
        return;
    handleImage(portalFrame);
}

void LinuxScreenRecorder::Impl::stopPortal(bool deferDeletion) {
    portalTimer.stop();
    usingPortal = false;
    portalStarting = false;
    portalFrame = QImage();
    portalPendingFrame = QImage();
    if (!portal)
        return;
    portal->stop();
    if (deferDeletion) {
        // stopPortal() may run inside PortalScreenCast::failed, so destroy the
        // sender after the signal emission has unwound.
        portal.release()->deleteLater();
    } else {
        portal.reset();
    }
}

void LinuxScreenRecorder::Impl::startAudio() {
    if (audio || options.audioBitrate <= 0 ||
        (!options.captureSystemAudio && !options.captureMicrophone)) {
        return;
    }
    auto capture = std::make_unique<PulseAudioCapture>();
    const auto sink = [this](const QByteArray& pcm, int track) {
        if (pcm.isEmpty() || encoder == nullptr || !encoderStarted)
            return;
        encoder->submitAudio(pcm, track);
    };
    if (!capture->start(options.captureSystemAudio, options.captureMicrophone,
                        options.systemAudioGainDb, options.microphoneGainDb,
                        options.separateAudioTracks, sink)) {
        qWarning().noquote()
            << "Linux screen recording: no audio source could be captured; continuing silently";
        return;
    }
    audio = std::move(capture);
}

void LinuxScreenRecorder::Impl::stopAudio() {
    if (!audio)
        return;
    audio->stop();
    audio.reset();
}

void LinuxScreenRecorder::Impl::startWebcam() {
    if (webcam || !options.webcamEnabled || options.audioOnly)
        return;
    auto capture = createWebcamCapture();
    if (!capture)
        return;
    QString error;
    if (!capture->start(QString(), &error)) {
        qWarning().noquote() << "Linux screen recording: webcam unavailable:" << error;
        return;
    }
    webcam = std::move(capture);
}

void LinuxScreenRecorder::Impl::stopWebcam() {
    if (!webcam)
        return;
    webcam->stop();
    webcam.reset();
}

void LinuxScreenRecorder::Impl::startInputOverlay() {
    if (inputOverlay || options.audioOnly)
        return;
    if (!options.mouseClickEffects && !options.mouseTrailEffects &&
        !options.mouseHighlightEffects && !options.keyboardEffects) {
        return;
    }
    RecordingInputOverlay::Options overlayOptions;
    overlayOptions.mouseClicks = options.mouseClickEffects;
    overlayOptions.mouseTrail = options.mouseTrailEffects;
    overlayOptions.mouseHighlight = options.mouseHighlightEffects;
    overlayOptions.keyboard = options.keyboardEffects;
    overlayOptions.recordNumbers = options.recordNumberKeys;
    overlayOptions.recordLettersAndSymbols = options.recordLetterAndSymbolKeys;
    overlayOptions.recordControlKeys = options.recordControlKeys;
    overlayOptions.trailColor = options.mouseTrailColor;
    overlayOptions.clickColor = options.mouseClickColor;
    overlayOptions.highlightColor = options.mouseHighlightColor;
    overlayOptions.keyboardBackground = options.keyboardBackgroundColor;
    overlayOptions.keyboardForeground = options.keyboardForegroundColor;
    overlayOptions.trailDurationMs = options.mouseTrailDurationMs;
    overlayOptions.highlightRadius = options.mouseHighlightRadius;
    overlayOptions.keyboardSize = options.keyboardSize;
    auto overlay = std::make_unique<RecordingInputOverlay>(std::move(overlayOptions));
    QString error;
    if (!overlay->start(&error)) {
        qInfo().noquote() << "Linux screen recording: input effects unavailable:" << error;
    }
    inputOverlay = std::move(overlay);
}

void LinuxScreenRecorder::Impl::stopInputOverlay() {
    if (!inputOverlay)
        return;
    inputOverlay->stop();
    inputOverlay.reset();
}

void LinuxScreenRecorder::Impl::queueEncoderFinish() {
    if (finishQueued || encoder == nullptr)
        return;
    finishQueued = true;
    encoder->finish();
}

void LinuxScreenRecorder::Impl::reset() {
    frameTimer.stop();
    portalTimer.stop();
    clockTimer.stop();
    stopAudio();
    stopWebcam();
    stopInputOverlay();
    stopPortal();
    stopping = false;
    paused = false;
    pauseStartedUs = -1;
    pausedDurationUs = 0;
    capturePending = false;
    finishQueued = false;
    consecutiveFailures = 0;
}

// ---------------------------------------------------------------------------
// LinuxRecordingIndicator
// ---------------------------------------------------------------------------

LinuxRecordingIndicator::LinuxRecordingIndicator(QWidget* parent)
    : QWidget(parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                          Qt::WindowDoesNotAcceptFocus) {
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFixedSize(252, 46);
    const QString description =
        QCoreApplication::translate("ScreenshotToolPalette", "Stop recording");
    setToolTip(description);
    setAccessibleName(description);
}

void LinuxRecordingIndicator::setPaused(bool paused) {
    if (m_paused == paused)
        return;
    m_paused = paused;
    const QString description = QCoreApplication::translate(
        "ScreenshotToolPalette", paused ? "Resume recording" : "Pause recording");
    setAccessibleName(description);
    update();
}

void LinuxRecordingIndicator::setElapsed(qint64 milliseconds) {
    m_elapsedMilliseconds = qMax<qint64>(0, milliseconds);
    update();
}

void LinuxRecordingIndicator::placeOnScreen(QScreen* screen) {
    if (screen == nullptr)
        return;
    const QRect available = screen->geometry();
    const int x = available.center().x() - width() / 2;
    const int y = available.top() + 28;
    move(x, y);
    show();
    platform::linux::applyWindowKeepAbove(this, true);
    platform::linux::applyWindowPosition(this, QPoint(x, y));
}

void LinuxRecordingIndicator::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF background = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    painter.setPen(QPen(QColor(255, 255, 255, 32), 1.0));
    painter.setBrush(QColor(24, 24, 28, 238));
    painter.drawRoundedRect(background, 14.0, 14.0);

    const QPointF dotCenter(22.0, height() / 2.0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 69, 58));
    painter.drawEllipse(dotCenter, 6.0, 6.0);

    const qint64 totalSeconds = m_elapsedMilliseconds / 1000;
    const QString elapsed = QStringLiteral("%1:%2")
                                .arg(totalSeconds / 60, 2, 10, QLatin1Char('0'))
                                .arg(totalSeconds % 60, 2, 10, QLatin1Char('0'));
    painter.setPen(QColor(245, 245, 247));
    QFont textFont = font();
    textFont.setPointSizeF(11.0);
    textFont.setBold(true);
    painter.setFont(textFont);
    painter.drawText(QRect(38, 0, width() - 38 - 96, height()), Qt::AlignVCenter | Qt::AlignLeft,
                     elapsed);

    const QRectF pauseButton(width() - 84.0, (height() - 30.0) / 2.0, 30.0, 30.0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255, 38));
    painter.drawRoundedRect(pauseButton, 8.0, 8.0);
    painter.setBrush(QColor(245, 245, 247));
    if (m_paused) {
        QPainterPath play;
        play.moveTo(pauseButton.left() + 11.0, pauseButton.top() + 8.0);
        play.lineTo(pauseButton.left() + 11.0, pauseButton.bottom() - 8.0);
        play.lineTo(pauseButton.right() - 8.0, pauseButton.center().y());
        play.closeSubpath();
        painter.drawPath(play);
    } else {
        const QRectF leftBar(pauseButton.left() + 9.0, pauseButton.top() + 9.0, 4.0, 12.0);
        const QRectF rightBar(pauseButton.left() + 17.0, pauseButton.top() + 9.0, 4.0, 12.0);
        painter.drawRoundedRect(leftBar, 1.0, 1.0);
        painter.drawRoundedRect(rightBar, 1.0, 1.0);
    }

    const QRectF stopButton(width() - 44.0, (height() - 30.0) / 2.0, 30.0, 30.0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 69, 58));
    painter.drawRoundedRect(stopButton, 8.0, 8.0);
    painter.setBrush(QColor(255, 255, 255));
    const QRectF stopGlyph = stopButton.adjusted(10.0, 10.0, -10.0, -10.0);
    painter.drawRoundedRect(stopGlyph, 1.5, 1.5);
}

void LinuxRecordingIndicator::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && event->position().x() >= width() - 90.0 &&
        event->position().x() < width() - 48.0) {
        event->accept();
        emit pauseToggled();
        return;
    }
    const QRectF stopButton(width() - 48.0, 0.0, 48.0, height());
    if (event->button() == Qt::LeftButton && stopButton.contains(event->position())) {
        event->accept();
        emit stopRequested();
        return;
    }
    QWidget::mousePressEvent(event);
}

} // namespace snow_shot::presentation::recording
