#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTQRRECOGNITIONSERVICE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTQRRECOGNITIONSERVICE_H

#include "snow_shot/app/edition.h"

#include <QImage>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QPolygonF>

#include <functional>
#include <memory>
#include <utility>

struct ScreenshotQrDetection {
    QString text;
    // Four ordered corners in the original input image's pixel coordinates.
    QPolygonF corners;
};

enum class ScreenshotQrRecognitionMode { QrAndBarcode, QrOnly };

struct ScreenshotQrRecognitionResult {
    QStringList contents;
    QString error;
    QList<ScreenshotQrDetection> detections;
};

class ScreenshotQrRecognitionPort : public QObject {
  public:
    explicit ScreenshotQrRecognitionPort(QObject* parent = nullptr) : QObject(parent) {}
    using RequestToken = quint64;
    using Completion = std::function<void(ScreenshotQrRecognitionResult)>;

    ~ScreenshotQrRecognitionPort() override = default;
    virtual RequestToken
    recognize(QImage image, QObject* receiver, Completion completion,
              ScreenshotQrRecognitionMode mode = ScreenshotQrRecognitionMode::QrAndBarcode) = 0;
    // Repeated requests can use warm decoders while the recognition session is alive.
    virtual RequestToken recognizeForSession(QImage image, QObject* session,
                                             Completion completion) {
        return recognize(std::move(image), session, std::move(completion));
    }
    virtual void cancel(RequestToken token) = 0;
    virtual void endRecognitionSession(QObject*) {}
    virtual void endAutomaticRecognitionSession() {}
};

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
// Implemented by the platform: the QR module loader on Linux, the directly
// linked service on Windows/macOS.
std::unique_ptr<ScreenshotQrRecognitionPort>
createScreenshotQrRecognitionService(QObject* parent, const QString& modelsDirectory = QString(),
                                     int idleTimeoutMilliseconds = 30'000);

std::unique_ptr<ScreenshotQrRecognitionPort>
createScreenshotQrRecognitionServiceImpl(QObject* parent, const QString& modelsDirectory,
                                         int idleTimeoutMilliseconds);

#endif // SNOW_SHOT_ENABLE_QR_RECOGNITION

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTQRRECOGNITIONSERVICE_H
