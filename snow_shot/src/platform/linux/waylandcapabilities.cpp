// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/waylandcapabilities.h"

#include <QGuiApplication>
#include <QString>

#include <wayland-client.h>

#include <cstring>

namespace snow_shot::platform::linux {
namespace {

void onRegistryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface,
                      uint32_t version) {
    Q_UNUSED(registry);
    Q_UNUSED(name);
    Q_UNUSED(version);
    if (interface != nullptr && std::strcmp(interface, "zwlr_layer_shell_v1") == 0)
        *static_cast<bool*>(data) = true;
}

void onRegistryGlobalRemove(void* data, wl_registry* registry, uint32_t name) {
    Q_UNUSED(data);
    Q_UNUSED(registry);
    Q_UNUSED(name);
}

bool probeLayerShell() {
    wl_display* display = wl_display_connect(nullptr);
    if (display == nullptr)
        return false;
    wl_registry* registry = wl_display_get_registry(display);
    if (registry == nullptr) {
        wl_display_disconnect(display);
        return false;
    }
    bool found = false;
    const wl_registry_listener listener{onRegistryGlobal, onRegistryGlobalRemove};
    wl_registry_add_listener(registry, &listener, &found);
    // A roundtrip is required for the compositor to send the global list. It is
    // a separate connection, so Qt's event queue is untouched.
    if (wl_display_roundtrip(display) < 0)
        found = false;
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return found;
}

} // namespace

bool runningOnWayland() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
}

bool waylandLayerShellAvailable() {
    if (!runningOnWayland())
        return false;
    static const bool available = probeLayerShell();
    return available;
}

} // namespace snow_shot::platform::linux
