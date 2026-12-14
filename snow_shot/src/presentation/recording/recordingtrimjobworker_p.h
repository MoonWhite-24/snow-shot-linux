// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMJOBWORKER_P_H
#define SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMJOBWORKER_P_H

#include "snow_shot/presentation/recording/recordingtrimjob.h"

#include <QObject>
#include <QString>

#include <memory>

namespace snow_shot::presentation::recording {

// QObject worker behind the lazy RecordingTrimJob adapter. It owns the
// transcode thread and reports completion through its signal.
class TrimJobWorker final : public QObject {
    Q_OBJECT

  public:
    explicit TrimJobWorker(QObject* parent = nullptr);
    ~TrimJobWorker() override;

    [[nodiscard]] static qint64 durationMs(const QString& path);
    [[nodiscard]] static bool hasVideoStream(const QString& path);
    [[nodiscard]] static bool hasAudioStream(const QString& path);

    void start(const RecordingTrimRequest& request);
    void cancel();
    [[nodiscard]] bool running() const;
    [[nodiscard]] int progressPercent() const;

  signals:
    void finished(bool success, const QString& message, const QString& path);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::presentation::recording

#endif
