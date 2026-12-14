// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime loader for the optional X11 input extensions. No new shared library
// is linked into the application: libXtst (XRecord/XTest) and libXext (XShape)
// are only dlopen'ed when an X11 backend actually starts.
#ifndef SNOW_SHOT_PLATFORM_LINUX_X11INPUT_P_H
#define SNOW_SHOT_PLATFORM_LINUX_X11INPUT_P_H

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/record.h>
#include <X11/extensions/shape.h>

namespace snow_shot::platform::linux::x11 {

struct XtstApi {
    decltype(&::XRecordAllocRange) recordAllocRange = nullptr;
    decltype(&::XRecordCreateContext) recordCreateContext = nullptr;
    decltype(&::XRecordEnableContext) recordEnableContext = nullptr;
    decltype(&::XRecordEnableContextAsync) recordEnableContextAsync = nullptr;
    decltype(&::XRecordProcessReplies) recordProcessReplies = nullptr;
    decltype(&::XRecordDisableContext) recordDisableContext = nullptr;
    decltype(&::XRecordFreeContext) recordFreeContext = nullptr;
    decltype(&::XRecordFreeData) recordFreeData = nullptr;
    decltype(&::XTestQueryExtension) testQueryExtension = nullptr;
    decltype(&::XTestFakeButtonEvent) testFakeButtonEvent = nullptr;
    decltype(&::XTestFakeMotionEvent) testFakeMotionEvent = nullptr;
    decltype(&::XTestFakeKeyEvent) testFakeKeyEvent = nullptr;
};

struct XextApi {
    decltype(&::XShapeQueryExtension) shapeQueryExtension = nullptr;
    decltype(&::XShapeCombineRegion) shapeCombineRegion = nullptr;
    decltype(&::XShapeCombineMask) shapeCombineMask = nullptr;
};

// Thread-safe, cached loaders. Return nullptr when the library or one of the
// required entry points is unavailable.
const XtstApi* xtstApi();
const XextApi* xextApi();

} // namespace snow_shot::platform::linux::x11

#endif
