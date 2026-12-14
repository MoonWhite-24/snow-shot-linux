// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/portalscreenshot.h"
#include "portalrequest_p.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusReply>
#include <QDebug>
#include <QEventLoop>
#include <QFile>
#include <QTimer>
#include <QUrl>
#include <QUuid>

namespace snow_shot::platform::linux {
namespace {

const QString kPortalService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kPortalPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString kScreenshotInterface = QStringLiteral("org.freedesktop.portal.Screenshot");
const QString kPropertiesInterface = QStringLiteral("org.freedesktop.DBus.Properties");
const QString kRequestInterface = QStringLiteral("org.freedesktop.portal.Request");

QString predictedRequestPath(const QDBusConnection& bus, const QString& token) {
    const QString sender = bus.baseService().mid(1).replace(QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
}

} // namespace

PortalScreenshot::Capabilities PortalScreenshot::capabilities() {
    Capabilities capabilities;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || bus.interface() == nullptr)
        return capabilities;
    const QDBusReply<bool> registered = bus.interface()->isServiceRegistered(kPortalService);
    if (!registered.isValid() || !registered.value())
        return capabilities;

    QDBusMessage message = QDBusMessage::createMethodCall(
        kPortalService, kPortalPath, kPropertiesInterface, QStringLiteral("GetAll"));
    message << kScreenshotInterface;
    QDBusPendingCallWatcher watcher(bus.asyncCall(message, 5000));
    QEventLoop loop;
    QObject::connect(&watcher, &QDBusPendingCallWatcher::finished, &loop, &QEventLoop::quit);
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(5000);
    loop.exec();

    const QDBusMessage reply = watcher.reply();
    if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty()) {
        qWarning().noquote() << "Screenshot portal capability query failed:"
                             << (reply.type() == QDBusMessage::ErrorMessage
                                     ? reply.errorMessage()
                                     : QStringLiteral("empty reply"));
        return capabilities;
    }
    // Compound a{sv} arguments arrive as QDBusArgument in a raw reply message;
    // qdbus_cast runs the registered QVariantMap demarshaller.
    const QVariantMap properties = qdbus_cast<QVariantMap>(reply.arguments().first());
    // Version is exposed as a uint; be tolerant of portals returning an int.
    capabilities.version = properties.value(QStringLiteral("version")).toInt();
    capabilities.targets = properties.value(QStringLiteral("AvailableTargets")).toUInt();
    capabilities.available = capabilities.version > 0;
    return capabilities;
}

PortalScreenshot::Result PortalScreenshot::capture(bool interactive, unsigned target,
                                                   int timeoutMs) {
    Result result;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        result.error = QStringLiteral("Session D-Bus is not available");
        return result;
    }

    const Capabilities caps = capabilities();
    if (!caps.available) {
        result.error = QStringLiteral("The desktop portal does not expose screenshot capture");
        return result;
    }

    const QString token =
        QStringLiteral("snowshot") + QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString path = predictedRequestPath(bus, token);

    PortalRequestReceiver receiver;
    PortalRequestReceiver alternateReceiver;
    QEventLoop loop;
    bool done = false;
    uint code = 2;
    QVariantMap response;
    QString methodError;
    QString alternatePath;
    const auto handleResponse = [&](uint responseCode, const QVariantMap& results) {
        if (done)
            return;
        code = responseCode;
        response = results;
        done = true;
        loop.quit();
    };
    receiver.callback = handleResponse;
    alternateReceiver.callback = handleResponse;
    if (!bus.connect(kPortalService, path, kRequestInterface, QStringLiteral("Response"), &receiver,
                     SLOT(response(uint, QVariantMap)))) {
        result.error = QStringLiteral("Could not subscribe to the portal response");
        return result;
    }

    QVariantMap options{{QStringLiteral("handle_token"), token},
                        {QStringLiteral("modal"), false},
                        {QStringLiteral("interactive"), interactive}};
    if (target != 0 && caps.version >= 3 && (caps.targets & target) != 0)
        options.insert(QStringLiteral("target"), target);

    QDBusMessage message = QDBusMessage::createMethodCall(
        kPortalService, kPortalPath, kScreenshotInterface, QStringLiteral("Screenshot"));
    message.setArguments({QString(), options});
    QDBusPendingCallWatcher watcher(bus.asyncCall(message, 10000));
    QObject::connect(
        &watcher, &QDBusPendingCallWatcher::finished, &loop, [&](QDBusPendingCallWatcher* call) {
            const QDBusMessage reply = call->reply();
            if (reply.type() == QDBusMessage::ErrorMessage) {
                methodError = reply.errorMessage();
                loop.quit();
                return;
            }
            // Listen on the returned request handle as well, for
            // implementations that ignore handle_token.
            if (!reply.arguments().isEmpty() && !done) {
                const QString returned = reply.arguments().first().value<QDBusObjectPath>().path();
                if (!returned.isEmpty() && returned != path) {
                    alternatePath = returned;
                    bus.connect(kPortalService, alternatePath, kRequestInterface,
                                QStringLiteral("Response"), &alternateReceiver,
                                SLOT(response(uint, QVariantMap)));
                }
            }
        });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(timeoutMs);
    loop.exec();

    bus.disconnect(kPortalService, path, kRequestInterface, QStringLiteral("Response"), &receiver,
                   SLOT(response(uint, QVariantMap)));
    if (!alternatePath.isEmpty()) {
        bus.disconnect(kPortalService, alternatePath, kRequestInterface, QStringLiteral("Response"),
                       &alternateReceiver, SLOT(response(uint, QVariantMap)));
    }
    if (!methodError.isEmpty()) {
        result.error = methodError;
        return result;
    }
    if (!done) {
        result.error = QStringLiteral("The screenshot portal did not answer");
        return result;
    }
    if (code != 0) {
        result.cancelled = code == 1;
        result.error = result.cancelled ? QStringLiteral("Screenshot capture was canceled")
                                        : QStringLiteral("The screenshot portal rejected the "
                                                         "request");
        return result;
    }

    const QString uri = response.value(QStringLiteral("uri")).toString();
    if (uri.isEmpty()) {
        result.error = QStringLiteral("The screenshot portal returned no image");
        return result;
    }
    QUrl url(uri);
    QString localPath = url.isLocalFile() ? url.toLocalFile() : uri;
    if (localPath.startsWith(QLatin1String("file://")))
        localPath = QUrl(localPath).toLocalFile();
    QImage image(localPath);
    // The portal writes a temporary file; the application owns the pixels from
    // here on, so remove the on-disk copy instead of leaving captures behind.
    QFile::remove(localPath);
    if (image.isNull()) {
        result.error = QStringLiteral("Could not read the screenshot returned by the portal");
        return result;
    }
    result.image = std::move(image);
    return result;
}

} // namespace snow_shot::platform::linux
