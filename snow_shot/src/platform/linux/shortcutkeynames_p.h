// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_SHORTCUTKEYNAMES_P_H
#define SNOW_SHOT_PLATFORM_LINUX_SHORTCUTKEYNAMES_P_H

#include <QChar>
#include <QKeySequence>
#include <QString>
#include <Qt>

namespace snow_shot::platform::linux {

// XKB keysym name for a Qt key, shared by the portal trigger format
// (CTRL+ALT+t) and the X11 XStringToKeysym path.
inline QString xkbKeyNameForQtKey(Qt::Key key) {
    switch (key) {
    case Qt::Key_Escape:
        return QStringLiteral("Escape");
    case Qt::Key_Tab:
        return QStringLiteral("Tab");
    case Qt::Key_Backtab:
        return QStringLiteral("ISO_Left_Tab");
    case Qt::Key_Backspace:
        return QStringLiteral("BackSpace");
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return QStringLiteral("Return");
    case Qt::Key_Insert:
        return QStringLiteral("Insert");
    case Qt::Key_Delete:
        return QStringLiteral("Delete");
    case Qt::Key_Home:
        return QStringLiteral("Home");
    case Qt::Key_End:
        return QStringLiteral("End");
    case Qt::Key_Left:
        return QStringLiteral("Left");
    case Qt::Key_Right:
        return QStringLiteral("Right");
    case Qt::Key_Up:
        return QStringLiteral("Up");
    case Qt::Key_Down:
        return QStringLiteral("Down");
    case Qt::Key_PageUp:
        return QStringLiteral("Page_Up");
    case Qt::Key_PageDown:
        return QStringLiteral("Page_Down");
    case Qt::Key_CapsLock:
        return QStringLiteral("Caps_Lock");
    case Qt::Key_NumLock:
        return QStringLiteral("Num_Lock");
    case Qt::Key_ScrollLock:
        return QStringLiteral("Scroll_Lock");
    case Qt::Key_Print:
        return QStringLiteral("Print");
    case Qt::Key_Pause:
        return QStringLiteral("Pause");
    case Qt::Key_Menu:
        return QStringLiteral("Menu");
    case Qt::Key_Space:
        return QStringLiteral("space");
    default:
        break;
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F35)
        return QStringLiteral("F%1").arg(int(key) - int(Qt::Key_F1) + 1);
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return QChar(key).toLower();
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return QChar(key);
    const QString fallback = QKeySequence(key).toString(QKeySequence::PortableText);
    QString sanitized;
    for (const QChar character : fallback) {
        if (character.isLetterOrNumber() || character == QLatin1Char('_'))
            sanitized.append(character);
    }
    return sanitized;
}

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_SHORTCUTKEYNAMES_P_H
