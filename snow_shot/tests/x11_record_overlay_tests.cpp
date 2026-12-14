// SPDX-License-Identifier: GPL-3.0-or-later
// Xvfb acceptance for the RECORD-based recording input fallback: with no KWin
// gesture/input service, injected device input must reach RecordingInputOverlay
// and render a click effect into the recorded frame.
#include "snow_shot/presentation/recording/recordinputoverlay.h"

// Qt headers must precede Xlib: Xlib's Status/Bool macros otherwise rewrite
// declarations in Qt headers that have not been included yet.
#include <QGuiApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QThread>

#include "x11input_p.h"

#include <X11/Xlib.h>

#include <cstdlib>
#include <iostream>
#include <memory>

#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif

namespace {

using snow_shot::presentation::recording::RecordingInputOverlay;

struct DisplayCloser {
    void operator()(Display* display) const {
        if (display != nullptr)
            XCloseDisplay(display);
    }
};
using DisplayPtr = std::unique_ptr<Display, DisplayCloser>;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool nearColor(const QImage& image, const QPoint& center, const QColor& expected, int radius = 36,
               int tolerance = 80) {
    for (int y = qMax(0, center.y() - radius); y <= qMin(image.height() - 1, center.y() + radius);
         ++y) {
        for (int x = qMax(0, center.x() - radius);
             x <= qMin(image.width() - 1, center.x() + radius); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (std::abs(color.red() - expected.red()) <= tolerance &&
                std::abs(color.green() - expected.green()) <= tolerance &&
                std::abs(color.blue() - expected.blue()) <= tolerance) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    if (!QGuiApplication::platformName().startsWith(QStringLiteral("xcb")))
        return 77;
    const auto* api = snow_shot::platform::linux::x11::xtstApi();
    if (api == nullptr) {
        std::cerr << "libXtst is unavailable\n";
        return 77;
    }
    DisplayPtr display(XOpenDisplay(nullptr));
    require(display != nullptr, "could not open the X11 display");

    RecordingInputOverlay::Options options;
    options.mouseClicks = true;
    options.clickColor = QColor(255, 0, 0);
    options.clock = [] { return qint64(0); };
    RecordingInputOverlay overlay(options);
    QString error;
    require(overlay.start(&error), error.isEmpty() ? "recording input overlay must start" :
                                                       error.toUtf8().constData());
    require(overlay.active(), "the X11 RECORD fallback must activate the overlay");
    // RECORD is installed asynchronously by the monitor worker.
    QThread::msleep(250);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    api->testFakeMotionEvent(display.get(), DefaultScreen(display.get()), 200, 150, 0);
    api->testFakeButtonEvent(display.get(), 1, True, 0);
    api->testFakeButtonEvent(display.get(), 1, False, 0);
    XSync(display.get(), False);
    QElapsedTimer deadline;
    deadline.start();
    while (deadline.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }

    QImage frame(640, 480, QImage::Format_ARGB32);
    frame.fill(Qt::white);
    overlay.render(frame, QPointF(0, 0), QSizeF(640, 480));
    require(nearColor(frame, QPoint(200, 150), QColor(255, 0, 0)),
            "injected clicks must render a click effect from the X11 RECORD stream");

    overlay.stop();
    require(!overlay.active(), "stopping the overlay must release the RECORD fallback");
    std::cout << "x11 recording input overlay tests passed\n";
    return 0;
}
