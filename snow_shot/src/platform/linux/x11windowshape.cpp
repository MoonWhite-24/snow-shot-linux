// SPDX-License-Identifier: GPL-3.0-or-later
#include "x11windowshape_p.h"

#include <QGuiApplication>
#include <QWidget>

#include <memory>

#include "x11input_p.h"

#include <X11/Xlib.h>

namespace snow_shot::platform::linux {
namespace {

struct DisplayCloser {
    void operator()(Display* display) const {
        if (display != nullptr)
            XCloseDisplay(display);
    }
};

bool x11Session() {
    return QGuiApplication::platformName().startsWith(QStringLiteral("xcb"));
}

} // namespace

bool setWindowInputRegion(QWidget* widget, const QRegion& region) {
    if (widget == nullptr || !x11Session())
        return false;
    const x11::XextApi* api = x11::xextApi();
    if (api == nullptr)
        return false;
    std::unique_ptr<Display, DisplayCloser> display(XOpenDisplay(nullptr));
    if (!display)
        return false;
    int eventBase = 0;
    int errorBase = 0;
    if (api->shapeQueryExtension(display.get(), &eventBase, &errorBase) == 0)
        return false;
    Region xregion = XCreateRegion();
    if (xregion == nullptr)
        return false;
    const QRegion deviceRegion =
        x11WindowInputRegion(region, widget->devicePixelRatioF());
    for (const QRect& rect : deviceRegion) {
        XRectangle xrect{static_cast<short>(rect.x()), static_cast<short>(rect.y()),
                               static_cast<unsigned short>(rect.width()),
                               static_cast<unsigned short>(rect.height())};
        XUnionRectWithRegion(&xrect, xregion, xregion);
    }
    api->shapeCombineRegion(display.get(), static_cast<Window>(widget->winId()), ShapeInput, 0, 0,
                            xregion, ShapeSet);
    XDestroyRegion(xregion);
    XFlush(display.get());
    return true;
}

void clearWindowInputRegion(QWidget* widget) {
    if (widget == nullptr || !x11Session())
        return;
    const x11::XextApi* api = x11::xextApi();
    if (api == nullptr)
        return;
    std::unique_ptr<Display, DisplayCloser> display(XOpenDisplay(nullptr));
    if (!display)
        return;
    int eventBase = 0;
    int errorBase = 0;
    if (api->shapeQueryExtension(display.get(), &eventBase, &errorBase) == 0)
        return;
    api->shapeCombineMask(display.get(), static_cast<Window>(widget->winId()), ShapeInput, 0, 0,
                          None, ShapeSet);
    XFlush(display.get());
}

} // namespace snow_shot::platform::linux
