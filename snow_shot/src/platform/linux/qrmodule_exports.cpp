// SPDX-License-Identifier: GPL-3.0-or-later
// C entry point of libsnow_shot_qr.so. The application resolves it with QLibrary
// and never links against OpenCV.
#include "snow_shot/presentation/screenshotqrrecognitionservice.h"

#include <QString>
#include <QtGlobal>

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
extern "C" {

Q_DECL_EXPORT void* snow_shot_qr_create_service(QObject* parent, const char* modelsDirectory,
                                                int idleTimeoutMilliseconds) {
    return createScreenshotQrRecognitionServiceImpl(
               parent, modelsDirectory != nullptr ? QString::fromUtf8(modelsDirectory) : QString(),
               idleTimeoutMilliseconds)
        .release();
}

} // extern "C"
#endif
