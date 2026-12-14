// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMJOB_H
#define SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMJOB_H

#include <QString>

#include <functional>
#include <memory>

class QObject;

namespace snow_shot::presentation::recording {

struct RecordingTrimRequest {
    QString source;
    QString destination;
    qint64 startMs = 0;
    qint64 endMs = 0; // 0 trims to the end of the source
    QString preset = QStringLiteral("veryfast");
    int crf = 21;
    bool audioOnly = false;
};

// Decodes an existing recording, re-encodes the selected time range and writes
// a new MP4/M4A. Runs off the GUI thread; progress is polled through
// progressPercent(). On Linux the implementation lives in
// libsnow_shot_media.so; Windows and macOS compile it into the application.
class RecordingTrimJob {
  public:
    virtual ~RecordingTrimJob() = default;

    virtual void start(const RecordingTrimRequest& request) = 0;
    virtual void cancel() = 0;
    [[nodiscard]] virtual bool running() const = 0;
    [[nodiscard]] virtual int progressPercent() const = 0;

    std::function<void(bool success, const QString& message, const QString& path)> finished;
};

// Implemented by the platform: the media module loader on Linux, the directly
// linked implementation on Windows/macOS.
std::unique_ptr<RecordingTrimJob> createRecordingTrimJob(QObject* callbackContext);
qint64 recordingTrimDurationMs(const QString& path);
bool recordingTrimHasVideoStream(const QString& path);
bool recordingTrimHasAudioStream(const QString& path);

namespace detail {
std::unique_ptr<RecordingTrimJob> createRecordingTrimJobImpl(QObject* callbackContext);
qint64 recordingTrimDurationMsImpl(const QString& path);
bool recordingTrimHasVideoStreamImpl(const QString& path);
bool recordingTrimHasAudioStreamImpl(const QString& path);
} // namespace detail

} // namespace snow_shot::presentation::recording

#endif
