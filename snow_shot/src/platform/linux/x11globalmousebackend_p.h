// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11GLOBALMOUSEBACKEND_P_H
#define SNOW_SHOT_PLATFORM_LINUX_X11GLOBALMOUSEBACKEND_P_H

#include <memory>

namespace snow_shot::presentation {
class GlobalMouseBackend;
std::unique_ptr<GlobalMouseBackend> createX11GlobalMouseBackend();
} // namespace snow_shot::presentation

#endif
