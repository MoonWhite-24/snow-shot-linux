#ifndef SNOW_SHOT_PRESENTATION_RECORDING_SCREENRECORDINGENCODER_H
#define SNOW_SHOT_PRESENTATION_RECORDING_SCREENRECORDINGENCODER_H

#include <QByteArray>
#include <QImage>
#include <QSize>
#include <QString>

#include <functional>
#include <memory>

class QObject;

namespace snow_shot::presentation::recording {

// Minimal H.264/MP4 encoder used by the Linux screen recorder. The
// implementation lives in libsnow_shot_media.so (FFmpeg) and runs on its own
// worker thread; callbacks are delivered on the QObject context passed to the
// factory. Frames carry a microsecond presentation timestamp so capture jitter
// is preserved instead of being forced onto a fixed cadence.
class ScreenRecordingEncoder {
  public:
    virtual ~ScreenRecordingEncoder() = default;

    // maxHeight caps the encoded resolution (0 keeps the source height); crf
    // maps the quality setting onto x264's constant rate factor. A non-zero
    // audioBitrate adds AAC stereo tracks fed through submitAudio().
    // audioTrackCount 2 keeps system audio and microphone on separate tracks.
    // audioOnly skips video entirely and writes an M4A-compatible audio file.
    [[nodiscard]] virtual bool start(const QString& path, const QSize& frameSize, int fps,
                                     QString* error, int crf = 23, int maxHeight = 0,
                                     int audioBitrate = 0, int audioTrackCount = 1,
                                     bool audioOnly = false,
                                     const QString& preset = QStringLiteral("ultrafast")) = 0;
    virtual void submitFrame(const QImage& frame, qint64 presentationTimeUs) = 0;
    // Interleaved signed 16-bit stereo PCM at 48 kHz.
    virtual void submitAudio(const QByteArray& pcm, int track = 0) = 0;
    virtual void finish() = 0;

    std::function<void(const QString& path)> finished;
    std::function<void(const QString& message)> failed;
};

// Implemented by the platform loader (Linux) and resolved from the media
// module on first use.
std::unique_ptr<ScreenRecordingEncoder> createScreenRecordingEncoder(QObject* callbackContext);

// Implemented by the media module (detail) and resolved lazily by
// createScreenRecordingEncoder() in the application.
namespace detail {
std::unique_ptr<ScreenRecordingEncoder> createScreenRecordingEncoderImpl(QObject* callbackContext);
}

} // namespace snow_shot::presentation::recording

#endif
