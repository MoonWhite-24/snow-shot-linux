// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMDIALOG_H
#define SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMDIALOG_H

#include <QDialog>

#include <memory>

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTimer;

namespace snow_shot::presentation::recording {
class RecordingTrimJob;

// Selects a time range and preset for an existing recording and re-encodes it
// to a new MP4/M4A file.
class RecordingTrimDialog final : public QDialog {
    Q_OBJECT

  public:
    explicit RecordingTrimDialog(QWidget* parent = nullptr);
    ~RecordingTrimDialog() override;

    void setSourceFile(const QString& path);

  private:
    void buildUi();
    void chooseSource();
    void loadSource();
    void chooseDestination();
    void startExport();
    void updateOutputSuffix();
    void setRunning(bool running);
    QString suggestedDestination() const;

    QLineEdit* m_source = nullptr;
    QDoubleSpinBox* m_start = nullptr;
    QDoubleSpinBox* m_end = nullptr;
    QComboBox* m_preset = nullptr;
    QComboBox* m_format = nullptr;
    QLineEdit* m_destination = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_status = nullptr;
    QPushButton* m_export = nullptr;
    QPushButton* m_cancel = nullptr;
    QPushButton* m_openFolder = nullptr;
    QPushButton* m_copyPath = nullptr;
    QTimer* m_poll = nullptr;
    std::unique_ptr<RecordingTrimJob> m_job;
    qint64 m_durationMs = 0;
    bool m_hasVideo = false;
    bool m_hasAudio = false;
};

} // namespace snow_shot::presentation::recording

#endif // SNOW_SHOT_PRESENTATION_RECORDING_RECORDINGTRIMDIALOG_H
