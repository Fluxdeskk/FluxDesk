#include "colorprofile.h"
#include "virtualscreen.h"
#include "log.h"
#include <QGuiApplication>
#include <QWidget>
#import <AppKit/AppKit.h>

namespace flux {
QByteArray displayProfile(const Display &d) {
    const auto id=CGDirectDisplayID(macDisplay(d.id));
    if (!id || d.portal || !CGDisplayIsActive(id)) return {};
    // ScreenCaptureKit keeps the colors of the display unless told otherwise.
    const auto space=CGDisplayCopyColorSpace(id);
    const auto icc=space ? CGColorSpaceCopyICCData(space) : nullptr;
    if (space) CGColorSpaceRelease(space);
    if (!icc) {
        qCInfo(lcCapture)<<"Display"<<id<<"has no ICC profile, so viewers cannot match its colors.";
        return {};
    }
    auto result=QByteArray::fromCFData(icc);
    CFRelease(icc);
    return result;
}
QColorSpace screenColors(const QWidget *widget) {
    if (!widget || QGuiApplication::platformName()!="cocoa") return QColorSpace::SRgb;
    @autoreleasepool {
        // Qt draws widgets in the colors of their window, which follow its display.
        NSView *view=(__bridge NSView *)reinterpret_cast<void *>(widget->window()->winId());
        NSWindow *window=view.window;
        NSColorSpace *space=window.colorSpace ?: window.screen.colorSpace;
        const auto icc=QByteArray::fromNSData(space.ICCProfileData);
        if (icc.isEmpty()) return QColorSpace::SRgb;
        const auto colors=QColorSpace::fromIccProfile(icc);
        return colors.isValidTarget() && colors.colorModel()==QColorSpace::ColorModel::Rgb ? colors : QColorSpace();
    }
}
}
