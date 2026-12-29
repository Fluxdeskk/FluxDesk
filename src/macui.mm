#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include "design.h"
#include "guide.h"
#include "log.h"
#include "pointershape.h"
#include <QCursor>
#include <QGuiApplication>
#include <QPixmap>
#include <QPointer>
#include <QWidget>
#include <functional>
#include <utility>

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
namespace {
int run(NSString *program,NSArray<NSString *> *arguments) {
    NSTask *task=[NSTask new];
    task.executableURL=[NSURL fileURLWithPath:program];task.arguments=arguments;
    task.standardOutput=task.standardError=NSFileHandle.fileHandleWithNullDevice;
    if (![task launchAndReturnError:nil]) return -1;
    [task waitUntilExit];
    return task.terminationReason==NSTaskTerminationReasonExit?task.terminationStatus:-1;
}
// What macOS answers to a new process, which it counts as this app. One that runs
// keeps the answer it had, and is not put on the list again after its entry went.
bool countsNow(SystemAccess::Part part) {
    return run(NSBundle.mainBundle.executablePath,@[@"--system-access",part==SystemAccess::Screen?@"screen":@"control"])==0;
}
void whenGone(NSArray<NSRunningApplication *> *apps,int tries,dispatch_block_t then) {
    bool gone=true;
    for (NSRunningApplication *app in apps) gone=gone && app.terminated;
    if (gone || !tries) return then();
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,50*NSEC_PER_MSEC),dispatch_get_main_queue(),^{whenGone(apps,tries-1,then);});
}
// A window of the settings that is open already goes on showing the list it has,
// without an app that came onto it since. Another page and back does not change that.
void closeSettings(dispatch_block_t then) {
    NSArray<NSRunningApplication *> *open=[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.systempreferences"];
    for (NSRunningApplication *app in open) [app terminate];
    whenGone(open,40,then);
}
void openPage(SystemAccess::Part part) {
    NSString *page=part==SystemAccess::Screen?@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture":
                                              @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility";
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:page]];
}
// macOS asks about Screen Recording in a program of its own, and only the answer puts
// the app on the list. A question that is out of sight also holds up all later ones.
void showQuestion(int tries,std::function<void(bool)> then) {
    NSRunningApplication *question=[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.accessibility.universalAccessAuthWarn"].firstObject;
    if (question) {
        if (@available(macOS 14.0,*)) {
            [NSApp yieldActivationToApplication:question];
            [question activateFromApplication:NSRunningApplication.currentApplication options:NSApplicationActivateAllWindows];
        } else [question activateWithOptions:NSApplicationActivateAllWindows];
        return then(true);
    }
    if (!tries) return then(false);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,100*NSEC_PER_MSEC),dispatch_get_main_queue(),^{showQuestion(tries-1,then);});
}
}
int SystemAccess::answer(int argc,char **argv) {
    if (argc!=3 || qstrcmp(argv[1],"--system-access")) return -1;
    if (!qstrcmp(argv[2],"screen")) return CGPreflightScreenCaptureAccess()?0:1;
    return AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)@{(__bridge NSString *)kAXTrustedCheckOptionPrompt:@NO})?0:1;
}
void SystemAccess::counts(QObject *context,std::function<void(bool)> done) {
    const QPointer<QObject> here(context);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        const bool yes=countsNow(Screen);
        dispatch_async(dispatch_get_main_queue(),^{if (here) done(yes);});
    });
}
void SystemAccess::request(Part part,QObject *context,std::function<void(Step)> done) {
    const QPointer<QObject> here(context);
    const auto tell=[here,done](Step step){if (here) done(step);};
    static bool cleared[2]={false,false};
    const bool clear=!std::exchange(cleared[part],true);
    NSString *app=NSBundle.mainBundle.bundleIdentifier;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        const bool already=part==Screen && countsNow(part);
        // The list can have this app switched on for a build with another signature.
        // macOS then shows it as on and still says no, for good. Only what does not
        // count goes, and only once, so that nobody loses what they just allowed.
        if (!already && clear && app) {
            const int bad=run(@"/usr/bin/tccutil",@[@"reset",part==Screen?@"ScreenCapture":@"Accessibility",app]);
            if (bad) qCWarning(lcAccess)<<"Could not clear an earlier entry for this app in Privacy & Security, code"<<bad;
        }
        if (part==Control) countsNow(part); // Asking puts the app on the list.
        dispatch_async(dispatch_get_main_queue(),^{
            if (already) return tell(Step::Reopen);
            closeSettings(^{
                if (part==Control) {
                    openPage(part);
                    return tell(Step::Page);
                }
                CGRequestScreenCaptureAccess();
                // The page would cover the question, which has a button for it.
                showQuestion(15,[tell](bool asks){
                    if (!asks) openPage(Screen);
                    tell(asks?Step::Question:Step::Page);
                });
            });
        });
    });
}
void SystemAccess::letQuit(QWidget *dialog) {
    if (QGuiApplication::platformName()!="cocoa" || !dialog->internalWinId()) return;
    ((__bridge NSView *)reinterpret_cast<void *>(dialog->internalWinId())).window.preventsApplicationTerminationWhenModal=NO;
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
