// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/recording/recordinputoverlay.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QElapsedTimer>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QKeySequence>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>

#ifdef Q_OS_LINUX
#include "../../platform/linux/x11inputmonitor_p.h"
#include "../../platform/linux/x11screens_p.h"
#endif

#include <algorithm>
#include <cmath>
#include <deque>
#include <optional>

namespace snow_shot::presentation::recording {
namespace {
constexpr auto kService = "org.kde.snowshot.Gestures";
constexpr auto kPath = "/org/kde/snowshot/Gestures";
constexpr auto kInterface = "org.kde.snowshot.Gestures";
constexpr qint64 kClickLifetimeUs = 600000;
constexpr qint64 kKeyLifetimeUs = 900000;
constexpr int kKeyKind = 2;

QColor withFallback(const QColor& color, const QColor& fallback) {
    return color.isValid() && color.alpha() > 0 ? color : fallback;
}

bool isNumberKey(int key) {
    return key >= Qt::Key_0 && key <= Qt::Key_9;
}

bool isLetterOrSymbolKey(int key) {
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return true;
    return key >= Qt::Key_Space && key <= Qt::Key_AsciiTilde;
}

bool isModifierKey(int key) {
    return key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt ||
           key == Qt::Key_Meta || key == Qt::Key_AltGr;
}
} // namespace

struct RecordingInputOverlay::Impl {
    struct TrailPoint {
        QPointF position;
        qint64 time = 0;
    };
    struct ClickMark {
        QPointF position;
        qint64 time = 0;
    };
    struct KeyMark {
        QString label;
        qint64 time = 0;
        qint64 releaseTime = -1;
        bool down = false;
    };

    Impl(RecordingInputOverlay& owner, Options opts) : q(owner), options(std::move(opts)) {
        options.trailDurationMs = qBound(80, options.trailDurationMs, 3000);
        options.highlightRadius = qBound(8, options.highlightRadius, 300);
        options.keyboardSize = qBound(24, options.keyboardSize, 200);
        options.trailColor = withFallback(options.trailColor, QColor(255, 213, 79, 200));
        options.clickColor = withFallback(options.clickColor, QColor(255, 255, 255, 230));
        options.highlightColor = withFallback(options.highlightColor, QColor(255, 255, 0, 128));
        options.keyboardBackground = withFallback(options.keyboardBackground, QColor(0, 0, 0, 204));
        options.keyboardForeground =
            withFallback(options.keyboardForeground, QColor(255, 255, 255));
        if (!options.clock) {
            clock = std::make_shared<QElapsedTimer>();
            clock->start();
            options.clock = [clock = clock] { return clock->nsecsElapsed() / 1000; };
        }
    }

    bool sendEnabled(bool enabled) {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            return false;
        QDBusMessage message = QDBusMessage::createMethodCall(
            QString::fromLatin1(kService), QString::fromLatin1(kPath),
            QString::fromLatin1(kInterface), QStringLiteral("SetRecordingInputEnabled"));
        message << enabled;
        const QDBusMessage reply = bus.call(message, QDBus::Block, 2000);
        return reply.type() == QDBusMessage::ReplyMessage;
    }

    void prune(qint64 now) {
        const qint64 trailLifetime = qint64(options.trailDurationMs) * 1000;
        while (!trail.empty() && now - trail.front().time > trailLifetime)
            trail.pop_front();
        while (!clicks.empty() && now - clicks.front().time > kClickLifetimeUs)
            clicks.pop_front();
        for (auto iterator = keys.begin(); iterator != keys.end();) {
            const bool expired = iterator->down ? now - iterator->time > 5 * kKeyLifetimeUs
                                                : now - iterator->releaseTime > kKeyLifetimeUs;
            if (expired)
                iterator = keys.erase(iterator);
            else
                ++iterator;
        }
        if (keys.size() > 8)
            keys.erase(keys.begin(), keys.begin() + (keys.size() - 8));
    }

    bool keyCategoryEnabled(int key) const {
        if (isNumberKey(key))
            return options.recordNumbers;
        if (isLetterOrSymbolKey(key))
            return options.recordLettersAndSymbols;
        return options.recordControlKeys;
    }

    QString keyLabel(int key, int modifiers) const {
        const QString label = QKeySequence(key | modifiers).toString(QKeySequence::NativeText);
        if (!label.isEmpty())
            return label;
        return QString::number(key);
    }

    void handleInput(int kind, const QPointF& position, int key, int modifiers, bool pressed) {
        const qint64 now = options.clock();
        if (kind == 0) {
            lastPointer = position;
            if (options.mouseTrail) {
                trail.push_back({position, now});
                if (trail.size() > 512)
                    trail.pop_front();
            }
        } else if (kind == 1) {
            lastPointer = position;
            if (!pressed)
                return;
            if (options.mouseClicks)
                clicks.push_back({position, now});
            if (options.mouseTrail) {
                trail.push_back({position, now});
                if (trail.size() > 512)
                    trail.pop_front();
            }
        } else if (kind == kKeyKind) {
            if (!options.keyboard || isModifierKey(key) || !keyCategoryEnabled(key))
                return;
            const QString label = keyLabel(key, modifiers);
            if (pressed) {
                if (!keys.empty() && keys.back().down && keys.back().label == label) {
                    keys.back().time = now;
                } else {
                    keys.push_back({label, now, -1, true});
                }
            } else {
                for (auto iterator = keys.rbegin(); iterator != keys.rend(); ++iterator) {
                    if (iterator->down && iterator->label == label) {
                        iterator->down = false;
                        iterator->releaseTime = now;
                        break;
                    }
                }
            }
        }
        prune(now);
    }

    QPointF toFrame(const QPointF& position, const QPointF& origin, const QSizeF& logicalSize,
                    const QSize& frameSize) const {
        if (logicalSize.width() <= 0 || logicalSize.height() <= 0)
            return {};
        return QPointF((position.x() - origin.x()) * frameSize.width() / logicalSize.width(),
                       (position.y() - origin.y()) * frameSize.height() / logicalSize.height());
    }

    void renderTrail(QPainter& painter, const QPointF& origin, const QSizeF& logicalSize,
                     const QSize& frameSize, qint64 now) const {
        if (!options.mouseTrail || trail.size() < 2)
            return;
        const qint64 lifetime = qint64(options.trailDurationMs) * 1000;
        const qreal scale = (frameSize.width() / qMax(1.0, logicalSize.width()) +
                             frameSize.height() / qMax(1.0, logicalSize.height())) /
                            2.0;
        for (std::size_t index = 1; index < trail.size(); ++index) {
            const auto& previous = trail[index - 1];
            const auto& current = trail[index];
            const qint64 age = now - current.time;
            if (age < 0 || age > lifetime)
                continue;
            const qreal progress = qreal(age) / qreal(qMax<qint64>(1, lifetime));
            QColor color = options.trailColor;
            color.setAlphaF(color.alphaF() * (1.0 - progress * 0.85));
            QPen pen(color, qMax(1.0, 5.0 * scale * (1.0 - progress * 0.6)), Qt::SolidLine,
                     Qt::RoundCap, Qt::RoundJoin);
            painter.setPen(pen);
            painter.drawLine(toFrame(previous.position, origin, logicalSize, frameSize),
                             toFrame(current.position, origin, logicalSize, frameSize));
        }
    }

    void renderClicks(QPainter& painter, const QPointF& origin, const QSizeF& logicalSize,
                      const QSize& frameSize, qint64 now) const {
        if (!options.mouseClicks)
            return;
        const qreal scaleX = frameSize.width() / qMax(1.0, logicalSize.width());
        const qreal scaleY = frameSize.height() / qMax(1.0, logicalSize.height());
        const qreal scale = (scaleX + scaleY) / 2.0;
        for (const auto& click : clicks) {
            const qint64 age = now - click.time;
            if (age < 0 || age > kClickLifetimeUs)
                continue;
            const qreal progress = qreal(age) / qreal(kClickLifetimeUs);
            const QPointF center = toFrame(click.position, origin, logicalSize, frameSize);
            QColor color = options.clickColor;
            color.setAlphaF(color.alphaF() * (1.0 - progress));
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(color, qMax(1.0, 3.0 * scale * (1.0 - progress * 0.5))));
            const qreal radius = (6.0 + 34.0 * progress) * scale;
            painter.drawEllipse(center, radius, radius);
        }
    }

    void renderHighlight(QPainter& painter, const QPointF& origin, const QSizeF& logicalSize,
                         const QSize& frameSize) const {
        if (!options.mouseHighlight || !lastPointer)
            return;
        const qreal scaleY = frameSize.height() / qMax(1.0, logicalSize.height());
        const QPointF center = toFrame(*lastPointer, origin, logicalSize, frameSize);
        const qreal radius = options.highlightRadius * scaleY;
        QColor fill = options.highlightColor;
        painter.setPen(QPen(QColor(255, 255, 255, 150), qMax(1.0, 2.0 * scaleY)));
        painter.setBrush(fill);
        painter.drawEllipse(center, radius, radius);
    }

    void renderKeyboard(QPainter& painter, const QSize& frameSize, qint64 now) const {
        if (!options.keyboard)
            return;
        QStringList labels;
        for (const auto& key : keys) {
            if (key.down || (key.releaseTime >= 0 && now - key.releaseTime <= kKeyLifetimeUs))
                labels.push_back(key.label);
        }
        if (labels.isEmpty())
            return;
        // Keep the badge readable when a whole shortcut is held down.
        while (labels.size() > 4)
            labels.removeFirst();
        const qreal scaleY = frameSize.height() / 1080.0;
        const qreal height = qBound<qreal>(22.0, options.keyboardSize * scaleY, 96.0);
        QFont font = painter.font();
        font.setBold(true);
        font.setPixelSize(qMax(10, int(height * 0.42)));
        painter.setFont(font);
        const QFontMetricsF metrics(font);
        const qreal padding = height * 0.34;
        const qreal spacing = height * 0.16;
        qreal totalWidth = spacing * (labels.size() - 1);
        for (const QString& label : labels)
            totalWidth += metrics.horizontalAdvance(label) + padding * 2;
        qreal x = (frameSize.width() - totalWidth) / 2.0;
        const qreal y = frameSize.height() - height - height * 0.35;
        painter.setPen(Qt::NoPen);
        for (const QString& label : labels) {
            const qreal width = metrics.horizontalAdvance(label) + padding * 2;
            const QRectF badge(x, y, width, height);
            painter.setBrush(options.keyboardBackground);
            painter.drawRoundedRect(badge, height * 0.22, height * 0.22);
            painter.setPen(options.keyboardForeground);
            painter.drawText(badge, Qt::AlignCenter, label);
            painter.setPen(Qt::NoPen);
            x += width + spacing;
        }
    }

    RecordingInputOverlay& q;
    Options options;
    std::shared_ptr<QElapsedTimer> clock;
    std::unique_ptr<QDBusServiceWatcher> watcher;
    std::deque<TrailPoint> trail;
    std::deque<ClickMark> clicks;
    std::deque<KeyMark> keys;
    std::optional<QPointF> lastPointer;
    bool running = false;
    bool connected = false;
#ifdef Q_OS_LINUX
    snow_shot::platform::linux::X11InputMonitor* x11Monitor = nullptr;
#endif

    bool startX11Fallback(RecordingInputOverlay* overlay, QString* error) {
#ifdef Q_OS_LINUX
        if (!QGuiApplication::platformName().startsWith(QStringLiteral("xcb")))
            return false;
        auto* monitor = new snow_shot::platform::linux::X11InputMonitor(overlay);
        QObject::connect(
            monitor, &snow_shot::platform::linux::X11InputMonitor::inputEvent, overlay,
            [overlay](int kind, QPointF rootPosition, int button, int key, int modifiers,
                      bool pressed) {
                const QPointF logical =
                    snow_shot::platform::linux::x11LogicalPointFromRoot(rootPosition);
                overlay->handleInput(kind, logical.x(), logical.y(), button, key, modifiers,
                                     pressed);
            });
        QString monitorError;
        if (!monitor->start(&monitorError)) {
            delete monitor;
            if (error != nullptr)
                *error = monitorError;
            return false;
        }
        if (x11Monitor != nullptr)
            x11Monitor->deleteLater();
        x11Monitor = monitor;
        return true;
#else
        Q_UNUSED(overlay);
        Q_UNUSED(error);
        return false;
#endif
    }

    void stopX11Fallback() {
#ifdef Q_OS_LINUX
        if (x11Monitor != nullptr) {
            x11Monitor->stop();
            x11Monitor->deleteLater();
            x11Monitor = nullptr;
        }
#endif
    }
};

RecordingInputOverlay::RecordingInputOverlay(Options options, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, std::move(options))) {}

RecordingInputOverlay::~RecordingInputOverlay() {
    stop();
}

bool RecordingInputOverlay::active() const {
    return m_impl->connected;
}

bool RecordingInputOverlay::start(QString* error) {
    auto& impl = *m_impl;
    if (impl.running)
        return impl.connected;
    impl.running = true;
    QDBusConnection bus = QDBusConnection::sessionBus();
    impl.connected = bus.connect(QString::fromLatin1(kService), QString::fromLatin1(kPath),
                                 QString::fromLatin1(kInterface), QStringLiteral("RecordingInput"),
                                 this, SLOT(handleInput(int, double, double, int, int, int, bool)));
    bool enabled = impl.sendEnabled(true);
    if (!enabled)
        enabled = impl.startX11Fallback(this, error);
    // The KWin D-Bus connection is optional: an X11 RECORD fallback can provide
    // input even when there is no session bus at all.
    impl.connected = enabled;
    if (!enabled && error != nullptr) {
        *error = QStringLiteral("No global input source is available for recording effects. "
                                "Install the Snow Shot KWin plugin on KDE, or use an X11 "
                                "session with the X11 RECORD extension.");
    }
    // The plugin may be loaded by a later KWin start; enable the broadcast when
    // its service appears.
    impl.watcher = std::make_unique<QDBusServiceWatcher>(
        QString::fromLatin1(kService), bus, QDBusServiceWatcher::WatchForRegistration, this);
    QObject::connect(impl.watcher.get(), &QDBusServiceWatcher::serviceRegistered, this,
                     [this](const QString&) {
                         m_impl->connected = m_impl->sendEnabled(true);
                         if (m_impl->connected)
                             m_impl->stopX11Fallback();
                     });
    return impl.connected;
}

void RecordingInputOverlay::stop() {
    auto& impl = *m_impl;
    if (!impl.running)
        return;
    impl.running = false;
    impl.sendEnabled(false);
    impl.stopX11Fallback();
    QDBusConnection::sessionBus().disconnect(
        QString::fromLatin1(kService), QString::fromLatin1(kPath), QString::fromLatin1(kInterface),
        QStringLiteral("RecordingInput"), this,
        SLOT(handleInput(int, double, double, int, int, int, bool)));
    impl.watcher.reset();
    impl.connected = false;
    impl.trail.clear();
    impl.clicks.clear();
    impl.keys.clear();
    impl.lastPointer.reset();
}

void RecordingInputOverlay::handleInput(int kind, double x, double y, int button, int key,
                                        int modifiers, bool pressed) {
    Q_UNUSED(button);
    m_impl->handleInput(kind, QPointF(x, y), key, modifiers, pressed);
}

void RecordingInputOverlay::render(QImage& frame, const QPointF& logicalOrigin,
                                   const QSizeF& logicalSize) {
    auto& impl = *m_impl;
    if (frame.isNull() || logicalSize.width() <= 0 || logicalSize.height() <= 0)
        return;
    const bool wantsAnything = impl.options.mouseClicks || impl.options.mouseTrail ||
                               impl.options.mouseHighlight || impl.options.keyboard;
    if (!wantsAnything)
        return;
    const qint64 now = impl.options.clock();
    impl.prune(now);
    QPainter painter(&frame);
    painter.setRenderHint(QPainter::Antialiasing, true);
    impl.renderTrail(painter, logicalOrigin, logicalSize, frame.size(), now);
    impl.renderClicks(painter, logicalOrigin, logicalSize, frame.size(), now);
    impl.renderHighlight(painter, logicalOrigin, logicalSize, frame.size());
    impl.renderKeyboard(painter, frame.size(), now);
}

} // namespace snow_shot::presentation::recording
