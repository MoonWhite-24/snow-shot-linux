// SPDX-License-Identifier: GPL-3.0-or-later
// Unit tests for mapping a desktop region onto a portal ScreenCast frame.
#include "portalframecrop_p.h"

#include <QImage>
#include <QRect>
#include <QSize>

#include <cstdio>
#include <cstdlib>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

void hiDpiBufferIsScaled() {
    using namespace snow_shot::presentation::recording;
    QImage frame(1920, 1080, QImage::Format_ARGB32);
    frame.fill(Qt::black);
    const QImage cropped =
        cropPortalFrame(frame, QPoint(0, 0), QSize(1536, 864), QRect(200, 200, 640, 360));
    require(cropped.size() == QSize(800, 450), "logical region is scaled to physical pixels");
    require(cropped.constBits() != frame.constBits(), "a cropped frame owns its pixels");
}

void streamPositionIsSubtracted() {
    using namespace snow_shot::presentation::recording;
    QImage frame(1920, 1080, QImage::Format_ARGB32);
    frame.fill(Qt::black);
    const QImage cropped =
        cropPortalFrame(frame, QPoint(1536, 0), QSize(1536, 864), QRect(1600, 100, 640, 360));
    require(cropped.size() == QSize(800, 450), "regions off the stream origin keep their size");
}

void logicalSizedBuffersAreNotScaled() {
    using namespace snow_shot::presentation::recording;
    QImage frame(1536, 864, QImage::Format_ARGB32);
    frame.fill(Qt::black);
    const QImage cropped =
        cropPortalFrame(frame, QPoint(0, 0), QSize(1536, 864), QRect(200, 200, 640, 360));
    require(cropped.size() == QSize(640, 360), "logical buffers crop one to one");
}

void emptyOrForeignRegionsAreIgnored() {
    using namespace snow_shot::presentation::recording;
    QImage frame(800, 600, QImage::Format_ARGB32);
    frame.fill(Qt::black);
    require(cropPortalFrame(frame, QPoint(0, 0), QSize(800, 600), QRect()).size() == frame.size(),
            "empty regions record the whole stream");
    require(
        cropPortalFrame(frame, QPoint(0, 0), QSize(800, 600), QRect(2000, 2000, 100, 100)).size() ==
            frame.size(),
        "regions outside the stream fall back to the whole frame");
    require(cropPortalFrame(QImage(), QPoint(0, 0), QSize(800, 600), QRect(1, 1, 10, 10)).isNull(),
            "null frames stay null");
    require(cropPortalFrame(frame, QPoint(0, 0), QSize(), QRect(1, 1, 10, 10)).size() ==
                frame.size(),
            "missing stream metadata leaves the frame untouched");
}
} // namespace

int main() {
    hiDpiBufferIsScaled();
    streamPositionIsSubtracted();
    logicalSizedBuffersAreNotScaled();
    emptyOrForeignRegionsAreIgnored();
    std::printf("portal frame crop tests passed\n");
    return 0;
}
