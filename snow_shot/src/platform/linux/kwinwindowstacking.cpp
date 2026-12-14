// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/kwinwindowstacking.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QPoint>
#include <QPointer>
#include <QStandardPaths>
#include <QTimer>
#include <QVariant>
#include <QWidget>

namespace snow_shot::platform::linux {
namespace {
constexpr auto kKWinService = "org.kde.KWin";
constexpr auto kScriptingPath = "/Scripting";
constexpr auto kScriptingInterface = "org.kde.kwin.Scripting";
constexpr auto kScriptPluginName = "snow-shot-keep-above";
// Presented as the window caption. The suffix toggles the stacking band; the
// title itself is hidden from task lists by the same script.
constexpr auto kPinnedTitle = "Snow Shot Pin";
constexpr auto kNormalSuffix = " [normal]";
constexpr auto kPositionProperty = "snowShotPinPosition";

bool onKdeWayland() {
    if (!QGuiApplication::platformName().startsWith(QStringLiteral("wayland")))
        return false;
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected() || bus.interface() == nullptr)
        return false;
    // Being on Wayland is not enough: GNOME and wlroots compositors have no
    // KWin scripting, and mutating the caption there would only change the
    // window title without any stacking effect.
    return bus.interface()->isServiceRegistered(QStringLiteral("org.kde.KWin")).value();
}

bool keepAboveFromTitle(const QString& title) {
    return !title.endsWith(QString::fromLatin1(kNormalSuffix));
}

QString pinnedTitle(const QWidget* window, bool keepAbove) {
    QString title = QString::fromLatin1(kPinnedTitle);
    const QVariant pending = window != nullptr ? window->property(kPositionProperty) : QVariant();
    if (pending.isValid()) {
        const QPoint position = pending.toPoint();
        title += QStringLiteral(" @%1,%2").arg(position.x()).arg(position.y());
    }
    if (!keepAbove)
        title += QString::fromLatin1(kNormalSuffix);
    return title;
}

QString watcherScript() {
    return QStringLiteral(R"JS(
(function () {
    var pid = %1;
    var marker = '%2';
    var normalSuffix = '%3';
    // xdg_toplevel has no position request, but KWin owns the surface and can
    // place it. The app briefly appends " @x,y" (global logical coordinates)
    // to the caption; parse that marker and move the window's frame once.
    function positionFromCaption(caption) {
        var at = caption.indexOf(' @');
        if (at < 0)
            return null;
        var value = caption.substring(at + 2);
        var space = value.indexOf(' ');
        if (space >= 0)
            value = value.substring(0, space);
        var comma = value.indexOf(',');
        if (comma <= 0 || comma + 1 >= value.length)
            return null;
        var x = parseInt(value.substring(0, comma), 10);
        var y = parseInt(value.substring(comma + 1), 10);
        if (isNaN(x) || isNaN(y))
            return null;
        return {x: x, y: y};
    }
    function apply(w) {
        if (!w || w.pid !== pid || !w.normalWindow)
            return;
        var caption = w.caption || '';
        if (caption.indexOf(marker) !== 0)
            return;
        // Qt::Tool has no Wayland equivalent; keep pins out of task lists just
        // like the Windows tool-window style does.
        w.skipTaskbar = true;
        w.skipSwitcher = true;
        w.keepAbove = caption.indexOf(normalSuffix) < 0;
        var position = positionFromCaption(caption);
        if (position === null)
            return;
        var geometry = w.frameGeometry;
        geometry.x = position.x;
        geometry.y = position.y;
        w.frameGeometry = geometry;
    }
    function watch(w) {
        apply(w);
        if (w)
            w.captionChanged.connect(function () { apply(w); });
    }
    workspace.windowList().forEach(watch);
    workspace.windowAdded.connect(watch);
    console.info('snow-shot pin watcher ready pid=' + pid);
})();
)JS")
        .arg(QCoreApplication::applicationPid())
        .arg(QString::fromLatin1(kPinnedTitle), QString::fromLatin1(kNormalSuffix));
}

bool loadWatcher() {
    if (!onKdeWayland())
        return false;
    QDBusInterface scripting(QString::fromLatin1(kKWinService), QString::fromLatin1(kScriptingPath),
                             QString::fromLatin1(kScriptingInterface),
                             QDBusConnection::sessionBus());
    if (!scripting.isValid())
        return false;

    QString directory = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (directory.isEmpty())
        directory = QDir::tempPath();
    directory += QStringLiteral("/snow_shot");
    if (!QDir().mkpath(directory))
        return false;
    const QString path = directory + QStringLiteral("/keep-above.js");
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QByteArray contents = watcherScript().toUtf8();
    if (file.write(contents) != contents.size())
        return false;
    file.close();

    // A previous instance of this process may have left the plugin loaded
    // (KWin keeps scripts for the whole session).
    scripting.call(QStringLiteral("unloadScript"), QString::fromLatin1(kScriptPluginName));
    const QDBusMessage loaded =
        scripting.call(QStringLiteral("loadScript"), path, QString::fromLatin1(kScriptPluginName));
    if (loaded.type() == QDBusMessage::ErrorMessage)
        return false;
    const QDBusMessage started = scripting.call(QStringLiteral("start"));
    return started.type() != QDBusMessage::ErrorMessage;
}

bool watcherAvailable() {
    static bool loaded = false;
    if (!loaded)
        loaded = loadWatcher();
    return loaded;
}
} // namespace

bool kwinScriptingAvailable() {
    if (!onKdeWayland())
        return false;
    QDBusInterface scripting(QString::fromLatin1(kKWinService), QString::fromLatin1(kScriptingPath),
                             QString::fromLatin1(kScriptingInterface),
                             QDBusConnection::sessionBus());
    return scripting.isValid();
}

void applyWindowKeepAbove(QWidget* window, bool keepAbove) {
    if (!window || !onKdeWayland())
        return;
    const QString title = pinnedTitle(window, keepAbove);
    if (window->windowTitle() != title)
        window->setWindowTitle(title);
    static_cast<void>(watcherAvailable());
}

void applyWindowPosition(QWidget* window, const QPoint& globalLogicalTopLeft) {
    if (!window || !onKdeWayland())
        return;
    const bool keepAbove = keepAboveFromTitle(window->windowTitle());
    window->setProperty(kPositionProperty, globalLogicalTopLeft);
    const QString title = pinnedTitle(window, keepAbove);
    if (window->windowTitle() != title)
        window->setWindowTitle(title);
    static_cast<void>(watcherAvailable());
    // The coordinates are an internal placement hint, not part of the visible
    // caption. Keep them only long enough for the compositor script to react;
    // a newer placement request replaces the pending value.
    const QPointer<QWidget> guard(window);
    QTimer::singleShot(1500, window, [guard, globalLogicalTopLeft]() {
        if (guard.isNull() ||
            guard->property(kPositionProperty).toPoint() != globalLogicalTopLeft) {
            return;
        }
        guard->setProperty(kPositionProperty, QVariant());
        const bool stillKeepAbove = keepAboveFromTitle(guard->windowTitle());
        const QString cleaned = pinnedTitle(guard.data(), stillKeepAbove);
        if (guard->windowTitle() != cleaned)
            guard->setWindowTitle(cleaned);
    });
}
} // namespace snow_shot::platform::linux
