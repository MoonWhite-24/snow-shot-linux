// SPDX-License-Identifier: Apache-2.0
// Qt 6.8 compatibility: QWidget::setAccessibleIdentifier()/accessibleIdentifier()
// were introduced in Qt 6.9. Map them to accessibleName on older Qt.
#pragma once
#include <QWidget>
#include <QtGlobal>

namespace snow_linux_compat {
inline void setAccessibleIdentifier(QWidget* widget, const QString& value) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    widget->setAccessibleIdentifier(value);
#else
    Q_UNUSED(widget);
    Q_UNUSED(value);
    // Qt 6.8 has no independent accessibility identifier. The widget's
    // objectName already serves this role in Qt's accessibility bridge.
#endif
}
} // namespace snow_linux_compat
