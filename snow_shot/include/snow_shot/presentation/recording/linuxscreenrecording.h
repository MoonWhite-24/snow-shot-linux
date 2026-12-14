#ifndef SNOW_SHOT_PRESENTATION_RECORDING_LINUXSCREENRECORDING_H
#define SNOW_SHOT_PRESENTATION_RECORDING_LINUXSCREENRECORDING_H

#include <QColor>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QWidget>
#include <memory>

class QMouseEvent;
class QPaintEvent;
class QScreen;

namespace snow_shot::presentation::recording {

// Linux/KDE screen recorder: repeated KWin ScreenShot2 captures encoded to
// H.264/MP4 with FFmpeg, plus optional PulseAudio-compatible system audio and
// microphone capture mixed into an AAC track.
class LinuxScreenRecorder final : public QObject {
    Q_OBJECT

  public:
    struct Options {
        QString outputPath;
        int fps = 15;
        bool includeCursor = true;
        QString screenName;
        QRect region;         // desktop-logical area; empty records the whole screen
        QString windowHandle; // KWin window UUID; takes precedence over region/screen
        QRect windowRect;     // logical window bounds, used for screen placement
        // No KWin window handle is available (non-KDE Wayland): let the portal's
        // own picker choose the window and record that stream directly.
        bool portalWindowSource = false;
        bool audioOnly = false;
        bool separateAudioTracks = false;
        bool webcamEnabled = false;
        int webcamSize = 150;
        QString webcamShape = QStringLiteral("square");
        int webcamOffsetLeft = 48;
        int webcamOffsetBottom = 48;
        int webcamRotation = 0;
        int maxHeight = 0;
        int crf = 23;
        bool captureSystemAudio = false;
        bool captureMicrophone = false;
        int systemAudioGainDb = 0;
        int microphoneGainDb = 0;
        int audioBitrate = 0; // 0 keeps the recording silent
        // Input effect overlays rendered onto each frame (KWin plugin input).
        bool mouseClickEffects = false;
        bool mouseTrailEffects = false;
        bool mouseHighlightEffects = false;
        bool keyboardEffects = false;
        bool recordNumberKeys = true;
        bool recordLetterAndSymbolKeys = true;
        bool recordControlKeys = true;
        QColor mouseTrailColor;
        QColor mouseClickColor;
        QColor mouseHighlightColor;
        QColor keyboardBackgroundColor;
        QColor keyboardForegroundColor;
        int mouseTrailDurationMs = 500;
        int mouseHighlightRadius = 41;
        int keyboardSize = 64;
    };

    explicit LinuxScreenRecorder(QObject* parent = nullptr);
    ~LinuxScreenRecorder() override;

    [[nodiscard]] bool recording() const;
    [[nodiscard]] bool paused() const;
    bool start(const Options& options);
    void pause();
    void resume();
    void stop();

  signals:
    void started(const QString& path, QScreen* screen);
    void stopped(const QString& path);
    void failed(const QString& message);
    void elapsedChanged(qint64 milliseconds);
    void pausedChanged(bool paused);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

// Small always-on-top stop control shown while the Linux recorder is running.
class LinuxRecordingIndicator final : public QWidget {
    Q_OBJECT

  public:
    explicit LinuxRecordingIndicator(QWidget* parent = nullptr);

    void setElapsed(qint64 milliseconds);
    void setPaused(bool paused);
    void placeOnScreen(QScreen* screen);

  signals:
    void stopRequested();
    void pauseToggled();

  protected:
    void mousePressEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

  private:
    qint64 m_elapsedMilliseconds = 0;
    bool m_paused = false;
};

} // namespace snow_shot::presentation::recording

#endif
