#ifndef SNOW_SHOT_PRESENTATION_RECORDING_SCREENRECORDINGENCODERWORKER_P_H
#define SNOW_SHOT_PRESENTATION_RECORDING_SCREENRECORDINGENCODERWORKER_P_H

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>

#include <memory>

namespace snow_shot::presentation::recording {

// QObject encoder worker that lives on the module's encoder thread. The public
// ScreenRecordingEncoder adapter owns it and forwards the signals.
class ScreenRecordingEncoderWorker final : public QObject {
    Q_OBJECT

  public:
    explicit ScreenRecordingEncoderWorker(QObject* parent = nullptr);
    ~ScreenRecordingEncoderWorker() override;

    [[nodiscard]] bool start(const QString& path, const QSize& frameSize, int fps, QString* error,
                             int crf = 23, int maxHeight = 0, int audioBitrate = 0,
                             int audioTrackCount = 1, bool audioOnly = false,
                             const QString& preset = QStringLiteral("ultrafast"));
    void submitFrame(const QImage& frame, qint64 presentationTimeUs);
    void submitAudio(const QByteArray& pcm, int track = 0);
    void finish();

  signals:
    void failed(const QString& message);
    void finished(const QString& path);

  private:
    void close();
    void reportFailure(const QString& message);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::presentation::recording

#endif
