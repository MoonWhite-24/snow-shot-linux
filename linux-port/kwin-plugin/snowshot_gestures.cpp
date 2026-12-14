/*
    SPDX-License-Identifier: GPL-3.0-or-later

    KWin input filter that implements Snow Shot's global mouse gestures.

    KWin owns the compositor input path, so a binary KWin plugin can observe and
    consume pointer chords before they reach client applications. The Snow Shot
    application pushes its configured bindings over the session bus; the plugin
    only consumes a press when it matches an enabled binding, then emits the
    gesture lifecycle to the application. No input is captured while the app is
    not running.
*/

#include <kwin/input.h>
#include <kwin/input_event.h>
#include <kwin/plugin.h>

#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QPointF>
#include <QString>
#include <Qt>

#include <algorithm>
#include <memory>
#include <vector>

namespace {
constexpr auto kService = "org.kde.snowshot.Gestures";
constexpr auto kPath = "/org/kde/snowshot/Gestures";
constexpr auto kInterface = "org.kde.snowshot.Gestures";
constexpr int kRadialMenuAction = 9; // SettingsGlobalMouseAction::RadialMenu
constexpr qint64 kMotionIntervalUs = 8000;
constexpr qint64 kBroadcastMotionIntervalUs = 16000;

// Recording overlay protocol. The application enables it only while recording
// with mouse/keyboard effects turned on; events are informational and never
// consumed.
enum class RecordingInputKind : int {
    PointerMove = 0,
    PointerButton = 1,
    Key = 2,
};

enum class GestureKind : int {
    Begin = 0,
    Update = 1,
    Finish = 2,
    Cancel = 3,
};

struct Binding {
    int action = 0;
    unsigned modifiers = 0;
    int button = 0;
};

unsigned modifierBit(Qt::Key key) {
    switch (key) {
    case Qt::Key_Control:
        return 1; // GlobalMouseModifier::Control
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
        return 2; // GlobalMouseModifier::Alt
    case Qt::Key_Shift:
        return 4; // GlobalMouseModifier::Shift
    case Qt::Key_Meta:
        return 8; // GlobalMouseModifier::Super
    default:
        return 0;
    }
}

// The application protocol uses Snow Shot's own low bits (Control=1, Alt=2,
// Shift=4, Super=8); KWin reports Qt::KeyboardModifiers, whose values are
// unrelated, so translate before comparing.
unsigned modifierMask(Qt::KeyboardModifiers modifiers) {
    unsigned mask = 0;
    if (modifiers.testFlag(Qt::ControlModifier))
        mask |= 1;
    if (modifiers.testFlag(Qt::AltModifier))
        mask |= 2;
    if (modifiers.testFlag(Qt::ShiftModifier))
        mask |= 4;
    if (modifiers.testFlag(Qt::MetaModifier))
        mask |= 8;
    return mask;
}

class GestureService;

class GestureFilter final : public KWin::InputEventFilter {
  public:
    explicit GestureFilter(GestureService* service)
        : KWin::InputEventFilter(KWin::InputFilterOrder::ScreenEdge), m_service(service) {}

    bool pointerButton(KWin::PointerButtonEvent* event) override;
    bool pointerMotion(KWin::PointerMotionEvent* event) override;
    bool keyboardKey(KWin::KeyboardKeyEvent* event) override;

    void setBindings(std::vector<Binding> bindings, bool enabled);
    void setInputBroadcast(bool enabled);
    void beginPreview(int action, const QPointF& position);
    void cancel();
    [[nodiscard]] bool active() const {
        return m_active;
    }
    [[nodiscard]] int activeId() const {
        return m_id;
    }

  private:
    [[nodiscard]] const Binding* matchingBinding(const KWin::PointerButtonEvent& event) const;
    void start(int action, int button, const QPointF& position, unsigned modifiers, bool preview);
    void emitEvent(GestureKind kind, const QPointF& position, unsigned modifiers = 0);
    void broadcast(int kind, const QPointF& position, int button, int key, int modifiers,
                   bool pressed);

    GestureService* m_service = nullptr;
    std::vector<Binding> m_bindings;
    bool m_enabled = false;
    bool m_inputBroadcast = false;
    bool m_active = false;
    bool m_preview = false;
    bool m_escapeConsumed = false;
    int m_id = 0;
    int m_nextId = 0;
    int m_action = 0;
    int m_button = 0;
    unsigned m_activationModifiers = 0;
    qint64 m_lastMotionUs = 0;
    qint64 m_lastBroadcastMotionUs = 0;
};

class GestureService final : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.snowshot.Gestures")

  public:
    explicit GestureService(QObject* parent = nullptr)
        : QObject(parent), m_filter(std::make_unique<GestureFilter>(this)) {
        KWin::input()->installInputEventFilter(m_filter.get());
        auto bus = QDBusConnection::sessionBus();
        if (!bus.registerService(QString::fromLatin1(kService))) {
            qWarning("snow-shot gestures: could not register %s", kService);
        }
        bus.registerObject(QString::fromLatin1(kPath), this,
                           QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals);
    }
    ~GestureService() override {
        auto bus = QDBusConnection::sessionBus();
        bus.unregisterObject(QString::fromLatin1(kPath));
        bus.unregisterService(QString::fromLatin1(kService));
        KWin::input()->uninstallInputEventFilter(m_filter.get());
    }

    void emitGesture(GestureKind kind, int id, int action, const QPointF& position, bool preview,
                     unsigned modifiers) {
        emit GestureEvent(int(kind), id, action, position.x(), position.y(), preview,
                          int(modifiers));
    }

    void emitRecordingInput(int kind, const QPointF& position, int button, int key,
                            int modifiers, bool pressed) {
        emit RecordingInput(kind, position.x(), position.y(), button, key, modifiers, pressed);
    }

    [[nodiscard]] GestureFilter* filter() const {
        return m_filter.get();
    }
    [[nodiscard]] bool hasClient() const {
        return !m_clientService.isEmpty();
    }

  public Q_SLOTS:
    void SetConfiguration(const QString& json) {
        if (calledFromDBus())
            rememberClient(message().service());
        const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8());
        if (!document.isObject()) {
            m_filter->setBindings({}, false);
            return;
        }
        const QJsonObject object = document.object();
        const bool enabled = object.value(QStringLiteral("enabled")).toBool(false);
        std::vector<Binding> bindings;
        const QJsonArray array = object.value(QStringLiteral("bindings")).toArray();
        bindings.reserve(array.size());
        for (const QJsonValue& value : array) {
            if (!value.isObject())
                continue;
            const QJsonObject entry = value.toObject();
            Binding binding;
            binding.action = entry.value(QStringLiteral("action")).toInt(-1);
            binding.modifiers =
                static_cast<unsigned>(entry.value(QStringLiteral("modifiers")).toInt(0));
            binding.button = entry.value(QStringLiteral("button")).toInt(0);
            if (binding.action >= 0 && binding.button != 0)
                bindings.push_back(binding);
        }
        m_filter->setBindings(std::move(bindings), enabled);
    }

    void BeginPreview(int action, double x, double y) {
        m_filter->beginPreview(action, QPointF(x, y));
    }

    void Cancel(int id) {
        if (m_filter->active() && (id == 0 || id == m_filter->activeId()))
            m_filter->cancel();
    }

    void SetRecordingInputEnabled(bool enabled) {
        if (calledFromDBus())
            rememberClient(message().service());
        m_inputBroadcast = enabled && !m_clientService.isEmpty();
        m_filter->setInputBroadcast(m_inputBroadcast);
    }

  Q_SIGNALS:
    void GestureEvent(int kind, int id, int action, double x, double y, bool preview,
                      int modifiers);
    void RecordingInput(int kind, double x, double y, int button, int key, int modifiers,
                        bool pressed);

  private:
    void rememberClient(const QString& sender) {
        if (sender.isEmpty() || sender == m_clientService)
            return;
        delete m_clientWatcher;
        m_clientWatcher = nullptr;
        m_clientService = sender;
        m_clientWatcher =
            new QDBusServiceWatcher(m_clientService, QDBusConnection::sessionBus(),
                                    QDBusServiceWatcher::WatchForUnregistration, this);
        connect(m_clientWatcher, &QDBusServiceWatcher::serviceUnregistered, this,
                [this](const QString& service) {
                    if (service == m_clientService) {
                        m_clientService.clear();
                        m_filter->setBindings({}, false);
                        m_filter->setInputBroadcast(false);
                        m_inputBroadcast = false;
                    }
                });
    }

    std::unique_ptr<GestureFilter> m_filter;
    QDBusServiceWatcher* m_clientWatcher = nullptr;
    QString m_clientService;
    bool m_inputBroadcast = false;
};

const Binding* GestureFilter::matchingBinding(const KWin::PointerButtonEvent& event) const {
    const unsigned modifiers = modifierMask(event.modifiers);
    const auto found =
        std::find_if(m_bindings.cbegin(), m_bindings.cend(), [&](const Binding& binding) {
            return binding.button == static_cast<int>(event.button) &&
                   binding.modifiers == modifiers;
        });
    return found == m_bindings.cend() ? nullptr : &*found;
}

void GestureFilter::setBindings(std::vector<Binding> bindings, bool enabled) {
    m_bindings = std::move(bindings);
    m_enabled = enabled;
    // A live gesture must survive configuration churn: starting a capture makes
    // the application drop its binding list (capture unavailable) while the
    // user's finger is still down. Only an explicit disable ends it.
    if (!m_enabled && m_active)
        cancel();
}

void GestureFilter::setInputBroadcast(bool enabled) {
    m_inputBroadcast = enabled;
    m_lastBroadcastMotionUs = 0;
}

void GestureFilter::broadcast(int kind, const QPointF& position, int button, int key,
                              int modifiers, bool pressed) {
    if (m_inputBroadcast && m_service && m_service->hasClient())
        m_service->emitRecordingInput(kind, position, button, key, modifiers, pressed);
}

void GestureFilter::start(int action, int button, const QPointF& position, unsigned modifiers,
                          bool preview) {
    m_active = true;
    m_preview = preview;
    m_escapeConsumed = false;
    m_id = ++m_nextId;
    m_action = action;
    m_button = button;
    m_activationModifiers = modifiers;
    m_lastMotionUs = 0;
    emitEvent(GestureKind::Begin, position, modifiers);
}

void GestureFilter::emitEvent(GestureKind kind, const QPointF& position, unsigned modifiers) {
    if (m_service)
        m_service->emitGesture(kind, m_id, m_action, position, m_preview, modifiers);
}

void GestureFilter::cancel() {
    if (!m_active)
        return;
    emitEvent(GestureKind::Cancel, QPointF());
    m_active = false;
    m_preview = false;
    m_activationModifiers = 0;
}

void GestureFilter::beginPreview(int action, const QPointF& position) {
    // Settings previews are valid even before any chord has been recorded, so
    // they only require a connected client, not a populated binding list.
    if (!m_enabled || m_active || m_service == nullptr || !m_service->hasClient())
        return;
    start(action, static_cast<int>(Qt::LeftButton), position, 0, true);
}

bool GestureFilter::pointerButton(KWin::PointerButtonEvent* event) {
    if (event == nullptr)
        return false;
    if (m_inputBroadcast) {
        broadcast(int(RecordingInputKind::PointerButton), event->position,
                  static_cast<int>(event->button), 0, static_cast<int>(event->modifiers),
                  event->state != KWin::PointerButtonState::Released);
    }
    if (!m_enabled)
        return false;
    if (event->state == KWin::PointerButtonState::Released) {
        if (m_active && static_cast<int>(event->button) == m_button) {
            emitEvent(GestureKind::Finish, event->position, modifierMask(event->modifiers));
            m_active = false;
            m_preview = false;
            m_activationModifiers = 0;
            return true;
        }
        return false;
    }
    if (m_active)
        return false;
    const Binding* binding = matchingBinding(*event);
    if (binding == nullptr)
        return false;
    start(binding->action, binding->button, event->position, modifierMask(event->modifiers), false);
    return true;
}

bool GestureFilter::pointerMotion(KWin::PointerMotionEvent* event) {
    if (event == nullptr)
        return false;
    if (m_inputBroadcast &&
        event->timestamp.count() - m_lastBroadcastMotionUs >= kBroadcastMotionIntervalUs) {
        m_lastBroadcastMotionUs = event->timestamp.count();
        broadcast(int(RecordingInputKind::PointerMove), event->position, 0, 0,
                  static_cast<int>(event->modifiers), false);
    }
    if (!m_enabled || !m_active)
        return false;
    if (!event->buttons.testFlag(static_cast<Qt::MouseButton>(m_button))) {
        // The release was delivered outside the filter (for example during a
        // compositor grab). Never leave a gesture consuming motion forever.
        cancel();
        return false;
    }
    if (event->timestamp.count() - m_lastMotionUs >= kMotionIntervalUs) {
        m_lastMotionUs = event->timestamp.count();
        emitEvent(GestureKind::Update, event->position, modifierMask(event->modifiers));
    }
    return true;
}

bool GestureFilter::keyboardKey(KWin::KeyboardKeyEvent* event) {
    if (event == nullptr)
        return false;
    if (m_inputBroadcast) {
        broadcast(int(RecordingInputKind::Key), QPointF(), 0, static_cast<int>(event->key),
                  static_cast<int>(event->modifiers),
                  event->state == KWin::KeyboardKeyState::Pressed);
    }
    if (!m_enabled)
        return false;
    if (!m_active) {
        if (m_escapeConsumed && event->key == Qt::Key_Escape &&
            event->state == KWin::KeyboardKeyState::Released) {
            m_escapeConsumed = false;
            return true;
        }
        return false;
    }
    if (event->key == Qt::Key_Escape) {
        if (event->state == KWin::KeyboardKeyState::Pressed) {
            cancel();
            m_escapeConsumed = true;
            return true;
        }
        if (event->state == KWin::KeyboardKeyState::Released && m_escapeConsumed) {
            m_escapeConsumed = false;
            return true;
        }
        return false;
    }
    const unsigned bit = modifierBit(event->key);
    if (bit != 0 && (m_activationModifiers & bit) != 0 &&
        event->state == KWin::KeyboardKeyState::Released) {
        // Prevent a bare Super/Alt release from activating the launcher or menu
        // after the button chord has already been consumed.
        return true;
    }
    return false;
}

class SnowShotGesturesPlugin final : public KWin::Plugin {
    Q_OBJECT

  public:
    SnowShotGesturesPlugin() : m_service(std::make_unique<GestureService>()) {
        qInfo("snow-shot gestures: input filter ready");
    }

  private:
    std::unique_ptr<GestureService> m_service;
};

class SnowShotGesturesFactory final : public KWin::PluginFactory {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID PluginFactory_iid FILE "snowshot_gestures.json")
    Q_INTERFACES(KWin::PluginFactory)

  public:
    std::unique_ptr<KWin::Plugin> create() const override {
        return std::make_unique<SnowShotGesturesPlugin>();
    }
};
} // namespace

#include "snowshot_gestures.moc"
