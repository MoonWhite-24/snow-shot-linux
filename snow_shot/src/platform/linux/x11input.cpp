// SPDX-License-Identifier: GPL-3.0-or-later
#include <QLibrary>
#include <QMutex>
#include <QMutexLocker>

#include <mutex>

#include "x11input_p.h"

namespace snow_shot::platform::linux::x11 {
namespace {
template <typename T> T resolve(QLibrary& library, const char* name) {
    return reinterpret_cast<T>(library.resolve(name));
}
} // namespace

const XtstApi* xtstApi() {
    static std::once_flag once;
    static XtstApi api;
    static bool available = false;
    std::call_once(once, [] {
        static QLibrary library(QStringLiteral("libXtst.so.6"));
        library.setLoadHints(QLibrary::PreventUnloadHint);
        if (!library.load())
            return;
        api.recordAllocRange = resolve<decltype(api.recordAllocRange)>(library, "XRecordAllocRange");
        api.recordCreateContext =
            resolve<decltype(api.recordCreateContext)>(library, "XRecordCreateContext");
        api.recordEnableContext =
            resolve<decltype(api.recordEnableContext)>(library, "XRecordEnableContext");
        api.recordEnableContextAsync =
            resolve<decltype(api.recordEnableContextAsync)>(library, "XRecordEnableContextAsync");
        api.recordProcessReplies =
            resolve<decltype(api.recordProcessReplies)>(library, "XRecordProcessReplies");
        api.recordDisableContext =
            resolve<decltype(api.recordDisableContext)>(library, "XRecordDisableContext");
        api.recordFreeContext =
            resolve<decltype(api.recordFreeContext)>(library, "XRecordFreeContext");
        api.recordFreeData = resolve<decltype(api.recordFreeData)>(library, "XRecordFreeData");
        api.testQueryExtension =
            resolve<decltype(api.testQueryExtension)>(library, "XTestQueryExtension");
        api.testFakeButtonEvent =
            resolve<decltype(api.testFakeButtonEvent)>(library, "XTestFakeButtonEvent");
        api.testFakeMotionEvent =
            resolve<decltype(api.testFakeMotionEvent)>(library, "XTestFakeMotionEvent");
        api.testFakeKeyEvent = resolve<decltype(api.testFakeKeyEvent)>(library, "XTestFakeKeyEvent");
        available = api.recordAllocRange != nullptr && api.recordCreateContext != nullptr &&
                    api.recordEnableContext != nullptr && api.recordEnableContextAsync != nullptr &&
                    api.recordProcessReplies != nullptr && api.recordDisableContext != nullptr &&
                    api.recordFreeContext != nullptr && api.recordFreeData != nullptr &&
                    api.testQueryExtension != nullptr && api.testFakeButtonEvent != nullptr &&
                    api.testFakeMotionEvent != nullptr && api.testFakeKeyEvent != nullptr;
    });
    return available ? &api : nullptr;
}

const XextApi* xextApi() {
    static std::once_flag once;
    static XextApi api;
    static bool available = false;
    std::call_once(once, [] {
        static QLibrary library(QStringLiteral("libXext.so.6"));
        library.setLoadHints(QLibrary::PreventUnloadHint);
        if (!library.load())
            return;
        api.shapeQueryExtension =
            resolve<decltype(api.shapeQueryExtension)>(library, "XShapeQueryExtension");
        api.shapeCombineRegion =
            resolve<decltype(api.shapeCombineRegion)>(library, "XShapeCombineRegion");
        api.shapeCombineMask =
            resolve<decltype(api.shapeCombineMask)>(library, "XShapeCombineMask");
        available = api.shapeQueryExtension != nullptr && api.shapeCombineRegion != nullptr &&
                    api.shapeCombineMask != nullptr;
    });
    return available ? &api : nullptr;
}

} // namespace snow_shot::platform::linux::x11
