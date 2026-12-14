// SPDX-License-Identifier: GPL-3.0-or-later
// Smoke test for the Linux idle-memory backend: sampling, pressure reading,
// pixmap-cache preparation and glibc arena trimming must all be callable.
#include "snow_shot/runtime/memoryoptimizationcontroller.h"

#include <QGuiApplication>
#include <QPixmapCache>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}
} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    using namespace snow_shot::runtime;
    const auto options = nativeMemoryOptimizationOptions();
    require(options.sample && options.lowMemory && options.trim && options.prepare,
            "the Linux memory backend exposes sample, pressure, trim and prepare callbacks");

    const auto before = options.sample();
    require(before.has_value() && before->memoryBytes > 1024 * 1024,
            "resident memory is sampled from /proc/self/status");
    options.lowMemory(); // Either a value or nullopt outside /proc/cgroups is fine.

    std::vector<void*> blocks;
    for (int index = 0; index < 20000; ++index) {
        void* block = std::malloc(4096);
        require(block != nullptr, "allocate the memory fixture");
        std::memset(block, index & 0xff, 4096);
        blocks.push_back(block);
    }
    for (void* block : blocks)
        std::free(block);

    QPixmapCache::insert(QStringLiteral("snow-shot-memory-fixture"), QPixmap(64, 64));
    options.prepare();
    QPixmap cached;
    require(!QPixmapCache::find(QStringLiteral("snow-shot-memory-fixture"), &cached),
            "preparing a trim clears the pixmap cache");

    const auto result = options.trim();
    require(result.succeeded, "glibc arena trimming succeeds");
    const auto after = options.sample();
    require(after.has_value(), "resident memory is sampled after trimming");
    require(after->memoryBytes < before->memoryBytes + 8 * 1024 * 1024,
            "trimming does not retain the released fixture");

    static_cast<void>(currentProcessOwnsForegroundWindow());
    std::printf("linux memory optimization tests passed (rss %llu -> %llu bytes)\n",
                static_cast<unsigned long long>(before->memoryBytes),
                static_cast<unsigned long long>(after->memoryBytes));
    return 0;
}
