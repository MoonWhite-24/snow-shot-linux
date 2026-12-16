#pragma once

#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <functional>

#ifdef Q_OS_LINUX
#include "snow_shot/platform/linux/layershelloverlay.h"
#endif

namespace snow_shot::presentation::capture_dialogs {

#ifdef Q_OS_LINUX
// QFileDialog's own overwrite confirmation is a child message box created inside
// QFileDialog::accept(); on Wayland it lands on a normal layer beneath the capture
// overlay and the user cannot see it. Show the confirmation ourselves, promoted
// above the overlay, whenever the selected file already exists.
inline bool confirmOverwriteAboveCaptureOverlay(QWidget* owner, const QString& path) {
    QMessageBox dialog(QMessageBox::Question, QFileDialog::tr("Save As"),
                       QFileDialog::tr("%1 already exists.\nDo you want to replace it?")
                           .arg(QFileInfo(path).fileName()),
                       QMessageBox::Yes | QMessageBox::No, owner);
    dialog.setOption(QMessageBox::Option::DontUseNativeDialog);
    dialog.setDefaultButton(QMessageBox::No);
    static_cast<void>(
        snow_shot::platform::linux::prepareDialogAboveCaptureOverlay(&dialog, owner,
                                                                     QStringLiteral("snow-shot-message-box")));
    return dialog.exec() == QMessageBox::Yes;
}

// Confirms overwrite from inside accept() so the dialog stays mapped: hiding and
// re-showing it re-creates the native window as an ordinary surface below the overlay.
class CaptureSaveFileDialog final : public QFileDialog {
  public:
    using QFileDialog::QFileDialog;

    std::function<bool(const QString&)> confirmOverwrite;

    void accept() override {
        if (confirmOverwrite) {
            const QString path = selectedFiles().value(0);
            if (!path.isEmpty() && QFileInfo::exists(path) && !confirmOverwrite(path))
                return;
        }
        QFileDialog::accept();
    }
};
#endif

// While a screenshot overlay is visible, an ordinary top-level dialog opens on a
// compositor layer below the layer-shell overlay (Wayland) and is therefore invisible.
// These helpers present the same QFileDialog in-process, promoted above the overlay.
// Outside capture they delegate to the platform-native static dialogs.
inline QString getSaveFileName(QWidget* owner, const QString& caption, const QString& initialPath,
                               const QString& filter, QString* selectedFilter = nullptr,
                               QFileDialog::Options options = {}) {
#ifdef Q_OS_LINUX
    if (snow_shot::platform::linux::captureOverlayVisible()) {
        CaptureSaveFileDialog dialog(owner, caption, QDir::homePath());
        dialog.setOption(QFileDialog::DontUseNativeDialog);
        // Overwrite is confirmed below so the prompt can be promoted above the overlay.
        dialog.setOption(QFileDialog::DontConfirmOverwrite, true);
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setFileMode(QFileDialog::AnyFile);
        if (!filter.isEmpty())
            dialog.setNameFilter(filter);
        if (selectedFilter != nullptr && !selectedFilter->isEmpty())
            dialog.selectNameFilter(*selectedFilter);
        if (!initialPath.isEmpty()) {
            const QFileInfo info(initialPath);
            if (info.isDir()) {
                dialog.setDirectory(initialPath);
            } else {
                dialog.setDirectory(info.absolutePath());
                if (!info.fileName().isEmpty())
                    dialog.selectFile(info.fileName());
            }
        }
        if (!options.testFlag(QFileDialog::DontConfirmOverwrite)) {
            dialog.confirmOverwrite = [&dialog](const QString& path) {
                return confirmOverwriteAboveCaptureOverlay(&dialog, path);
            };
        }
        if (snow_shot::platform::linux::prepareDialogAboveCaptureOverlay(
                &dialog, owner, QStringLiteral("snow-shot-file-dialog"))) {
            if (dialog.exec() != QDialog::Accepted)
                return {};
            if (selectedFilter != nullptr)
                *selectedFilter = dialog.selectedNameFilter();
            return dialog.selectedFiles().value(0);
        }
    }
#endif
    return QFileDialog::getSaveFileName(owner, caption, initialPath, filter, selectedFilter,
                                        options);
}

inline QString getExistingDirectory(QWidget* owner, const QString& caption, const QString& dir,
                                    QFileDialog::Options options = QFileDialog::ShowDirsOnly) {
#ifdef Q_OS_LINUX
    if (snow_shot::platform::linux::captureOverlayVisible()) {
        QFileDialog dialog(owner, caption, dir);
        dialog.setOption(QFileDialog::DontUseNativeDialog);
        dialog.setOption(QFileDialog::ShowDirsOnly, options.testFlag(QFileDialog::ShowDirsOnly));
        dialog.setAcceptMode(QFileDialog::AcceptOpen);
        dialog.setFileMode(QFileDialog::Directory);
        if (!dir.isEmpty())
            dialog.setDirectory(dir);
        if (snow_shot::platform::linux::prepareDialogAboveCaptureOverlay(
                &dialog, owner, QStringLiteral("snow-shot-directory-dialog"))) {
            if (dialog.exec() != QDialog::Accepted)
                return {};
            return dialog.selectedFiles().value(0);
        }
    }
#endif
    return QFileDialog::getExistingDirectory(owner, caption, dir, options);
}

} // namespace snow_shot::presentation::capture_dialogs