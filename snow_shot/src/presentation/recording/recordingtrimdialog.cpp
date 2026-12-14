// SPDX-License-Identifier: GPL-3.0-or-later
#include "recordingtrimdialog.h"

#include "snow_shot/presentation/recording/recordingtrimjob.h"

#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace snow_shot::presentation::recording {

RecordingTrimDialog::RecordingTrimDialog(QWidget* parent) : QDialog(parent) {
    buildUi();
}

RecordingTrimDialog::~RecordingTrimDialog() {
    if (m_job) {
        m_job->finished = {};
        m_job->cancel();
    }
}

void RecordingTrimDialog::buildUi() {
    setWindowTitle(tr("Trim recording"));
    setModal(false);
    resize(620, 320);

    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;

    auto* sourceRow = new QHBoxLayout;
    m_source = new QLineEdit(this);
    m_source->setObjectName(QStringLiteral("trimSource"));
    m_source->setPlaceholderText(tr("Choose a recording to trim"));
    sourceRow->addWidget(m_source, 1);
    auto* browseSource = new QPushButton(tr("Browse…"), this);
    connect(browseSource, &QPushButton::clicked, this, &RecordingTrimDialog::chooseSource);
    sourceRow->addWidget(browseSource);
    form->addRow(tr("Source recording"), sourceRow);

    auto* rangeRow = new QHBoxLayout;
    m_start = new QDoubleSpinBox(this);
    m_start->setDecimals(1);
    m_start->setSingleStep(0.5);
    m_start->setSuffix(tr(" s"));
    m_end = new QDoubleSpinBox(this);
    m_end->setDecimals(1);
    m_end->setSingleStep(0.5);
    m_end->setSuffix(tr(" s"));
    rangeRow->addWidget(new QLabel(tr("Start"), this));
    rangeRow->addWidget(m_start);
    rangeRow->addSpacing(16);
    rangeRow->addWidget(new QLabel(tr("End"), this));
    rangeRow->addWidget(m_end);
    rangeRow->addStretch(1);
    form->addRow(tr("Range"), rangeRow);

    m_preset = new QComboBox(this);
    m_preset->addItem(tr("Fast (larger file)"), QStringLiteral("ultrafast"));
    m_preset->addItem(tr("Balanced"), QStringLiteral("medium"));
    m_preset->addItem(tr("Small file (slow)"), QStringLiteral("veryslow"));
    m_preset->setCurrentIndex(1);
    form->addRow(tr("Export preset"), m_preset);

    m_format = new QComboBox(this);
    m_format->addItem(tr("MP4 video"), QStringLiteral("mp4"));
    m_format->addItem(tr("M4A audio only"), QStringLiteral("m4a"));
    connect(m_format, &QComboBox::currentIndexChanged, this, [this] { updateOutputSuffix(); });
    form->addRow(tr("Format"), m_format);

    auto* destinationRow = new QHBoxLayout;
    m_destination = new QLineEdit(this);
    m_destination->setObjectName(QStringLiteral("trimDestination"));
    destinationRow->addWidget(m_destination, 1);
    auto* browseDestination = new QPushButton(tr("Browse…"), this);
    connect(browseDestination, &QPushButton::clicked, this,
            &RecordingTrimDialog::chooseDestination);
    destinationRow->addWidget(browseDestination);
    form->addRow(tr("Output file"), destinationRow);
    layout->addLayout(form);

    m_progress = new QProgressBar(this);
    m_progress->setObjectName(QStringLiteral("trimProgress"));
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    layout->addWidget(m_progress);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("trimStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    auto* buttons = new QHBoxLayout;
    m_openFolder = new QPushButton(tr("Open folder"), this);
    m_copyPath = new QPushButton(tr("Copy path"), this);
    m_openFolder->hide();
    m_copyPath->hide();
    connect(m_openFolder, &QPushButton::clicked, this, [this] {
        if (!m_destination->text().isEmpty())
            QDesktopServices::openUrl(
                QUrl::fromLocalFile(QFileInfo(m_destination->text()).absolutePath()));
    });
    connect(m_copyPath, &QPushButton::clicked, this, [this] {
        if (!m_destination->text().isEmpty())
            QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(m_destination->text()));
    });
    buttons->addWidget(m_openFolder);
    buttons->addWidget(m_copyPath);
    buttons->addStretch(1);
    m_cancel = new QPushButton(tr("Cancel"), this);
    m_export = new QPushButton(tr("Export"), this);
    m_export->setObjectName(QStringLiteral("trimExport"));
    m_export->setDefault(true);
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        if (m_job && m_job->running()) {
            m_job->cancel();
            m_cancel->setEnabled(false);
            m_status->setText(tr("Canceling…"));
            return;
        }
        reject();
    });
    connect(m_export, &QPushButton::clicked, this, &RecordingTrimDialog::startExport);
    buttons->addWidget(m_cancel);
    buttons->addWidget(m_export);
    layout->addLayout(buttons);

    m_poll = new QTimer(this);
    m_poll->setInterval(100);
    connect(m_poll, &QTimer::timeout, this, [this] {
        if (m_job)
            m_progress->setValue(m_job->progressPercent());
    });
    setRunning(false);
}

void RecordingTrimDialog::setSourceFile(const QString& path) {
    m_source->setText(QDir::toNativeSeparators(path));
    loadSource();
}

void RecordingTrimDialog::chooseSource() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Choose a recording to trim"),
                                                      QFileInfo(m_source->text()).absolutePath(),
                                                      tr("Recordings (*.mp4 *.m4a *.mov)"));
    if (path.isEmpty())
        return;
    setSourceFile(path);
}

void RecordingTrimDialog::loadSource() {
    const QString path = m_source->text();
    m_durationMs = recordingTrimDurationMs(path);
    m_hasVideo = recordingTrimHasVideoStream(path);
    m_hasAudio = recordingTrimHasAudioStream(path);
    if (m_durationMs <= 0) {
        m_status->setText(tr("Unable to read this recording"));
        m_start->setRange(0, 0);
        m_end->setRange(0, 0);
        return;
    }
    const double seconds = m_durationMs / 1000.0;
    m_start->setRange(0, seconds);
    m_end->setRange(0, seconds);
    m_start->setValue(0);
    m_end->setValue(seconds);
    const int m4aIndex = m_format->findData(QStringLiteral("m4a"));
    m_format->setItemData(m4aIndex, m_hasAudio ? QVariant() : QVariant(0), Qt::UserRole - 1);
    if (!m_hasVideo && m_hasAudio)
        m_format->setCurrentIndex(m4aIndex);
    updateOutputSuffix();
    m_status->clear();
}

void RecordingTrimDialog::updateOutputSuffix() {
    const bool audioOnly = m_format->currentData().toString() == QStringLiteral("m4a");
    if (m_source->text().isEmpty())
        return;
    const QFileInfo source(m_source->text());
    QString destination = m_destination->text();
    if (destination.isEmpty() || QFileInfo(destination).absolutePath() == source.absolutePath()) {
        destination = source.absolutePath() + QLatin1Char('/') + source.completeBaseName() +
                      QStringLiteral("_trim.") +
                      (audioOnly ? QStringLiteral("m4a") : QStringLiteral("mp4"));
    } else {
        destination = QFileInfo(destination).absolutePath() + QLatin1Char('/') +
                      QFileInfo(destination).completeBaseName() + QLatin1Char('.') +
                      (audioOnly ? QStringLiteral("m4a") : QStringLiteral("mp4"));
    }
    m_destination->setText(QDir::toNativeSeparators(destination));
}

void RecordingTrimDialog::chooseDestination() {
    const bool audioOnly = m_format->currentData().toString() == QStringLiteral("m4a");
    const QString path =
        QFileDialog::getSaveFileName(this, tr("Export trimmed recording"), m_destination->text(),
                                     audioOnly ? tr("M4A audio (*.m4a)") : tr("MP4 video (*.mp4)"));
    if (path.isEmpty())
        return;
    QString normalized = path;
    const QString suffix = audioOnly ? QStringLiteral(".m4a") : QStringLiteral(".mp4");
    if (!normalized.endsWith(suffix, Qt::CaseInsensitive))
        normalized += suffix;
    m_destination->setText(QDir::toNativeSeparators(normalized));
}

void RecordingTrimDialog::startExport() {
    if (m_job && m_job->running())
        return;
    if (m_source->text().isEmpty() || !QFileInfo::exists(m_source->text())) {
        QMessageBox::warning(this, windowTitle(), tr("Choose a recording to trim"));
        return;
    }
    if (m_destination->text().isEmpty()) {
        QMessageBox::warning(this, windowTitle(), tr("Choose an output file"));
        return;
    }
    const double startSeconds = m_start->value();
    const double endSeconds = m_end->value();
    if (endSeconds <= startSeconds) {
        QMessageBox::warning(this, windowTitle(), tr("The selected range is invalid"));
        return;
    }
    QString destination = QDir::fromNativeSeparators(m_destination->text());
    if (QFileInfo::exists(destination) &&
        QMessageBox::question(this, windowTitle(),
                              tr("Replace the existing file?\n%1").arg(destination)) !=
            QMessageBox::Yes) {
        return;
    }
    RecordingTrimRequest request;
    request.source = m_source->text();
    request.destination = destination;
    request.startMs = qRound64(startSeconds * 1000);
    request.endMs = qRound64(endSeconds * 1000);
    request.audioOnly = m_format->currentData().toString() == QStringLiteral("m4a");
    request.preset = m_preset->currentData().toString();
    request.crf = request.preset == QStringLiteral("veryslow") ? 19
                  : request.preset == QStringLiteral("medium") ? 21
                                                               : 23;
    if (!m_job) {
        m_job = createRecordingTrimJob(this);
        if (!m_job) {
            m_status->setText(tr("Export unavailable: media components are missing"));
            return;
        }
    }
    m_job->finished = [this](bool success, const QString& message, const QString& path) {
        m_poll->stop();
        setRunning(false);
        m_progress->setValue(success ? 100 : m_progress->value());
        if (success) {
            m_status->setText(tr("Export complete: %1").arg(QDir::toNativeSeparators(path)));
            m_openFolder->show();
            m_copyPath->show();
        } else {
            m_status->setText(tr("Export failed: %1").arg(message));
        }
    };
    m_openFolder->hide();
    m_copyPath->hide();
    m_progress->setValue(0);
    m_status->setText(tr("Exporting…"));
    setRunning(true);
    m_job->start(request);
    m_poll->start();
}

void RecordingTrimDialog::setRunning(bool running) {
    m_export->setEnabled(!running);
    m_cancel->setEnabled(true);
    m_cancel->setText(running ? tr("Cancel export") : tr("Close"));
    m_source->setEnabled(!running);
    m_start->setEnabled(!running);
    m_end->setEnabled(!running);
    m_preset->setEnabled(!running);
    m_format->setEnabled(!running);
    m_destination->setEnabled(!running);
}

} // namespace snow_shot::presentation::recording
