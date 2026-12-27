#include "handmouse.h"
#include <QDesktopServices>
#include <QGuiApplication>
#include <QUrl>
#include <chrono>
#include <cmath>
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include "macclicks.h"
#include <ApplicationServices/ApplicationServices.h>
#else
#include "x11.h"
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>
#endif

namespace flux {
namespace {
// Whole steps of a wheel that can only do those. The rest waits.
int steps(double &left,double more,double each) {
    left+=more*each;
    const int whole=int(left);
    left-=whole;
    return whole;
}
#ifndef Q_OS_MACOS
// Windows and X11 count clicks by the time between them. When the first one is
// too long ago, another one comes right before the second.
class Pair {
public:
    bool late(bool again,int within) {
        const auto now=std::chrono::steady_clock::now();
        const bool is=again && now-last>std::chrono::milliseconds(within);
        last=now;
        return is;
    }
private:
    std::chrono::steady_clock::time_point last{};
};
#endif
#ifdef Q_OS_WIN
class WinMouse final : public HandMouse {
public:
    std::vector<hand::Area> screens() override {
        std::vector<hand::Area> all;
        EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR,HDC,LPRECT r,LPARAM to)->BOOL{
            reinterpret_cast<std::vector<hand::Area> *>(to)->push_back({double(r->left),double(r->top),double(r->right-r->left),double(r->bottom-r->top)});
            return TRUE;
        },reinterpret_cast<LPARAM>(&all));
        return all;
    }
    hand::Point position() override {
        POINT p;
        if (GetCursorPos(&p)) last={double(p.x),double(p.y)}; // Not while Windows asks for a password.
        return last;
    }
    void move(hand::Point to) override {
        last={std::round(to.x),std::round(to.y)};
        const auto part=[](double at,int start,int size){return LONG((at-start+.5)*65536/std::max(1,size));};
        send(MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK,part(last.x,GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_CXVIRTUALSCREEN)),
             part(last.y,GetSystemMetrics(SM_YVIRTUALSCREEN),GetSystemMetrics(SM_CYVIRTUALSCREEN)));
    }
    void button(int number,bool down,bool again) override {
        // Windows takes a right button for a left one where the person swapped them.
        if (GetSystemMetrics(SM_SWAPBUTTON)) number=3-number;
        const DWORD press=number==2?MOUSEEVENTF_RIGHTDOWN:MOUSEEVENTF_LEFTDOWN,release=number==2?MOUSEEVENTF_RIGHTUP:MOUSEEVENTF_LEFTUP;
        if (down && pair.late(again,int(GetDoubleClickTime()))) {send(press);send(release);}
        send(down?press:release);
    }
    void wheel(double right,double down) override {
        if (const int n=steps(restY,-down,30)) send(MOUSEEVENTF_WHEEL,0,0,DWORD(n*4));
        if (const int n=steps(restX,right,30)) send(MOUSEEVENTF_HWHEEL,0,0,DWORD(n*4));
    }
private:
    static void send(DWORD flags,LONG x=0,LONG y=0,DWORD data=0) {
        INPUT e{};e.type=INPUT_MOUSE;
        e.mi.dx=x;e.mi.dy=y;e.mi.dwFlags=flags;e.mi.mouseData=data;
        SendInput(1,&e,sizeof e);
    }
    hand::Point last;
    double restX=0,restY=0;
    Pair pair;
};
#elif defined(Q_OS_MACOS)
class MacMouse final : public HandMouse {
public:
    MacMouse() : source(CGEventSourceCreate(kCGEventSourceStateHIDSystemState)) {}
    ~MacMouse() override {if (source) CFRelease(source);}
    std::vector<hand::Area> screens() override {
        CGDirectDisplayID ids[32];
        uint32_t count=0;
        std::vector<hand::Area> all;
        if (CGGetActiveDisplayList(32,ids,&count)==kCGErrorSuccess) for (uint32_t i=0;i<count;++i) {
            const auto r=CGDisplayBounds(ids[i]);
            all.push_back({r.origin.x,r.origin.y,r.size.width,r.size.height});
        }
        return all;
    }
    hand::Point position() override {
        const auto e=CGEventCreate(nullptr);
        if (!e) return {at.x,at.y};
        const auto p=CGEventGetLocation(e);CFRelease(e);
        return {p.x,p.y};
    }
    void move(hand::Point to) override {
        const auto was=at;
        at=CGPointMake(to.x,to.y);
        const auto e=CGEventCreateMouseEvent(source,held?kCGEventLeftMouseDragged:kCGEventMouseMoved,at,kCGMouseButtonLeft);
        if (!e) return;
        // Programs such as games look at the way, not the place.
        CGEventSetIntegerValueField(e,kCGMouseEventDeltaX,int64_t(std::lround(at.x-was.x)));
        CGEventSetIntegerValueField(e,kCGMouseEventDeltaY,int64_t(std::lround(at.y-was.y)));
        if (held) CGEventSetIntegerValueField(e,kCGMouseEventClickState,clicks.count());
        CGEventPost(kCGHIDEventTap,e);CFRelease(e);
    }
    void button(int number,bool down,bool again) override {
        const auto p=position();at=CGPointMake(p.x,p.y);
        if (down) clicks.press(number,at,std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(),again?5000:-1,50);
        if (number==1) held=down;
        if (const auto e=clickEvent(number,down,at,clicks.count())) {CGEventPost(kCGHIDEventTap,e);CFRelease(e);}
    }
    void wheel(double right,double down) override {
        const int y=steps(restY,-down,40),x=steps(restX,-right,40);
        if (!x && !y) return;
        if (const auto e=CGEventCreateScrollWheelEvent(source,kCGScrollEventUnitPixel,2,y,x)) {CGEventPost(kCGHIDEventTap,e);CFRelease(e);}
    }
private:
    CGEventSourceRef source;
    CGPoint at{};
    bool held=false;
    double restX=0,restY=0;
    ClickCounter clicks;
};
#else
class XMouse final : public HandMouse {
public:
    XMouse() : x(openX11()) {}
    ~XMouse() override {if (x) XCloseDisplay(x);}
    bool works() const {int a,b,c,d;return x && XTestQueryExtension(x,&a,&b,&c,&d);}
    std::vector<hand::Area> screens() override {
        std::vector<hand::Area> all;
        int count=0;
        if (auto *list=XRRGetMonitors(x,DefaultRootWindow(x),True,&count)) {
            for (int i=0;i<count;++i) all.push_back({double(list[i].x),double(list[i].y),double(list[i].width),double(list[i].height)});
            XRRFreeMonitors(list);
        }
        if (all.empty()) all.push_back({0,0,double(DisplayWidth(x,DefaultScreen(x))),double(DisplayHeight(x,DefaultScreen(x)))});
        return all;
    }
    hand::Point position() override {
        Window root,child;int a=0,b=0,c,d;unsigned mask;
        XQueryPointer(x,DefaultRootWindow(x),&root,&child,&a,&b,&c,&d,&mask);
        return {double(a),double(b)};
    }
    void move(hand::Point to) override {XTestFakeMotionEvent(x,DefaultScreen(x),int(std::lround(to.x)),int(std::lround(to.y)),0);XFlush(x);}
    void button(int number,bool down,bool again) override {
        const unsigned which=number==2?3:1;
        // Most programs allow 400 milliseconds.
        if (down && pair.late(again,400)) {XTestFakeButtonEvent(x,which,True,0);XTestFakeButtonEvent(x,which,False,0);}
        XTestFakeButtonEvent(x,which,down,0);XFlush(x);
    }
    void wheel(double right,double down) override {turn(steps(restY,down,1),5,4);turn(steps(restX,right,1),7,6);XFlush(x);}
private:
    void turn(int count,unsigned on,unsigned back) {
        for (int i=0;i<std::abs(count);++i) {XTestFakeButtonEvent(x,count>0?on:back,True,0);XTestFakeButtonEvent(x,count>0?on:back,False,0);}
    }
    ::Display *x;
    double restX=0,restY=0;
    Pair pair;
};
#endif
}
HandMouse::Access HandMouse::access(bool ask) {
    // Tests of the interface ask nobody.
    if (QGuiApplication::platformName()=="offscreen") return Access::Yes;
#ifdef Q_OS_MACOS
    const void *keys[]{kAXTrustedCheckOptionPrompt},*values[]{ask?kCFBooleanTrue:kCFBooleanFalse};
    const auto options=CFDictionaryCreate(nullptr,keys,values,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const bool yes=AXIsProcessTrustedWithOptions(options);
    CFRelease(options);
    return yes?Access::Yes:Access::Ask;
#elif defined(Q_OS_WIN)
    Q_UNUSED(ask)
    return Access::Yes;
#else
    Q_UNUSED(ask)
    return QGuiApplication::platformName()=="xcb"?Access::Yes:Access::Never;
#endif
}
void HandMouse::openSettings() {
#ifdef Q_OS_MACOS
    QDesktopServices::openUrl(QUrl("x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"));
#endif
}
std::unique_ptr<HandMouse> HandMouse::make() {
#ifdef Q_OS_WIN
    return std::make_unique<WinMouse>();
#elif defined(Q_OS_MACOS)
    return std::make_unique<MacMouse>();
#else
    auto mouse=std::make_unique<XMouse>();
    return mouse->works()?std::move(mouse):nullptr;
#endif
}
}
