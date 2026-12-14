// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_PORTALSCREENCAST_H
#define SNOW_SHOT_PLATFORM_LINUX_PORTALSCREENCAST_H

#include <QImage>
#include <QObject>
#include <QPoint>
#include <QSize>
#include <QString>

#include <memory>

namespace snow_shot::platform::linux {

// Generic Linux screen capture through xdg-desktop-portal ScreenCast and
// PipeWire. Works with KDE, GNOME, and wlroots portals; the compositor may show
// its own source picker when the stream starts.
class PortalScreenCast final : public QObject {
    Q_OBJECT

  public:
    explicit PortalScreenCast(QObject* parent = nullptr);
    ~PortalScreenCast() override;

    enum class SourceType : unsigned {
        Monitor = 1,
        Window = 2,
    };

    [[nodiscard]] static bool available();

    // Blocks until the portal session and the first frame are ready. `error`
    // receives a user-facing reason when the portal is unavailable, the user
    // cancels, or no frame arrives. `includeCursor` embeds the cursor in the
    // stream when the compositor supports it. Window sources always come from
    // the compositor's own picker and allow a single selection.
    bool start(QString* error, int timeoutMs = 120000, bool includeCursor = true,
               SourceType sourceType = SourceType::Monitor);
    void stop();
    [[nodiscard]] bool running() const;

  signals:
    // Frames are delivered on the GUI thread. streamPosition/streamSize are in
    // compositor logical coordinates; the image may be scaled relative to them.
    void frameReady(const QImage& image, const QPoint& streamPosition, const QSize& streamSize);
    void failed(const QString& message);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::platform::linux

#endif // SNOW_SHOT_PLATFORM_LINUX_PORTALSCREENCAST_H
