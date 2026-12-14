// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_RECORDING_RECORDINPUTOVERLAY_H
#define SNOW_SHOT_PRESENTATION_RECORDING_RECORDINPUTOVERLAY_H

#include <QColor>
#include <QImage>
#include <QObject>
#include <QPointF>
#include <QSizeF>
#include <QString>

#include <functional>
#include <memory>

namespace snow_shot::presentation::recording {

// Draws mouse-click rings, a mouse trail, a cursor highlight and key badges on
// recorded frames. Input arrives from the Snow Shot KWin plugin via D-Bus; when
// the plugin is unavailable the overlay simply stays inactive.
class RecordingInputOverlay final : public QObject {
    Q_OBJECT

  public:
    struct Options {
        bool mouseClicks = false;
        bool mouseTrail = false;
        bool mouseHighlight = false;
        bool keyboard = false;
        bool recordNumbers = true;
        bool recordLettersAndSymbols = true;
        bool recordControlKeys = true;
        QColor trailColor{255, 213, 79, 200};
        QColor clickColor{255, 255, 255, 230};
        QColor highlightColor{255, 255, 0, 128};
        QColor keyboardBackground{0, 0, 0, 204};
        QColor keyboardForeground{255, 255, 255, 255};
        int trailDurationMs = 500;
        int highlightRadius = 41;
        int keyboardSize = 64;
        // Microseconds on the recording timeline. Tests inject a fake clock.
        std::function<qint64()> clock;
    };

    explicit RecordingInputOverlay(Options options, QObject* parent = nullptr);
    ~RecordingInputOverlay() override;

    [[nodiscard]] bool active() const;
    // Connects to the KWin plugin and enables its recording input broadcast.
    // Missing plugin support is reported through `error` but is not fatal.
    bool start(QString* error = nullptr);
    void stop();

    // `logicalOrigin`/`logicalSize` describe the desktop area covered by the
    // frame, so HiDPI and region captures map correctly.
    void render(QImage& frame, const QPointF& logicalOrigin, const QSizeF& logicalSize);

  public slots:
    // kind: 0 = pointer move, 1 = pointer button, 2 = key.
    void handleInput(int kind, double x, double y, int button, int key, int modifiers,
                     bool pressed);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::presentation::recording

#endif
