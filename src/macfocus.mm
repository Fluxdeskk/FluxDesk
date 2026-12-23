// What the keyboard of this Mac makes, and what is in front, for keymapper.h.
// Input arrives on the transport's thread. The keyboard layout and the app in
// front are read on the main thread when they change, and kept for it.
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#include "keymapper.h"
#include "macfocus.h"
#include <atomic>
#include <mutex>

namespace flux {
bool capsLockOn(); // mac.mm
namespace {
std::mutex lock;
std::shared_ptr<const MacLayout> current,used;
std::atomic<pid_t> front=0;
std::atomic<bool> terminal=false;
void readLayout() {
    TISInputSourceRef source=TISCopyCurrentKeyboardLayoutInputSource();
    auto next=source?MacLayout::read(source):nullptr;
    if (source) CFRelease(source);
    std::lock_guard guard(lock);
    if (next) current=std::move(next);
}
void readFront(NSRunningApplication *app) {
    static NSSet *const terminals=[NSSet setWithObjects:@"com.apple.terminal",@"com.googlecode.iterm2",@"com.mitchellh.ghostty",
        @"net.kovidgoyal.kitty",@"org.alacritty",@"io.alacritty",@"com.github.wez.wezterm",@"dev.warp.warp-stable",@"co.zeit.hyper",
        @"org.tabby",@"com.raphaelamorim.rio",nil];
    front=app?app.processIdentifier:0;
    terminal=app && app.bundleIdentifier && [terminals containsObject:app.bundleIdentifier.lowercaseString];
}
void begin() {
    static std::once_flag once;
    std::call_once(once,[]{
        dispatch_async(dispatch_get_main_queue(),^{
            readLayout();
            readFront(NSWorkspace.sharedWorkspace.frontmostApplication);
            [NSDistributedNotificationCenter.defaultCenter addObserverForName:(__bridge NSString *)kTISNotifySelectedKeyboardInputSourceChanged
                object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *){readLayout();}];
            [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification
                object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note){
                    readFront(note.userInfo[NSWorkspaceApplicationKey]);
                }];
        });
    });
}
// The element with the focus in the app in front, or null if it does not say
// so in time. A busy app must not hold up what is typed.
AXUIElementRef focused() {
    begin();
    const auto pid=front.load();
    if (!pid) return nullptr;
    AXUIElementRef app=AXUIElementCreateApplication(pid);
    if (!app) return nullptr;
    AXUIElementSetMessagingTimeout(app,0.05f);
    CFTypeRef element=nullptr;
    const auto error=AXUIElementCopyAttributeValue(app,kAXFocusedUIElementAttribute,&element);
    CFRelease(app);
    if (error!=kAXErrorSuccess || !element) return nullptr;
    AXUIElementSetMessagingTimeout((AXUIElementRef)element,0.05f);
    return (AXUIElementRef)element;
}
}
std::shared_ptr<const MacLayout> MacLayout::read(TISInputSourceRef source) {
    const auto data=(CFDataRef)TISGetInputSourceProperty(source,kTISPropertyUnicodeKeyLayoutData);
    if (!data) return nullptr;
    auto result=std::make_shared<MacLayout>();
    result->data=QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(data)),CFDataGetLength(data));
    result->keyboard=LMGetKbdType();
    // The keys of the main block, so that a shortcut finds its character.
    for (int key=0;key<=50;++key) {
        if (key==kVK_Return || key==kVK_Tab || key==kVK_Space) continue;
        for (const bool shift:{false,true}) {
            const auto c=result->makes(key,shift,false);
            auto &map=shift?result->shifted:result->plain;
            if (c>0x20 && !map.contains(c)) map.insert(c,key);
        }
    }
    return result;
}
char32_t MacLayout::makes(int key,bool shift,bool caps) const {
    UInt32 dead=0;UniChar text[8];UniCharCount length=0;
    const UInt32 state=((shift?shiftKey:0)|(caps?alphaLock:0))>>8;
    if (UCKeyTranslate(reinterpret_cast<const UCKeyboardLayout *>(data.constData()),UInt16(key),kUCKeyActionDown,state,keyboard,0,
                       &dead,8,&length,text)!=noErr || dead || !length) return 0;
    const auto scalars=QString(reinterpret_cast<const QChar *>(text),qsizetype(length)).toUcs4();
    return scalars.size()==1?char32_t(scalars[0]):0;
}
int MacLayout::key(int code) const {
    if (code<=0x20 || code>0xffff) return -1;
    const auto small=char32_t(QChar(char16_t(code)).toLower().unicode());
    const auto direct=plain.value(small,-1);
    return direct>=0?direct:shifted.value(char32_t(code),-1);
}
int layoutKey(int code,bool idle) {
    begin();
    std::lock_guard guard(lock);
    // A key goes up as it went down, whatever the layout is by then.
    if (idle || !used) used=current;
    return used?used->key(code):-1;
}
std::optional<char32_t> keyMakes(int code,bool shift) {
    begin();
    const int key=nativeKey(code);
    std::shared_ptr<const MacLayout> layout;
    {std::lock_guard guard(lock);layout=used?used:current;}
    if (!layout || key<0) return std::nullopt;
    return layout->makes(key,shift,capsLockOn());
}
bool terminalInFront() {begin();return terminal;}
std::optional<bool> textSelected() {
    @autoreleasepool {
        auto element=focused();
        if (!element) return std::nullopt;
        CFTypeRef value=nullptr;
        std::optional<bool> result;
        if (AXUIElementCopyAttributeValue(element,kAXSelectedTextRangeAttribute,&value)==kAXErrorSuccess && value) {
            CFRange range{};
            if (CFGetTypeID(value)==AXValueGetTypeID() && AXValueGetValue((AXValueRef)value,kAXValueTypeCFRange,&range)) result=range.length>0;
            CFRelease(value);
        }
        CFRelease(element);
        return result;
    }
}
std::optional<bool> editingText() {
    @autoreleasepool {
        auto element=focused();
        if (!element) return std::nullopt;
        CFTypeRef value=nullptr;
        std::optional<bool> result;
        if (AXUIElementCopyAttributeValue(element,kAXRoleAttribute,&value)==kAXErrorSuccess && value) {
            NSString *role=(__bridge NSString *)value;
            result=[role isEqualToString:(__bridge NSString *)kAXTextFieldRole] || [role isEqualToString:(__bridge NSString *)kAXTextAreaRole] ||
                   [role isEqualToString:(__bridge NSString *)kAXComboBoxRole];
            CFRelease(value);
        }
        CFRelease(element);
        return result;
    }
}
}
