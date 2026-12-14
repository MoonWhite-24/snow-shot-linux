// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/linux/x11screenshot.h"

#include <QGuiApplication>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <memory>

namespace snow_shot::platform::linux {
namespace {

struct DisplayCloser {
    void operator()(Display* display) const {
        if (display != nullptr)
            XCloseDisplay(display);
    }
};

using DisplayPtr = std::unique_ptr<Display, DisplayCloser>;

struct XImageDeleter {
    void operator()(XImage* image) const {
        if (image != nullptr)
            XDestroyImage(image);
    }
};

using XImagePtr = std::unique_ptr<XImage, XImageDeleter>;

QImage imageFromXImage(XImage* ximage, QString* error) {
    if (ximage == nullptr) {
        *error = QStringLiteral("The X11 server refused the screen capture");
        return {};
    }
    XImagePtr imageHolder(ximage);
    const auto* bytes = reinterpret_cast<const uchar*>(ximage->data);
    if (ximage->byte_order != LSBFirst) {
        *error = QStringLiteral("Unsupported X11 image byte order");
        return {};
    }
    QImage image;
    if (ximage->bits_per_pixel == 32 && ximage->red_mask == 0x00ff0000 &&
        ximage->green_mask == 0x0000ff00 && ximage->blue_mask == 0x000000ff) {
        // ZPixmap 32bpp on a little-endian server stores B, G, R, X. Format_RGB32
        // reads the same byte order and ignores the unused alpha byte.
        const QImage view(bytes, ximage->width, ximage->height, ximage->bytes_per_line,
                          QImage::Format_RGB32);
        image = view.copy();
    } else if (ximage->bits_per_pixel == 24 && ximage->red_mask == 0x00ff0000 &&
               ximage->green_mask == 0x0000ff00 && ximage->blue_mask == 0x000000ff) {
        const QImage view(bytes, ximage->width, ximage->height, ximage->bytes_per_line,
                          QImage::Format_BGR888);
        image = view.copy();
    } else {
        *error = QStringLiteral("Unsupported X11 visual (need 24/32-bit BGR TrueColor)");
        return {};
    }
    if (image.isNull())
        *error = QStringLiteral("Could not decode the X11 screen image");
    return image;
}

} // namespace

bool X11Screenshot::available() {
    if (QGuiApplication::platformName() != QLatin1String("xcb"))
        return false;
    DisplayPtr display(XOpenDisplay(nullptr));
    return display != nullptr;
}

X11Screenshot::Result X11Screenshot::captureRoot() {
    Result result;
    DisplayPtr display(XOpenDisplay(nullptr));
    if (!display) {
        result.error = QStringLiteral("Could not open the X11 display");
        return result;
    }
    const Window root = DefaultRootWindow(display.get());
    XWindowAttributes attributes{};
    if (XGetWindowAttributes(display.get(), root, &attributes) == 0 || attributes.width <= 0 ||
        attributes.height <= 0) {
        result.error = QStringLiteral("Could not read the X11 root window geometry");
        return result;
    }
    result.rootRect = QRect(0, 0, attributes.width, attributes.height);
    result.image = imageFromXImage(XGetImage(display.get(), root, 0, 0, attributes.width,
                                             attributes.height, AllPlanes, ZPixmap),
                                   &result.error);
    return result;
}

QRect X11Screenshot::rootGeometry() {
    DisplayPtr display(XOpenDisplay(nullptr));
    if (!display)
        return {};
    const Window root = DefaultRootWindow(display.get());
    XWindowAttributes attributes{};
    if (XGetWindowAttributes(display.get(), root, &attributes) == 0 || attributes.width <= 0 ||
        attributes.height <= 0)
        return {};
    return QRect(0, 0, attributes.width, attributes.height);
}

X11Screenshot::Result X11Screenshot::captureRootRect(const QRect& rect) {
    Result result;
    if (rect.isEmpty()) {
        result.error = QStringLiteral("The X11 capture rectangle is empty");
        return result;
    }
    // Scrolling capture calls this at frame rate; reuse one connection per
    // worker thread instead of reconnecting for every frame.
    struct ThreadDisplay {
        Display* display = nullptr;
        ~ThreadDisplay() {
            if (display != nullptr)
                XCloseDisplay(display);
        }
    };
    thread_local ThreadDisplay cached;
    if (cached.display == nullptr)
        cached.display = XOpenDisplay(nullptr);
    Display* display = cached.display;
    if (display == nullptr) {
        result.error = QStringLiteral("Could not open the X11 display");
        return result;
    }
    const Window root = DefaultRootWindow(display);
    XWindowAttributes attributes{};
    if (XGetWindowAttributes(display, root, &attributes) == 0 || attributes.width <= 0 ||
        attributes.height <= 0) {
        result.error = QStringLiteral("Could not read the X11 root window geometry");
        return result;
    }
    const QRect rootRect(0, 0, attributes.width, attributes.height);
    const QRect clipped = rect.intersected(rootRect);
    if (clipped.isEmpty()) {
        result.error = QStringLiteral("The X11 capture rectangle is outside the root window");
        return result;
    }
    result.rootRect = clipped;
    result.image = imageFromXImage(
        XGetImage(display, root, clipped.x(), clipped.y(), clipped.width(), clipped.height(),
                  AllPlanes, ZPixmap),
        &result.error);
    return result;
}

X11Screenshot::Result X11Screenshot::captureActiveWindow() {
    Result result;
    DisplayPtr display(XOpenDisplay(nullptr));
    if (!display) {
        result.error = QStringLiteral("Could not open the X11 display");
        return result;
    }
    const Window root = DefaultRootWindow(display.get());
    XWindowAttributes rootAttributes{};
    if (XGetWindowAttributes(display.get(), root, &rootAttributes) == 0) {
        result.error = QStringLiteral("Could not read the X11 root window geometry");
        return result;
    }
    result.rootRect = QRect(0, 0, rootAttributes.width, rootAttributes.height);

    Window active = 0;
    Atom activeAtom = XInternAtom(display.get(), "_NET_ACTIVE_WINDOW", True);
    if (activeAtom != None) {
        Atom actualType = None;
        int actualFormat = 0;
        unsigned long itemCount = 0;
        unsigned long bytesAfter = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(display.get(), root, activeAtom, 0, 1, False, XA_WINDOW, &actualType,
                               &actualFormat, &itemCount, &bytesAfter, &data) == Success &&
            actualType == XA_WINDOW && actualFormat == 32 && itemCount > 0 && data != nullptr) {
            active = *reinterpret_cast<Window*>(data);
        }
        if (data != nullptr)
            XFree(data);
    }
    if (active == 0) {
        Window focused = 0;
        int revertTo = 0;
        XGetInputFocus(display.get(), &focused, &revertTo);
        if (focused != None && focused != PointerRoot && focused != root)
            active = focused;
    }
    if (active == 0 || active == root) {
        result.error = QStringLiteral("No active X11 window is available");
        return result;
    }

    XWindowAttributes attributes{};
    if (XGetWindowAttributes(display.get(), active, &attributes) == 0 || attributes.width <= 0 ||
        attributes.height <= 0 || attributes.map_state != IsViewable) {
        result.error = QStringLiteral("The active X11 window cannot be captured");
        return result;
    }
    Window child = 0;
    int rootX = 0;
    int rootY = 0;
    if (XTranslateCoordinates(display.get(), active, root, 0, 0, &rootX, &rootY, &child) == 0) {
        rootX = 0;
        rootY = 0;
    }
    result.windowRect = QRect(rootX, rootY, attributes.width, attributes.height);
    result.image = imageFromXImage(XGetImage(display.get(), active, 0, 0, attributes.width,
                                             attributes.height, AllPlanes, ZPixmap),
                                   &result.error);
    return result;
}

} // namespace snow_shot::platform::linux
