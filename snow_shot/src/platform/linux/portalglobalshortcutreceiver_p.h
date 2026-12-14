// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_PORTALGLOBALSHORTCUTRECEIVER_P_H
#define SNOW_SHOT_PLATFORM_LINUX_PORTALGLOBALSHORTCUTRECEIVER_P_H

#include <QDBusObjectPath>
#include <QObject>
#include <QVariantMap>

#include <functional>

namespace snow_shot::presentation {

// Receives org.freedesktop.portal.GlobalShortcuts activation signals.
class PortalGlobalShortcutSignalReceiver final : public QObject {
    Q_OBJECT

  public:
    explicit PortalGlobalShortcutSignalReceiver(QObject* parent = nullptr) : QObject(parent) {}

    std::function<void(const QString& shortcutId)> activated;
    std::function<void(const QString& shortcutId)> deactivated;

  public slots:
    void handleActivated(const QDBusObjectPath& session, const QString& shortcutId,
                         qulonglong timestamp, const QVariantMap& options) {
        Q_UNUSED(session);
        Q_UNUSED(timestamp);
        Q_UNUSED(options);
        if (activated)
            activated(shortcutId);
    }

    void handleDeactivated(const QDBusObjectPath& session, const QString& shortcutId,
                           qulonglong timestamp, const QVariantMap& options) {
        Q_UNUSED(session);
        Q_UNUSED(timestamp);
        Q_UNUSED(options);
        if (deactivated)
            deactivated(shortcutId);
    }
};

// Receiver for org.freedesktop.portal.Request responses. Kept separate from
// portalrequest_p.h so the shortcut library owns exactly one moc copy.
class PortalShortcutRequestReceiver final : public QObject {
    Q_OBJECT

  public:
    explicit PortalShortcutRequestReceiver(QObject* parent = nullptr) : QObject(parent) {}
    std::function<void(uint, const QVariantMap&)> callback;

  public slots:
    void response(uint code, const QVariantMap& results) {
        if (callback)
            callback(code, results);
    }
};

} // namespace snow_shot::presentation

#endif
