// SPDX-License-Identifier: GPL-3.0-or-later
// Global X11 input observation through the RECORD extension. Used as the
// adaptive fallback for recording input effects when the KWin plugin is not
// available. It never consumes input.
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11INPUTMONITOR_P_H
#define SNOW_SHOT_PLATFORM_LINUX_X11INPUTMONITOR_P_H

#include <QObject>
#include <QPointF>
#include <QString>

#include <memory>

namespace snow_shot::platform::linux {

class X11InputMonitor final : public QObject {
    Q_OBJECT

  public:
    explicit X11InputMonitor(QObject* parent = nullptr);
    ~X11InputMonitor() override;

    [[nodiscard]] bool start(QString* error = nullptr);
    void stop();
    [[nodiscard]] bool running() const;

  signals:
    // kind: 0 = pointer move, 1 = pointer button, 2 = key. Position is in X11
    // root-window physical pixels.
    void inputEvent(int kind, QPointF rootPosition, int button, int key, int modifiers,
                    bool pressed);

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace snow_shot::platform::linux

#endif
