#include "snow_shot/presentation/capture/nativecapturefailure.h"
#include "directcapturenative.h"
#include "captureframeimage.h"
#include "captureframegeometry.h"
#include "portalimagesplit_p.h"

#ifdef Q_OS_LINUX
#include "snow_shot/platform/linux/kwinscreenshotbackend.h"
#include "snow_shot/platform/linux/portalscreenshot.h"
#include "snow_shot/platform/linux/x11screenshot.h"
#include <QCursor>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QEventLoop>
#include <QGuiApplication>
#include <QScreen>
#include <QThread>
#include <QVariantMap>
#endif

#include <atomic>
#include <limits>
#include <memory>
#include <QCoreApplication>
#include <utility>

namespace snow_shot::presentation {
#ifdef Q_OS_LINUX
namespace {
// The direct-capture controller asks the compositor to run KWin's own window
// picker. KWin returns the picked window's UUID and logical frame geometry;
// ScreenShot2 then captures exactly that window.
constexpr quintptr kKWinWindowPickerRequest = 1;

DirectCaptureFrame captureKWinPickedWindow() {
    DirectCaptureFrame result;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        result.failure = CaptureFailure(QStringLiteral("Session D-Bus unavailable"));
        return result;
    }
    QDBusInterface kwin(QStringLiteral("org.kde.KWin"), QStringLiteral("/KWin"),
                        QStringLiteral("org.kde.KWin"), bus);
    if (!kwin.isValid()) {
        result.failure = CaptureFailure(QStringLiteral("KWin window selection is unavailable"));
        return result;
    }

    QDBusPendingCallWatcher watcher(kwin.asyncCall(QStringLiteral("queryWindowInfo")));
    QEventLoop selectionLoop;
    QObject::connect(&watcher, &QDBusPendingCallWatcher::finished, &selectionLoop,
                     &QEventLoop::quit);
    selectionLoop.exec();
    const QDBusPendingReply<QVariantMap> reply(watcher);
    if (reply.isError()) {
        // KWin reports a user cancellation as an error; it is not a failure
        // worth a notification.
        const bool cancelled =
            reply.error().name() == QStringLiteral("org.kde.KWin.Error.UserCancel") ||
            reply.error().message().contains(QStringLiteral("cancel"), Qt::CaseInsensitive);
        result.failure = CaptureFailure(cancelled ? QString() : reply.error().message(),
                                        cancelled ? CaptureFailure::Kind::BlockingFirstFrameTimeout
                                                  : CaptureFailure::Kind::Other);
        return result;
    }
    const QVariantMap info = reply.value();
    const QString uuid = info.value(QStringLiteral("uuid")).toString();
    const QRect logicalBounds(
        info.value(QStringLiteral("x")).toInt(), info.value(QStringLiteral("y")).toInt(),
        info.value(QStringLiteral("width")).toInt(), info.value(QStringLiteral("height")).toInt());
    if (uuid.isEmpty() || !logicalBounds.isValid() || logicalBounds.isEmpty()) {
        result.failure = CaptureFailure(QStringLiteral("KWin returned an invalid window"));
        return result;
    }

    using namespace snow_shot::platform::linux;
    KWinCaptureRequest request;
    request.mode = KWinCaptureMode::Window;
    request.target = uuid;
    request.includeCursor = false;
    request.nativeResolution = true;
    request.timeoutMs = 15000;
    KWinCaptureResult capture;
    bool finished = false;
    QEventLoop captureLoop;
    KWinScreenshotBackend backend;
    backend.capture(request, [&](KWinCaptureResult value) {
        capture = std::move(value);
        finished = true;
        captureLoop.quit();
    });
    if (!finished)
        captureLoop.exec();
    if (!capture.ok()) {
        result.failure = CaptureFailure(
            capture.error.isEmpty() ? QStringLiteral("KWin window capture failed") : capture.error);
        return result;
    }
    result.image = capture.image;
    result.physicalBounds = QRect(QPoint(0, 0), capture.image.size());
    result.logicalBounds = logicalBounds;
    result.identity = QStringLiteral("window:%1").arg(uuid);
    result.backend = 0;
    DirectCaptureDisplay display;
    display.image = capture.image;
    display.physicalBounds = result.physicalBounds;
    display.stableId = uuid;
    display.name = info.value(QStringLiteral("caption")).toString();
    display.logicalBounds = logicalBounds;
    result.displays.push_back(std::move(display));
    return result;
}

// QScreen is a GUI-thread object; capture runs on a worker thread, so snapshot
// the geometry the same way the screenshot worker does.
struct PortalScreenInfo {
    QString name;
    QRect logicalRect;
    qreal devicePixelRatio = 1.0;
    bool primary = false;
};

QVector<PortalScreenInfo> portalScreenSnapshot() {
    QVector<PortalScreenInfo> screens;
    const auto fill = [&screens] {
        QScreen* primary = QGuiApplication::primaryScreen();
        for (QScreen* screen : QGuiApplication::screens()) {
            if (screen == nullptr)
                continue;
            screens.push_back(PortalScreenInfo{screen->name(), screen->geometry(),
                                               screen->devicePixelRatio(), screen == primary});
        }
    };
    QCoreApplication* app = QCoreApplication::instance();
    if (app != nullptr && QThread::currentThread() != app->thread()) {
        QMetaObject::invokeMethod(app, fill, Qt::BlockingQueuedConnection);
    } else {
        fill();
    }
    return screens;
}

QPoint portalCursorPosition() {
    QPoint position;
    const auto fill = [&position] { position = QCursor::pos(); };
    QCoreApplication* app = QCoreApplication::instance();
    if (app != nullptr && QThread::currentThread() != app->thread()) {
        QMetaObject::invokeMethod(app, fill, Qt::BlockingQueuedConnection);
    } else {
        fill();
    }
    return position;
}

const PortalScreenInfo* portalScreenAt(const QVector<PortalScreenInfo>& screens,
                                       const QPoint& position) {
    const PortalScreenInfo* primary = nullptr;
    for (const PortalScreenInfo& screen : screens) {
        if (screen.logicalRect.contains(position))
            return &screen;
        if (screen.primary)
            primary = &screen;
    }
    if (primary != nullptr)
        return primary;
    return screens.isEmpty() ? nullptr : &screens.first();
}

DirectCaptureFrame makePortalFrame(QImage image, const QRect& logicalBounds,
                                   const QString& identity, const QString& name) {
    DirectCaptureFrame result;
    if (image.isNull()) {
        result.failure = CaptureFailure(QStringLiteral("The portal returned an empty image"));
        return result;
    }
    result.image = std::move(image);
    result.physicalBounds = QRect(QPoint(0, 0), result.image.size());
    result.logicalBounds = logicalBounds;
    result.identity = identity;
    DirectCaptureDisplay display;
    display.image = result.image;
    display.physicalBounds = result.physicalBounds;
    display.logicalBounds = logicalBounds;
    display.stableId = identity;
    display.name = name;
    result.displays.push_back(std::move(display));
    return result;
}

DirectCaptureFrame capturePortalWindow() {
    using snow_shot::platform::linux::PortalScreenshot;
    const PortalScreenshot::Capabilities caps = PortalScreenshot::capabilities();
    if (!caps.available) {
        DirectCaptureFrame failure;
        failure.failure = CaptureFailure(QStringLiteral(
            "Neither KWin ScreenShot2 nor the desktop portal provides window capture"));
        return failure;
    }
    // Prefer the portal's active-window target (no picker round trip). Portals
    // without it get their normal interactive window/area UI, which is also the
    // Wayland-native way of choosing a window.
    unsigned target = 0;
    bool interactive = true;
    if (caps.version >= 3 && (caps.targets & PortalScreenshot::ActiveWindow) != 0) {
        target = PortalScreenshot::ActiveWindow;
        interactive = false;
    } else if (caps.version >= 3 && (caps.targets & PortalScreenshot::Window) != 0) {
        target = PortalScreenshot::Window;
    }
    const PortalScreenshot::Result captured =
        PortalScreenshot::capture(interactive, target, 300000);
    if (!captured.ok()) {
        DirectCaptureFrame failure;
        failure.failure =
            CaptureFailure(captured.cancelled ? QString() : captured.error,
                           captured.cancelled ? CaptureFailure::Kind::BlockingFirstFrameTimeout
                                              : CaptureFailure::Kind::Other);
        return failure;
    }
    const QVector<PortalScreenInfo> screens = portalScreenSnapshot();
    const PortalScreenInfo* screen = portalScreenAt(screens, portalCursorPosition());
    qreal dpr = screen != nullptr ? screen->devicePixelRatio : 1.0;
    if (dpr <= 0.0)
        dpr = 1.0;
    QRect logical(QPoint(0, 0), QSize(qMax(1, qRound(captured.image.width() / dpr)),
                                      qMax(1, qRound(captured.image.height() / dpr))));
    if (screen != nullptr)
        logical.moveCenter(screen->logicalRect.center());
    return makePortalFrame(captured.image, logical, QStringLiteral("portal:window"),
                           QStringLiteral("Window"));
}

DirectCaptureFrame captureDesktopMonitor(const DirectCaptureRequest& request) {
    using snow_shot::platform::linux::PortalScreenshot;
    QImage desktopImage;
    QString captureError;
    const PortalScreenshot::Capabilities caps = PortalScreenshot::capabilities();
    if (caps.available) {
        const PortalScreenshot::Result captured =
            PortalScreenshot::capture(false, PortalScreenshot::Screen, 60000);
        if (captured.ok())
            desktopImage = captured.image;
        else
            captureError = captured.error;
    }
    if (desktopImage.isNull() && snow_shot::platform::linux::X11Screenshot::available()) {
        const auto captured = snow_shot::platform::linux::X11Screenshot::captureRoot();
        if (captured.ok())
            desktopImage = captured.image;
        else if (captureError.isEmpty())
            captureError = captured.error;
    }
    if (desktopImage.isNull()) {
        DirectCaptureFrame failure;
        failure.failure = CaptureFailure(
            captureError.isEmpty()
                ? QStringLiteral("No supported screen capture backend is available")
                : captureError);
        return failure;
    }
    const QVector<PortalScreenInfo> screens = portalScreenSnapshot();
    if (screens.isEmpty()) {
        DirectCaptureFrame failure;
        failure.failure = CaptureFailure(QStringLiteral("No screens available"));
        return failure;
    }
    // Resolve the monitor the direct capture was started on (cursor position).
    const PortalScreenInfo* cursorScreen = portalScreenAt(screens, portalCursorPosition());
    const QString targetName =
        cursorScreen != nullptr
            ? cursorScreen->name
            : (request.monitorName.isEmpty() ? screens.first().name : request.monitorName);
    QRect desktopRect;
    for (const PortalScreenInfo& screen : screens)
        desktopRect = desktopRect.united(screen.logicalRect);
    const PortalScreenInfo* target = nullptr;
    for (const PortalScreenInfo& screen : screens) {
        if (screen.name == targetName) {
            target = &screen;
            break;
        }
    }
    if (target == nullptr || desktopRect.isEmpty()) {
        DirectCaptureFrame failure;
        failure.failure = CaptureFailure(QStringLiteral("The recording monitor is unavailable"));
        return failure;
    }
    const QRect pixelRect =
        portalImageRect(desktopRect, desktopImage.size(), target->logicalRect);
    QImage image = pixelRect.isEmpty() ? desktopImage : desktopImage.copy(pixelRect);
    if (request.admitRaster && !request.admitRaster(image.size())) {
        DirectCaptureFrame failure;
        failure.failure = CaptureFailure(QStringLiteral("resource_limit"));
        return failure;
    }
    return makePortalFrame(std::move(image), target->logicalRect, target->name, target->name);
}
DirectCaptureFrame captureX11ActiveWindow(const DirectCaptureRequest& request) {
    using snow_shot::platform::linux::X11Screenshot;
    const X11Screenshot::Result captured = X11Screenshot::captureActiveWindow();
    DirectCaptureFrame failure;
    if (!captured.ok()) {
        failure.failure = CaptureFailure(captured.error);
        return failure;
    }
    if (request.admitRaster && !request.admitRaster(captured.image.size())) {
        failure.failure = CaptureFailure(QStringLiteral("resource_limit"));
        return failure;
    }
    const QVector<PortalScreenInfo> screens = portalScreenSnapshot();
    QRect desktopRect;
    for (const PortalScreenInfo& screen : screens)
        desktopRect = desktopRect.united(screen.logicalRect);
    QRect logical = captured.windowRect;
    if (!desktopRect.isEmpty() && captured.rootRect.width() > 0 &&
        captured.rootRect.height() > 0) {
        const qreal scaleX = desktopRect.width() / qreal(captured.rootRect.width());
        const qreal scaleY = desktopRect.height() / qreal(captured.rootRect.height());
        const QPoint relative = captured.windowRect.topLeft() - captured.rootRect.topLeft();
        logical = QRect(desktopRect.topLeft() +
                            QPoint(qRound(relative.x() * scaleX), qRound(relative.y() * scaleY)),
                        QSize(qRound(captured.windowRect.width() * scaleX),
                              qRound(captured.windowRect.height() * scaleY)));
    }
    return makePortalFrame(captured.image, logical, QStringLiteral("x11:active-window"),
                           QStringLiteral("Window"));
}

} // namespace
#endif

DirectCaptureFrame captureDirectTarget(const DirectCaptureRequest& request) {
    DirectCaptureFrame result;
    const bool focusedWindow = request.target == DirectCaptureTarget::FocusedWindow;
    const bool fullHistory = request.historyMode == storage::CaptureHistoryMode::Full;
#ifdef Q_OS_LINUX
    if (focusedWindow && request.window == kKWinWindowPickerRequest) {
        using namespace snow_shot::platform::linux;
        if (KWinScreenshotBackend::available())
            return captureKWinPickedWindow();
        if (PortalScreenshot::capabilities().available)
            return capturePortalWindow();
        if (X11Screenshot::available())
            return captureX11ActiveWindow(request);
        return capturePortalWindow();
    }
    if (!focusedWindow && !snow_shot::platform::linux::KWinScreenshotBackend::available())
        return captureDesktopMonitor(request);
#endif
    if (focusedWindow ? request.window == 0 : request.monitorName.isEmpty()) {
        return result;
    }
    SnowCaptureDesktopSessionConfig config{};
    config.capture_retry_count = 1;
    if (!focusedWindow)
        config.capture_backend = capture::nativeBackendForNormalScreenshot(request.apiMode);
    config.pixel_format = SNOW_CAPTURE_PIXEL_FORMAT_BGRA8;
    SnowCaptureScreenshotRequest nativeRequest{};
    nativeRequest.version = SNOW_CAPTURE_SCREENSHOT_REQUEST_VERSION;
    nativeRequest.struct_size = sizeof(nativeRequest);
    if (request.captureCursor)
        nativeRequest.flags |= SNOW_CAPTURE_SCREENSHOT_REQUEST_INCLUDE_CURSOR;
    if (request.restoreOriginalScreenColors) {
        nativeRequest.flags |= SNOW_CAPTURE_SCREENSHOT_REQUEST_RESTORE_ORIGINAL_COLORS;
    }
    const QByteArray monitorIdentity = request.monitorName.toUtf8();
    SnowCaptureTargetScreenshotRequest targetRequest{};
    targetRequest.version = SNOW_CAPTURE_TARGET_SCREENSHOT_REQUEST_VERSION;
    targetRequest.struct_size = sizeof(targetRequest);
    targetRequest.screenshot = nativeRequest;
    if (focusedWindow)
        targetRequest.screenshot.focused_window = static_cast<intptr_t>(request.window);
    targetRequest.monitor_utf8 = focusedWindow ? nullptr : monitorIdentity.constData();
    targetRequest.pixel_format = config.pixel_format;
    targetRequest.capture_backend = config.capture_backend;
    struct Admission {
        const DirectCaptureRequest& request;
        std::atomic_bool rejected{false};
    } admission{request};
    if (request.admitRaster) {
        targetRequest.admission_context = &admission;
        targetRequest.admit_raster = [](void* context, uint32_t width,
                                        uint32_t height) noexcept -> uint8_t {
            auto& state = *static_cast<Admission*>(context);
            if (state.rejected.load(std::memory_order_acquire))
                return 0;
            bool accepted = false;
            try {
                if (width > 0 && height > 0 &&
                    width <= static_cast<uint32_t>(std::numeric_limits<int>::max()) &&
                    height <= static_cast<uint32_t>(std::numeric_limits<int>::max())) {
                    accepted = state.request.admitRaster(
                        QSize(static_cast<int>(width), static_cast<int>(height)));
                }
            } catch (...) {
                // Exceptions must never unwind through the native C ABI.
            }
            if (!accepted)
                state.rejected.store(true, std::memory_order_release);
            return accepted ? 1 : 0;
        };
    }
    using Snapshot = std::unique_ptr<SnowCaptureScreenshotResult,
                                     decltype(&snow_capture_screenshot_result_destroy)>;
    Snapshot targetSnapshot(nullptr, snow_capture_screenshot_result_destroy);
    if (focusedWindow || !fullHistory) {
        // Freeze the focused window before creating the desktop workers for history.
        targetSnapshot.reset(snow_capture_target_screenshot(&targetRequest));
        const bool rejected = admission.rejected.load(std::memory_order_acquire);
        if (!targetSnapshot || rejected) {
            result.failure =
                rejected ? CaptureFailure(QStringLiteral("resource_limit")) : lastCaptureFailure();
            return result;
        }
    }
    Snapshot desktopSnapshot(nullptr, snow_capture_screenshot_result_destroy);
    if (fullHistory) {
        const std::unique_ptr<SnowCaptureDesktopSession,
                              decltype(&snow_capture_desktop_session_destroy)>
            session(snow_capture_desktop_session_create(&config),
                    snow_capture_desktop_session_destroy);
        if (session)
            desktopSnapshot.reset(
                snow_capture_desktop_session_capture(session.get(), &nativeRequest));
        if (!desktopSnapshot) {
            result.failure = lastCaptureFailure();
            return result;
        }
    }
    const auto* displaySnapshot = fullHistory ? desktopSnapshot.get() : targetSnapshot.get();
    const size_t count = snow_capture_screenshot_result_display_count(displaySnapshot);
    for (size_t index = 0; index < count; ++index) {
        SnowCaptureFrameInfo info{};
        if (!snow_capture_screenshot_result_display_info(displaySnapshot, index, &info) ||
            !capture::validFrameInfo(info)) {
            result.failure = lastCaptureFailure();
            break;
        }
        DirectCaptureDisplay display;
        display.image = capture::imageFromFrameLease(
            snow_capture_screenshot_result_display_retain(displaySnapshot, index), info.rgba_bytes,
            info.rgba_len, info.width, info.height, info.stride_bytes, info.pixel_format,
            capture::FrameAlphaMode::Opaque);
        display.physicalBounds =
            QRect(info.x, info.y, static_cast<int>(info.width), static_cast<int>(info.height));
#ifdef Q_OS_MACOS
        SnowCaptureFrameGeometry geometry{};
        geometry.version = SNOW_CAPTURE_FRAME_GEOMETRY_VERSION;
        geometry.struct_size = sizeof(geometry);
        if (!snow_capture_screenshot_result_display_geometry(displaySnapshot, index, &geometry)) {
            result.failure = lastCaptureFailure();
            break;
        }
        const auto logicalBounds = capture::logicalFrameRect(geometry);
        if (!logicalBounds) {
            result.failure = QCoreApplication::translate(
                "DirectCaptureController", "The captured display geometry is invalid");
            break;
        }
        display.logicalBounds = *logicalBounds;
        display.nativeDisplayId = geometry.display_id;
#endif
        display.stableId = QString::fromUtf8(info.stable_id);
        display.name = QString::fromUtf8(info.name);
        bool currentMonitor =
            display.name == request.monitorName || display.stableId == request.monitorName;
#ifdef Q_OS_MACOS
        currentMonitor =
            currentMonitor ||
            request.monitorName == QStringLiteral("display:%1").arg(display.nativeDisplayId);
#endif
        if (!focusedWindow && currentMonitor) {
            result.image = display.image;
            result.logicalBounds = display.logicalBounds;
            result.physicalBounds = display.physicalBounds;
            result.identity = display.stableId;
            result.backend = info.backend_kind;
        }
        if (display.image.isNull())
            break;
        result.displays.push_back(std::move(display));
    }
    if (((fullHistory || !focusedWindow) && result.displays.isEmpty()) ||
        static_cast<size_t>(result.displays.size()) != count) {
        result.image = {};
        result.displays.clear();
        return result;
    }
    if (focusedWindow) {
        SnowCaptureWindowFrameInfo info{};
        info.version = SNOW_CAPTURE_WINDOW_FRAME_INFO_VERSION;
        info.struct_size = sizeof(info);
        if (!snow_capture_screenshot_result_focused_window_info(targetSnapshot.get(), &info)) {
            result.failure = lastCaptureFailure();
            return result;
        }
        result.image = capture::imageFromFrameLease(
            snow_capture_screenshot_result_focused_window_retain(targetSnapshot.get()),
            info.rgba_bytes, info.rgba_len, info.width, info.height, info.stride_bytes,
            info.pixel_format,
            info.backend_kind == SNOW_CAPTURE_BACKEND_SCREEN_CAPTURE_KIT
                ? capture::FrameAlphaMode::Premultiplied
                : capture::FrameAlphaMode::Preserve);
        result.physicalBounds =
            QRect(info.x, info.y, static_cast<int>(info.width), static_cast<int>(info.height));
#ifdef Q_OS_MACOS
        SnowCaptureFrameGeometry geometry{};
        geometry.version = SNOW_CAPTURE_FRAME_GEOMETRY_VERSION;
        geometry.struct_size = sizeof(geometry);
        if (!snow_capture_screenshot_result_focused_window_geometry(targetSnapshot.get(),
                                                                    &geometry)) {
            result.failure = lastCaptureFailure();
            return result;
        }
        const auto logicalBounds = capture::logicalFrameRect(geometry);
        if (!logicalBounds) {
            result.failure = QCoreApplication::translate("DirectCaptureController",
                                                         "The captured window geometry is invalid");
            return result;
        }
        result.logicalBounds = *logicalBounds;
#endif
        result.identity = QStringLiteral("window:%1").arg(request.window);
        result.backend = info.backend_kind;
    }
    return result;
}
} // namespace snow_shot::presentation
