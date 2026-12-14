// SPDX-License-Identifier: GPL-3.0-or-later
// Global shortcuts on KDE Plasma: org.kde.kglobalaccel (KGlobalAccel) D-Bus API.
// The service owns the compositor-level key grabs; the application registers
// action IDs and receives activation signals on its per-component object.
#include "../../presentation/services/globalshortcutbackend_p.h"
#include "kglobalaccelsignalreceiver_p.h"
#include "portalglobalshortcutreceiver_p.h"
#include "portalglobalshortcuttypes_p.h"
#include "shortcutkeynames_p.h"
#include "x11globalshortcutbackend_p.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDebug>
#include <QEventLoop>
#include <QHash>
#include <QKeySequence>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QUuid>

#include <memory>

namespace snow_shot::presentation {
namespace {

const QString kService = QStringLiteral("org.kde.kglobalaccel");
const QString kPath = QStringLiteral("/kglobalaccel");
const QString kInterface = QStringLiteral("org.kde.KGlobalAccel");
const QString kComponentInterface = QStringLiteral("org.kde.kglobalaccel.Component");
// The component name becomes part of a D-Bus object path, so keep it to
// [A-Za-z0-9_]. KGlobalAccel stores per-component shortcuts in
// kglobalshortcutsrc and shows the friendly name in System Settings.
const QString kComponentUnique = QStringLiteral("snow_shot");
const QString kComponentFriendly = QStringLiteral("Snow Shot");
// KGlobalAccel::SetPresent: apply the keys as the current (active) shortcut.
// NoAutoloading forces the keys we pass: without it libkglobalacceld treats a
// known action as autoloaded and returns its saved keys (empty for an action
// whose earlier run never stored a shortcut) instead of applying ours.
constexpr uint kSetPresent = 2;
constexpr uint kNoAutoloading = 0x4;

QString actionUniqueFor(int registrationId) {
    return QStringLiteral("action_%1").arg(registrationId);
}

class KGlobalAccelBackend final : public GlobalShortcutBackend {
  public:
    KGlobalAccelBackend() {
        const QDBusConnection bus = QDBusConnection::sessionBus();
        m_available = bus.isConnected() && bus.interface() != nullptr &&
                      bus.interface()->isServiceRegistered(kService).value();
        if (m_available) {
            m_interface = std::make_unique<QDBusInterface>(kService, kPath, kInterface, bus);
            m_interface->setTimeout(3000);
        }
    }

    ~KGlobalAccelBackend() override {
        // Deleting the receiver drops the D-Bus signal subscription.
        m_receiver.reset();
        for (auto it = m_actionIdLists.cbegin(); it != m_actionIdLists.cend(); ++it) {
            QDBusMessage message = QDBusMessage::createMethodCall(kService, kPath, kInterface,
                                                                  QStringLiteral("unRegister"));
            message.setArguments({QVariant::fromValue(it.value())});
            QDBusConnection::sessionBus().call(message, QDBus::NoBlock);
        }
    }

    void setActivationHandler(ActivationHandler handler) override {
        m_handler = std::move(handler);
    }

    [[nodiscard]] bool available() const {
        return m_available;
    }

    [[nodiscard]] GlobalShortcutValidationResult
    validateShortcut(const shortcuts::ShortcutBinding& binding) const override {
        GlobalShortcutValidationResult result;
        result.binding = binding;
        result.shortcut = binding.portableText;
        if (!m_available) {
            result.failureReason = GlobalShortcutFailureReason::UnsupportedPlatform;
            return result;
        }
        const QKeySequence sequence(binding.portableText);
        if (sequence.isEmpty()) {
            result.failureReason = GlobalShortcutFailureReason::InvalidShortcut;
            return result;
        }
        if (m_interface != nullptr) {
            const QDBusMessage reply =
                m_interface->call(QStringLiteral("isGlobalShortcutAvailable"),
                                  sequence[0].toCombined(), kComponentUnique);
            if (reply.type() != QDBusMessage::ErrorMessage && !reply.arguments().isEmpty() &&
                !reply.arguments().first().toBool()) {
                result.failureReason = GlobalShortcutFailureReason::AlreadyInUse;
                return result;
            }
        }
        result.supported = true;
        result.failureReason = GlobalShortcutFailureReason::None;
        return result;
    }

    GlobalShortcutBackendResult
    registerShortcut(int registrationId, const shortcuts::ShortcutBinding& binding) override {
        return registerWithActionId(registrationId, actionUniqueFor(registrationId), binding);
    }

    GlobalShortcutBackendResult
    registerStableShortcut(int registrationId, const QString& persistentId,
                           const shortcuts::ShortcutBinding& binding) override {
        return registerWithActionId(registrationId, persistentId, binding);
    }

    void unregisterShortcut(int registrationId) override {
        const QStringList actionId = m_actionIdLists.take(registrationId);
        if (actionId.isEmpty() || m_interface == nullptr) {
            return;
        }
        m_actionIds.remove(actionId.value(1));
        const QDBusMessage reply = m_interface->call(QStringLiteral("unRegister"), actionId);
        Q_UNUSED(reply);
    }

  private:
    GlobalShortcutBackendResult registerWithActionId(int registrationId,
                                                     const QString& actionUnique,
                                                     const shortcuts::ShortcutBinding& binding) {
        if (!m_available || m_interface == nullptr) {
            return {false, GlobalShortcutFailureReason::UnsupportedPlatform, 0};
        }
        const QKeySequence sequence(binding.portableText);
        if (sequence.isEmpty()) {
            return {false, GlobalShortcutFailureReason::InvalidShortcut, 0};
        }

        const QStringList actionId{kComponentUnique, actionUnique, kComponentFriendly,
                                   QStringLiteral("Snow Shot shortcut %1").arg(registrationId)};
        removeInheritedActions();
        const QDBusMessage registerReply =
            m_interface->call(QStringLiteral("doRegister"), actionId);
        if (registerReply.type() == QDBusMessage::ErrorMessage) {
            qWarning().noquote() << "KGlobalAccel doRegister failed:"
                                 << registerReply.errorMessage();
            return {false, GlobalShortcutFailureReason::SystemError, 0};
        }
        // Track the action before applying keys so every failure path below can
        // unregister it again instead of leaving an empty action behind.
        m_actionIdLists.insert(registrationId, actionId);
        ensureSignalReceiver();

        const QDBusMessage setReply =
            m_interface->call(QStringLiteral("setShortcut"), actionId,
                              QVariant::fromValue(QList<int>{sequence[0].toCombined()}),
                              kSetPresent | kNoAutoloading);
        if (setReply.type() == QDBusMessage::ErrorMessage) {
            qWarning().noquote() << "KGlobalAccel setShortcut failed:" << setReply.errorMessage();
            unregisterShortcut(registrationId);
            return {false, GlobalShortcutFailureReason::SystemError, 0};
        }
        QList<int> applied;
        if (!setReply.arguments().isEmpty()) {
            const QVariant value = setReply.arguments().first();
            if (value.metaType().id() == qMetaTypeId<QDBusArgument>()) {
                value.value<QDBusArgument>() >> applied;
            } else {
                applied = value.value<QList<int>>();
            }
        }
        // A clashing key is not an error reply: libkglobalacceld stores an empty
        // sequence in place of the rejected key, so the reply can be [0] rather
        // than an empty list. Only the requested key counts as success.
        applied.removeAll(0);
        if (!applied.contains(sequence[0].toCombined())) {
            qWarning().noquote() << "KGlobalAccel did not apply" << binding.portableText
                                 << "combined" << sequence[0].toCombined();
            unregisterShortcut(registrationId);
            return {false, GlobalShortcutFailureReason::AlreadyInUse, 0};
        }

        m_actionIds.insert(actionUnique, registrationId);
        return {true, GlobalShortcutFailureReason::None, 0};
    }

    void ensureSignalReceiver() {
        if (m_receiver != nullptr || m_interface == nullptr) {
            return;
        }
        const QDBusReply<QDBusObjectPath> reply =
            m_interface->call(QStringLiteral("getComponent"), kComponentUnique);
        if (!reply.isValid() || reply.value().path().isEmpty()) {
            return;
        }
        const QString componentPath = reply.value().path();
        m_receiver = std::make_unique<KGlobalAccelSignalReceiver>();
        m_receiver->shortcutPressed = [this](const QString& component, const QString& action) {
            if (component != kComponentUnique) {
                return;
            }
            const int registrationId = m_actionIds.value(action, -1);
            if (registrationId >= 0 && m_handler) {
                m_handler(registrationId);
            }
        };
        const bool connected = QDBusConnection::sessionBus().connect(
            kService, componentPath, kComponentInterface, QStringLiteral("globalShortcutPressed"),
            m_receiver.get(), SLOT(handleShortcutPressed(QString, QString, qlonglong)));
        if (!connected) {
            m_receiver.reset();
        }
    }

    void removeInheritedActions() {
        if (m_componentReset || m_interface == nullptr) {
            return;
        }
        m_componentReset = true;
        // KGlobalAccel keeps a component's actions after the owning process
        // exits and still reports them as present, so their keys stay reserved.
        // Drop everything inherited from earlier runs once per process; this run
        // then recreates exactly the stable action ids it needs below.
        QDBusMessage request = QDBusMessage::createMethodCall(
            kService, QStringLiteral("/component/%1").arg(kComponentUnique), kComponentInterface,
            QStringLiteral("allShortcutInfos"));
        const QDBusMessage reply = QDBusConnection::sessionBus().call(request);
        if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty()) {
            return;
        }
        const QDBusArgument infos = reply.arguments().first().value<QDBusArgument>();
        QList<QStringList> inherited;
        infos.beginArray();
        while (!infos.atEnd()) {
            infos.beginStructure();
            QString uniqueName;
            QString friendlyName;
            QString componentUnique;
            QString componentFriendly;
            QString contextUnique;
            QString contextFriendly;
            infos >> uniqueName >> friendlyName >> componentUnique >> componentFriendly >>
                contextUnique >> contextFriendly;
            infos.beginArray();
            while (!infos.atEnd()) {
                int key = 0;
                infos >> key;
            }
            infos.endArray();
            infos.beginArray();
            while (!infos.atEnd()) {
                int key = 0;
                infos >> key;
            }
            infos.endArray();
            infos.endStructure();
            if (componentUnique == kComponentUnique && !uniqueName.isEmpty()) {
                inherited.append({kComponentUnique, uniqueName, kComponentFriendly, friendlyName});
            }
        }
        infos.endArray();

        for (const QStringList& actionId : inherited) {
            m_interface->call(QStringLiteral("unRegister"), actionId);
        }
    }

    bool m_available = false;
    bool m_componentReset = false;
    std::unique_ptr<QDBusInterface> m_interface;
    std::unique_ptr<KGlobalAccelSignalReceiver> m_receiver;
    QHash<QString, int> m_actionIds;
    QHash<int, QStringList> m_actionIdLists;
    ActivationHandler m_handler;
};

// ---------------------------------------------------------------------------
// xdg-desktop-portal GlobalShortcuts backend (GNOME, wlroots portals, ...).
// KGlobalAccel remains the native backend on KDE; this one is chosen when the
// KDE service is absent. BindShortcuts normally opens the desktop's shortcut
// configuration dialog, so registrations are debounced into one request.
// ---------------------------------------------------------------------------

const QString kPortalService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kPortalPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString kPortalShortcutsInterface = QStringLiteral("org.freedesktop.portal.GlobalShortcuts");
const QString kPortalSessionInterface = QStringLiteral("org.freedesktop.portal.Session");
const QString kPortalRequestInterface = QStringLiteral("org.freedesktop.portal.Request");


QString portalTrigger(const shortcuts::ShortcutBinding& binding) {
    const QKeySequence sequence(binding.portableText);
    if (sequence.isEmpty())
        return {};
    const QKeyCombination combination = sequence[0];
    QStringList parts;
    const Qt::KeyboardModifiers modifiers = combination.keyboardModifiers();
    if (modifiers.testFlag(Qt::ControlModifier))
        parts.append(QStringLiteral("CTRL"));
    if (modifiers.testFlag(Qt::AltModifier))
        parts.append(QStringLiteral("ALT"));
    if (modifiers.testFlag(Qt::ShiftModifier))
        parts.append(QStringLiteral("SHIFT"));
    if (modifiers.testFlag(Qt::MetaModifier))
        parts.append(QStringLiteral("LOGO"));
    const QString keyName =
        snow_shot::platform::linux::xkbKeyNameForQtKey(combination.key());
    if (keyName.isEmpty())
        return {};
    parts.append(keyName);
    return parts.join(QLatin1Char('+'));
}

bool portalGlobalShortcutsAvailable() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return false;
    const QDBusReply<bool> registered = bus.interface()->isServiceRegistered(kPortalService);
    if (!registered.isValid() || !registered.value())
        return false;
    QDBusMessage message = QDBusMessage::createMethodCall(
        kPortalService, kPortalPath, QStringLiteral("org.freedesktop.DBus.Properties"),
        QStringLiteral("Get"));
    message << kPortalShortcutsInterface << QStringLiteral("version");
    // Use an async call plus a local event loop: a blocking call would deadlock
    // when a test or a same-process portal serves the request.
    QDBusPendingCallWatcher watcher(bus.asyncCall(message, 3000));
    QEventLoop loop;
    QObject::connect(&watcher, &QDBusPendingCallWatcher::finished, &loop, &QEventLoop::quit);
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(3000);
    loop.exec();
    const QDBusPendingReply<QVariant> reply(watcher);
    return !reply.isError();
}

class PortalGlobalShortcutBackend final : public GlobalShortcutBackend {
  public:
    PortalGlobalShortcutBackend() {
        qDBusRegisterMetaType<PortalShortcut>();
        qDBusRegisterMetaType<QList<PortalShortcut>>();
        m_receiver = std::make_unique<PortalGlobalShortcutSignalReceiver>();
        m_receiver->activated = [this](const QString& shortcutId) {
            const int registrationId = m_idToRegistration.value(shortcutId, -1);
            if (registrationId >= 0 && m_handler)
                m_handler(registrationId);
        };
        QDBusConnection::sessionBus().connect(
            kPortalService, kPortalPath, kPortalShortcutsInterface, QStringLiteral("Activated"),
            m_receiver.get(),
            SLOT(handleActivated(QDBusObjectPath, QString, qulonglong, QVariantMap)));
        QDBusConnection::sessionBus().connect(
            kPortalService, kPortalPath, kPortalShortcutsInterface, QStringLiteral("Deactivated"),
            m_receiver.get(),
            SLOT(handleDeactivated(QDBusObjectPath, QString, qulonglong, QVariantMap)));
        m_bindTimer.setSingleShot(true);
        m_bindTimer.setInterval(600);
        QObject::connect(&m_bindTimer, &QTimer::timeout, &m_bindTimer, [this] { bindPending(); });
    }

    ~PortalGlobalShortcutBackend() override {
        closeSession();
    }

    void setActivationHandler(ActivationHandler handler) override {
        m_handler = std::move(handler);
    }

    void setAvailabilityChangedHandler(AvailabilityChangedHandler handler) override {
        m_availabilityHandler = std::move(handler);
    }

    [[nodiscard]] GlobalShortcutValidationResult
    validateShortcut(const shortcuts::ShortcutBinding& binding) const override {
        GlobalShortcutValidationResult result;
        result.binding = binding;
        result.shortcut = binding.portableText;
        const QKeySequence sequence(binding.portableText);
        if (sequence.isEmpty()) {
            result.failureReason = GlobalShortcutFailureReason::InvalidShortcut;
            return result;
        }
        if (portalTrigger(binding).isEmpty()) {
            result.failureReason = GlobalShortcutFailureReason::UnsupportedPlatform;
            return result;
        }
        result.supported = true;
        result.failureReason = GlobalShortcutFailureReason::None;
        return result;
    }

    GlobalShortcutBackendResult
    registerShortcut(int registrationId, const shortcuts::ShortcutBinding& binding) override {
        return registerInternal(registrationId, QString(), binding);
    }

    GlobalShortcutBackendResult
    registerStableShortcut(int registrationId, const QString& persistentId,
                           const shortcuts::ShortcutBinding& binding) override {
        return registerInternal(registrationId, persistentId, binding);
    }

    void unregisterShortcut(int registrationId) override {
        const auto found = m_bindings.find(registrationId);
        if (found == m_bindings.end())
            return;
        m_idToRegistration.remove(found->portalId);
        m_bindings.erase(found);
        if (m_bindings.isEmpty()) {
            closeSession();
            m_boundOnce = false;
        } else if (m_boundOnce) {
            m_dirty = true;
            m_bindTimer.start();
        }
    }

  private:
    struct Binding {
        QString portalId;
        shortcuts::ShortcutBinding binding;
    };

    GlobalShortcutBackendResult registerInternal(int registrationId, const QString& persistentId,
                                                 const shortcuts::ShortcutBinding& binding) {
        const QKeySequence sequence(binding.portableText);
        if (sequence.isEmpty() || portalTrigger(binding).isEmpty())
            return {false, GlobalShortcutFailureReason::InvalidShortcut, 0};
        const auto existing = m_bindings.find(registrationId);
        if (existing != m_bindings.end()) {
            m_idToRegistration.remove(existing->portalId);
            m_bindings.erase(existing);
        }
        QString portalId = persistentId.isEmpty() ? actionUniqueFor(registrationId) : persistentId;
        QString candidate = portalId;
        int suffix = 1;
        while (m_idToRegistration.contains(candidate)) {
            candidate = portalId + QStringLiteral("_%1").arg(++suffix);
        }
        portalId = candidate;
        m_bindings.insert(registrationId, {portalId, binding});
        m_idToRegistration.insert(portalId, registrationId);
        m_dirty = true;
        m_bindTimer.start();
        return {true, GlobalShortcutFailureReason::None, 0};
    }

    bool request(const QString& method, QVariantList arguments, QVariantMap* results,
                 QString* error, int timeoutMs) {
        const QString token =
            QStringLiteral("snowsc") + QUuid::createUuid().toString(QUuid::Id128).left(10);
        for (auto& argument : arguments) {
            if (argument.typeId() == QMetaType::QVariantMap) {
                QVariantMap options = argument.toMap();
                options.insert(QStringLiteral("handle_token"), token);
                argument = options;
            }
        }
        QDBusConnection bus = QDBusConnection::sessionBus();
        const QString sender = bus.baseService().mid(1).replace(QLatin1Char('.'), QLatin1Char('_'));
        const QString path =
            QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
        PortalShortcutRequestReceiver receiver;
        PortalShortcutRequestReceiver alternateReceiver;
        QEventLoop loop;
        bool done = false;
        uint code = 2;
        QVariantMap response;
        QString methodError;
        QString alternatePath;
        const auto responseHandler = [&](uint responseCode, const QVariantMap& responseResults) {
            code = responseCode;
            response = responseResults;
            done = true;
            loop.quit();
        };
        receiver.callback = responseHandler;
        alternateReceiver.callback = responseHandler;
        if (!bus.connect(kPortalService, path, kPortalRequestInterface, QStringLiteral("Response"),
                         &receiver, SLOT(response(uint, QVariantMap)))) {
            *error = QStringLiteral("Could not subscribe to the portal response");
            return false;
        }
        QDBusMessage message = QDBusMessage::createMethodCall(kPortalService, kPortalPath,
                                                              kPortalShortcutsInterface, method);
        message.setArguments(arguments);
        QDBusPendingCallWatcher watcher(bus.asyncCall(message, 10000));
        QObject::connect(&watcher, &QDBusPendingCallWatcher::finished, &loop,
                         [&](QDBusPendingCallWatcher* call) {
                             const QDBusMessage reply = call->reply();
                             if (reply.type() == QDBusMessage::ErrorMessage) {
                                 methodError = reply.errorMessage();
                                 loop.quit();
                                 return;
                             }
                             // Portals return the Request object path. Listen on
                             // it as well so implementations that ignore
                             // handle_token still deliver their response.
                             if (!reply.arguments().isEmpty() && !done) {
                                 const QString returned =
                                     reply.arguments().first().value<QDBusObjectPath>().path();
                                 if (!returned.isEmpty() && returned != path) {
                                     alternatePath = returned;
                                     bus.connect(kPortalService, alternatePath,
                                                 kPortalRequestInterface,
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
        bus.disconnect(kPortalService, path, kPortalRequestInterface, QStringLiteral("Response"),
                       &receiver, SLOT(response(uint, QVariantMap)));
        if (!alternatePath.isEmpty()) {
            bus.disconnect(kPortalService, alternatePath, kPortalRequestInterface,
                           QStringLiteral("Response"), &alternateReceiver,
                           SLOT(response(uint, QVariantMap)));
        }
        if (!methodError.isEmpty()) {
            *error = methodError;
            return false;
        }
        if (!done) {
            *error = QStringLiteral("The desktop portal did not answer the shortcut request");
            return false;
        }
        if (code != 0) {
            *error = code == 1 ? QStringLiteral("Shortcut configuration was canceled")
                               : QStringLiteral("The desktop portal rejected the shortcut request");
            return false;
        }
        *results = response;
        return true;
    }

    bool ensureSession() {
        if (!m_session.isEmpty())
            return true;
        QVariantMap results;
        QString error;
        if (!request(
                QStringLiteral("CreateSession"),
                {QVariantMap{{QStringLiteral("session_handle_token"), QStringLiteral("snowshot")}}},
                &results, &error, 10000)) {
            qWarning().noquote() << "GlobalShortcuts CreateSession failed:" << error;
            return false;
        }
        m_session = results.value(QStringLiteral("session_handle")).toString();
        return !m_session.isEmpty();
    }

    void closeSession() {
        if (m_session.isEmpty())
            return;
        QDBusMessage message = QDBusMessage::createMethodCall(
            kPortalService, m_session, kPortalSessionInterface, QStringLiteral("Close"));
        QDBusConnection::sessionBus().send(message);
        m_session.clear();
        m_boundOnce = false;
        m_boundIds.clear();
    }

    void reportBindFailure(const QList<int>& registrationIds) {
        if (registrationIds.isEmpty() || !m_availabilityHandler)
            return;
        for (int registrationId : registrationIds) {
            const auto found = m_bindings.find(registrationId);
            if (found != m_bindings.end()) {
                m_idToRegistration.remove(found->portalId);
                m_bindings.erase(found);
            }
        }
        m_availabilityHandler(registrationIds);
    }

    void bindPending() {
        if (m_bindInFlight || m_bindings.isEmpty())
            return;
        m_bindInFlight = true;
        m_dirty = false;
        if (m_boundOnce) {
            // The portal permits one BindShortcuts call per session; changing
            // shortcuts requires a fresh session (and its confirmation UI).
            closeSession();
        }
        if (!ensureSession()) {
            m_bindInFlight = false;
            QList<int> ids;
            for (auto it = m_bindings.cbegin(); it != m_bindings.cend(); ++it)
                ids.append(it.key());
            reportBindFailure(ids);
            return;
        }

        QList<PortalShortcut> shortcuts;
        QList<QPair<int, QString>> requested;
        for (auto it = m_bindings.cbegin(); it != m_bindings.cend(); ++it) {
            QVariantMap options;
            options.insert(QStringLiteral("description"),
                           QStringLiteral("Snow Shot: %1").arg(it->binding.portableText));
            const QString trigger = portalTrigger(it->binding);
            if (!trigger.isEmpty())
                options.insert(QStringLiteral("preferred_trigger"), trigger);
            shortcuts.append({it->portalId, options});
            requested.append({it.key(), it->portalId});
        }

        QVariantMap results;
        QString error;
        const bool accepted = request(QStringLiteral("BindShortcuts"),
                                      {QVariant::fromValue(QDBusObjectPath(m_session)),
                                       QVariant::fromValue(shortcuts), QString(), QVariantMap{}},
                                      &results, &error, 60000);
        m_bindInFlight = false;
        if (!accepted) {
            qWarning().noquote() << "GlobalShortcuts BindShortcuts failed:" << error;
            closeSession();
            QList<int> ids;
            for (const auto& entry : requested)
                ids.append(entry.first);
            reportBindFailure(ids);
            return;
        }

        QSet<QString> bound;
        const QVariant streams = results.value(QStringLiteral("shortcuts"));
        if (streams.canConvert<QDBusArgument>()) {
            // beginStructure() has separate read (const) and write (non-const)
            // overloads; a non-const argument would select the write path and
            // then read the struct fields from the wrong offset.
            const QDBusArgument array = streams.value<QDBusArgument>();
            array.beginArray();
            while (!array.atEnd()) {
                QString id;
                QVariantMap options;
                array.beginStructure();
                array >> id >> options;
                array.endStructure();
                if (!id.isEmpty())
                    bound.insert(id);
            }
            array.endArray();
        }
        m_boundOnce = true;
        m_boundIds = bound;
        if (m_dirty)
            m_bindTimer.start();
    }

    std::unique_ptr<PortalGlobalShortcutSignalReceiver> m_receiver;
    QTimer m_bindTimer;
    QHash<int, Binding> m_bindings;
    QHash<QString, int> m_idToRegistration;
    QSet<QString> m_boundIds;
    QString m_session;
    ActivationHandler m_handler;
    AvailabilityChangedHandler m_availabilityHandler;
    bool m_bindInFlight = false;
    bool m_boundOnce = false;
    bool m_dirty = false;
};

} // namespace

std::unique_ptr<GlobalShortcutBackend> createLinuxGlobalShortcutBackend() {
    auto kglobalaccel = std::make_unique<KGlobalAccelBackend>();
    if (kglobalaccel->available())
        return kglobalaccel;
    if (portalGlobalShortcutsAvailable())
        return std::make_unique<PortalGlobalShortcutBackend>();
    // X11 sessions without KGlobalAccel or a GlobalShortcuts portal (Xfce, i3,
    // bare X) still get compositor-independent grabs through XGrabKey.
    if (x11GlobalShortcutsSupported()) {
        if (auto x11 = createX11GlobalShortcutBackend())
            return x11;
    }
    // Neither native KDE shortcuts nor the standard portal are available; keep
    // the KDE backend so validation reports UnsupportedPlatform consistently.
    return kglobalaccel;
}

} // namespace snow_shot::presentation
