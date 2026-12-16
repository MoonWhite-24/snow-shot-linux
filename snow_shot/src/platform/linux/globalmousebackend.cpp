// SPDX-License-Identifier: GPL-3.0-or-later
// KDE Wayland global mouse gestures. KWin owns the compositor input path, so a
// small binary KWin plugin filters the configured chords and reports gesture
// events over the session bus. This backend only consumes those events; it does
// not read input devices or require additional privileges.

#include "snow_shot/presentation/globalmousemanager.h"

#include "x11globalmousebackend_p.h"

#include <QCursor>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointF>
#include <QString>
#include <Qt>

#include <memory>
#include <utility>

namespace snow_shot::presentation {
namespace {
constexpr auto kService = "org.kde.snowshot.Gestures";
constexpr auto kPath = "/org/kde/snowshot/Gestures";
constexpr auto kInterface = "org.kde.snowshot.Gestures";

class LinuxGlobalMouseBackend final : public QObject, public GlobalMouseBackend {
    Q_OBJECT

  public:
    LinuxGlobalMouseBackend() {
        QDBusConnection::sessionBus().connect(
            QString::fromLatin1(kService), QString::fromLatin1(kPath),
            QString::fromLatin1(kInterface), QStringLiteral("GestureEvent"), this,
            SLOT(onGestureEvent(int, int, int, double, double, bool, int)));
        m_watcher =
            new QDBusServiceWatcher(QString::fromLatin1(kService), QDBusConnection::sessionBus(),
                                    QDBusServiceWatcher::WatchForOwnerChange, this);
        connect(m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
                [this](const QString&, const QString&, const QString&) { refreshReady(); });
        refreshReady();
    }

    ~LinuxGlobalMouseBackend() override {
        stop();
    }

    void start(Handler handler, FailureHandler failure) override {
        // Failures surface through the permission state: the KWin plugin either
        // registered its bus name or it did not. There is no asynchronous hook
        // installation that could fail separately.
        static_cast<void>(failure);
        m_handler = std::move(handler);
        m_started = true;
        refreshReady();
        pushConfiguration();
    }

    void stop() override {
        if (m_started)
            m_started = false;
        pushConfiguration();
        m_handler = {};
    }

    void configure(const GlobalMouseConfiguration& configuration) override {
        m_configuration = configuration;
        pushConfiguration();
    }

    void cancel(quint64 id) override {
        if (!m_ready || id == 0)
            return;
        QDBusMessage message = QDBusMessage::createMethodCall(
            QString::fromLatin1(kService), QString::fromLatin1(kPath),
            QString::fromLatin1(kInterface), QStringLiteral("Cancel"));
        message << static_cast<int>(id);
        QDBusConnection::sessionBus().send(message);
    }

    void beginButtonDrag(settings::SettingsGlobalMouseAction action) override {
        if (!m_ready || !m_started || !m_configuration.allows(action) ||
            !QGuiApplication::mouseButtons().testFlag(Qt::LeftButton)) {
            return;
        }
        const QPoint position = QCursor::pos();
        QDBusMessage message = QDBusMessage::createMethodCall(
            QString::fromLatin1(kService), QString::fromLatin1(kPath),
            QString::fromLatin1(kInterface), QStringLiteral("BeginPreview"));
        message << static_cast<int>(action) << static_cast<double>(position.x())
                << static_cast<double>(position.y());
        QDBusConnection::sessionBus().send(message);
    }

    GlobalMousePermissionState permissionState() const override {
        if (m_ready)
            return {GlobalMousePermissionState::Status::Ready, true, true, true};
        return {GlobalMousePermissionState::Status::Unavailable};
    }

    void setStateHandler(StateHandler handler) override {
        m_stateHandler = std::move(handler);
    }

    void refreshPermission() override {
        refreshReady();
    }

  private:
    void refreshReady() {
        const QDBusConnection bus = QDBusConnection::sessionBus();
        const bool ready =
            bus.interface() != nullptr &&
            bus.interface()->isServiceRegistered(QString::fromLatin1(kService)).value();
        if (ready == m_ready)
            return;
        m_ready = ready;
        if (m_ready)
            pushConfiguration();
        if (m_stateHandler)
            m_stateHandler(permissionState());
    }

    void pushConfiguration() {
        if (!m_ready)
            return;
        QJsonArray bindings;
        if (m_started) {
            for (const auto& binding : m_configuration.bindings) {
                if (!m_configuration.allows(binding.action))
                    continue;
                bindings.append(QJsonObject{
                    {QStringLiteral("action"), static_cast<int>(binding.action)},
                    {QStringLiteral("modifiers"), static_cast<int>(binding.modifiers.toInt())},
                    {QStringLiteral("button"), static_cast<int>(binding.button)},
                });
            }
        }
        // Keep the compositor input filter inert unless at least one chord is
        // configured. This avoids touching unrelated mouse/keyboard events when
        // the user has disabled global mouse gestures.
        const QJsonObject configuration{
            {QStringLiteral("enabled"), m_started && !bindings.isEmpty()},
            {QStringLiteral("bindings"), bindings},
        };
        QDBusMessage message = QDBusMessage::createMethodCall(
            QString::fromLatin1(kService), QString::fromLatin1(kPath),
            QString::fromLatin1(kInterface), QStringLiteral("SetConfiguration"));
        message << QString::fromUtf8(QJsonDocument(configuration).toJson(QJsonDocument::Compact));
        QDBusConnection::sessionBus().send(message);
    }

  private Q_SLOTS:
    void onGestureEvent(int kind, int id, int action, double x, double y, bool preview,
                        int modifiers) {
        if (!m_started || !m_handler || id <= 0)
            return;
        const GlobalMouseModifiers activeModifiers = GlobalMouseModifiers::fromInt(modifiers);
        GlobalMouseDragEvent event;
        switch (kind) {
        case 0:
            event.kind = GlobalMouseDragEvent::Kind::Begin;
            beginActivationHold(activeModifiers);
            break;
        case 1:
            event.kind = GlobalMouseDragEvent::Kind::Update;
            retainActivationHold(activeModifiers);
            break;
        case 2:
            event.kind = GlobalMouseDragEvent::Kind::Finish;
            retainActivationHold(activeModifiers);
            break;
        case 3:
            event.kind = GlobalMouseDragEvent::Kind::Cancel;
            beginActivationHold({});
            break;
        default:
            return;
        }
        event.id = static_cast<quint64>(id);
        event.action = static_cast<settings::SettingsGlobalMouseAction>(action);
        event.position = QPointF(x, y);
        event.coordinateSpace = GlobalMouseCoordinateSpace::DesktopPoints;
        event.fromSettingsButton = preview;
        m_handler(event);
    }

  private:
    QDBusServiceWatcher* m_watcher = nullptr;
    Handler m_handler;
    GlobalMouseConfiguration m_configuration;
    StateHandler m_stateHandler;
    bool m_started = false;
    bool m_ready = false;
};
} // namespace

std::unique_ptr<GlobalMouseBackend> createLinuxGlobalMouseBackend() {
    const bool x11 = QGuiApplication::platformName().startsWith(QStringLiteral("xcb"));
    bool kwinRegistered = false;
    if (const auto* interface = QDBusConnection::sessionBus().interface())
        kwinRegistered =
            interface->isServiceRegistered(QString::fromLatin1(kService)).value();
    const bool kdeSession =
        qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains(QStringLiteral("KDE"),
                                                             Qt::CaseInsensitive);
    // Prefer the KWin plugin on KDE (it can consume input in the compositor).
    // On other X11 desktops fall back to root-window button grabs.
    if (x11 && !kwinRegistered && !kdeSession)
        return createX11GlobalMouseBackend();
    return std::make_unique<LinuxGlobalMouseBackend>();
}
} // namespace snow_shot::presentation

#include "globalmousebackend.moc"
