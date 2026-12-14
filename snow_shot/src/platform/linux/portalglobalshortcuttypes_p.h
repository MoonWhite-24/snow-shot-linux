// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_PORTALGLOBALSHORTCUTTYPES_P_H
#define SNOW_SHOT_PLATFORM_LINUX_PORTALGLOBALSHORTCUTTYPES_P_H

#include <QDBusArgument>
#include <QList>
#include <QMetaType>
#include <QString>
#include <QVariantMap>

namespace snow_shot::presentation {

// Wire representation of a(sa{sv}) used by GlobalShortcuts.BindShortcuts.
struct PortalShortcut {
    QString id;
    QVariantMap options;
};

inline QDBusArgument& operator<<(QDBusArgument& argument, const PortalShortcut& shortcut) {
    argument.beginStructure();
    argument << shortcut.id << shortcut.options;
    argument.endStructure();
    return argument;
}

inline const QDBusArgument& operator>>(const QDBusArgument& argument, PortalShortcut& shortcut) {
    argument.beginStructure();
    argument >> shortcut.id >> shortcut.options;
    argument.endStructure();
    return argument;
}

} // namespace snow_shot::presentation

Q_DECLARE_METATYPE(snow_shot::presentation::PortalShortcut)
Q_DECLARE_METATYPE(QList<snow_shot::presentation::PortalShortcut>)

#endif
