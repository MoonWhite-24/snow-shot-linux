// SPDX-License-Identifier: GPL-3.0-or-later
// Linux/KDE platform backend: screen capture via KWin ScreenShot2 D-Bus API.
#ifndef SNOW_SHOT_PLATFORM_LINUX_KWINSCREENSHOTBACKEND_H
#define SNOW_SHOT_PLATFORM_LINUX_KWINSCREENSHOTBACKEND_H

#include <QImage>
#include <QObject>
#include <QRect>
#include <QString>

#include <functional>
#include <memory>

namespace snow_shot::platform::linux {

enum class KWinCaptureMode {
    Workspace,   // whole virtual desktop
    Screen,      // one output by KWin name
    ActiveScreen,
    Area,        // logical desktop rectangle
    Window,      // window by KWin UUID handle
    ActiveWindow,
};

struct KWinCaptureRequest {
    KWinCaptureMode mode = KWinCaptureMode::Workspace;
    QString target;                 // screen name or window handle, depending on mode
    QRect area;                     // logical desktop coords, for Area mode
    bool includeCursor = false;
    bool nativeResolution = true;   // request physical pixels
    int timeoutMs = 15000;
};

struct KWinCaptureResult {
    QImage image;
    QRect physicalRect;             // physical pixels, desktop coords
    qreal devicePixelRatio = 1.0;   // KWin "scale" metadata
    QString error;                  // empty on success
    bool ok() const { return error.isEmpty() && !image.isNull(); }
};

// Async, GUI-thread friendly. Completion is delivered on the calling thread.
class KWinScreenshotBackend final {
  public:
    using Completion = std::function<void(KWinCaptureResult)>;
    KWinScreenshotBackend();
    ~KWinScreenshotBackend();

    [[nodiscard]] static bool available();
    [[nodiscard]] static int interfaceVersion();

    void capture(const KWinCaptureRequest& request, Completion completion);

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_KWINSCREENSHOTBACKEND_H
