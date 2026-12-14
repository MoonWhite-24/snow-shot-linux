// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_OCR_SCREENSHOTQRRECOGNITIONSERVICE_P_H
#define SNOW_SHOT_PRESENTATION_OCR_SCREENSHOTQRRECOGNITIONSERVICE_P_H

#include "snow_shot/presentation/screenshotqrrecognitionservice.h"

#include <memory>

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
class ScreenshotQrRecognitionService final : public ScreenshotQrRecognitionPort {
    Q_OBJECT

  public:
    // Consecutive requests share one serialized worker and its decoder sessions. The worker
    // releases its models after a bounded idle grace period. A worker without a remaining
    // session or an unscoped request expires sooner.
    // An empty modelsDirectory resolves to <application dir>/assets/qrcode at runtime; tests
    // inject a custom directory to exercise non-ASCII installation paths.
    explicit ScreenshotQrRecognitionService(QObject* parent = nullptr,
                                            const QString& modelsDirectory = QString(),
                                            int idleTimeoutMilliseconds = 30'000);
    ~ScreenshotQrRecognitionService() override;

    RequestToken recognize(
        QImage image, QObject* receiver, Completion completion,
        ScreenshotQrRecognitionMode mode = ScreenshotQrRecognitionMode::QrAndBarcode) override;
    RequestToken recognizeForSession(QImage image, QObject* session,
                                     Completion completion) override;
    void cancel(RequestToken token) override;
    void endRecognitionSession(QObject* session) override;
    void endAutomaticRecognitionSession() override;

  private:
    RequestToken enqueue(QImage image, QObject* receiver, Completion completion,
                         ScreenshotQrRecognitionMode mode, bool sessionBound);

    class Impl;
    std::unique_ptr<Impl> m_impl;
    RequestToken m_nextToken = 0;
};
#endif // SNOW_SHOT_ENABLE_QR_RECOGNITION

#endif
