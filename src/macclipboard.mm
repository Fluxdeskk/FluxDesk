#import <AppKit/AppKit.h>
#include <QByteArray>
#include <QString>

// What Qt leaves out about the Mac's clipboard. The main thread only.
namespace flux {
qint64 clipboardChanges() {
    // Reading the counter reads nothing that was copied, so macOS never asks.
    @autoreleasepool {return [NSPasteboard generalPasteboard].changeCount;}
}
// macOS slows the timers of an app that nobody sees, which is what a host is.
void stayPrompt(bool on) {
    static id activity=nil;
    if (on && !activity)
        activity=[NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep reason:@"Sharing the clipboard with a session"];
    if (!on && activity) {[NSProcessInfo.processInfo endActivity:activity];activity=nil;}
}
bool clipboardConcealed() {
    @autoreleasepool {
        for (NSPasteboardType type in [NSPasteboard generalPasteboard].types)
            if ([type isEqualToString:@"org.nspasteboard.ConcealedType"] || [type isEqualToString:@"org.nspasteboard.TransientType"] ||
                [type isEqualToString:@"com.agilebits.onepassword"]) return true;
        return false;
    }
}
void placeConcealed(const QString &text,const QByteArray &png,const QByteArray &mark) {
    @autoreleasepool {
        NSPasteboard *board=[NSPasteboard generalPasteboard];
        [board clearContents];
        if (!png.isEmpty()) [board setData:png.toNSData() forType:NSPasteboardTypePNG];
        if (!text.isEmpty()) [board setString:text.toNSString() forType:NSPasteboardTypeString];
        [board setData:[NSData data] forType:@"org.nspasteboard.ConcealedType"];
        // As Qt names a type of its own, so that it reads it back.
        [board setData:mark.toNSData() forType:@"com.trolltech.anymime.application--x-fluxdesk-clipboard"];
    }
}
}
