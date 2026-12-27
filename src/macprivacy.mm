#import <Cocoa/Cocoa.h>
#import <ApplicationServices/ApplicationServices.h>
#include "macprivacy.h"
#include "brandinfo.h"
#include "endlock.h"
#include "log.h"
#include "model.h"
#include <QRandomGenerator>
#include <algorithm>
#include <dlfcn.h>
#include <map>
#include <pthread.h>
#include <thread>

// Each display gets a black window above everything else, the menu bar and
// the Dock included. FluxDesk's own capture leaves these windows out, so the
// viewer still sees the desktop. Clicks that FluxDesk injects go through them.
@interface FluxCurtainWindow : NSWindow
@end
@implementation FluxCurtainWindow
- (BOOL)canBecomeKeyWindow {return NO;}
- (BOOL)canBecomeMainWindow {return NO;}
- (NSRect)constrainFrameRect:(NSRect)frame toScreen:(NSScreen *)screen {return frame;}
@end
@interface FluxCurtainView : NSView
@property(nonatomic,copy) NSString *who;
@property(nonatomic) int countdown;
@property(nonatomic) BOOL dark;
@property(nonatomic) BOOL notice; // Only a few lines in front of what everybody sees.
@end
@implementation FluxCurtainView
- (BOOL)isOpaque {return self.dark;}
- (void)drawRect:(NSRect)dirty {
    // Clear until the capture leaves this window out.
    [(self.dark?NSColor.blackColor:NSColor.clearColor) set];
    NSRectFillUsingOperation(dirty,NSCompositingOperationCopy);
    if (!self.dark) return;
    if (self.notice) return [self drawNotice];
    const CGFloat unit=16;
    // Move a little every minute, so that nothing burns into the panel.
    const CGFloat drift=CGFloat(qint64(NSDate.date.timeIntervalSince1970/60)%5-2)*unit;
    NSColor *dim=[NSColor colorWithSRGBRed:150/255. green:158/255. blue:170/255. alpha:1];
    struct Line {NSString *text;CGFloat size;NSFontWeight weight;NSColor *color;};
    const Line lines[]{
        {[NSString stringWithFormat:@"%s  ·  %@",flux::brand::name,flux::brand::madeBy().toNSString()],unit,NSFontWeightSemibold,[NSColor colorWithSRGBRed:34/255. green:211/255. blue:238/255. alpha:1]},
        {@"This computer is in use from another device",unit*3/2,NSFontWeightSemibold,
         [NSColor colorWithSRGBRed:235/255. green:238/255. blue:242/255. alpha:1]},
        {self.who.length?[self.who stringByAppendingString:@" is connected."]:@"",unit,NSFontWeightRegular,dim},
        {self.countdown>0?[NSString stringWithFormat:@"Keep holding. The session ends in %d.",self.countdown]
                         :@"To end the session and lock this Mac, hold Esc for three seconds.",unit,NSFontWeightRegular,dim}};
    NSMutableParagraphStyle *centered=[NSMutableParagraphStyle new];
    centered.alignment=NSTextAlignmentCenter;centered.lineBreakMode=NSLineBreakByTruncatingTail;
    const NSRect area=self.bounds;
    CGFloat y=(area.size.height+unit*9)/2-drift;
    for (const auto &line:lines) {
        y-=line.size*2;
        [line.text drawInRect:NSMakeRect(drift,y,area.size.width,line.size*2) withAttributes:@{
            NSFontAttributeName:[NSFont systemFontOfSize:line.size weight:line.weight],
            NSForegroundColorAttributeName:line.color,NSParagraphStyleAttributeName:centered}];
        y-=unit/2;
    }
}
- (void)drawNotice {
    const NSRect area=self.bounds;
    [[NSColor colorWithSRGBRed:17/255. green:19/255. blue:23/255. alpha:1] set];
    NSRectFill(area);
    NSString *who=self.who.length?self.who:@"Someone";
    NSString *lines[]{[who stringByAppendingString:@" uses this Mac from another device. The keyboard and mouse here are blocked."],
        self.countdown>0?[NSString stringWithFormat:@"Keep holding. They work again in %d.",self.countdown]
                        :@"To use them again, hold Esc for three seconds."};
    NSMutableParagraphStyle *left=[NSMutableParagraphStyle new];
    left.lineBreakMode=NSLineBreakByTruncatingTail;
    for (int i=0;i<2;++i)
        [lines[i] drawInRect:NSMakeRect(16,area.size.height-(i+1)*22-8,area.size.width-32,20) withAttributes:@{
            NSFontAttributeName:[NSFont systemFontOfSize:13 weight:i?NSFontWeightRegular:NSFontWeightSemibold],
            NSForegroundColorAttributeName:i?[NSColor colorWithSRGBRed:178/255. green:185/255. blue:196/255. alpha:1]:NSColor.whiteColor,
            NSParagraphStyleAttributeName:left}];
}
@end

namespace flux {
quint64 injectionTag() {
    static const quint64 tag=QRandomGenerator::system()->generate64()|1;
    return tag;
}
namespace {
struct Registry {
    std::mutex lock;
    quint64 version=0;
    std::map<const void *,std::vector<uint32_t>> owners;
    std::vector<std::weak_ptr<HiddenWindows::Capture>> captures;
};
Registry &registry() {static Registry one;return one;}
}
HiddenWindows::List HiddenWindows::now() {
    auto &r=registry();
    std::lock_guard guard(r.lock);
    List list{r.version,{}};
    for (const auto &[owner,windows]:r.owners) list.windows.insert(list.windows.end(),windows.begin(),windows.end());
    return list;
}
void HiddenWindows::follow(const std::shared_ptr<Capture> &capture) {
    auto &r=registry();
    {
        std::lock_guard guard(r.lock);
        std::erase_if(r.captures,[](const auto &c){return c.expired();});
        r.captures.push_back(capture);
        if (capture->applied>=r.version) return;
    }
    if (capture->refresh) capture->refresh();
}
quint64 HiddenWindows::publish(const void *owner,std::vector<uint32_t> windows) {
    auto &r=registry();
    std::vector<std::shared_ptr<Capture>> live;
    quint64 version=0;
    {
        std::lock_guard guard(r.lock);
        if (windows.empty()) r.owners.erase(owner);
        else r.owners[owner]=std::move(windows);
        version=++r.version;
        for (const auto &c:r.captures) if (auto one=c.lock()) live.push_back(std::move(one));
    }
    for (const auto &c:live) if (c->refresh) c->refresh();
    return version;
}
bool HiddenWindows::everywhere(quint64 version) {
    auto &r=registry();
    std::lock_guard guard(r.lock);
    return std::all_of(r.captures.begin(),r.captures.end(),[&](const auto &c){
        const auto one=c.lock();
        return !one || one->applied>=version;
    });
}

namespace {
constexpr int escapeKey=53; // kVK_Escape, the same key on every layout.
constexpr CGEventFlags modifiers=kCGEventFlagMaskShift|kCGEventFlagMaskControl|kCGEventFlagMaskAlternate|
                                 kCGEventFlagMaskCommand|kCGEventFlagMaskSecondaryFn;
bool pointing(CGEventType type) {
    switch (type) {
    case kCGEventMouseMoved: case kCGEventLeftMouseDown: case kCGEventLeftMouseUp: case kCGEventLeftMouseDragged:
    case kCGEventRightMouseDown: case kCGEventRightMouseUp: case kCGEventRightMouseDragged:
    case kCGEventOtherMouseDown: case kCGEventOtherMouseUp: case kCGEventOtherMouseDragged: return true;
    default: return false;
    }
}
}
void Gate::begin(QSet<int> held,quint32 pressed,CGEventFlags state,CGPoint at) {
    keys=std::move(held);buttons=pressed;flags=state&modifiers;anchor=at;escape=0;
}
bool Gate::pass(CGEventType type,CGEventRef event,qint64 now) {
    if (quint64(CGEventGetIntegerValueField(event,kCGEventSourceUserData))==injectionTag()) {
        if (pointing(type)) anchor=CGEventGetLocation(event);
        return true;
    }
    switch (type) {
    case kCGEventKeyDown: case kCGEventKeyUp: {
        const int key=int(CGEventGetIntegerValueField(event,kCGKeyboardEventKeycode));
        const bool down=type==kCGEventKeyDown;
        // A held key repeats. The first press counts.
        if (key==escapeKey) escape=down?(escape?escape:qMax<qint64>(now,1)):0;
        return !down && keys.remove(key);
    }
    case kCGEventFlagsChanged: {
        // Only letting go of modifiers that were held when the cover went up.
        const auto held=CGEventGetFlags(event)&modifiers;
        if ((held&~flags) || held==flags) return false;
        flags=held;
        return true;
    }
    case kCGEventLeftMouseUp: case kCGEventRightMouseUp: case kCGEventOtherMouseUp: {
        const auto button=CGEventGetIntegerValueField(event,kCGMouseEventButtonNumber);
        if (button<0 || button>31 || !(buttons>>button&1)) return false;
        buttons&=~(1u<<button);
        return true;
    }
    default: return false;
    }
}

Curtain::Curtain(std::unique_ptr<CurtainParts> p,std::function<void(Cover::Event)> t,Cover::Style s):parts(std::move(p)),style(s),tell(std::move(t)) {}
Curtain::~Curtain() {if (started && !gone) takeDown();}
void Curtain::say(Cover::Event event) {
    std::lock_guard guard(telling);
    if (tell) tell(event);
}
void Curtain::lock() {
    // At once, in case this process ends right after.
    if (!locking.exchange(true)) parts->lock(attempts++);
}
void Curtain::lift() {
    {std::lock_guard guard(telling);tell={};}
    lifting=true;
}
void Curtain::takeDown() {
    parts->unblock();
    parts->hide();
    if (!shown.empty()) HiddenWindows::publish(this,{});
    gone=true;
}
bool Curtain::end(Cover::Event event) {
    say(event);
    takeDown();
    return false;
}
bool Curtain::step(qint64 now) {
    if (gone) return false;
    if (!started) {
        started=true;
        // Without both permissions it would cover the screen and let the
        // keyboard through, or the other way round.
        if (!parts->allowed() || !parts->block(&gate)) return end(Cover::Failed);
        parts->show();
        deadline=now+5000000;
    }
    if (lifting && !ending) {ending=true;endBy=now+3000000;tried=now;}
    if (!ending) {
        // A window goes dark only once every capture leaves it out. Displays
        // can come and go, and then new windows join.
        const auto windows=parts->windows();
        if (!windows.empty() && windows!=shown) {
            shown=windows;
            version=HiddenWindows::publish(this,shown);
            clearing=true;deadline=now+5000000;
        }
        if (clearing && HiddenWindows::everywhere(version)) {
            clearing=false;painted=now;
            parts->dark(shown,countdown=0);
            if (!up) {up=true;say(Cover::Up);}
        }
        if (!up) {
            if (now<deadline) return true;
            qCWarning(lcInput).noquote()<<(shown.empty()?QString("Privacy mode could not cover the displays: no cover window appeared within 5 s."):
                QString("Privacy mode could not cover the displays: the screen capture did not leave its %1 cover windows out within 5 s.").arg(shown.size()));
            return end(Cover::Failed);
        }
        if (clearing && now>=deadline) { // A display would stay uncovered.
            qCWarning(lcInput)<<"Privacy mode ended: the screen capture did not leave the cover of a new display out within 5 s.";
            return end(Cover::Lost);
        }
        if (now-checked>=1000000) {
            checked=now;
            if (!parts->blocking()) return end(Cover::Lost);
        }
        if (!gate.escape || now-gate.escape<Gate::holdToEnd) {
            const int left=gate.escape?int((Gate::holdToEnd-(now-gate.escape)+999999)/1000000):0;
            // Also every second, in case another program came to the front.
            if (!clearing && (left!=countdown || now-painted>=1000000)) {countdown=left;painted=now;parts->dark(shown,left);}
            return true;
        }
        if (style==Cover::Clear) return end(Cover::EndedHere); // Nothing was hidden, so nothing has to be locked.
        lock();
        say(Cover::EndedHere);
        ending=true;endBy=now+3000000;tried=now;
    }
    // Nobody may see what the viewer left open, so wait until this Mac is locked.
    if (locking && !parts->locked() && now<endBy) {
        if (attempts<2 && now-tried>=1000000) {tried=now;parts->lock(attempts++);}
        return true;
    }
    if (locking && now>=endBy && !parts->locked())
        qCWarning(lcInput)<<"Privacy mode ended, but this Mac did not lock within 3 s after"<<attempts.load()<<"attempts.";
    takeDown();
    return false;
}
QString coverName(const QString &who) {
    QString name;
    int count=0;
    for (const char32_t c:who.toUcs4()) {
        const auto kind=QChar::category(c);
        if (!QChar::isPrint(c) || kind==QChar::Separator_Line || kind==QChar::Separator_Paragraph) continue;
        name+=QString::fromUcs4(&c,1);
        if (++count==60) break;
    }
    return name.trimmed();
}

void lockMac(int attempt) {
    // macOS has no public call for this. The Lock Screen menu item uses
    // this one, and Control-Command-Q is the shortcut Apple documents.
    using Now=void (*)();
    static const auto immediately=[]{
        void *login=dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/Current/login",RTLD_LAZY);
        return login?reinterpret_cast<Now>(dlsym(login,"SACLockScreenImmediate")):Now();
    }();
    if (!attempt && immediately) return immediately();
    for (const bool down:{true,false}) {
        auto key=CGEventCreateKeyboardEvent(nullptr,12 /* kVK_ANSI_Q */,down);
        if (!key) return;
        const UniChar q='q';
        CGEventKeyboardSetUnicodeString(key,1,&q);
        CGEventSetFlags(key,kCGEventFlagMaskControl|kCGEventFlagMaskCommand);
        CGEventSetIntegerValueField(key,kCGEventSourceUserData,qint64(injectionTag()));
        CGEventPost(kCGHIDEventTap,key);CFRelease(key);
    }
}
bool macLocked() {
    auto session=CGSessionCopyCurrentDictionary();
    if (!session) return false;
    const auto value=CFDictionaryGetValue(session,CFSTR("CGSSessionScreenIsLocked"));
    const bool on=value && CFGetTypeID(value)==CFBooleanGetTypeID() && CFBooleanGetValue(CFBooleanRef(value));
    CFRelease(session);
    return on;
}
namespace EndLock {
void lockScreen() {
    if (macLocked()) return;
    lockMac(0);
    // The first way is not documented and may be gone one day.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,1500*NSEC_PER_MSEC),dispatch_get_main_queue(),^{if (!macLocked()) lockMac(1);});
}
}

namespace {
// The windows of one cover, on the main thread.
class Sheets final : public std::enable_shared_from_this<Sheets> {
public:
    Sheets(NSString *name,Cover::Style style):who(name),notice(style==Cover::Clear) {}
    // A notice sits below the menu bar, in the middle.
    NSRect place(NSScreen *screen) const {
        const NSRect all=screen.frame,free=screen.visibleFrame;
        if (!notice) return all;
        const CGFloat width=MIN(640,all.size.width-32),height=62;
        return NSMakeRect(NSMidX(all)-width/2,NSMaxY(free)-height-10,width,height);
    }
    void show() {
        std::weak_ptr<Sheets> weak=weak_from_this();
        watcher=[NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification
            object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *){if (auto me=weak.lock()) me->arrange();}];
        arrange();
    }
    // One window for each display. A new one stays clear until its number
    // is out of every capture.
    void arrange() {
        NSArray<NSScreen *> *screens=NSScreen.screens;
        while (windows.count>screens.count) {
            [windows.lastObject orderOut:nil];[windows.lastObject close];[windows removeLastObject];
        }
        for (NSUInteger i=0;i<screens.count;++i) {
            const NSRect frame=place(screens[i]);
            if (i<windows.count) {[windows[i] setFrame:frame display:YES];continue;}
            FluxCurtainWindow *sheet=[[FluxCurtainWindow alloc] initWithContentRect:frame styleMask:NSWindowStyleMaskBorderless
                                                                             backing:NSBackingStoreBuffered defer:NO];
            sheet.releasedWhenClosed=NO;sheet.opaque=NO;sheet.backgroundColor=NSColor.clearColor;sheet.hasShadow=NO;
            sheet.ignoresMouseEvents=YES;sheet.excludedFromWindowsMenu=YES;
            sheet.animationBehavior=NSWindowAnimationBehaviorNone;
            sheet.level=CGShieldingWindowLevel();
            sheet.collectionBehavior=NSWindowCollectionBehaviorCanJoinAllSpaces|NSWindowCollectionBehaviorStationary|
                NSWindowCollectionBehaviorIgnoresCycle|NSWindowCollectionBehaviorFullScreenAuxiliary;
            FluxCurtainView *view=[[FluxCurtainView alloc] initWithFrame:NSMakeRect(0,0,frame.size.width,frame.size.height)];
            view.who=who;view.notice=notice;
            sheet.contentView=view;
            [sheet orderFrontRegardless];
            [windows addObject:sheet];
        }
        std::vector<uint32_t> list;
        for (NSWindow *sheet in windows) if (sheet.windowNumber>0) list.push_back(uint32_t(sheet.windowNumber));
        std::lock_guard guard(lock);
        numbers=std::move(list);
    }
    void dark(const std::vector<uint32_t> &hidden,int countdown) {
        for (FluxCurtainWindow *sheet in windows) {
            if (std::find(hidden.begin(),hidden.end(),uint32_t(sheet.windowNumber))==hidden.end()) continue;
            auto *view=static_cast<FluxCurtainView *>(sheet.contentView);
            view.dark=YES;view.countdown=countdown;
            sheet.opaque=YES;sheet.backgroundColor=NSColor.blackColor;
            [view setNeedsDisplay:YES];
            [sheet orderFrontRegardless];
        }
    }
    void hide() {
        if (watcher) [NSNotificationCenter.defaultCenter removeObserver:watcher];
        watcher=nil;
        for (NSWindow *sheet in windows) {[sheet orderOut:nil];[sheet close];}
        [windows removeAllObjects];
        std::lock_guard guard(lock);
        numbers.clear();
    }
    std::vector<uint32_t> ids() {
        std::lock_guard guard(lock);
        return numbers;
    }
private:
    NSString *who;
    const BOOL notice;
    NSMutableArray<FluxCurtainWindow *> *windows=[NSMutableArray array];
    id watcher=nil;
    std::mutex lock;
    std::vector<uint32_t> numbers;
};
// The parts of a real cover. The event tap lives on the cover's thread.
class MacParts final : public CurtainParts {
public:
    MacParts(const QString &who,Cover::Style style):sheets(std::make_shared<Sheets>(who.toNSString(),style)) {}
    ~MacParts() override {unblock();}
    bool allowed() override {
        if (NSApp && AXIsProcessTrusted() && CGPreflightScreenCaptureAccess()) return true;
        qCWarning(lcInput)<<"Privacy mode cannot start:"<<(!NSApp?"this process shows no windows.":!AXIsProcessTrusted()?
            "the Accessibility permission is missing.":"the Screen Recording permission is missing.");
        return false;
    }
    bool block(Gate *g) override {
        gate=g;
        tap=CGEventTapCreate(kCGSessionEventTap,kCGHeadInsertEventTap,kCGEventTapOptionDefault,kCGEventMaskForAllEvents,&filter,this);
        if (!tap) {qCWarning(lcInput)<<"Privacy mode cannot block the keyboard and mouse here: macOS refused the event tap.";return false;}
        source=CFMachPortCreateRunLoopSource(kCFAllocatorDefault,tap,0);
        CFRunLoopAddSource(CFRunLoopGetCurrent(),source,kCFRunLoopCommonModes);
        QSet<int> keys;
        for (int key=0;key<128;++key) if (CGEventSourceKeyState(kCGEventSourceStateHIDSystemState,CGKeyCode(key))) keys.insert(key);
        quint32 buttons=0;
        for (int b=0;b<32;++b) if (CGEventSourceButtonState(kCGEventSourceStateHIDSystemState,CGMouseButton(b))) buttons|=1u<<b;
        CGPoint at{};
        if (auto here=CGEventCreate(nullptr)) {at=CGEventGetLocation(here);CFRelease(here);}
        gate->begin(keys,buttons,CGEventSourceFlagsState(kCGEventSourceStateHIDSystemState),at);
        CGEventTapEnable(tap,true);
        return true;
    }
    bool blocking() override {
        if (!tap || !AXIsProcessTrusted()) {
            qCWarning(lcInput)<<"Privacy mode stopped blocking local input: the Accessibility permission was removed.";
            return false;
        }
        // macOS turns off a tap that answers late.
        if (!CGEventTapIsEnabled(tap)) CGEventTapEnable(tap,true);
        if (!CGEventTapIsEnabled(tap)) {qCWarning(lcInput)<<"Privacy mode stopped blocking local input: macOS turned its event tap off.";return false;}
        // Taking the permission away can leave a tap that holds back clicks
        // everywhere. Only a new tap shows whether the permission is still there.
        auto probe=CGEventTapCreate(kCGSessionEventTap,kCGTailAppendEventTap,kCGEventTapOptionDefault,
                                    CGEventMaskBit(kCGEventKeyDown),&ignore,nullptr);
        if (!probe) {
            qCWarning(lcInput)<<"Privacy mode stopped blocking local input: macOS refused a new event tap, so Accessibility is no longer allowed.";
            return false;
        }
        CFMachPortInvalidate(probe);CFRelease(probe);
        return true;
    }
    void unblock() override {
        if (tap) {CGEventTapEnable(tap,false);CFMachPortInvalidate(tap);}
        if (source) {CFRunLoopSourceInvalidate(source);CFRelease(std::exchange(source,nullptr));}
        if (tap) CFRelease(std::exchange(tap,nullptr));
    }
    void show() override {onMain([](Sheets &s){s.show();});}
    std::vector<uint32_t> windows() override {return sheets->ids();}
    void dark(const std::vector<uint32_t> &hidden,int countdown) override {onMain([hidden,countdown](Sheets &s){s.dark(hidden,countdown);});}
    void hide() override {onMain([](Sheets &s){s.hide();});}
    void lock(int attempt) override {lockMac(attempt);}
    bool locked() override {return macLocked();}
private:
    template<class Job> void onMain(Job job) {
        auto keep=sheets;
        dispatch_async(dispatch_get_main_queue(),^{job(*keep);});
    }
    static CGEventRef filter(CGEventTapProxy,CGEventType type,CGEventRef event,void *self) {
        auto &me=*static_cast<MacParts *>(self);
        if (type==kCGEventTapDisabledByTimeout || type==kCGEventTapDisabledByUserInput) {
            if (me.tap) CGEventTapEnable(me.tap,true);
            return event;
        }
        if (!me.gate || me.gate->pass(type,event,micros())) return event;
        // The pointer follows the mouse here even when nobody gets the event.
        if (type==kCGEventMouseMoved || type==kCGEventLeftMouseDragged || type==kCGEventRightMouseDragged ||
            type==kCGEventOtherMouseDragged) CGWarpMouseCursorPosition(me.gate->anchor);
        return nullptr;
    }
    static CGEventRef ignore(CGEventTapProxy,CGEventType,CGEventRef event,void *) {return event;}
    std::shared_ptr<Sheets> sheets;
    Gate *gate=nullptr;
    CFMachPortRef tap=nullptr;
    CFRunLoopSourceRef source=nullptr;
};
class MacCover final : public Cover {
public:
    explicit MacCover(std::shared_ptr<Curtain> c):curtain(std::move(c)) {}
    ~MacCover() override {curtain->lift();}
    void lock() override {curtain->lock();}
    // The tap tells FluxDesk's pen apart from a pen here like all its input.
    void pen(bool) override {}
private:
    std::shared_ptr<Curtain> curtain;
};
}
std::unique_ptr<Cover> coverDisplays(const QString &who,Cover::Style style,std::function<void(Cover::Event)> tell) {
    std::shared_ptr<Curtain> curtain;
    @autoreleasepool {curtain=std::make_shared<Curtain>(std::make_unique<MacParts>(coverName(who),style),std::move(tell),style);}
    // Every event on this Mac passes the tap, so it gets a thread of its own.
    try {std::thread([curtain]{
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE,0);
        CFRunLoopTimerContext context{0,curtain.get(),nullptr,nullptr,nullptr};
        auto timer=CFRunLoopTimerCreate(kCFAllocatorDefault,CFAbsoluteTimeGetCurrent(),0.04,0,0,[](CFRunLoopTimerRef,void *info){
            @autoreleasepool {if (!static_cast<Curtain *>(info)->step(micros())) CFRunLoopStop(CFRunLoopGetCurrent());}
        },&context);
        CFRunLoopAddTimer(CFRunLoopGetCurrent(),timer,kCFRunLoopCommonModes);
        CFRunLoopRun();
        CFRunLoopTimerInvalidate(timer);CFRelease(timer);
    }).detach();}
    catch (const std::system_error &) {return {};} // macOS has no more threads.
    return std::make_unique<MacCover>(std::move(curtain));
}
bool coverSupported() {return true;}
}
