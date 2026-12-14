#include "snow_shot/runtime/memoryoptimizationcontroller.h"

#include <QDebug>
#include <QFile>
#include <QGuiApplication>
#include <QPixmapCache>

#include <chrono>
#include <cstdint>
#include <optional>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace snow_shot::runtime {
namespace {
std::optional<std::uint64_t> readNumberFile(const char* path) {
    QFile file(QString::fromLatin1(path));
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    bool ok = false;
    const std::uint64_t value = file.readAll().trimmed().toULongLong(&ok);
    if (!ok)
        return std::nullopt;
    return value;
}

std::optional<std::uint64_t> readMeminfoKib(const char* key) {
    QFile file(QStringLiteral("/proc/meminfo"));
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QByteArray prefix = QByteArray(key) + ':';
    for (const QByteArray& line : file.readAll().split('\n')) {
        if (!line.startsWith(prefix))
            continue;
        bool ok = false;
        const std::uint64_t kib =
            line.mid(prefix.size()).trimmed().split(' ').value(0).toULongLong(&ok);
        if (ok)
            return kib * 1024;
    }
    return std::nullopt;
}

std::optional<std::uint64_t> residentBytes() {
    QFile file(QStringLiteral("/proc/self/status"));
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    for (const QByteArray& line : file.readAll().split('\n')) {
        if (!line.startsWith("VmRSS:"))
            continue;
        bool ok = false;
        const std::uint64_t kib = line.mid(6).trimmed().split(' ').value(0).toULongLong(&ok);
        if (ok)
            return kib * 1024;
    }
    return std::nullopt;
}

std::optional<bool> memoryIsLow() {
    // cgroup v2 limits matter inside containers and Flatpak-style sandboxes.
    const auto usage = readNumberFile("/sys/fs/cgroup/memory.current");
    if (usage) {
        QFile maxFile(QStringLiteral("/sys/fs/cgroup/memory.max"));
        if (maxFile.open(QIODevice::ReadOnly)) {
            const QByteArray max = maxFile.readAll().trimmed();
            bool ok = false;
            const std::uint64_t limit = max.toULongLong(&ok);
            if (ok && limit > 0)
                return *usage * 100 >= limit * 92;
        }
    }
    const auto total = readMeminfoKib("MemTotal");
    const auto available = readMeminfoKib("MemAvailable");
    if (total && available && *total > 0)
        return *available * 100 < *total * 8;
    return std::nullopt;
}
} // namespace

MemoryOptimizationController::Options nativeMemoryOptimizationOptions() {
    MemoryOptimizationController::Options options;
    options.lowMemory = [] { return memoryIsLow(); };
    options.sample = [] {
        const auto resident = residentBytes();
        if (!resident)
            return std::optional<ProcessMemorySample>{};
        return std::optional<ProcessMemorySample>{ProcessMemorySample{*resident, 0}};
    };
    options.trim = [] {
        MemoryTrimResult result;
#if defined(__GLIBC__)
        // Return arenas that have become completely free to the kernel.
        malloc_trim(0);
        result.succeeded = true;
#else
        result.succeeded = false;
#endif
        return result;
    };
    options.prepare = [] {
        // Runs on the GUI thread before the worker trims the allocator. Icons
        // and thumbnails are the largest evictable cache in the idle process.
        QPixmapCache::clear();
    };
    options.report = [](const MemoryTrimReport& report) {
        const auto elapsed = std::chrono::duration<double, std::milli>(report.duration).count();
        if (!report.result.succeeded) {
            qWarning() << "Memory trim failed:" << report.result.error << "duration_ms=" << elapsed;
            return;
        }
        qInfo() << "Memory trim: pressure=" << report.lowMemory
                << "resident_before=" << report.before.memoryBytes << "resident_after="
                << (report.after ? QString::number(report.after->memoryBytes)
                                 : QStringLiteral("unavailable"))
                << "duration_ms=" << elapsed;
    };
    return options;
}

bool currentProcessOwnsForegroundWindow() {
    if (QGuiApplication::applicationState() == Qt::ApplicationActive)
        return true;
    if (QGuiApplication::focusWindow() != nullptr)
        return true;
    // Unknown or inactive desktop state is a safe trim opportunity.
    return false;
}
} // namespace snow_shot::runtime
