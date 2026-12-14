// SPDX-License-Identifier: GPL-3.0-or-later
// Exercises the portal GlobalShortcuts backend against a fake portal on a
// private session bus: session creation, batched BindShortcuts, trigger string
// conversion and Activated delivery.
#include "globalshortcutbackend_p.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVirtualObject>
#include <QDBusVariant>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTimer>
#include <QVariantMap>

#include <cstdio>
#include <cstdlib>
#include <memory>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

constexpr auto kPortalService = "org.freedesktop.portal.Desktop";
constexpr auto kPortalPath = "/org/freedesktop/portal/desktop";
constexpr auto kShortcutsInterface = "org.freedesktop.portal.GlobalShortcuts";
constexpr auto kRequestInterface = "org.freedesktop.portal.Request";

QString requestPathFor(int serial) {
    const QString sender = QDBusConnection::sessionBus().baseService().mid(1).replace(
        QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/fake%2")
        .arg(sender)
        .arg(serial);
}

class FakePortal final : public QDBusVirtualObject {
  public:
    explicit FakePortal(QObject* parent = nullptr) : QDBusVirtualObject(parent) {}

    QString introspect(const QString&) const override {
        return {};
    }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        if (message.interface() == QStringLiteral("org.freedesktop.DBus.Properties") &&
            message.member() == QStringLiteral("Get")) {
            QDBusMessage reply = message.createReply(
                {QVariant::fromValue(QDBusVariant(QVariant::fromValue(uint(2))))});
            connection.send(reply);
            return true;
        }
        if (message.interface() != QLatin1String(kShortcutsInterface))
            return false;
        const QVariantList arguments = message.arguments();
        if (message.member() == QStringLiteral("CreateSession")) {
            sessionPath = QStringLiteral("/org/freedesktop/portal/desktop/session/fake/snowtest");
            const QString path = requestPathFor(++requestSerial);
            const QDBusMessage reply =
                message.createReply({QVariant::fromValue(QDBusObjectPath(path))});
            connection.send(reply);
            QTimer::singleShot(50, this, [this, connection, path] {
                QDBusMessage response =
                    QDBusMessage::createSignal(path, kRequestInterface, QStringLiteral("Response"));
                response << uint(0) << QVariantMap{{QStringLiteral("session_handle"), sessionPath}};
                connection.send(response);
            });
            return true;
        }
        if (message.member() == QStringLiteral("BindShortcuts")) {
            shortcuts.clear();
            const QDBusArgument array = arguments.value(1).value<QDBusArgument>();
            array.beginArray();
            while (!array.atEnd()) {
                QString id;
                QVariantMap shortcutOptions;
                array.beginStructure();
                array >> id >> shortcutOptions;
                array.endStructure();
                shortcuts.insert(id, shortcutOptions);
            }
            array.endArray();
            const QString path = requestPathFor(++requestSerial);
            const QDBusMessage reply =
                message.createReply({QVariant::fromValue(QDBusObjectPath(path))});
            connection.send(reply);
            QTimer::singleShot(50, this, [this, connection, path] {
                QDBusMessage response =
                    QDBusMessage::createSignal(path, kRequestInterface, QStringLiteral("Response"));
                response << uint(0) << QVariantMap{};
                connection.send(response);
            });
            return true;
        }
        return false;
    }

    void emitActivated(const QString& shortcutId) {
        QDBusMessage signal = QDBusMessage::createSignal(kPortalPath, kShortcutsInterface,
                                                         QStringLiteral("Activated"));
        signal << QVariant::fromValue(QDBusObjectPath(sessionPath)) << shortcutId << qulonglong(1)
               << QVariantMap{};
        QDBusConnection::sessionBus().send(signal);
    }

    QString sessionPath;
    QMap<QString, QVariantMap> shortcuts;
    int requestSerial = 0;
};

void waitUntil(const std::function<bool()>& condition, int timeoutMs, const char* failure) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs) {
            std::fprintf(stderr, "%s\n", failure);
            std::exit(1);
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QDBusConnection bus = QDBusConnection::sessionBus();
    require(bus.isConnected(), "private session bus is available");
    require(!bus.interface()->isServiceRegistered(QStringLiteral("org.kde.kglobalaccel")).value(),
            "KGlobalAccel must be absent so the portal backend is selected");

    FakePortal portal;
    require(bus.registerVirtualObject(QString::fromLatin1(kPortalPath), &portal,
                                      QDBusConnection::SingleNode),
            "fake portal object registers");
    require(bus.registerService(QString::fromLatin1(kPortalService)),
            "fake portal service registers");
    require(bus.interface()->serviceOwner(QString::fromLatin1(kPortalService)).value() ==
                bus.baseService(),
            "the fake portal owns the portal service name");

    auto backend = snow_shot::presentation::createLinuxGlobalShortcutBackend();
    require(backend != nullptr, "an adaptive shortcut backend is created");
    int activatedRegistration = -1;
    backend->setActivationHandler(
        [&](int registrationId) { activatedRegistration = registrationId; });
    const snow_shot::shortcuts::ShortcutBinding binding(QStringLiteral("Ctrl+Alt+T"));
    require(backend->validateShortcut(binding).supported,
            "the portal backend accepts a convertible shortcut");
    const auto registration =
        backend->registerStableShortcut(7, QStringLiteral("screenshot.copy"), binding);
    require(registration.registered, "shortcut registration is accepted");

    waitUntil([&] { return portal.shortcuts.contains(QStringLiteral("screenshot.copy")); }, 5000,
              "BindShortcuts reaches the portal");
    const QVariantMap options = portal.shortcuts.value(QStringLiteral("screenshot.copy"));
    require(options.value(QStringLiteral("preferred_trigger")).toString() ==
                QStringLiteral("CTRL+ALT+t"),
            "Qt shortcut text is converted to the XDG trigger format");
    require(options.value(QStringLiteral("description"))
                .toString()
                .contains(QStringLiteral("Ctrl+Alt+T")),
            "the description carries the human-readable shortcut");

    portal.emitActivated(QStringLiteral("screenshot.copy"));
    waitUntil([&] { return activatedRegistration == 7; }, 3000,
              "Activated is routed to the registration id");

    backend->unregisterShortcut(7);
    backend.reset();
    bus.unregisterObject(QString::fromLatin1(kPortalPath));
    bus.unregisterService(QString::fromLatin1(kPortalService));
    std::printf("portal global shortcut tests passed\n");
    return 0;
}
