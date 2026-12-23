#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#include "systemkeys.h"
#include "model.h"
#include <QApplication>
#include <QPointer>
#include <utility>

namespace flux::SystemKeys {
namespace {
QPointer<QWidget> target;
bool all=false;
id monitor=nil;
void *quiet=nullptr;
// The menu of the app takes Command+Q, Command+H and others before a window
// sees them. In a window that is not full screen, those two stay here.
NSEvent *pass(NSEvent *event) {
    if (!target || !(event.modifierFlags&NSEventModifierFlagCommand) || QApplication::activePopupWidget() || SystemKeys::questioned(target)) return event;
    NSView *view=(__bridge NSView *)reinterpret_cast<void *>(target->window()->winId());
    if (!view || event.window!=view.window) return event;
    if (!all) {
        NSString *key=event.charactersIgnoringModifiers.lowercaseString;
        if ([key isEqualToString:@"q"] || [key isEqualToString:@"h"]) return event;
    }
    if (event.type==NSEventTypeKeyDown) [view keyDown:event];else [view keyUp:event];
    return nil;
}
}
void take(QWidget *window,Sink,bool everything) {
    if (QGuiApplication::platformName()!="cocoa") return;
    target=window;all=everything;
    if (!monitor) monitor=[NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown|NSEventMaskKeyUp handler:^(NSEvent *event){return pass(event);}];
    // Command+Tab, Command+Space and Mission Control. macOS allows it only
    // with Accessibility access, and nothing asks for that here.
    if (everything && !quiet && AXIsProcessTrusted()) quiet=PushSymbolicHotKeyMode(kHIHotKeyModeAllDisabledExceptUniversalAccess);
    if (!everything && quiet) PopSymbolicHotKeyMode(std::exchange(quiet,nullptr));
}
void give(QWidget *window) {
    if (target!=window) return;
    target.clear();
    if (monitor) {[NSEvent removeMonitor:monitor];monitor=nil;}
    if (quiet) PopSymbolicHotKeyMode(std::exchange(quiet,nullptr));
}
int locks(int &have) {
    have=0;
    if (QGuiApplication::platformName()!="cocoa") return 0;
    have=CapsLock;
    return NSEvent.modifierFlags&NSEventModifierFlagCapsLock?CapsLock:0;
}
bool composes() {
    if (QGuiApplication::platformName()!="cocoa") return false;
    TISInputSourceRef source=TISCopyCurrentKeyboardInputSource();
    if (!source) return false;
    bool found=false;
    // An input method, as for Japanese, has a menu entry of its own.
    const auto type=(CFStringRef)TISGetInputSourceProperty(source,kTISPropertyInputSourceType);
    const auto data=(CFDataRef)TISGetInputSourceProperty(source,kTISPropertyUnicodeKeyLayoutData);
    if (type && CFEqual(type,kTISTypeKeyboardLayout) && data)
        for (int key=0;key<=50 && !found;++key) for (const UInt32 state:{0u,UInt32(shiftKey>>8)}) {
            UInt32 dead=0;UniChar text[8];UniCharCount length=0;
            UCKeyTranslate(reinterpret_cast<const UCKeyboardLayout *>(CFDataGetBytePtr(data)),UInt16(key),kUCKeyActionDown,state,LMGetKbdType(),0,&dead,8,&length,text);
            found|=dead!=0;
        }
    CFRelease(source);
    return found;
}
}
