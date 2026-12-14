// SPDX-License-Identifier: GPL-3.0-or-later
// Verifies the proportional mapping of the single desktop image returned by the
// Screenshot portal back onto per-display rectangles.
#include "portalimagesplit_p.h"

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

using snow_shot::presentation::portalImageRect;
using snow_shot::presentation::portalImageScale;
} // namespace

int main() {
    const QRect singleDesktop(0, 0, 1920, 1080);
    require(portalImageRect(singleDesktop, QSize(1920, 1080), singleDesktop) ==
                QRect(0, 0, 1920, 1080),
            "a scale-1 single display keeps the whole image");

    const QRect uniformHiDpi(0, 0, 1920, 1080);
    require(portalImageRect(uniformHiDpi, QSize(3840, 2160), uniformHiDpi) ==
                QRect(0, 0, 3840, 2160),
            "a uniformly scaled image covers the display");

    // Two outputs side by side, rendered at 2x by the compositor.
    const QRect dualDesktop(0, 0, 4480, 1440);
    const QRect left(0, 0, 1920, 1080);
    const QRect right(1920, 0, 2560, 1440);
    require(portalImageRect(dualDesktop, QSize(8960, 2880), left) == QRect(0, 0, 3840, 2160),
            "the left output maps to its own pixels");
    require(portalImageRect(dualDesktop, QSize(8960, 2880), right) == QRect(3840, 0, 5120, 2880),
            "the right output is offset by the left output");
    require(portalImageScale(portalImageRect(dualDesktop, QSize(8960, 2880), left), left.width()) ==
                2.0,
            "the mapped scale reflects the image density");

    // A display left of the primary output uses negative logical coordinates.
    const QRect offsetDesktop(-1280, 0, 3200, 1080);
    const QRect offsetLeft(-1280, 0, 1280, 1024);
    require(portalImageRect(offsetDesktop, QSize(3200, 1080), offsetLeft) ==
                QRect(0, 0, 1280, 1024),
            "negative desktop origins are translated");

    // Non-uniform image density (for example fractional scaling) still maps
    // proportionally and stays inside the image.
    require(portalImageRect(dualDesktop, QSize(6720, 2160), right) == QRect(2880, 0, 3840, 2160),
            "fractional desktop scaling maps proportionally");

    require(portalImageRect(QRect(), QSize(100, 100), left).isEmpty(),
            "an empty desktop maps to nothing");
    require(portalImageRect(dualDesktop, QSize(), left).isEmpty(),
            "an empty image maps to nothing");
    require(portalImageRect(dualDesktop, QSize(8960, 2880), QRect()).isEmpty(),
            "an empty display maps to nothing");

    std::printf("portal image split tests passed\n");
    return 0;
}
