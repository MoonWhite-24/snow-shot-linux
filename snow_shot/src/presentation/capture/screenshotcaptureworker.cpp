#include "snow_shot/presentation/capture/nativecapturefailure.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "screenshotcaptureworker.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "captureframeimage.h"
#include "captureframegeometry.h"

#include "screenshotcaptureperfinstrumentation.h"
#include "portalimagesplit_p.h"
#include "snow_shot/presentation/screenshotcapturecoordinator.h"
#include "snow_shot/presentation/capture/screenshotcapturepolicy.h"
#include "snow_shot/storage/settingsadapters.h"

#include "snow_capture.h"

#ifdef Q_OS_LINUX
#include "snow_shot/platform/linux/kwinscreenshotbackend.h"
#include "snow_shot/platform/linux/portalscreenshot.h"
#include "snow_shot/platform/linux/x11screenshot.h"
#include "snow_shot/presentation/screenshotgeometry.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QThread>
#endif

#include <QDebug>
#include <QImage>
#include <QMetaObject>
#include <QStringList>

#include <limits>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
using snow_shot::presentation::capture::imageFromFrameLease;
using snow_shot::presentation::capture::validFrameInfo;

ScreenshotCaptureBackend backendFromNative(std::uint8_t backend) {
    switch (backend) {
    case SNOW_CAPTURE_BACKEND_DXGI:
        return ScreenshotCaptureBackend::Dxgi;
    case SNOW_CAPTURE_BACKEND_WGC:
        return ScreenshotCaptureBackend::WindowsGraphicsCapture;
    case SNOW_CAPTURE_BACKEND_SCREEN_CAPTURE_KIT:
        return ScreenshotCaptureBackend::ScreenCaptureKit;
    case SNOW_CAPTURE_BACKEND_GDI:
        return ScreenshotCaptureBackend::Gdi;
    default:
        return ScreenshotCaptureBackend::Auto;
    }
}

} // namespace

ScreenshotCaptureWorker::~ScreenshotCaptureWorker() {
    if (m_session != nullptr) {
        snow_capture_desktop_session_destroy(m_session);
        m_session = nullptr;
    }
#ifdef Q_OS_LINUX
    delete m_kwinBackend;
    m_kwinBackend = nullptr;
#endif
}

void ScreenshotCaptureWorker::prepare(quint64 requestId,
                                      const QPointer<ScreenshotCaptureCoordinator>& coordinator) {
#ifdef Q_OS_LINUX
    // KWin ScreenShot2 is stateless: there is no persistent session to warm up.
    postPrepared(requestId, coordinator, true);
#else
    const bool ok = prepareSessionIfNeeded();
    postPrepared(requestId, coordinator, ok);
#endif
}

bool ScreenshotCaptureWorker::applyLayoutRevision(quint64 revision, bool forCapture) {
#ifdef Q_OS_WIN
    const bool ok = (forCapture ? snow_capture_desktop_session_refresh_layout_for_capture(m_session)
                                : snow_capture_desktop_session_recover(m_session)) != 0;
    if (!ok)
        snow_capture_desktop_session_destroy(std::exchange(m_session, nullptr));
#else
    Q_UNUSED(forCapture);
    const bool ok = snow_capture_desktop_session_refresh_layout(m_session) != 0;
#endif
    if (ok)
        m_layoutRevision = revision;
    return ok;
}

void ScreenshotCaptureWorker::refreshLayout(
    quint64 requestId, const QPointer<ScreenshotCaptureCoordinator>& coordinator) {
#ifdef Q_OS_LINUX
    // Screen geometry is re-read from QGuiApplication for every capture.
    const bool ok = true;
#else
    const bool ok = ensureSession() && applyLayoutRevision(requestId);
#endif
    if (!coordinator.isNull()) {
        QMetaObject::invokeMethod(
            coordinator, snow_shot::runtime::trackRuntimeWork([coordinator, requestId, ok]() {
                if (!coordinator.isNull()) {
                    emit coordinator->layoutRefreshed(requestId, ok);
                }
            }),
            Qt::QueuedConnection);
    }
}

void ScreenshotCaptureWorker::capture(const ScreenshotCaptureRequest& request,
                                      const QPointer<ScreenshotCaptureCoordinator>& coordinator,
                                      SnowCaptureCancellationToken* cancellationToken) {
#ifdef Q_OS_LINUX
    Q_UNUSED(cancellationToken);
    captureWithKWin(request, coordinator);
    return;
#endif
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.worker_entry");
    ScreenshotCaptureResult captureResult;
    captureResult.requestId = request.requestId;
    captureResult.layoutRevision = request.layoutRevision;
    captureResult.purpose = request.purpose;
    if (!ensureSession(request.excludedWindowIds)) {
        captureResult.failure =
            snow_shot::lastCaptureFailure("Failed to create desktop capture session");
        postCaptureResult(coordinator, std::move(captureResult));
        return;
    }
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.session_ready");
    const bool revisionChanged = request.layoutRevision != m_layoutRevision;
    if (revisionChanged && !applyLayoutRevision(request.layoutRevision, true)) {
        captureResult.failure = snow_shot::lastCaptureFailure("Failed to snapshot desktop layout");
        postCaptureResult(coordinator, std::move(captureResult));
        return;
    }

    std::unique_ptr<SnowCaptureDesktopLayout, decltype(&snow_capture_desktop_layout_destroy)>
        layout(nullptr, snow_capture_desktop_layout_destroy);
    if (request.purpose == ScreenshotCapturePurpose::Initial) {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("capture.layout_snapshot");
        layout.reset(snow_capture_desktop_session_layout_snapshot(m_session, 0));
        if (!layout) {
            captureResult.failure =
                snow_shot::lastCaptureFailure("Failed to snapshot desktop layout");
            postCaptureResult(coordinator, std::move(captureResult));
            return;
        }
        ScreenshotCaptureLayout prepared;
        prepared.requestId = request.requestId;
        prepared.generation = request.requestId;
        const size_t displayCount = snow_capture_desktop_layout_count(layout.get());
        bool validLayout = displayCount > 0 && displayCount <= 128;
        for (size_t i = 0; validLayout && i < displayCount; ++i) {
            SnowCaptureDisplayDescriptor d{};
            d.version = 1;
            d.struct_size = sizeof(d);
            if (!snow_capture_desktop_layout_display(layout.get(), i, &d) || !std::isfinite(d.x) ||
                !std::isfinite(d.y) || !std::isfinite(d.width) || !std::isfinite(d.height) ||
                !std::isfinite(d.backing_scale) || d.backing_scale <= 0 || d.coordinate_space > 1 ||
                d.width < 1 || d.height < 1 || d.width > std::numeric_limits<int>::max() ||
                d.height > std::numeric_limits<int>::max() ||
                d.x < std::numeric_limits<int>::min() || d.y < std::numeric_limits<int>::min() ||
                d.x + std::max(d.width, static_cast<double>(d.pixel_width)) >
                    std::numeric_limits<int>::max() ||
                d.y + std::max(d.height, static_cast<double>(d.pixel_height)) >
                    std::numeric_limits<int>::max() ||
                d.pixel_width == 0 || d.pixel_height == 0 ||
                d.pixel_width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
                d.pixel_height > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
                validLayout = false;
                break;
            }
            CapturedDisplayModel display;
            display.stableId = QString::fromUtf8(d.stable_id);
            display.name = QString::fromUtf8(d.name);
            display.nativeDisplayId = d.display_id;
            display.physicalRect = QRect(qRound(d.x), qRound(d.y), static_cast<int>(d.pixel_width),
                                         static_cast<int>(d.pixel_height));
            display.canvasUsesPoints = d.coordinate_space == 1;
            if (display.canvasUsesPoints) {
                display.capturedLogicalRect =
                    QRect(qRound(d.x), qRound(d.y), qRound(d.width), qRound(d.height));
                display.backingScale = d.backing_scale;
            }
            display.primary = d.is_primary != 0;
            display.active = true;
            prepared.displays.push_back(std::move(display));
        }
        if (!validLayout) {
            captureResult.failure = QStringLiteral("Invalid desktop layout snapshot");
            postCaptureResult(coordinator, std::move(captureResult));
            return;
        }
        SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.layout_ready");
        QMetaObject::invokeMethod(
            coordinator,
            snow_shot::runtime::trackRuntimeWork([coordinator, prepared = std::move(prepared)]() {
                if (coordinator)
                    emit coordinator->layoutReady(prepared);
            }),
            Qt::QueuedConnection);
    }

    SnowCaptureScreenshotRequest nativeRequest{};
    nativeRequest.version = SNOW_CAPTURE_SCREENSHOT_REQUEST_VERSION;
    nativeRequest.struct_size = sizeof(nativeRequest);
    if (request.purpose == ScreenshotCapturePurpose::Recapture && !revisionChanged)
        nativeRequest.flags = SNOW_CAPTURE_SCREENSHOT_REQUEST_REFRESH_LAYOUT;
    if (request.restoreOriginalScreenColors) {
        nativeRequest.flags |= SNOW_CAPTURE_SCREENSHOT_REQUEST_RESTORE_ORIGINAL_COLORS;
    }
    nativeRequest.cancellation_token = cancellationToken;

    if (request.beforeAcquisition)
        request.beforeAcquisition();
    SnowCaptureScreenshotResult* nativeResult = nullptr;
    {
        SNOW_SHOT_CAPTURE_PERF_SCOPE("capture.native_ffi");
        nativeResult = layout ? snow_capture_desktop_session_capture_with_layout(
                                    m_session, &nativeRequest, layout.get())
                              : snow_capture_desktop_session_capture(m_session, &nativeRequest);
    }
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.native_returned");
    if (nativeResult == nullptr) {
        captureResult.failure = snow_shot::lastCaptureFailure("Screenshot capture failed");
        if (captureResult.failure.firstFrameTimeout()) {
            postCaptureResult(coordinator, std::move(captureResult));
            return;
        }
        std::unique_ptr<SnowCaptureDesktopSession, decltype(&snow_capture_desktop_session_destroy)>
            retiredSession(nullptr, snow_capture_desktop_session_destroy);
        if (snow_capture_desktop_session_reset_to_prepared(m_session) == 0) {
            qWarning("Failed to reset desktop capture session: %s",
                     qPrintable(snow_shot::lastCaptureFailure("Unknown reset error").detail));
            // A worker can retain its initialization error until the session is recreated.
            retiredSession.reset(std::exchange(m_session, nullptr));
        }
        // Post the failure before teardown can block on the monitor workers.
        postCaptureResult(coordinator, std::move(captureResult));
        return;
    }

    const size_t count = snow_capture_screenshot_result_display_count(nativeResult);
    captureResult.displays.reserve(static_cast<int>(count));
    bool valid = count != 0;
    for (size_t index = 0; index < count; ++index) {
        SnowCaptureFrameInfo info{};
        if (snow_capture_screenshot_result_display_info(nativeResult, index, &info) == 0 ||
            !validFrameInfo(info)) {
            valid = false;
            break;
        }

        SnowCaptureFrameLease* lease =
            snow_capture_screenshot_result_display_retain(nativeResult, index);
        QImage image = imageFromFrameLease(
            lease, info.rgba_bytes, info.rgba_len, info.width, info.height, info.stride_bytes,
            info.pixel_format, snow_shot::presentation::capture::FrameAlphaMode::Opaque);
        if (image.isNull()) {
            valid = false;
            break;
        }

        CapturedDisplayModel display;
        display.stableId = QString::fromUtf8(info.stable_id != nullptr ? info.stable_id : "");
        display.name = QString::fromUtf8(info.name != nullptr ? info.name : "");
        display.physicalRect =
            QRect(info.x, info.y, static_cast<int>(info.width), static_cast<int>(info.height));
#ifdef Q_OS_MACOS
        SnowCaptureFrameGeometry geometry{};
        geometry.version = SNOW_CAPTURE_FRAME_GEOMETRY_VERSION;
        geometry.struct_size = sizeof(geometry);
        if (!snow_capture_screenshot_result_display_geometry(nativeResult, index, &geometry)) {
            valid = false;
            break;
        }
        const auto logicalRect = snow_shot::presentation::capture::logicalFrameRect(geometry);
        if (!logicalRect || geometry.display_id == 0) {
            valid = false;
            break;
        }
        display.capturedLogicalRect = *logicalRect;
        display.physicalRect.moveTopLeft(display.capturedLogicalRect.topLeft());
        display.nativeDisplayId = geometry.display_id;
        display.backingScale = geometry.backing_scale;
        display.canvasUsesPoints = true;
#endif
        display.canvasRect = display.physicalRect;
        display.image = std::move(image);
        if (request.captureCursor && request.cursorSnapshot) {
            SnowCaptureFrameInfo patchInfo{};
            SnowCaptureFrameLease* patchLease = nullptr;
            if (snow_capture_screenshot_result_cursor_patch(
                    nativeResult, request.cursorSnapshot.get(), index, &patchInfo, &patchLease) &&
                patchLease != nullptr) {
                display.cursorPatch = imageFromFrameLease(
                    patchLease, patchInfo.rgba_bytes, patchInfo.rgba_len, patchInfo.width,
                    patchInfo.height, patchInfo.stride_bytes, patchInfo.pixel_format,
                    snow_shot::presentation::capture::FrameAlphaMode::Opaque);
                display.cursorPixelRect =
                    QRect(patchInfo.x, patchInfo.y, static_cast<int>(patchInfo.width),
                          static_cast<int>(patchInfo.height));
                captureResult.cursorAvailable |= !display.cursorPatch.isNull();
            }
        }
        display.active = true;
        display.backend = backendFromNative(info.backend_kind);
        captureResult.displays.push_back(std::move(display));
    }

    if (!valid && !captureResult.failure.failed()) {
        captureResult.failure =
            snow_shot::lastCaptureFailure("Screenshot capture returned invalid data");
    }
    if (!valid) {
        captureResult.displays.clear();
    }
    captureResult.succeeded = valid;
    snow_capture_screenshot_result_destroy(nativeResult);
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.frames_wrapped");
    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.result_posted");
    postCaptureResult(coordinator, std::move(captureResult));
}

#ifdef Q_OS_LINUX
void ScreenshotCaptureWorker::captureWithKWin(
    const ScreenshotCaptureRequest& request,
    const QPointer<ScreenshotCaptureCoordinator>& coordinator) {
    using snow_shot::platform::linux::KWinCaptureMode;
    using snow_shot::platform::linux::KWinCaptureRequest;
    using snow_shot::platform::linux::KWinCaptureResult;

    SNOW_SHOT_CAPTURE_PERF_MILESTONE("capture.worker_entry");

    ScreenshotCaptureResult captureResult;
    captureResult.requestId = request.requestId;
    captureResult.layoutRevision = request.layoutRevision;
    captureResult.purpose = request.purpose;

    // QScreen is a GUI-thread object. Read the layout on the main thread so the
    // logical geometry matches what the workflow snapshotted there.
    struct ScreenSnapshot {
        QString name;
        QRect logicalRect;
        qreal devicePixelRatio = 1.0;
        bool primary = false;
    };
    QVector<ScreenSnapshot> screens;
    const auto fillScreens = [&screens] {
        QScreen* primary = QGuiApplication::primaryScreen();
        for (QScreen* screen : QGuiApplication::screens()) {
            if (screen == nullptr)
                continue;
            screens.push_back(ScreenSnapshot{screen->name(), screen->geometry(),
                                             screen->devicePixelRatio(), screen == primary});
        }
    };
    if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
        fillScreens();
    } else {
        QMetaObject::invokeMethod(QCoreApplication::instance(), fillScreens,
                                  Qt::BlockingQueuedConnection);
    }
    if (screens.isEmpty()) {
        captureResult.failure = QStringLiteral("No screens available");
        postCaptureResult(coordinator, std::move(captureResult));
        return;
    }

    if (m_kwinBackend == nullptr)
        m_kwinBackend = new snow_shot::platform::linux::KWinScreenshotBackend;

    // Capture every output separately. KWin's workspace grab is a single image
    // with one scale metadata value, which cannot represent mixed-DPI desktops;
    // per-output grabs carry the correct pixel extent and scale for each screen.
    struct ScreenCaptures {
        QVector<ScreenSnapshot> screens;
        QVector<QImage> images;
        QVector<qreal> scales;
        QVector<QString> errors;
        ScreenshotCaptureResult result;
        int remaining = 0;
    };
    auto captures = std::make_shared<ScreenCaptures>();
    captures->screens = std::move(screens);
    captures->result = std::move(captureResult);
    captures->images.resize(captures->screens.size());
    captures->scales.resize(captures->screens.size());
    captures->errors.resize(captures->screens.size());
    captures->remaining = captures->screens.size();

    const QPointer<ScreenshotCaptureWorker> self(this);
    const bool kwinAvailable = snow_shot::platform::linux::KWinScreenshotBackend::available();
    const auto finishCaptures = [self, coordinator, captures,
                                 request](ScreenshotCaptureBackend backend) {
        if (self.isNull())
            return;
        QStringList failures;
        for (const QString& error : std::as_const(captures->errors)) {
            if (!error.isEmpty())
                failures.append(error);
        }
        if (!failures.isEmpty()) {
            captures->result.failure = failures.join(QStringLiteral("; "));
            self->postCaptureResult(coordinator, std::move(captures->result));
            return;
        }

        const auto makeDisplay = [&](const ScreenSnapshot& screen, qsizetype slot,
                                     const QSize& pixelSize) {
            CapturedDisplayModel display;
            display.stableId = screen.name;
            display.name = screen.name;
            display.logicalRect = screen.logicalRect;
            display.capturedLogicalRect = screen.logicalRect;
            display.physicalRect = QRect(screen.logicalRect.topLeft(), pixelSize);
            display.backingScale = captures->scales.at(slot);
            display.logicalToPhysicalScale = captures->scales.at(slot);
            // Wayland input arrives in Qt logical coordinates, so the canvas
            // is the logical desktop and captured pixels are mapped with the
            // backend scale (macOS points model).
            display.canvasUsesPoints = true;
            display.primary = screen.primary;
            display.active = true;
            display.backend = backend;
            return display;
        };

        if (request.purpose == ScreenshotCapturePurpose::Initial) {
            ScreenshotCaptureLayout prepared;
            prepared.requestId = request.requestId;
            prepared.generation = request.requestId;
            for (qsizetype slot = 0; slot < captures->screens.size(); ++slot) {
                prepared.displays.push_back(makeDisplay(captures->screens.at(slot), slot,
                                                        captures->images.at(slot).size()));
            }
            if (!coordinator.isNull()) {
                QMetaObject::invokeMethod(coordinator,
                                          snow_shot::runtime::trackRuntimeWork(
                                              [coordinator, prepared = std::move(prepared)]() {
                                                  if (coordinator)
                                                      emit coordinator->layoutReady(prepared);
                                              }),
                                          Qt::QueuedConnection);
            }
        }

        for (qsizetype slot = 0; slot < captures->screens.size(); ++slot) {
            captures->result.displays.push_back(
                makeDisplay(captures->screens.at(slot), slot, captures->images.at(slot).size()));
            captures->result.displays.back().image = captures->images.at(slot);
        }
        captures->result.succeeded = !captures->result.displays.isEmpty();
        self->postCaptureResult(coordinator, std::move(captures->result));
    };

    if (!kwinAvailable) {
        // No KWin ScreenShot2 (GNOME, wlroots portals, plain X11, ...): take one
        // desktop image through the standard Screenshot portal, or the X11 root
        // window on Xfce/i3-style sessions, then split it back into per-output
        // images so the per-display overlay model stays intact.
        QImage desktopImage;
        QString captureError;
        ScreenshotCaptureBackend desktopBackend = ScreenshotCaptureBackend::PortalScreenshot;
        const auto portalCapabilities =
            snow_shot::platform::linux::PortalScreenshot::capabilities();
        if (portalCapabilities.available) {
            const auto captured = snow_shot::platform::linux::PortalScreenshot::capture(false);
            if (captured.ok()) {
                desktopImage = captured.image;
            } else {
                captureError = captured.error;
            }
        }
        if (desktopImage.isNull() &&
            snow_shot::platform::linux::X11Screenshot::available()) {
            const auto captured = snow_shot::platform::linux::X11Screenshot::captureRoot();
            if (captured.ok()) {
                desktopImage = captured.image;
                desktopBackend = ScreenshotCaptureBackend::X11Screen;
            } else if (captureError.isEmpty()) {
                captureError = captured.error;
            }
        }
        if (desktopImage.isNull()) {
            captures->result.failure =
                captureError.isEmpty()
                    ? QStringLiteral("No supported screen capture backend is available")
                    : captureError;
            self->postCaptureResult(coordinator, std::move(captures->result));
            return;
        }
        QRect desktopRect;
        for (const ScreenSnapshot& screen : std::as_const(captures->screens))
            desktopRect = desktopRect.united(screen.logicalRect);
        if (desktopRect.isEmpty()) {
            captures->result.failure = QStringLiteral("The captured desktop layout is empty");
            self->postCaptureResult(coordinator, std::move(captures->result));
            return;
        }
        // The compositor (portal) or X server returns the desktop image in
        // physical pixels (logical size on scale-1 desktops); map the Qt logical
        // layout onto it proportionally. On desktops that render every output at
        // a uniform scale this is exact.
        for (qsizetype index = 0; index < captures->screens.size(); ++index) {
            const ScreenSnapshot& screen = captures->screens.at(index);
            const QRect pixelRect = snow_shot::presentation::portalImageRect(
                desktopRect, desktopImage.size(), screen.logicalRect);
            if (pixelRect.isEmpty() || screen.logicalRect.width() <= 0) {
                captures->errors[index] =
                    QStringLiteral("%1: the captured image does not cover this display")
                        .arg(screen.name);
                continue;
            }
            captures->images[index] = desktopImage.copy(pixelRect);
            captures->scales[index] =
                snow_shot::presentation::portalImageScale(pixelRect, screen.logicalRect.width());
        }
        finishCaptures(desktopBackend);
        return;
    }

    for (qsizetype index = 0; index < captures->screens.size(); ++index) {
        KWinCaptureRequest kwinRequest;
        kwinRequest.mode = KWinCaptureMode::Screen;
        kwinRequest.target = captures->screens.at(index).name;
        kwinRequest.includeCursor = request.captureCursor;
        kwinRequest.nativeResolution = true;
        m_kwinBackend->capture(kwinRequest, [self, captures, index,
                                             finishCaptures](KWinCaptureResult kwinResult) mutable {
            if (self.isNull())
                return;
            if (!kwinResult.ok()) {
                captures->errors[index] = QStringLiteral("%1: %2").arg(
                    captures->screens.at(index).name, kwinResult.error.isEmpty()
                                                          ? QStringLiteral("capture failed")
                                                          : kwinResult.error);
            } else {
                captures->images[index] = kwinResult.image;
                // KWin reports the real output scale (for example 1.25) while Qt
                // can report an integer buffer ratio (for example 2.0).
                captures->scales[index] =
                    kwinResult.devicePixelRatio > 0.0 ? kwinResult.devicePixelRatio : 1.0;
            }
            if (--captures->remaining > 0)
                return;
            finishCaptures(ScreenshotCaptureBackend::KWinScreenShot2);
        });
    }
}
#endif

bool ScreenshotCaptureWorker::ensureSession(const QVector<std::uint32_t>& excludedWindowIds) {
    const QString apiMode = snow_shot::storage::ScreenshotSettings().apiMode();
    const auto requested = snow_shot::presentation::capture::screenshotApiModeFromValue(
        apiMode.toLatin1().constData());
    const auto backend =
        snow_shot::presentation::capture::nativeBackendForNormalScreenshot(requested);
    if (m_session != nullptr && m_sessionBackend == backend &&
        m_sessionExcludedWindowIds == excludedWindowIds) {
        return true;
    }

    // Reuse the session while its requested policy and exclusions stay the same. Native Auto
    // can update its preferred backend as the display configuration changes.
    m_layoutRevision = 0;
    if (m_session != nullptr) {
        snow_capture_desktop_session_destroy(m_session);
        m_session = nullptr;
    }

    SnowCaptureDesktopSessionConfig config{};
    config.capture_retry_count = 1;
    config.capture_backend = backend;
    config.exclusions.windows = excludedWindowIds.constData();
    config.exclusions.window_count = static_cast<size_t>(excludedWindowIds.size());
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    // ScreenCaptureKit and the Windows desktop path both produce BGRA natively.
    config.pixel_format = SNOW_CAPTURE_PIXEL_FORMAT_BGRA8;
#endif
    m_session = snow_capture_desktop_session_create(&config);
    if (m_session == nullptr) {
        qWarning("Failed to create desktop capture session: %s", snow_capture_last_error_message());
        return false;
    }
    m_sessionBackend = backend;
    m_sessionExcludedWindowIds = excludedWindowIds;
    snow_shot::diagnostics::logEvent(
        QStringLiteral("snow_shot.capture"), QStringLiteral("capture.backend_ready"),
        {{QStringLiteral("backend"), static_cast<int>(backend)},
         {QStringLiteral("count"), static_cast<qint64>(config.capture_retry_count)}});
    return true;
}

bool ScreenshotCaptureWorker::sessionPrepared() const {
    if (m_session == nullptr) {
        return false;
    }

    SnowCaptureDesktopSessionState state{};
    if (snow_capture_desktop_session_state(m_session, &state) == 0) {
        return false;
    }
    return state.prepared != 0;
}

bool ScreenshotCaptureWorker::prepareSessionIfNeeded() {
    if (!ensureSession()) {
        return false;
    }
    if (sessionPrepared()) {
        return true;
    }
    if (snow_capture_desktop_session_prepare(m_session) != 0) {
        return true;
    }
    qWarning("Failed to prepare desktop capture session: %s",
             qPrintable(snow_shot::lastCaptureFailure("Unknown preparation error").detail));
    snow_capture_desktop_session_destroy(std::exchange(m_session, nullptr));
    return false;
}

void ScreenshotCaptureWorker::postPrepared(
    quint64 requestId, const QPointer<ScreenshotCaptureCoordinator>& coordinator, bool ok) {
    if (coordinator.isNull()) {
        return;
    }

    QMetaObject::invokeMethod(coordinator,
                              snow_shot::runtime::trackRuntimeWork([coordinator, requestId, ok]() {
                                  if (!coordinator.isNull()) {
                                      emit coordinator->prepared(requestId, ok);
                                  }
                              }),
                              Qt::QueuedConnection);
}

void ScreenshotCaptureWorker::postCaptureResult(
    const QPointer<ScreenshotCaptureCoordinator>& coordinator, ScreenshotCaptureResult result) {
    QJsonObject fields{{QStringLiteral("operation"), QString::number(result.requestId)},
                       {QStringLiteral("count"), result.displays.size()},
                       {QStringLiteral("outcome"), result.succeeded ? QStringLiteral("succeeded")
                                                   : coordinator.isNull()
                                                       ? QStringLiteral("cancelled")
                                                       : QStringLiteral("failed")}};
    if (result.succeeded) {
        QStringList displayBackends;
        displayBackends.reserve(result.displays.size());
        for (const auto& display : result.displays) {
            displayBackends.append(QString::number(static_cast<int>(display.backend)));
        }
        // Structured diagnostics store scalar fields. Keep the backend codes in display order.
        fields.insert(QStringLiteral("display_backends"), displayBackends.join(u','));
        fields.insert(QStringLiteral("preferred_backend"), static_cast<int>(m_sessionBackend));
    }
    snow_shot::diagnostics::logEvent(
        QStringLiteral("snow_shot.capture"), QStringLiteral("capture.finished"), fields,
        result.succeeded || coordinator.isNull() ? QtInfoMsg : QtWarningMsg);
    if (coordinator.isNull()) {
        return;
    }

    QMetaObject::invokeMethod(
        coordinator,
        snow_shot::runtime::trackRuntimeWork([coordinator, result = std::move(result)]() mutable {
            if (!coordinator.isNull()) {
                emit coordinator->captureFinished(std::move(result));
            }
        }),
        Qt::QueuedConnection);
}
