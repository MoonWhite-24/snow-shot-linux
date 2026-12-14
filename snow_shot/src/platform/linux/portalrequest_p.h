// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_PORTALREQUEST_P_H
#define SNOW_SHOT_PLATFORM_LINUX_PORTALREQUEST_P_H

#include <QObject>
#include <QVariantMap>

#include <functional>

namespace snow_shot::platform::linux {

// Small QObject used as the receiver for org.freedesktop.portal.Request
// Response signals. QtDBus string-based connections require a QObject slot.
class PortalRequestReceiver final : public QObject {
    Q_OBJECT

  public:
    using Callback = std::function<void(uint, const QVariantMap&)>;
    explicit PortalRequestReceiver(QObject* parent = nullptr) : QObject(parent) {}
    Callback callback;

  public slots:
    void response(uint code, const QVariantMap& results) {
        if (callback)
            callback(code, results);
    }
};

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_PORTALREQUEST_P_H
