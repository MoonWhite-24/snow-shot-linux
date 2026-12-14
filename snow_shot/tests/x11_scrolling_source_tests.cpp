// SPDX-License-Identifier: GPL-3.0-or-later
// Xvfb acceptance for the X11 scrolling-capture source: poll a root-window
// rectangle, scale it to the requested selection and produce live frames.
#include "presentation/capture/screenshotscrollingpipeline.h"
#include "snow_shot/platform/linux/x11screenshot.h"
#include "snow_capture.h"

#include <QApplication>
#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QThread>

#include <X11/Xlib.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <variant>

#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif

namespace {

using snow_shot::CaptureFailure;
using snow_shot::capture_detail::ScrollingFrameSource;
using snow_shot::capture_detail::ScrollingSourceEvent;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool holdsFailure(const snow_shot::capture_detail::ScrollingSourceOpen& open) {
    return std::holds_alternative<CaptureFailure>(open);
}

ScrollingSourceEvent receiveFrame(ScrollingFrameSource& source, int timeoutMilliseconds) {
    QElapsedTimer deadline;
    deadline.start();
    while (deadline.elapsed() < timeoutMilliseconds) {
        auto event = source.receive(250);
        if (event.kind != ScrollingSourceEvent::Kind::Timeout)
            return event;
    }
    return {};
}

} // namespace

extern "C" {
// The X11 path never opens a native capture stream; these satisfy the shared
// translation unit without linking the Rust capture library into the test.
SnowCaptureStream* snow_capture_stream_create_region(const SnowCaptureStreamConfig*) {
    return nullptr;
}
uint8_t snow_capture_stream_receive(SnowCaptureStream*, uint32_t, SnowCaptureStreamEvent*) {
    return 0;
}
uint8_t snow_capture_stream_stop(SnowCaptureStream*) {
    return 0;
}
void snow_capture_stream_destroy(SnowCaptureStream*) {}
uint8_t snow_capture_stream_stats(const SnowCaptureStream*, SnowCaptureStreamStats*) {
    return 0;
}
uint8_t snow_capture_stream_set_target_fps(SnowCaptureStream*, uint32_t) {
    return 0;
}
uint8_t snow_capture_stream_frame_info(const SnowCaptureStreamFrame*, SnowCaptureStreamFrameInfo*) {
    return 0;
}
void snow_capture_stream_frame_release(SnowCaptureStreamFrame*) {}
const char* snow_capture_last_error_message() {
    return "";
}
SnowCaptureErrorStatus snow_capture_last_error_status() {
    return SNOW_CAPTURE_ERROR_OTHER;
}
}

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    if (!QGuiApplication::platformName().startsWith(QStringLiteral("xcb"))) {
        std::cerr << "xcb platform required\n";
        return 77;
    }
    const QRect root = snow_shot::platform::linux::X11Screenshot::rootGeometry();
    require(!root.isEmpty(), "the X11 root window must be available");

    Display* rawDisplay = XOpenDisplay(nullptr);
    require(rawDisplay != nullptr, "could not open the X11 display");
    const Window window = XCreateSimpleWindow(rawDisplay, DefaultRootWindow(rawDisplay), 60, 70,
                                              220, 160, 0, 0, 0x224488);
    require(window != 0, "could not create the scrolling fixture window");
    XSetWindowBackground(rawDisplay, window, 0x224488);
    XMapWindow(rawDisplay, window);
    XClearWindow(rawDisplay, window);
    XSync(rawDisplay, False);
    QThread::msleep(80);

    const QRect selection(80, 90, 120, 80);
    auto factory = snow_shot::capture_detail::nativeScrollingSource(selection, false, {}, 11);
    auto open = factory();
    auto* sourceHolder =
        std::get_if<std::unique_ptr<ScrollingFrameSource>>(&open);
    require(sourceHolder != nullptr && *sourceHolder != nullptr,
            "the X11 scrolling source must open");
    std::unique_ptr<ScrollingFrameSource> source = std::move(*sourceHolder);
    source->setTargetFps(30);

    auto frame = receiveFrame(*source, 3000);
    require(frame.kind == ScrollingSourceEvent::Kind::Frame,
            "the X11 scrolling source must produce a frame");
    require(frame.frame.image.size() == selection.size(),
            "the frame must match the requested selection size");
    const QColor firstColor = frame.frame.image.pixelColor(60, 40);
    require(firstColor == QColor(0x22, 0x44, 0x88),
            "the first frame must contain the captured window pixels");

    XSetWindowBackground(rawDisplay, window, 0xaa3300);
    XClearWindow(rawDisplay, window);
    XSync(rawDisplay, False);
    bool sawNewColor = false;
    QElapsedTimer deadline;
    deadline.start();
    while (!sawNewColor && deadline.elapsed() < 3000) {
        auto next = receiveFrame(*source, 500);
        if (next.kind != ScrollingSourceEvent::Kind::Frame)
            continue;
        sawNewColor = next.frame.image.pixelColor(60, 40) == QColor(0xaa, 0x33, 0x00);
    }
    require(sawNewColor, "the X11 scrolling source must follow live window changes");

    source->stop();
    source.reset();

    auto outsideFactory = snow_shot::capture_detail::nativeScrollingSource(
        QRect(root.width() + 20, 10, 40, 40), false, {}, 12);
    require(holdsFailure(outsideFactory()),
            "a selection outside the X11 root must fail");
    auto emptyFactory = snow_shot::capture_detail::nativeScrollingSource(QRect(), false, {}, 13);
    require(holdsFailure(emptyFactory()), "an empty selection must fail");

    XDestroyWindow(rawDisplay, window);
    XCloseDisplay(rawDisplay);
    std::cout << "x11 scrolling source tests passed\n";
    return 0;
}
