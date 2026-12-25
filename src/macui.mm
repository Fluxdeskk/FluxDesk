#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include "design.h"
#include "guide.h"
#include "pointershape.h"
#include <QCursor>
#include <QGuiApplication>
#include <QPixmap>
#include <QWidget>

namespace flux {
QString systemName();
QString systemName() {
    CFStringRef name=SCDynamicStoreCopyComputerName(nullptr,nullptr);
    const auto text=name?QString::fromCFString(name):QString();
    if (name) CFRelease(name);
    return text;
}
// macOS rounds every window and has no documented way to say no. Whatever is
// undocumented here is looked for first, so where it is missing the window
// simply keeps the corners of the system.
void ui::frameWindow(QWidget *widget) {
    if (!widget || !widget->isWindow() || !widget->internalWinId()) return;
    NSWindow *window=((__bridge NSView *)reinterpret_cast<void *>(widget->internalWinId())).window;
    if (!window || !(window.styleMask&(NSWindowStyleMaskTitled|NSWindowStyleMaskDocModalWindow))) return;
    const auto &c=colors();
    // The title bar is dark like the side bar, in every theme, and its text and buttons go with it.
    window.appearance=[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    window.titlebarAppearsTransparent=YES;
    window.backgroundColor=[NSColor colorWithSRGBRed:c.side.redF() green:c.side.greenF() blue:c.side.blueF() alpha:1];
    const SEL corners=NSSelectorFromString(@"_setCornerRadius:");
    if (![window respondsToSelector:corners]) return;
    // Exactly 0 means the usual ones.
    reinterpret_cast<void (*)(id,SEL,CGFloat)>([window methodForSelector:corners])(window,corners,.01);
    // On dark, the title bar has a highlight that follows round corners.
    for (NSView *bar in window.contentView.superview.subviews) for (NSView *part in bar.subviews)
        if ([NSStringFromClass(part.class) containsString:@"TitlebarDecoration"]) part.hidden=YES;
    [window invalidateShadow];
}
bool ui::systemWantsContrast() {return NSWorkspace.sharedWorkspace.accessibilityDisplayShouldIncreaseContrast;}
bool SystemAccess::allowed(Part part) {
    // For pictures and tests of the guide: which parts are allowed, as in "screen,control".
    static const bool pretend=qEnvironmentVariableIsSet("FLUXDESK_PRETEND_ACCESS");
    if (pretend) return qgetenv("FLUXDESK_PRETEND_ACCESS").split(',').contains(part==Screen?"screen":"control");
    return part==Screen?CGPreflightScreenCaptureAccess():AXIsProcessTrusted();
}
void SystemAccess::request(Part part) {
    // The first question puts the app on the list. Later ones show nothing,
    // so open the page as well.
    if (part==Screen) CGRequestScreenCaptureAccess();
    else AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)@{(__bridge NSString *)kAXTrustedCheckOptionPrompt:@NO});
    NSString *page=part==Screen?@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture":
                                @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility";
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:page]];
}
}
namespace {
NSCursor *systemCursor(const QCursor &cursor) {
    switch (cursor.shape()) {
    case Qt::IBeamCursor: return NSCursor.IBeamCursor;
    case Qt::PointingHandCursor: return NSCursor.pointingHandCursor;
    case Qt::CrossCursor: return NSCursor.crosshairCursor;
    case Qt::SizeVerCursor: case Qt::SplitVCursor: return NSCursor.resizeUpDownCursor;
    case Qt::SizeHorCursor: case Qt::SplitHCursor: return NSCursor.resizeLeftRightCursor;
    case Qt::OpenHandCursor: return NSCursor.openHandCursor;
    case Qt::ClosedHandCursor: return NSCursor.closedHandCursor;
    case Qt::ForbiddenCursor: return NSCursor.operationNotAllowedCursor;
    case Qt::BlankCursor: case Qt::BitmapCursor: break;
    default: return NSCursor.arrowCursor;
    }
    const auto picture=cursor.shape()==Qt::BlankCursor ? QPixmap() : cursor.pixmap();
    auto image=picture.isNull() ? QImage(1,1,QImage::Format_ARGB32_Premultiplied) : picture.toImage();
    if (picture.isNull()) image.fill(Qt::transparent);
    const auto drawn=image.toCGImage();
    if (!drawn) return NSCursor.arrowCursor;
    const auto size=QSizeF(image.size())/image.devicePixelRatio();
    auto *made=[[NSImage alloc] initWithCGImage:drawn size:NSMakeSize(size.width(),size.height())];
    CGImageRelease(drawn);
    const auto hot=picture.isNull() ? QPoint() : cursor.hotSpot();
    return [[NSCursor alloc] initWithImage:made hotSpot:NSMakePoint(hot.x(),hot.y())];
}
}
void flux::showCursorNow(QWidget *widget) {
    if (QGuiApplication::platformName()!="cocoa" || widget->window()->isActiveWindow() || !NSApp.active || !widget->underMouse()) return;
    // Making one from a picture takes a moment, and most motions change nothing.
    static QCursor last;
    static NSCursor *made=nil;
    const auto cursor=widget->cursor();
    if (!made || cursor!=last) {made=systemCursor(cursor);last=cursor;}
    if (NSCursor.currentCursor!=made) [made set];
}
void flux::keepCursorWhileTyping() {
    if (QGuiApplication::platformName()!="cocoa") return;
    // Once Qt is done with this key.
    dispatch_async(dispatch_get_main_queue(),^{[NSCursor setHiddenUntilMouseMoves:NO];});
}
void flux::movePointerHere(QPoint at) {
    if (QGuiApplication::platformName()!="cocoa") {QCursor::setPos(at);return;}
    CGWarpMouseCursorPosition(CGPointMake(at.x(),at.y()));
    // Otherwise the mouse rests for a quarter of a second after this.
    CGAssociateMouseAndMouseCursorPosition(true);
}
