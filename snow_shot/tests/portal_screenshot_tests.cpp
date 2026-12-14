// SPDX-License-Identifier: GPL-3.0-or-later
// Exercises the xdg-desktop-portal Screenshot fallback against a fake portal on
// a private session bus: capabilities, request options, response decoding and
// temporary-file cleanup.
#include "snow_shot/platform/linux/portalscreenshot.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

constexpr auto kPortalService = "org.freedesktop.portal.Desktop";
constexpr auto kPortalPath = "/org/freedesktop/portal/desktop";
constexpr auto kScreenshotInterface = "org.freedesktop.portal.Screenshot";
constexpr auto kRequestInterface = "org.freedesktop.portal.Request";

QString requestPathFor(const QString& token) {
    const QString sender = QDBusConnection::sessionBus().baseService().mid(1).replace(
        QLatin1Char('.'), QLatin1Char('_'));
    return QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
}

class FakePortal final : public QDBusVirtualObject {
  public:
    explicit FakePortal(QTemporaryDir* directory, QObject* parent = nullptr)
        : QDBusVirtualObject(parent), m_directory(directory) {}

    QString introspect(const QString&) const override {
        return {};
    }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        if (message.interface() == QStringLiteral("org.freedesktop.DBus.Properties") &&
            message.member() == QStringLiteral("GetAll")) {
            const QVariantMap properties{
                {QStringLiteral("version"), uint(3)},
                {QStringLiteral("AvailableTargets"), uint(availableTargets)}};
            connection.send(message.createReply({QVariant::fromValue(QVariantMap(properties))}));
            return true;
        }
        if (message.interface() != QLatin1String(kScreenshotInterface))
            return false;
        if (message.member() != QStringLiteral("Screenshot"))
            return false;

        lastCallOptions = qdbus_cast<QVariantMap>(message.arguments().value(1));
        lastParentWindow = message.arguments().value(0).toString();
        ++callCount;

        const QString token = lastCallOptions.value(QStringLiteral("handle_token")).toString();
        const QString path = token.isEmpty()
                                 ? QStringLiteral("/org/freedesktop/portal/desktop/request/fake/x")
                                 : requestPathFor(token);
        connection.send(message.createReply({QVariant::fromValue(QDBusObjectPath(path))}));

        const int responseCode = nextResponseCode;
        nextResponseCode = 0;
        QTimer::singleShot(50, this, [this, connection, path, responseCode] {
            QVariantMap results;
            if (responseCode == 0) {
                filePath = m_directory->filePath(QStringLiteral("portal-shot.png"));
                QImage image(4, 3, QImage::Format_RGB32);
                image.fill(Qt::darkGreen);
                image.save(filePath, "PNG");
                results.insert(QStringLiteral("uri"), QUrl::fromLocalFile(filePath).toString());
            }
            QDBusMessage response =
                QDBusMessage::createSignal(path, kRequestInterface, QStringLiteral("Response"));
            response << uint(responseCode) << results;
            connection.send(response);
        });
        return true;
    }

    QTemporaryDir* m_directory;
    unsigned availableTargets = 15;
    int nextResponseCode = 0;
    int callCount = 0;
    QVariantMap lastCallOptions;
    QString lastParentWindow;
    QString filePath;
};
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QDBusConnection bus = QDBusConnection::sessionBus();
    require(bus.isConnected(), "private session bus is available");

    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory is available");
    FakePortal portal(&directory);
    require(bus.registerVirtualObject(QString::fromLatin1(kPortalPath), &portal,
                                      QDBusConnection::SingleNode),
            "fake portal object registers");
    require(bus.registerService(QString::fromLatin1(kPortalService)),
            "fake portal service registers");

    using snow_shot::platform::linux::PortalScreenshot;
    const PortalScreenshot::Capabilities capabilities = PortalScreenshot::capabilities();
    require(capabilities.available, "the Screenshot portal is detected");
    require(capabilities.version == 3, "the portal version is parsed");
    require(capabilities.targets == 15, "the advertised targets are parsed");

    const PortalScreenshot::Result captured =
        PortalScreenshot::capture(false, PortalScreenshot::Screen);
    require(captured.ok(), "a full screenshot is decoded");
    require(captured.image.size() == QSize(4, 3), "the portal image keeps its pixel size");
    require(portal.lastCallOptions.value(QStringLiteral("interactive")).toBool() == false,
            "non-interactive capture is requested");
    require(portal.lastCallOptions.value(QStringLiteral("target")).toUInt() == 1,
            "the advertised screen target is forwarded");
    require(!portal.lastCallOptions.value(QStringLiteral("handle_token")).toString().isEmpty(),
            "a request token is sent");
    require(portal.lastParentWindow.isEmpty(), "no parent window is used");
    require(!QFile::exists(portal.filePath), "the portal temporary file is removed after decoding");

    portal.availableTargets = 1;
    const PortalScreenshot::Result activeWindow =
        PortalScreenshot::capture(false, PortalScreenshot::ActiveWindow);
    require(activeWindow.ok(), "an unadvertised target falls back to a plain capture");
    require(!portal.lastCallOptions.contains(QStringLiteral("target")),
            "an unadvertised target is not forwarded");

    portal.availableTargets = 15;
    portal.nextResponseCode = 1;
    const PortalScreenshot::Result cancelled =
        PortalScreenshot::capture(true, PortalScreenshot::Area);
    require(cancelled.cancelled, "a user cancellation is reported");
    require(cancelled.image.isNull(), "a cancelled capture carries no image");
    require(portal.lastCallOptions.value(QStringLiteral("interactive")).toBool(),
            "the compositor picker is requested in interactive mode");

    // The capture worker runs portal requests on its own thread with a nested
    // event loop; exercise the same shape here.
    portal.nextResponseCode = 0;
    std::atomic_bool finished{false};
    PortalScreenshot::Result threaded;
    std::thread worker([&] {
        threaded = PortalScreenshot::capture(false, PortalScreenshot::Screen);
        finished.store(true, std::memory_order_release);
    });
    QElapsedTimer timer;
    timer.start();
    while (!finished.load(std::memory_order_acquire) && timer.elapsed() < 5000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    worker.join();
    require(finished.load(std::memory_order_acquire),
            "the worker-thread capture completes");
    require(threaded.ok(), "the portal screenshot works from a worker thread");

    bus.unregisterObject(QString::fromLatin1(kPortalPath));
    bus.unregisterService(QString::fromLatin1(kPortalService));
    std::printf("portal screenshot tests passed\n");
    return 0;
}
