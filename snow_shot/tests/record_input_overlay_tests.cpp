// SPDX-License-Identifier: GPL-3.0-or-later
// Renders the recording input overlay with synthetic input events. No KWin
// plugin or real input device is involved.
#include "snow_shot/presentation/recording/recordinputoverlay.h"

#include <QGuiApplication>
#include <QImage>
#include <QPoint>
#include <QRect>

#include <cstdio>
#include <cstdlib>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

bool nearColor(const QImage& image, const QPoint& center, const QColor& expected, int radius = 4,
               int tolerance = 100) {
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

bool hasDarkPixelInBand(const QImage& image, const QRect& band) {
    for (int y = band.top(); y <= band.bottom(); ++y) {
        for (int x = band.left(); x <= band.right(); ++x) {
            const QColor color = image.pixelColor(x, y);
            if (color.red() < 60 && color.green() < 60 && color.blue() < 60)
                return true;
        }
    }
    return false;
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    using namespace snow_shot::presentation::recording;
    qint64 now = 0;
    RecordingInputOverlay::Options base;
    base.clock = [&now] { return now; };

    {
        now = 0;
        // Disabled overlays leave frames untouched.
        RecordingInputOverlay overlay(base);
        overlay.handleInput(1, 100, 50, Qt::LeftButton, 0, 0, true);
        QImage frame(400, 300, QImage::Format_ARGB32);
        frame.fill(Qt::white);
        const QImage before = frame;
        overlay.render(frame, QPointF(0, 0), QSizeF(400, 300));
        require(frame == before, "an overlay with no effects is a no-op");
    }

    {
        now = 0;
        RecordingInputOverlay::Options options = base;
        options.mouseClicks = true;
        options.clickColor = QColor(255, 0, 0);
        RecordingInputOverlay overlay(options);
        overlay.handleInput(1, 100, 50, Qt::LeftButton, 0, 0, true);
        now = 60000; // 60 ms into the click animation
        QImage frame(400, 300, QImage::Format_ARGB32);
        frame.fill(Qt::white);
        overlay.render(frame, QPointF(0, 0), QSizeF(400, 300));
        require(nearColor(frame, QPoint(113, 50), QColor(255, 0, 0), 6, 120),
                "mouse clicks draw an expanding ring");
        require(frame.pixelColor(100, 50).red() > 240 && frame.pixelColor(100, 50).green() > 240,
                "the click ring is not filled");
    }

    {
        now = 0;
        RecordingInputOverlay::Options options = base;
        options.mouseTrail = true;
        options.trailDurationMs = 500;
        options.trailColor = QColor(0, 200, 0);
        RecordingInputOverlay overlay(options);
        overlay.handleInput(0, 50, 50, 0, 0, 0, false);
        now = 100000;
        overlay.handleInput(0, 150, 50, 0, 0, 0, false);
        now = 200000;
        QImage frame(400, 300, QImage::Format_ARGB32);
        frame.fill(Qt::white);
        overlay.render(frame, QPointF(0, 0), QSizeF(400, 300));
        require(nearColor(frame, QPoint(100, 50), QColor(0, 200, 0), 5, 110),
                "the mouse trail connects recent pointer positions");
    }

    {
        now = 0;
        RecordingInputOverlay::Options options = base;
        options.mouseHighlight = true;
        options.highlightColor = QColor(0, 0, 255, 160);
        options.highlightRadius = 20;
        RecordingInputOverlay overlay(options);
        overlay.handleInput(0, 100, 50, 0, 0, 0, false);
        QImage frame(800, 600, QImage::Format_ARGB32);
        frame.fill(Qt::white);
        overlay.render(frame, QPointF(0, 0), QSizeF(400, 300));
        const QColor center = frame.pixelColor(200, 100);
        require(center.blue() > center.red() + 20 && center.blue() > center.green() + 20,
                "the cursor highlight maps through the frame scale");
        require(frame.pixelColor(10, 10) == QColor(Qt::white),
                "overlays do not touch pixels outside the effect");
    }

    {
        now = 0;
        RecordingInputOverlay::Options options = base;
        options.keyboard = true;
        options.keyboardBackground = QColor(0, 0, 0);
        options.keyboardForeground = QColor(255, 255, 255);
        options.keyboardSize = 64;
        RecordingInputOverlay overlay(options);
        overlay.handleInput(2, 0, 0, 0, Qt::Key_C, Qt::ControlModifier, true);
        now = 100000;
        QImage frame(400, 300, QImage::Format_ARGB32);
        frame.fill(Qt::white);
        overlay.render(frame, QPointF(0, 0), QSizeF(400, 300));
        require(hasDarkPixelInBand(frame, QRect(0, 240, 400, 60)),
                "key presses draw a badge near the bottom of the frame");
        now = 5000000; // Stuck-key guard expires the badge.
        QImage later(400, 300, QImage::Format_ARGB32);
        later.fill(Qt::white);
        overlay.render(later, QPointF(0, 0), QSizeF(400, 300));
        require(!hasDarkPixelInBand(later, QRect(0, 240, 400, 60)),
                "stale key badges eventually disappear");
    }

    {
        now = 0;
        RecordingInputOverlay::Options options = base;
        options.keyboard = false;
        RecordingInputOverlay overlay(options);
        overlay.handleInput(2, 0, 0, 0, Qt::Key_A, 0, true);
        QImage frame(200, 120, QImage::Format_ARGB32);
        frame.fill(Qt::white);
        overlay.render(frame, QPointF(0, 0), QSizeF(200, 120));
    }

    std::printf("record input overlay tests passed\n");
    return 0;
}
