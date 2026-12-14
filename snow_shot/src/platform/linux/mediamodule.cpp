// SPDX-License-Identifier: GPL-3.0-or-later
// Lazily loads libsnow_shot_media.so (FFmpeg: encoder/trim/webcam) and
// libsnow_shot_qr.so (OpenCV: QR/barcode recognition) the first time a feature
// needs them. The main executable no longer links these C++ implementations.
#include "snow_shot/media/mediamodule.h"

#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/diagnostics/ffmpegdiagnostics.h"
#include "snow_shot/presentation/recording/recordingtrimjob.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"
#include "snow_shot/presentation/recording/webcamcapture.h"
#include "snow_shot/presentation/screenshotqrrecognitionservice.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>

#include <mutex>

namespace snow_shot::media {
namespace {

using CreateEncoderFn = void* (*)(QObject*);
using CreateWebcamFn = void* (*)();
using CreateTrimJobFn = void* (*)(QObject*);
using TrimDurationFn = qint64 (*)(const char*);
using TrimHasStreamFn = int (*)(const char*);
using InstallDiagnosticsFn = void (*)(snow_shot::diagnostics::FfmpegLogSink);
using StopDiagnosticsFn = void (*)();
using CreateQrServiceFn = void* (*)(QObject*, const char*, int);

struct ModuleState {
    QLibrary library;
    bool tried = false;
    bool ok = false;
    QString error;

    CreateEncoderFn createEncoder = nullptr;
    CreateWebcamFn createWebcam = nullptr;
    CreateTrimJobFn createTrimJob = nullptr;
    TrimDurationFn trimDuration = nullptr;
    TrimHasStreamFn trimHasVideo = nullptr;
    TrimHasStreamFn trimHasAudio = nullptr;
    InstallDiagnosticsFn installDiagnostics = nullptr;
    StopDiagnosticsFn stopDiagnostics = nullptr;

    CreateQrServiceFn createQrService = nullptr;

    [[nodiscard]] bool mediaReady() const {
        return ok && createEncoder != nullptr && createWebcam != nullptr &&
               createTrimJob != nullptr && trimDuration != nullptr && trimHasVideo != nullptr &&
               trimHasAudio != nullptr;
    }
};

void forwardFfmpegLog(const char* message) {
    if (message == nullptr)
        return;
    snow_shot::diagnostics::DiagnosticsService::instance().record(
        QtCriticalMsg, QStringLiteral("snow_shot.ffmpeg"), QStringLiteral("ffmpeg.error"),
        QString::fromUtf8(message));
}

std::mutex g_mutex;
ModuleState g_media;
ModuleState g_qr;
Factories g_factories;

QStringList libraryCandidates(const QString& baseName) {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList candidates;
    const auto appendDirectory = [&candidates, &baseName](const QDir& directory) {
        if (!directory.exists())
            return;
        const QString direct = directory.filePath(baseName);
        if (QFileInfo::exists(direct))
            candidates.append(direct);
    };
    appendDirectory(QDir(appDir));
    const QDir libDir(appDir + QStringLiteral("/../lib"));
    appendDirectory(libDir);
    // Debian multiarch installs into lib/<triplet>/.
    for (const QString& entry : libDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        appendDirectory(QDir(libDir.filePath(entry)));
    }
    return candidates;
}

void resolveMediaSymbols(ModuleState& state) {
    state.createEncoder =
        reinterpret_cast<CreateEncoderFn>(state.library.resolve("snow_shot_media_create_encoder"));
    state.createWebcam =
        reinterpret_cast<CreateWebcamFn>(state.library.resolve("snow_shot_media_create_webcam"));
    state.createTrimJob =
        reinterpret_cast<CreateTrimJobFn>(state.library.resolve("snow_shot_media_create_trim_job"));
    state.trimDuration =
        reinterpret_cast<TrimDurationFn>(state.library.resolve("snow_shot_media_trim_duration_ms"));
    state.trimHasVideo =
        reinterpret_cast<TrimHasStreamFn>(state.library.resolve("snow_shot_media_trim_has_video"));
    state.trimHasAudio =
        reinterpret_cast<TrimHasStreamFn>(state.library.resolve("snow_shot_media_trim_has_audio"));
    state.installDiagnostics = reinterpret_cast<InstallDiagnosticsFn>(
        state.library.resolve("snow_shot_media_install_ffmpeg_diagnostics"));
    state.stopDiagnostics = reinterpret_cast<StopDiagnosticsFn>(
        state.library.resolve("snow_shot_media_stop_ffmpeg_diagnostics"));
}

bool loadModule(ModuleState& state, const QString& baseName, const QString& displayName,
                QString* error) {
    if (state.ok)
        return true;
    if (state.tried) {
        if (error != nullptr)
            *error = state.error;
        return false;
    }
    state.tried = true;

    // Keep the module mapped until process exit: its Qt and media globals must
    // not be torn down while factory-created objects are still alive.
    state.library.setLoadHints(QLibrary::PreventUnloadHint);
    QStringList errors;
    const QStringList candidates = libraryCandidates(baseName);
    for (const QString& candidate : candidates) {
        state.library.setFileName(candidate);
        if (state.library.load()) {
            state.ok = true;
            break;
        }
        errors.append(QStringLiteral("%1: %2").arg(candidate, state.library.errorString()));
    }
    if (!state.ok) {
        // Fall back to the dynamic linker's search path (LD_LIBRARY_PATH,
        // ld.so cache) for unusual packaging layouts.
        state.library.setFileName(baseName);
        state.ok = state.library.load();
        if (!state.ok)
            errors.append(QStringLiteral("%1: %2").arg(baseName, state.library.errorString()));
    }
    if (!state.ok) {
        state.error = QStringLiteral("Could not load %1 (%2)")
                          .arg(displayName, errors.isEmpty() ? QStringLiteral("not installed")
                                                             : errors.join(QStringLiteral("; ")));
        qWarning().noquote() << state.error;
        if (error != nullptr)
            *error = state.error;
        return false;
    }
    return true;
}

bool ensureMediaLoaded(QString* error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_media.ok)
        return true;
    if (!loadModule(g_media, QStringLiteral("libsnow_shot_media.so"),
                    QStringLiteral("the Linux media module"), error))
        return false;
    resolveMediaSymbols(g_media);
    if (!g_media.mediaReady()) {
        g_media.ok = false;
        g_media.error = QStringLiteral("The Linux media module is missing symbols");
        qWarning().noquote() << g_media.error;
        if (error != nullptr)
            *error = g_media.error;
        return false;
    }
    // FFmpeg is now in the process: wire its log callback into the app's
    // diagnostics service. The module cannot link that service itself without
    // creating a second singleton.
    if (g_media.installDiagnostics != nullptr)
        g_media.installDiagnostics(&forwardFfmpegLog);
    return true;
}

bool ensureQrLoaded(QString* error) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_qr.ok)
        return true;
    if (!loadModule(g_qr, QStringLiteral("libsnow_shot_qr.so"),
                    QStringLiteral("the barcode recognition module"), error))
        return false;
    g_qr.createQrService =
        reinterpret_cast<CreateQrServiceFn>(g_qr.library.resolve("snow_shot_qr_create_service"));
    if (g_qr.createQrService == nullptr) {
        g_qr.ok = false;
        g_qr.error = QStringLiteral("The barcode recognition module is missing symbols");
        qWarning().noquote() << g_qr.error;
        if (error != nullptr)
            *error = g_qr.error;
        return false;
    }
    return true;
}

} // namespace

void setFactoriesForTesting(Factories factories) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_factories = std::move(factories);
}

void installFfmpegDiagnostics() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_media.ok && g_media.installDiagnostics != nullptr)
        g_media.installDiagnostics(&forwardFfmpegLog);
}

void stopFfmpegDiagnostics() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_media.ok && g_media.stopDiagnostics != nullptr)
        g_media.stopDiagnostics();
}

} // namespace snow_shot::media

namespace snow_shot::presentation::recording {

std::unique_ptr<ScreenRecordingEncoder> createScreenRecordingEncoder(QObject* callbackContext) {
    {
        std::lock_guard<std::mutex> lock(media::g_mutex);
        if (media::g_factories.encoder)
            return media::g_factories.encoder(callbackContext);
    }
    if (!media::ensureMediaLoaded(nullptr))
        return nullptr;
    std::lock_guard<std::mutex> lock(media::g_mutex);
    if (media::g_media.createEncoder == nullptr)
        return nullptr;
    return std::unique_ptr<ScreenRecordingEncoder>(
        static_cast<ScreenRecordingEncoder*>(media::g_media.createEncoder(callbackContext)));
}

std::unique_ptr<WebcamCapture> createWebcamCapture() {
    {
        std::lock_guard<std::mutex> lock(media::g_mutex);
        if (media::g_factories.webcam)
            return media::g_factories.webcam();
    }
    if (!media::ensureMediaLoaded(nullptr))
        return nullptr;
    std::lock_guard<std::mutex> lock(media::g_mutex);
    if (media::g_media.createWebcam == nullptr)
        return nullptr;
    return std::unique_ptr<WebcamCapture>(
        static_cast<WebcamCapture*>(media::g_media.createWebcam()));
}

std::unique_ptr<RecordingTrimJob> createRecordingTrimJob(QObject* callbackContext) {
    {
        std::lock_guard<std::mutex> lock(media::g_mutex);
        if (media::g_factories.trimJob)
            return media::g_factories.trimJob(callbackContext);
    }
    if (!media::ensureMediaLoaded(nullptr))
        return nullptr;
    std::lock_guard<std::mutex> lock(media::g_mutex);
    if (media::g_media.createTrimJob == nullptr)
        return nullptr;
    return std::unique_ptr<RecordingTrimJob>(
        static_cast<RecordingTrimJob*>(media::g_media.createTrimJob(callbackContext)));
}

qint64 recordingTrimDurationMs(const QString& path) {
    {
        std::lock_guard<std::mutex> lock(media::g_mutex);
        if (media::g_factories.trimDurationMs)
            return media::g_factories.trimDurationMs(path);
    }
    if (!media::ensureMediaLoaded(nullptr))
        return -1;
    return media::g_media.trimDuration(path.toUtf8().constData());
}

bool recordingTrimHasVideoStream(const QString& path) {
    {
        std::lock_guard<std::mutex> lock(media::g_mutex);
        if (media::g_factories.trimHasVideoStream)
            return media::g_factories.trimHasVideoStream(path);
    }
    if (!media::ensureMediaLoaded(nullptr))
        return false;
    return media::g_media.trimHasVideo(path.toUtf8().constData()) != 0;
}

bool recordingTrimHasAudioStream(const QString& path) {
    {
        std::lock_guard<std::mutex> lock(media::g_mutex);
        if (media::g_factories.trimHasAudioStream)
            return media::g_factories.trimHasAudioStream(path);
    }
    if (!media::ensureMediaLoaded(nullptr))
        return false;
    return media::g_media.trimHasAudio(path.toUtf8().constData()) != 0;
}

} // namespace snow_shot::presentation::recording

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
std::unique_ptr<ScreenshotQrRecognitionPort>
createScreenshotQrRecognitionService(QObject* parent, const QString& modelsDirectory,
                                     int idleTimeoutMilliseconds) {
    {
        std::lock_guard<std::mutex> lock(snow_shot::media::g_mutex);
        if (snow_shot::media::g_factories.qrRecognition) {
            return snow_shot::media::g_factories.qrRecognition(parent, modelsDirectory,
                                                               idleTimeoutMilliseconds);
        }
    }
    if (!snow_shot::media::ensureQrLoaded(nullptr))
        return nullptr;
    std::lock_guard<std::mutex> lock(snow_shot::media::g_mutex);
    if (snow_shot::media::g_qr.createQrService == nullptr)
        return nullptr;
    const QByteArray models = modelsDirectory.toUtf8();
    return std::unique_ptr<ScreenshotQrRecognitionPort>(
        static_cast<ScreenshotQrRecognitionPort*>(snow_shot::media::g_qr.createQrService(
            parent, models.constData(), idleTimeoutMilliseconds)));
}
#endif
