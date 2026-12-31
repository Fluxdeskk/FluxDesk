#include "rescue.h"
#include "log.h"
#include <QCoreApplication>
#include <QHash>
#include <QMutex>
#include <QThread>
#include <QThreadPool>
#include <QVector>
#include <algorithm>
#include <optional>
#include <utility>
#ifdef Q_OS_WIN
#include "virtualscreen.h"
#include "winadmin.h"
#include <windows.h>
#include <dwmapi.h>
#elif defined(Q_OS_MACOS)
#include <ApplicationServices/ApplicationServices.h>
#include <unistd.h>
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "x11.h"
#include <cstring>
#include <memory>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#endif

namespace flux {
namespace Rescue {
QRect place(const QRect &window,const QRect &leaving,const QRect &home) {
    const auto size=window.size().boundedTo(home.size());
    // The same distance from the corner, as far as there is room.
    const auto fit=[](int offset,int from,int room){return from+std::clamp(offset,0,std::max(0,room));};
    return {{fit(window.x()-leaving.x(),home.x(),home.width()-size.width()),fit(window.y()-leaving.y(),home.y(),home.height()-size.height())},size};
}
void later(std::function<void()> work) {QThreadPool::globalInstance()->start(std::move(work));}
void welcome(const QString &key,std::function<QRect()> where) {
    later([key,where=std::move(where)]{
        // A new screen first gets the place that it had beside the others.
        for (int i=0;i<25;++i) {
            if (QCoreApplication::closingDown()) return;
            QThread::msleep(100);
        }
        if (const auto area=where();!area.isEmpty()) sendBack(key,area);
    });
}
namespace {
enum class State { Normal, Maximized, Minimized, FullScreen };
#ifdef Q_OS_WIN
using Handle=HWND;
#elif defined(Q_OS_MACOS)
using Handle=AXUIElementRef; // Held until it is forgotten.
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
using Handle=Window;
#else
using Handle=void *;
#endif
// A window that went home: where it was on its screen, and where it is now.
struct Moved {Handle window;QRect was;State state;QRect now;};
QMutex guard;
QHash<QString,QVector<Moved>> away;
void remember(const QString &key,QVector<Moved> list,const char *what) {
    qCInfo(lcCapture).noquote()<<what<<list.size()<<"windows of other programs from a virtual screen to the main one.";
    QMutexLocker lock(&guard);
    away[key]=std::move(list);
}
QVector<Moved> recall(const QString &key) {
    QMutexLocker lock(&guard);
    return away.take(key);
}
// Programs round to their own grid, and window managers add their frames.
bool alike(const QRect &a,const QRect &b) {
    return std::abs(a.x()-b.x())<12 && std::abs(a.y()-b.y())<40 && std::abs(a.width()-b.width())<24 && std::abs(a.height()-b.height())<40;
}
}
#ifdef Q_OS_WIN
namespace {
QRect rectangle(const RECT &r) {return {int(r.left),int(r.top),int(r.right-r.left),int(r.bottom-r.top)};}
RECT native(const QRect &r) {return {r.x(),r.y(),r.x()+r.width(),r.y()+r.height()};}
struct Screen {HMONITOR handle=nullptr;QRect all,work;bool primary=false;};
Screen describe(HMONITOR m) {
    MONITORINFO info{};info.cbSize=sizeof info;
    if (!m || !GetMonitorInfoW(m,&info)) return {};
    return {m,rectangle(info.rcMonitor),rectangle(info.rcWork),bool(info.dwFlags&MONITORINFOF_PRIMARY)};
}
Screen at(const QRect &area) {
    const auto center=area.center();
    return describe(MonitorFromPoint({center.x(),center.y()},MONITOR_DEFAULTTONULL));
}
// The main display, or another one if that is what goes away.
Screen staying(HMONITOR leaving) {
    struct Search {HMONITOR leaving;Screen best;} search{leaving,{}};
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR m,HDC,LPRECT,LPARAM p)->BOOL{
        auto &s=*reinterpret_cast<Search *>(p);
        if (const auto here=describe(m);m!=s.leaving && here.handle && (!s.best.handle || here.primary)) s.best=here;
        return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    return search.best;
}
bool ordinary(HWND w) {
    DWORD process=0;
    GetWindowThreadProcessId(w,&process);
    if (!IsWindowVisible(w) || process==GetCurrentProcessId()) return false;
    wchar_t type[64]{};
    GetClassNameW(w,type,64);
    for (const auto *shell:{L"Progman",L"WorkerW",L"Shell_TrayWnd",L"Shell_SecondaryTrayWnd",L"Windows.UI.Core.CoreWindow"}) if (!wcscmp(type,shell)) return false;
    // Hints and menus have no title bar and follow their window. A program in
    // full screen has none either, but fills the display.
    DWORD cloaked=0;
    if (SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_CLOAKED,&cloaked,sizeof cloaked)) && (cloaked&~DWORD(DWM_CLOAKED_SHELL))) return false;
    return true;
}
// Where a window is when it is neither maximised nor minimised.
std::optional<QRect> normal(HWND w,State state) {
    WINDOWPLACEMENT p{};p.length=sizeof p;
    RECT now{};
    if (!IsWindow(w) || !GetWindowPlacement(w,&p) || !GetWindowRect(w,&now)) return {};
    return rectangle(state==State::Maximized || state==State::Minimized?p.rcNormalPosition:now);
}
void put(HWND w,const QRect &to,State state) {
    WINDOWPLACEMENT p{};p.length=sizeof p;
    // None of this waits for the other program, which may be busy or stuck.
    if (state==State::Normal || state==State::FullScreen) {
        SetWindowPos(w,nullptr,to.x(),to.y(),to.width(),to.height(),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS);
        return;
    }
    if (!GetWindowPlacement(w,&p)) return;
    const auto keep=p.flags&WPF_RESTORETOMAXIMIZED;
    p.rcNormalPosition=native(to);
    p.flags=WPF_ASYNCWINDOWPLACEMENT|keep;
    if (state==State::Minimized) {p.showCmd=SW_SHOWMINNOACTIVE;SetWindowPlacement(w,&p);return;}
    // A maximised window belongs to the display where it was before.
    p.showCmd=SW_SHOWNOACTIVATE;SetWindowPlacement(w,&p);
    p.showCmd=SW_SHOWMAXIMIZED;SetWindowPlacement(w,&p);
}
// Whether this thread sees the desktop with the programs, and not the sign-in screen or a Windows prompt.
bool amongPrograms() {
    joinInputDesktop();
    wchar_t name[64]{};
    DWORD size=0;
    return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()),UOI_NAME,name,sizeof name,&size) && !_wcsicmp(name,L"Default");
}
// A window with a frame or a button in the taskbar. The desktop has surfaces of its own that are neither.
bool program(HWND w) {
    if (!ordinary(w)) return false;
    wchar_t type[64]{};
    GetClassNameW(w,type,64);
    for (const auto *shell:{L"XamlExplorerHostIslandWindow",L"MultitaskingViewFrame",L"TaskListThumbnailWnd",L"NotifyIconOverflowWindow",
                            L"TopLevelWindowForOverflowXamlIsland",L"Ghost"}) if (!wcscmp(type,shell)) return false;
    const auto style=GetWindowLongW(w,GWL_STYLE),extra=GetWindowLongW(w,GWL_EXSTYLE);
    return (extra&WS_EX_APPWINDOW) || (!(extra&WS_EX_TOOLWINDOW) && ((style&WS_CAPTION)==WS_CAPTION || (style&WS_THICKFRAME)));
}
State stateOf(const WINDOWPLACEMENT &p,const QRect &frame,const QRect &display) {
    return p.showCmd==SW_SHOWMAXIMIZED?State::Maximized:p.showCmd==SW_SHOWMINIMIZED?State::Minimized:
        !display.isEmpty() && frame.contains(display)?State::FullScreen:State::Normal;
}
}
bool barred(quintptr window) {
    const HWND w=reinterpret_cast<HWND>(window);
    DWORD process=0;
    if (!w || !GetWindowThreadProcessId(w,&process) || process==GetCurrentProcessId() || elevatedRoute()) return false;
    // The keyboard on the screen has more rights as well, but no administrator can help with that.
    wchar_t type[64]{};
    GetClassNameW(w,type,64);
    if (!wcscmp(type,L"OSKMainClass")) return false;
    // Windows holds messages back in the same way as input, and says so. No program knows this one, so where it
    // arrives, nothing happens. (RemoveProp() should say so too, but does not for a property that is not there.)
    static const UINT nothing=RegisterWindowMessageW(L"FluxDesk.Reach");
    return nothing && !PostMessageW(w,nothing,0,0) && GetLastError()==ERROR_ACCESS_DENIED;
}
QSet<quintptr> open() {
    QSet<quintptr> all;
    const auto add=[](HWND w,LPARAM p)->BOOL{
        if (IsWindowVisible(w) && !IsIconic(w)) reinterpret_cast<QSet<quintptr> *>(p)->insert(reinterpret_cast<quintptr>(w));
        return TRUE;
    };
    // The one that input goes to. This thread may belong to another.
    const HDESK desktop=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS|DESKTOP_ENUMERATE);
    EnumDesktopWindows(desktop,add,reinterpret_cast<LPARAM>(&all));
    if (desktop) CloseDesktop(desktop);
    return all;
}
InFront front() {
    InFront found;
    found.pointer={-100000,-100000};
    if (!amongPrograms()) return found;
    POINT at{};
    if (GetCursorPos(&at)) {
        found.pointer={int(at.x),int(at.y)};
        if (const HWND below=WindowFromPoint(at)) {
            const HWND root=GetAncestor(below,GA_ROOT);
            wchar_t type[64]{};
            GetClassNameW(root,type,64);
            for (const auto *bar:{L"Shell_TrayWnd",L"Shell_SecondaryTrayWnd",L"TaskListThumbnailWnd",L"XamlExplorerHostIslandWindow"}) found.taskbar|=!wcscmp(type,bar);
            found.barredBelow=barred(reinterpret_cast<quintptr>(root));
        }
    }
    const HWND w=GetForegroundWindow();
    if (!w) return found;
    found.barred=barred(reinterpret_cast<quintptr>(w));
    WINDOWPLACEMENT p{};p.length=sizeof p;
    RECT now{};
    if (!program(w) || IsIconic(w) || !GetWindowPlacement(w,&p) || !GetWindowRect(w,&now)) return found;
    found.window=reinterpret_cast<quintptr>(w);found.area=rectangle(now);
    found.still=stateOf(p,found.area,describe(MonitorFromWindow(w,MONITOR_DEFAULTTONULL)).all)==State::FullScreen;
    return found;
}
bool fetch(quintptr window,const QRect &display) {
    const HWND w=reinterpret_cast<HWND>(window);
    if (!amongPrograms()) return false;
    const auto home=at(display);
    // The nearest one, if it is on none at all.
    const auto from=describe(MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST));
    WINDOWPLACEMENT p{};p.length=sizeof p;
    RECT now{};
    if (!home.handle || !from.handle || barred(window) || !GetWindowPlacement(w,&p) || !GetWindowRect(w,&now)) return false;
    const auto state=stateOf(p,rectangle(now),from.all);
    if (state==State::Minimized || state==State::FullScreen) return false;
    put(w,place(state==State::Maximized?rectangle(p.rcNormalPosition):rectangle(now),from.work,home.work),state);
    // It moves in its own time, which is long while its program still loads, and changes its size where the display
    // has another scaling.
    for (int i=0;i<40;++i) {
        QThread::msleep(i<10?150:300);
        if (!IsWindow(w)) return true;
        const auto there=normal(w,State::Normal);
        if (!there || !home.all.contains(there->center())) continue;
        if (state==State::Normal && !home.work.contains(*there)) put(w,place(*there,home.work,home.work),state);
        return true;
    }
    return false;
}
int bringHome(const QString &key,const QRect &leaving) {
    const auto from=at(leaving);
    const auto home=staying(from.handle);
    if (!from.handle || !home.handle) return 0;
    struct Search {HMONITOR from;QVector<HWND> found;} search{from.handle,{}};
    EnumWindows([](HWND w,LPARAM p)->BOOL{
        auto &s=*reinterpret_cast<Search *>(p);
        if (ordinary(w) && MonitorFromWindow(w,MONITOR_DEFAULTTONULL)==s.from) s.found.append(w);
        return TRUE;
    },reinterpret_cast<LPARAM>(&search));
    QVector<Moved> list;
    // From the back to the front, so that they keep their order.
    for (auto it=search.found.crbegin();it!=search.found.crend();++it) {
        const HWND w=*it;
        WINDOWPLACEMENT p{};p.length=sizeof p;
        RECT now{};
        if (!GetWindowPlacement(w,&p) || !GetWindowRect(w,&now)) continue;
        const auto frame=rectangle(now);
        const auto state=stateOf(p,frame,from.all);
        if (state==State::Normal && GetWindow(w,GW_OWNER) && !(GetWindowLongW(w,GWL_STYLE)&WS_CAPTION)) continue;
        const auto was=state==State::Maximized || state==State::Minimized?rectangle(p.rcNormalPosition):frame;
        const auto to=state==State::FullScreen?home.all:place(was,from.work,home.work);
        put(w,to,state);
        list.append({w,was.translated(-from.all.topLeft()),state,to});
    }
    const int moved=int(list.size());
    if (!moved) return 0;
    // Each moves in its own time, and changes its size where the display has
    // another scaling. What does not fit any more gets smaller.
    QThread::msleep(150);
    for (auto &m:list) {
        const auto now=normal(m.window,m.state);
        if (!now || !home.all.contains(now->center())) continue;
        m.now=*now;
        if (m.state!=State::Normal || home.work.contains(*now)) continue;
        m.now=place(*now,home.work,home.work);
        put(m.window,m.now,m.state);
    }
    remember(key,std::move(list),"Brought");
    return moved;
}
void sendBack(const QString &key,const QRect &area) {
    const auto to=at(area);
    if (!to.handle) return;
    QVector<std::pair<HWND,QRect>> sent;
    for (const auto &m:recall(key)) {
        WINDOWPLACEMENT p{};p.length=sizeof p;
        const auto now=normal(m.window,m.state);
        if (!now || !alike(*now,m.now) || !GetWindowPlacement(m.window,&p)) continue;
        const bool special=m.state==State::Maximized || m.state==State::Minimized;
        if (special!=(p.showCmd==SW_SHOWMAXIMIZED || p.showCmd==SW_SHOWMINIMIZED)) continue;
        const auto back=m.state==State::FullScreen?to.all:place(m.was.translated(to.all.topLeft()),to.all,to.all);
        put(m.window,back,m.state);
        if (!special) sent.append({m.window,back});
    }
    if (sent.isEmpty()) return;
    // The size once more, as it changed with the scaling on the way.
    QThread::msleep(150);
    for (const auto &[window,back]:std::as_const(sent)) {
        const auto now=normal(window,State::Normal);
        if (now && to.all.contains(now->center()) && now->size()!=back.size()) put(window,back,State::Normal);
    }
}
#elif defined(Q_OS_MACOS)
namespace {
CFTypeRef detail(AXUIElementRef element,CFStringRef name) {
    CFTypeRef value=nullptr;
    AXUIElementCopyAttributeValue(element,name,&value);
    return value;
}
bool flag(AXUIElementRef element,CFStringRef name) {
    const auto value=detail(element,name);
    const bool on=value && CFGetTypeID(value)==CFBooleanGetTypeID() && CFBooleanGetValue(CFBooleanRef(value));
    if (value) CFRelease(value);
    return on;
}
QRect frame(AXUIElementRef window) {
    CGPoint at{};CGSize size{};
    const auto a=detail(window,kAXPositionAttribute),b=detail(window,kAXSizeAttribute);
    const bool known=a && b && AXValueGetValue(AXValueRef(a),kAXValueTypeCGPoint,&at) && AXValueGetValue(AXValueRef(b),kAXValueTypeCGSize,&size);
    if (a) CFRelease(a);
    if (b) CFRelease(b);
    return known?QRect(qRound(at.x),qRound(at.y),qRound(size.width),qRound(size.height)):QRect();
}
void put(AXUIElementRef window,const QRect &to) {
    CGPoint at=CGPointMake(to.x(),to.y());
    CGSize size=CGSizeMake(to.width(),to.height());
    const auto a=AXValueCreate(kAXValueTypeCGPoint,&at),b=AXValueCreate(kAXValueTypeCGSize,&size);
    // The size counts only once it is on the display where it fits.
    AXUIElementSetAttributeValue(window,kAXPositionAttribute,a);
    if (frame(window).size()!=to.size()) {
        AXUIElementSetAttributeValue(window,kAXSizeAttribute,b);
        AXUIElementSetAttributeValue(window,kAXPositionAttribute,a);
    }
    CFRelease(a);CFRelease(b);
}
const auto fullScreen=CFSTR("AXFullScreen");
// Out of full screen or into it, which macOS animates.
bool turn(AXUIElementRef window,bool full) {
    for (int i=0;i<40;++i) {
        if (!i) AXUIElementSetAttributeValue(window,fullScreen,full?kCFBooleanTrue:kCFBooleanFalse);
        QThread::msleep(50);
        if (flag(window,fullScreen)==full) {QThread::msleep(full?100:500);return true;}
    }
    return false;
}
// The programs with a window in sight on this display, apart from this one.
QVector<pid_t> programsOn(const QRect &area) {
    QVector<pid_t> programs;
    const auto all=CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly|kCGWindowListExcludeDesktopElements,kCGNullWindowID);
    for (CFIndex i=0;all && i<CFArrayGetCount(all);++i) {
        const auto w=CFDictionaryRef(CFArrayGetValueAtIndex(all,i));
        int layer=0,pid=0;
        CGRect r{};
        CFNumberGetValue(CFNumberRef(CFDictionaryGetValue(w,kCGWindowLayer)),kCFNumberIntType,&layer);
        CFNumberGetValue(CFNumberRef(CFDictionaryGetValue(w,kCGWindowOwnerPID)),kCFNumberIntType,&pid);
        const auto bounds=CFDictionaryGetValue(w,kCGWindowBounds);
        if (layer || !bounds || pid==getpid() || programs.contains(pid) || !CGRectMakeWithDictionaryRepresentation(CFDictionaryRef(bounds),&r)) continue;
        if (area.contains(int(CGRectGetMidX(r)),int(CGRectGetMidY(r)))) programs.append(pid);
    }
    if (all) CFRelease(all);
    return programs;
}
QRect usable(CGDirectDisplayID id) {
    const auto b=CGDisplayBounds(id);
    // Below the menu bar. The Dock may cover the lower end.
    return QRect(int(b.origin.x),int(b.origin.y),int(b.size.width),int(b.size.height)).adjusted(0,38,0,0);
}
}
int bringHome(const QString &key,const QRect &leaving) {
    if (!AXIsProcessTrusted()) return 0; // Asking without it would open a prompt.
    CGDirectDisplayID ids[32]{};
    uint32_t count=0;
    CGGetActiveDisplayList(32,ids,&count);
    CGDirectDisplayID home=0;
    // The main one comes first.
    for (uint32_t i=0;i<count && !home;++i) {
        const auto b=CGDisplayBounds(ids[i]);
        if (QPoint(int(b.origin.x),int(b.origin.y))!=leaving.topLeft()) home=ids[i];
    }
    if (!home) return 0;
    const auto room=usable(home);
    QVector<Moved> list;
    // A window in full screen hides the space with the others, and then only
    // it is known. Look again once it has left.
    for (int round=0;round<4;++round) {
        bool more=false;
        for (const auto pid:programsOn(leaving)) {
            const auto program=AXUIElementCreateApplication(pid);
            AXUIElementSetMessagingTimeout(program,1);
            const auto windows=detail(program,kAXWindowsAttribute);
            for (CFIndex i=windows && CFGetTypeID(windows)==CFArrayGetTypeID()?CFArrayGetCount(CFArrayRef(windows)):0;i-->0;) {
                const auto w=AXUIElementRef(CFArrayGetValueAtIndex(CFArrayRef(windows),i));
                AXUIElementSetMessagingTimeout(w,1);
                auto was=frame(w);
                if (was.isEmpty() || !leaving.contains(was.center())) continue;
                const bool full=flag(w,fullScreen);
                // Afterwards it would sit in a space of its own that few people look for.
                if (full && !turn(w,false)) continue;
                if (full) {was=frame(w);more=true;}
                const auto to=place(was,leaving,room);
                put(w,to);
                CFRetain(w);
                list.append({w,was.translated(-leaving.topLeft()),full?State::FullScreen:State::Normal,to});
            }
            if (windows) CFRelease(windows);
            CFRelease(program);
        }
        if (!more) break;
    }
    for (const auto &old:recall(key)) CFRelease(old.window);
    const int moved=int(list.size());
    if (moved) remember(key,std::move(list),"Brought");
    return moved;
}
void sendBack(const QString &key,const QRect &area) {
    auto list=recall(key);
    for (auto &m:list) {
        const auto now=frame(m.window);
        if (!now.isEmpty() && alike(now,m.now)) put(m.window,place(m.was.translated(area.topLeft()),area,area));
        else m.state=State::Normal; // Somebody has moved it, so it stays.
    }
    // Full screen comes last, as it hides the space with all the others. macOS
    // often refuses it to a window that nobody works in. Then it keeps its
    // normal size, which is better than taking the keyboard away from someone.
    for (const auto &m:std::as_const(list)) {
        if (m.state==State::FullScreen) {QThread::msleep(600);turn(m.window,true);}
        CFRelease(m.window);
    }
}
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
namespace {
struct Desk {
    const std::unique_ptr<Display,void (*)(Display *)> x{openX11(),[](Display *d){if (d) XCloseDisplay(d);}};
    const std::lock_guard<std::recursive_mutex> errors{x11Errors()};
    // A window can close at any moment.
    XErrorHandler before=XSetErrorHandler([](Display *,XErrorEvent *){return 0;});
    ~Desk() {if (x) XSync(x.get(),False);XSetErrorHandler(before);}
    Window root() const {return DefaultRootWindow(x.get());}
    Atom atom(const char *name) const {return XInternAtom(x.get(),name,False);}
    QVector<unsigned long> numbers(Window w,const char *name,Atom kind) const {
        Atom type=None;int format=0;unsigned long count=0,left=0;unsigned char *data=nullptr;
        QVector<unsigned long> list;
        if (XGetWindowProperty(x.get(),w,atom(name),0,4096,False,kind,&type,&format,&count,&left,&data)==Success && data && format==32)
            for (unsigned long i=0;i<count;++i) list.append(reinterpret_cast<unsigned long *>(data)[i]);
        if (data) XFree(data);
        return list;
    }
    QRect frame(Window w) const {
        Window top=None,child=None;int px=0,py=0,left=0,over=0;unsigned width=0,height=0,border=0,depth=0;
        if (!XGetGeometry(x.get(),w,&top,&px,&py,&width,&height,&border,&depth) ||
            !XTranslateCoordinates(x.get(),w,root(),0,0,&left,&over,&child)) return {};
        return {left,over,int(width),int(height)};
    }
    void tell(Window w,const char *what,std::initializer_list<long> values) const {
        XEvent e{};
        e.xclient.type=ClientMessage;e.xclient.window=w;e.xclient.message_type=atom(what);e.xclient.format=32;
        std::copy(values.begin(),values.end(),e.xclient.data.l);
        XSendEvent(x.get(),root(),False,SubstructureRedirectMask|SubstructureNotifyMask,&e);
    }
    void state(Window w,State state,bool on) const {
        const char *one=state==State::FullScreen?"_NET_WM_STATE_FULLSCREEN":"_NET_WM_STATE_MAXIMIZED_VERT";
        tell(w,"_NET_WM_STATE",{on?1:0,long(atom(one)),state==State::FullScreen?0:long(atom("_NET_WM_STATE_MAXIMIZED_HORZ")),2,0});
    }
    void put(Window w,const QRect &to,State now) const {
        if (now==State::Maximized || now==State::FullScreen) state(w,now,false);
        // Static gravity: the inside of the window goes there, and its frame around it.
        if (numbers(root(),"_NET_SUPPORTED",XA_ATOM).contains(atom("_NET_MOVERESIZE_WINDOW")))
            tell(w,"_NET_MOVERESIZE_WINDOW",{StaticGravity|(15<<8)|(2<<12),to.x(),to.y(),to.width(),to.height()});
        else XMoveResizeWindow(x.get(),w,to.x(),to.y(),unsigned(to.width()),unsigned(to.height()));
        if (now==State::Maximized || now==State::FullScreen) state(w,now,true);
    }
    // Room for the title bar and the other sides of its frame.
    QRect inside(Window w,QRect area) const {
        const auto sides=numbers(w,"_NET_FRAME_EXTENTS",XA_CARDINAL);
        return sides.size()==4?area.adjusted(int(sides[0]),int(sides[2]),-int(sides[1]),-int(sides[3])):area;
    }
};
}
int bringHome(const QString &key,const QRect &leaving) {
    const Desk desk;
    if (!desk.x) return 0;
    // The physical displays begin at the corner of the desktop, and the
    // virtual ones lie beside them.
    const QRect whole(0,0,leaving.x()>0?leaving.x():DisplayWidth(desk.x.get(),DefaultScreen(desk.x.get())),DisplayHeight(desk.x.get(),DefaultScreen(desk.x.get())));
    QRect home;
    int count=0;
    if (auto *monitors=XRRGetMonitors(desk.x.get(),desk.root(),True,&count)) {
        for (int i=0;i<count;++i) {
            const QRect area(monitors[i].x,monitors[i].y,monitors[i].width,monitors[i].height);
            if (area.topLeft()!=leaving.topLeft() && (home.isEmpty() || monitors[i].primary)) home=area;
        }
        XRRFreeMonitors(monitors);
    }
    if (home.isEmpty()) home=whole;
    QVector<Moved> list;
    for (const auto w:desk.numbers(desk.root(),"_NET_CLIENT_LIST_STACKING",XA_WINDOW)) {
        const auto was=desk.frame(w);
        const auto process=desk.numbers(w,"_NET_WM_PID",XA_CARDINAL);
        if (was.isEmpty() || !leaving.contains(was.center()) || (!process.isEmpty() && process.first()==static_cast<unsigned long>(getpid()))) continue;
        const auto states=desk.numbers(w,"_NET_WM_STATE",XA_ATOM);
        const auto state=states.contains(desk.atom("_NET_WM_STATE_FULLSCREEN"))?State::FullScreen:
            states.contains(desk.atom("_NET_WM_STATE_MAXIMIZED_VERT"))?State::Maximized:State::Normal;
        // Out of those states a window has another size, which it gets back by itself.
        const auto to=place(state==State::Normal?was:QRect(was.topLeft(),was.size()*2/3),leaving,desk.inside(w,home));
        desk.put(w,to,state);
        list.append({w,was.translated(-leaving.topLeft()),state,to});
    }
    const int moved=int(list.size());
    if (moved) remember(key,std::move(list),"Brought");
    return moved;
}
void sendBack(const QString &key,const QRect &area) {
    const auto list=recall(key);
    if (list.isEmpty()) return;
    const Desk desk;
    if (!desk.x) return;
    const auto open=desk.numbers(desk.root(),"_NET_CLIENT_LIST",XA_WINDOW);
    for (const auto &m:list) {
        if (!open.contains(m.window)) continue;
        if (m.state==State::Normal && !alike(desk.frame(m.window),m.now)) continue;
        desk.put(m.window,place(m.was.translated(area.topLeft()),area,desk.inside(m.window,area)),m.state);
    }
}
#else
int bringHome(const QString &,const QRect &) {return 0;}
void sendBack(const QString &,const QRect &) {}
#endif
}
}
