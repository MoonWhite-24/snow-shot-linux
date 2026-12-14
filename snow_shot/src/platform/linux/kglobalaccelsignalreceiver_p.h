#ifndef SNOW_SHOT_PLATFORM_LINUX_GLOBALSHORTCUTBACKEND_P_H
#define SNOW_SHOT_PLATFORM_LINUX_GLOBALSHORTCUTBACKEND_P_H

#include <QObject>
#include <QString>

#include <functional>

namespace snow_shot::presentation {

// Qt 6.8's QDBusConnection has no functor overload for signal subscriptions,
// so KGlobalAccel activation goes through this QObject slot.
class KGlobalAccelSignalReceiver final : public QObject {
    Q_OBJECT

  public:
    std::function<void(const QString& component, const QString& action)> shortcutPressed;

  public slots:
    void handleShortcutPressed(const QString& component, const QString& action, qlonglong) {
        if (shortcutPressed) {
            shortcutPressed(component, action);
        }
    }
};

} // namespace snow_shot::presentation

#endif // SNOW_SHOT_PLATFORM_LINUX_GLOBALSHORTCUTBACKEND_P_H
