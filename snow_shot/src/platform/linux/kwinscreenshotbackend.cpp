// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/kwinscreenshotbackend.h"

#include <QDateTime>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusReply>
#include <QDBusUnixFileDescriptor>
#include <QGuiApplication>
#include <QImage>
#include <QMutex>
#include <QSocketNotifier>
#include <QTimer>
#include <QVariantMap>

#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

namespace snow_shot::platform::linux {
namespace {
static const QString kService = QStringLiteral("org.kde.KWin.ScreenShot2");
static const QString kPath = QStringLiteral("/org/kde/KWin/ScreenShot2");
static const QString kInterface = QStringLiteral("org.kde.KWin.ScreenShot2");

QImage::Format qtFormatFromKWin(quint32 format) {
    // KWin returns a QImage::Format enum value as uint32 (see ScreenShotSinkPipe2::flush).
    // Common formats: 4 = ARGB32, 6 = RGB32, 28/29 = RGBA8888 variants.
    switch (format) {
    case 4:
        return QImage::Format_ARGB32;
    case 6:
        return QImage::Format_RGB32;
    case 28:
        return QImage::Format_RGBA8888;
    case 29:
        return QImage::Format_RGBA8888_Premultiplied;
    default:
        return QImage::Format_ARGB32;
    }
}

KWinCaptureResult dbusError(const QString& message) {
    KWinCaptureResult result;
    result.error = message;
    return result;
}
} // namespace

class KWinScreenshotBackend::Impl final : public QObject {
  public:
    explicit Impl(QObject* parent = nullptr) : QObject(parent) {}

    ~Impl() override {
        for (const auto& state : m_states) {
            state->finished = true;
            if (state->fd >= 0) {
                ::close(state->fd);
                state->fd = -1;
            }
        }
        m_states.clear();
    }

    // A cancelled or abandoned capture can leave KWin's screenshot effect stuck:
    // every later ScreenShot2 call (including Spectacle's) then times out with no
    // reply and no pipe data. Reloading the effect from D-Bus restores the
    // service without restarting KWin. Throttle this to at most once a minute.
    void noteCaptureTimeout() {
        ++m_consecutiveTimeouts;
        if (m_consecutiveTimeouts < 2)
            return;
        static QMutex recoveryMutex;
        static qint64 lastRecoveryMs = 0;
        QMutexLocker locker(&recoveryMutex);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (lastRecoveryMs > 0 && now - lastRecoveryMs < 60000)
            return;
        lastRecoveryMs = now;
        QDBusInterface effects(QStringLiteral("org.kde.KWin"), QStringLiteral("/Effects"),
                               QStringLiteral("org.kde.kwin.Effects"),
                               QDBusConnection::sessionBus());
        if (!effects.isValid())
            return;
        qWarning().noquote()
            << "KWin ScreenShot2 timed out repeatedly; reloading the screenshot effect";
        effects.call(QStringLiteral("unloadEffect"), QStringLiteral("screenshot"));
        effects.call(QStringLiteral("loadEffect"), QStringLiteral("screenshot"));
        m_consecutiveTimeouts = 0;
    }

    void capture(const KWinCaptureRequest& request, Completion completion) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            completion(dbusError(QStringLiteral("Session D-Bus unavailable")));
            return;
        }

        int pipefd[2];
        if (::pipe(pipefd) != 0) {
            completion(dbusError(QString::fromUtf8(std::strerror(errno))));
            return;
        }
#ifdef F_SETPIPE_SZ
        // Best effort: a larger pipe buffer lets KWin finish small frames without
        // waiting for the reader. Failure is harmless.
        static_cast<void>(::fcntl(pipefd[0], F_SETPIPE_SZ, 1 << 20));
#endif
        const int flags = ::fcntl(pipefd[0], F_GETFL);
        if (flags >= 0) {
            static_cast<void>(::fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK));
        }

        QVariantMap options;
        options.insert(QStringLiteral("include-cursor"), request.includeCursor);
        options.insert(QStringLiteral("native-resolution"), request.nativeResolution);
        // Hide our own windows from the capture; KWin resolves the caller PID.
        options.insert(QStringLiteral("hide-caller-windows"), true);

        QDBusInterface iface(kService, kPath, kInterface, bus);
        std::optional<QDBusPendingCall> pending;
        switch (request.mode) {
        case KWinCaptureMode::Workspace:
            pending.emplace(iface.asyncCall(QStringLiteral("CaptureWorkspace"), options,
                                            QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]))));
            break;
        case KWinCaptureMode::Screen:
            pending.emplace(iface.asyncCall(QStringLiteral("CaptureScreen"), request.target, options,
                                            QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]))));
            break;
        case KWinCaptureMode::ActiveScreen:
            pending.emplace(iface.asyncCall(QStringLiteral("CaptureActiveScreen"), options,
                                            QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]))));
            break;
        case KWinCaptureMode::Area:
            pending.emplace(iface.asyncCall(
                QStringLiteral("CaptureArea"), request.area.x(), request.area.y(),
                static_cast<uint>(request.area.width()), static_cast<uint>(request.area.height()),
                options, QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]))));
            break;
        case KWinCaptureMode::Window:
            pending.emplace(iface.asyncCall(QStringLiteral("CaptureWindow"), request.target, options,
                                            QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]))));
            break;
        case KWinCaptureMode::ActiveWindow:
            pending.emplace(iface.asyncCall(QStringLiteral("CaptureActiveWindow"), options,
                                            QVariant::fromValue(QDBusUnixFileDescriptor(pipefd[1]))));
            break;
        }
        ::close(pipefd[1]); // KWin dup()s the descriptor; our copy must close.

        auto state = std::make_shared<CaptureState>();
        state->fd = pipefd[0];
        state->request = request;
        state->completion = std::move(completion);
        m_states.push_back(state);

        auto finish = [this, state](KWinCaptureResult result) {
            if (state->finished) {
                return;
            }
            state->finished = true;
            if (state->notifier != nullptr) {
                state->notifier->setEnabled(false);
                state->notifier->deleteLater();
                state->notifier = nullptr;
            }
            if (state->fd >= 0) {
                ::close(state->fd);
                state->fd = -1;
            }
            m_states.erase(std::remove(m_states.begin(), m_states.end(), state), m_states.end());
            state->completion(std::move(result));
        };

        // Drain the pixel pipe continuously. KWin writes the frame into the pipe
        // while the D-Bus reply is still pending; if nobody reads, KWin's writer
        // blocks and every later screenshot request times out.
        auto drain = [state, finish]() {
            if (state->finished || state->fd < 0) {
                return;
            }
            char chunk[65536];
            while (true) {
                const ssize_t got = ::read(state->fd, chunk, sizeof(chunk));
                if (got > 0) {
                    state->buffer.append(chunk, static_cast<int>(got));
                    continue;
                }
                if (got < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            if (state->replyDone && state->expected >= 0 &&
                state->buffer.size() >= state->expected) {
                finish(buildResult(*state));
            }
        };

        auto* notifier = new QSocketNotifier(pipefd[0], QSocketNotifier::Read, this);
        state->notifier = notifier;
        connect(notifier, &QSocketNotifier::activated, this, [drain]() { drain(); });

        auto* watcher = new QDBusPendingCallWatcher(*pending, this);
        state->watcher = watcher;
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
                [this, watcher, state, drain, finish]() mutable {
                    watcher->deleteLater();
                    if (state->finished) {
                        return;
                    }
                    const QDBusReply<QVariantMap> reply(*watcher);
                    if (!reply.isValid()) {
                        finish(dbusError(reply.error().message()));
                        return;
                    }
                    m_consecutiveTimeouts = 0;
                    const QVariantMap meta = reply.value();
                    state->width = meta.value(QStringLiteral("width"), 0).toUInt();
                    state->height = meta.value(QStringLiteral("height"), 0).toUInt();
                    state->stride = meta.value(QStringLiteral("stride"), 0).toUInt();
                    state->format = meta.value(QStringLiteral("format"), 4).toUInt();
                    state->scale = meta.value(QStringLiteral("scale"), 1.0).toDouble();
                    if (state->width == 0 || state->height == 0 || state->stride == 0) {
                        finish(dbusError(QStringLiteral("Invalid screenshot metadata")));
                        return;
                    }
                    state->expected =
                        static_cast<qint64>(state->stride) * state->height;
                    state->replyDone = true;
                    drain();
                });

        if (request.timeoutMs > 0) {
            QTimer::singleShot(request.timeoutMs, watcher, [this, state, finish]() mutable {
                if (state->finished) {
                    return;
                }
                // Closing the read side here also unblocks KWin's pending write
                // with EPIPE instead of leaving the screenshot effect stuck.
                qWarning() << "KWinBackend timeout, buffered" << state->buffer.size()
                           << "expected" << state->expected << "replyDone" << state->replyDone;
                finish(dbusError(QStringLiteral("KWin screenshot timed out")));
                noteCaptureTimeout();
            });
        }
    }

  private:
    struct CaptureState {
        int fd = -1;
        QByteArray buffer;
        qint64 expected = -1;
        quint32 width = 0;
        quint32 height = 0;
        quint32 stride = 0;
        quint32 format = 4;
        qreal scale = 1.0;
        bool replyDone = false;
        bool finished = false;
        KWinCaptureRequest request;
        Completion completion;
        QSocketNotifier* notifier = nullptr;
        QDBusPendingCallWatcher* watcher = nullptr;
    };

    static KWinCaptureResult buildResult(const CaptureState& state) {
        KWinCaptureResult result;
        result.devicePixelRatio = state.scale;
        result.image = QImage(reinterpret_cast<const uchar*>(state.buffer.constData()),
                              static_cast<int>(state.width), static_cast<int>(state.height),
                              static_cast<qsizetype>(state.stride),
                              qtFormatFromKWin(state.format))
                           .copy(); // deep copy; QImage does not own pipe bytes
        // Area captures are relative to the requested logical rect; map back to desktop.
        if (state.request.mode == KWinCaptureMode::Area) {
            result.physicalRect =
                QRect(static_cast<int>(state.request.area.x() * state.scale),
                      static_cast<int>(state.request.area.y() * state.scale),
                      static_cast<int>(state.width), static_cast<int>(state.height));
        } else {
            result.physicalRect =
                QRect(0, 0, static_cast<int>(state.width), static_cast<int>(state.height));
        }
        return result;
    }

    std::vector<std::shared_ptr<CaptureState>> m_states;
    int m_consecutiveTimeouts = 0;
};

KWinScreenshotBackend::KWinScreenshotBackend() : m_impl(std::make_unique<Impl>()) {}
KWinScreenshotBackend::~KWinScreenshotBackend() = default;

bool KWinScreenshotBackend::available() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || bus.interface() == nullptr)
        return false;
    if (!bus.interface()->isServiceRegistered(kService).value())
        return false;
    // A running org.kde.KWin is not enough: the ScreenShot2 interface may be
    // absent (older KWin). The Version property distinguishes a usable backend
    // from a service that would fail every capture.
    return interfaceVersion() > 0;
}

int KWinScreenshotBackend::interfaceVersion() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return 0;
    QDBusInterface iface(kService, kPath, kInterface, bus);
    if (!iface.isValid())
        return 0;
    const QVariant reply = iface.property("Version");
    return reply.isValid() ? static_cast<int>(reply.toUInt()) : 0;
}

void KWinScreenshotBackend::capture(const KWinCaptureRequest& request, Completion completion) {
    m_impl->capture(request, std::move(completion));
}

} // namespace snow_shot::platform::linux
