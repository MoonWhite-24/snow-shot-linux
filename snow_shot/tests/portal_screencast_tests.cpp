// SPDX-License-Identifier: GPL-3.0-or-later
// Exercises PortalScreenCast on a private D-Bus session without a desktop
// portal: detection must fail cleanly and the object must be safe to destroy.
#include "snow_shot/platform/linux/portalscreencast.h"

#include <QCoreApplication>

#include <cstdio>
#include <cstdlib>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    using snow_shot::platform::linux::PortalScreenCast;
    require(!PortalScreenCast::available(),
            "no portal service is expected on the private test bus");
    {
        PortalScreenCast cast;
        require(!cast.running(), "a new portal cast is not running");
        cast.stop();
        require(!cast.running(), "stopping an idle portal cast is harmless");
    }
    std::printf("portal screencast availability tests passed\n");
    return 0;
}
