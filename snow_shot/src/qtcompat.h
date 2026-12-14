// SPDX-License-Identifier: GPL-3.0-or-later
// Qt 6.8 compatibility helpers.
#pragma once
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <QDataStream>
#include <QImageReader>
#include <QPainter>

namespace snow_qt_compat {
// Snow Shot pins the QDataStream format to Qt 6.11. Qt 6.8 has no Qt_6_11
// enum value; the serialized layout for the types used here is unchanged,
// so use the newest available version on older Qt.
#if QT_VERSION >= QT_VERSION_CHECK(6, 11, 0)
inline constexpr QDataStream::Version kStreamVersion = QDataStream::Qt_6_11;
#else
inline constexpr QDataStream::Version kStreamVersion = QDataStream::Qt_DefaultCompiledVersion;
#endif
}

namespace snow_qt_compat {
inline QString fromRawUtf16(const char16_t* data, qsizetype size) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    return QString::fromRawData(data, size);
#else
    // QChar and char16_t are both 16-bit and layout-compatible; Qt 6.8's
    // fromRawData overload only accepts QChar*.
    return QString::fromRawData(reinterpret_cast<const QChar*>(data), size);
#endif
}
inline QString fromRawView(QStringView value) {
    // QStringView::toString() works on all supported Qt versions (6.8+).
    return value.toString();
}
// Qt 6.8 lacks operator+ between QString and QStringView.
inline QString viewToString(QStringView value) { return value.toString(); }
// Qt 6.9 added QImageReader::effectiveSize(); on Qt 6.8 derive it from the
// encoded size plus the EXIF orientation transformation.
// Qt 6.9 added QPainterStateGuard (RAII save/restore); provide it on 6.8.
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
class QPainterStateGuard {
  public:
    explicit QPainterStateGuard(QPainter* painter) : m_painter(painter) {
        if (m_painter) m_painter->save();
    }
    explicit QPainterStateGuard(QPainter& painter) : m_painter(&painter) { m_painter->save(); }
    ~QPainterStateGuard() { if (m_painter) m_painter->restore(); }
    QPainterStateGuard(const QPainterStateGuard&) = delete;
    QPainterStateGuard& operator=(const QPainterStateGuard&) = delete;
  private:
    QPainter* m_painter;
};
#endif
inline QSize imageReaderEffectiveSize(const QImageReader& reader) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    return reader.effectiveSize();
#else
    QSize size = reader.size();
    if (!size.isValid())
        return size;
    // Every quarter-turn transformation carries the Rotate90 flag; they swap
    // the effective width and height.
    if (reader.transformation() & QImageIOHandler::TransformationRotate90)
        size.transpose();
    return size;
#endif
}
} // namespace snow_qt_compat

#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
// Code uses QPainterStateGuard unqualified; expose the compat type globally.
using snow_qt_compat::QPainterStateGuard;
#endif
