#include "rescue.h"
#include "model.h"
#include "keymapper.h"
#include "portal.h"
#ifndef FLUX_X11_ONLY
#include "portaldesk.h"
#endif
#include "virtualscreen.h"
#include "linuxinput.h"
#include "linuxscreen.h"
#include "x11.h"
#include "x11watch.h"
#include "log.h"
#include <QThread>
#include <QUuid>
#include <QGuiApplication>
#include <QMap>
#include <QSet>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <algorithm>
#include <utility>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>

namespace flux {
// libXext keeps one list for the connections of all threads. With the last of
// them it frees the list, without a lock, even while another thread is about to
// join (_xgeDpyClose in its Xge.c). That crashed the app when a session began
// or ended. So one connection joins first and stays.
::Display *openX11() {
    static std::mutex guard;
    static ::Display *stays=nullptr;
    {
        std::lock_guard lock(guard);
        int major,minor;
        if (!stays && (stays=XOpenDisplay(nullptr))) XRRQueryVersion(stays,&major,&minor);
    }
    return XOpenDisplay(nullptr);
}
namespace {
struct Connection {
    ::Display *display=openX11();
    Window root=display?DefaultRootWindow(display):0;
    ~Connection() {if (display) XCloseDisplay(display);}
    bool input() const {
        int event,error,major,minor;
        return display && XTestQueryExtension(display,&event,&error,&major,&minor);
    }
    QVector<Display> monitors(bool active=true) const {
        QVector<Display> result;
        int major=0,minor=0,count=0;
        if (!display || !XRRQueryVersion(display,&major,&minor) || major<1 || (major==1 && minor<5)) return result;
        auto *list=XRRGetMonitors(display,root,active ? True : False,&count);
        if (!list) return result;
        for (int i=0;i<count;++i) {
            auto &m=list[i];
            char *atom=XGetAtomName(display,m.name);
            if (!atom) continue;
            QString id=QString::fromLocal8Bit(atom);
            XFree(atom);
            QRect area(m.x,m.y,m.width,m.height);
            Display d{id,id,area,area.size()};
            if (m.primary) result.prepend(d);else result.append(d);
        }
        XRRFreeMonitors(list);
        return result;
    }
};
// Output-less RandR 1.5 monitors occupy their own pixels in the root
// framebuffer, side by side to the right of the physical screens. Do not
// reassign a physical connector or change its mode.
class RandrDesk {
    std::mutex guard;
    Connection connection;
    QSize original,mm,extended;
    int edge=0;             // Where the virtual monitors begin.
    QVector<Display> before;
    QMap<QString,QRect> screens; // The monitors this process added.
    QList<std::pair<RRCrtc,XRRPanning>> panning;
    QSize size() const {
        XWindowAttributes a{};
        return XGetWindowAttributes(connection.display,connection.root,&a) ? QSize(a.width,a.height) : QSize();
    }
    bool unchanged() const {
        auto current=connection.monitors(false);
        current.removeIf([&](const Display &d){return screens.contains(d.id);});
        return before.size()==current.size() && (before.isEmpty() || displaysIntact(before,current));
    }
    // The X server keeps the pointer inside the physical screens, so nothing
    // on a new monitor could be clicked. Widen the area each screen tracks
    // the pointer in. Its viewport stays where it is and does not scroll.
    void trackPointer() {
        auto *x=connection.display;
        auto *resources=XRRGetScreenResourcesCurrent(x,connection.root);
        if (!resources) return;
        for (int i=0;i<resources->ncrtc;++i) {
            const auto crtc=resources->crtcs[i];
            auto *info=XRRGetCrtcInfo(x,resources,crtc);
            auto *old=info && info->mode!=None ? XRRGetPanning(x,resources,crtc) : nullptr;
            if (old) {
                auto next=*old;
                if (!next.width || !next.height) {
                    next.left=info->x;next.top=info->y;next.width=info->width;next.height=info->height;
                }
                next.track_left=next.track_top=0;
                next.track_width=extended.width();next.track_height=extended.height();
                if (XRRSetPanning(x,resources,crtc,&next)==RRSetConfigSuccess) panning.append({crtc,*old});
                XRRFreePanning(old);
            }
            if (info) XRRFreeCrtcInfo(info);
        }
        XRRFreeScreenResources(resources);
        XSync(x,False);
    }
    void restorePointer() {
        auto *x=connection.display;
        auto *resources=panning.isEmpty() ? nullptr : XRRGetScreenResourcesCurrent(x,connection.root);
        if (!resources) return;
        for (auto &[crtc,old]:panning) {
            old.timestamp=CurrentTime;
            XRRSetPanning(x,resources,crtc,&old);
        }
        panning.clear();
        XRRFreeScreenResources(resources);
        XSync(x,False);
    }
    void resize(QSize pixels) {
        XRRSetScreenSize(connection.display,connection.root,pixels.width(),pixels.height(),
                         qMax(1,mm.width()*pixels.width()/original.width()),qMax(1,mm.height()*pixels.height()/original.height()));
        XSync(connection.display,False);
        extended=pixels;
    }
    // Give back what no screen needs any more. A user might have rearranged or
    // plugged in monitors during the call. Leave their layout alone.
    void shrink() {
        if (size()!=extended || !unchanged()) return;
        auto need=original;
        for (const auto &area:screens) need=need.expandedTo({area.right()+1,area.bottom()+1});
        if (need==extended) return;
        restorePointer();
        resize(need);
        if (!screens.isEmpty()) trackPointer();
    }
    // The next screen gets the same place, and its windows back.
    static QString keyOf(const QRect &area) {return QString("%1,%2").arg(area.x()).arg(area.y());}
    void forget(const QString &name) {
        qCInfo(lcCapture).noquote()<<"Removing virtual monitor"<<name;
        // Nothing can get to a window there once the desktop has shrunk.
        if (const auto area=screens.take(name);!area.isEmpty() && Rescue::bringHome(keyOf(area),area)) QThread::msleep(150);
        for (const auto &d:connection.monitors(false)) if (d.id==name) {
            XRRDeleteMonitor(connection.display,connection.root,XInternAtom(connection.display,name.toLatin1().constData(),False));
            XSync(connection.display,False);
            break;
        }
        shrink();
    }
public:
    QString open() {
        before=connection.monitors(false);
        int major=0,minor=0;
        if (connection.display) XRRQueryVersion(connection.display,&major,&minor);
        // With the lid closed or the monitor off there may be none. The
        // desktop is still there, so the first virtual screen takes its place.
        const bool alone=before.isEmpty() && (major>1 || (major==1 && minor>=5));
        if (before.isEmpty() && !alone) {
            qCWarning(lcCapture).noquote()<<QString("Cannot add virtual monitors: %1.").arg(connection.display ?
                QString("the X server has RandR %1.%2 and lists no monitors").arg(major).arg(minor) : QString("the X display does not open"));
            return "Virtual screens require RandR 1.5.";
        }
        const int screen=DefaultScreen(connection.display);
        extended=original=size();
        if (alone) edge=0;
        else edge=original.width();
        mm={DisplayWidthMM(connection.display,screen),DisplayHeightMM(connection.display,screen)};
        return original.isEmpty() || mm.isEmpty() ? "Cannot read the X11 desktop size." : QString();
    }
    static VirtualScreen add(const std::shared_ptr<RandrDesk> &desk,const CancelScreen &cancelled) {
        auto &self=*desk;
        std::lock_guard lock(self.guard);
        auto *x=self.connection.display;
        int minW=0,minH=0,maxW=0,maxH=0;
        if (!XRRGetScreenSizeRange(x,self.connection.root,&minW,&minH,&maxW,&maxH))
            return VirtualScreen::failed("Cannot read the X11 desktop size.");
        auto used=self.screens.values();
        std::sort(used.begin(),used.end(),[](const QRect &a,const QRect &b){return a.x()<b.x();});
        QRect area;
        for (const QSize pixels:virtualSizes()) {
            // The first gap beside the physical screens that is wide enough.
            int left=self.edge;
            for (const auto &other:used) if (left+pixels.width()>other.x()) left=other.right()+1;
            if (left+pixels.width()>maxW || pixels.height()>maxH || left>32767) continue;
            area=QRect(QPoint(left,0),pixels);
            break;
        }
        if (area.isEmpty()) {
            qCWarning(lcCapture).noquote()<<QString("No room for a virtual monitor: the X screen may be at most %1x%2, and its displays are %3 wide "
                "with %4 virtual monitors.").arg(maxW).arg(maxH).arg(self.original.width()).arg(used.size());
            return VirtualScreen::failed("The X11 framebuffer has no room for an extra monitor.");
        }
        const auto target=self.extended.expandedTo({area.right()+1,area.bottom()+1});
        self.restorePointer();
        if (target!=self.extended) self.resize(target);
        if (cancelled->load() || self.size()!=target || !self.unchanged()) {
            if (!cancelled->load()) qCWarning(lcCapture).noquote()<<QString("The X screen did not grow to %1x%2 for a virtual monitor: it is %3x%4%5.")
                .arg(target.width()).arg(target.height()).arg(self.size().width()).arg(self.size().height())
                .arg(self.unchanged()?"":", and the other monitors changed");
            self.shrink();
            return VirtualScreen::failed("The window manager could not extend the X11 desktop.");
        }
        const auto name="FluxDesk-"+QUuid::createUuid().toString(QUuid::Id128);
        XRRMonitorInfo info{};
        info.name=XInternAtom(x,name.toLatin1().constData(),False);
        info.x=area.x();info.width=area.width();info.height=area.height();
        info.mwidth=qMax(1,self.mm.width()*area.width()/self.original.width());
        info.mheight=qMax(1,self.mm.height()*area.height()/self.original.height());
        XRRSetMonitor(x,self.connection.root,&info);
        XSync(x,False);
        self.screens.insert(name,area);
        if (self.size()==target && self.unchanged()) for (auto d:self.connection.monitors(false)) {
            if (d.id!=name || d.bounds!=area) continue;
            self.trackPointer();
            if (!self.unchanged()) break;
            d.name="Virtual screen";
            qCInfo(lcCapture).noquote()<<QString("Added virtual monitor %1 at %2x%3+%4+%5; the X screen is %6x%7.").arg(name).arg(area.width())
                .arg(area.height()).arg(area.x()).arg(area.y()).arg(target.width()).arg(target.height());
            Rescue::welcome(keyOf(area),[area]{return area;});
            return {d,std::shared_ptr<void>(desk.get(),[desk,name](void *){
                std::lock_guard lock(desk->guard);
                desk->forget(name);
            }),{}};
        }
        qCWarning(lcCapture).noquote()<<QString("The X server did not keep virtual monitor %1 at %2x%3+%4+%5%6.").arg(name).arg(area.width())
            .arg(area.height()).arg(area.x()).arg(area.y()).arg(self.unchanged()?"":", or the other monitors changed");
        self.forget(name);
        return VirtualScreen::failed("This X11 server does not support virtual monitors.");
    }
};
bool x11() {
    return QGuiApplication::platformName()=="xcb" && qgetenv("XDG_SESSION_TYPE")!="wayland"
           && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
}
bool wayland() {
#ifdef FLUX_X11_ONLY
    return false;
#else
    // Qt can also run through Xwayland there, which shows other programs nothing.
    const auto platform=QGuiApplication::platformName();
    return platform.startsWith("wayland") ||
           (platform=="xcb" && (qgetenv("XDG_SESSION_TYPE")=="wayland" || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")));
#endif
}
class Desktop final : public Capture {
    Connection conn;
    Display screen;
    X11Screen reader;
    qint64 nextCheck=0;
    static ::Display *opened(::Display *display,const Display &screen) {
        if (display) return display;
        qCWarning(lcCapture).noquote()<<"Cannot open the X display"<<QString::fromLocal8Bit(qgetenv("DISPLAY"))<<"to capture"<<screen.id;
        throw std::runtime_error("Cannot open the X display.");
    }
public:
    explicit Desktop(Display d):screen(std::move(d)),reader(opened(conn.display,screen)) {}
    bool acquire(int timeout) override {
        const auto now=micros();
        if (now>=nextCheck || screen.virtualScreen) {
            const auto list=conn.monitors(!screen.virtualScreen);
            // Someone may arrange the monitors. The same one goes on elsewhere.
            if (!screen.virtualScreen) for (const auto &d:list)
                if (d.id==screen.id && d.bounds.size()==screen.bounds.size()) screen.bounds=d.bounds;
            // What the X server shows now, for the log.
            const auto stopped=[&]{
                return QString("Stopped capturing %1 at %2x%3+%4+%5: %6. Monitors now: %7.").arg(screen.id).arg(screen.bounds.width())
                    .arg(screen.bounds.height()).arg(screen.bounds.x()).arg(screen.bounds.y());
            };
            if (std::none_of(list.begin(),list.end(),[this](const Display &d){return d.id==screen.id && d.bounds==screen.bounds;})) {
                QStringList found;
                for (const auto &d:list) found<<QString("%1 %2x%3+%4+%5").arg(d.id).arg(d.bounds.width()).arg(d.bounds.height())
                    .arg(d.bounds.x()).arg(d.bounds.y());
                qCWarning(lcCapture).noquote()<<stopped().arg("it changed or is gone",found.isEmpty()?QString("none"):found.join(", "));
                throw std::runtime_error("Display configuration changed. Create a new invitation.");
            }
            if (screen.virtualScreen && std::any_of(list.begin(),list.end(),[this](const Display &d){
                return d.id!=screen.id && d.bounds.intersects(screen.bounds);
            })) {
                QStringList found;
                for (const auto &d:list) if (d.id!=screen.id && d.bounds.intersects(screen.bounds)) found<<d.id;
                qCWarning(lcCapture).noquote()<<stopped().arg("another monitor overlaps it",found.join(", "));
                throw std::runtime_error("The virtual screen is no longer separate.");
            }
            nextCheck=now+250000;
        }
        return reader.read(screen.bounds,timeout);
    }
    QImage pixels() override {return reader.picture();}
    bool nativeDamage() const override {return true;}
    std::span<const weave::Box> damage() const override {return reader.changes();}
    void release() override {}
};
KeySym symbol(int key) {
    if (key&keypadFlag) {
        key&=~keypadFlag;
        if (key>=Qt::Key_0 && key<=Qt::Key_9) return XK_KP_0+key-Qt::Key_0;
        switch (key) {
            case '+':return XK_KP_Add; case '-':return XK_KP_Subtract;
            case '*':return XK_KP_Multiply; case '/':return XK_KP_Divide;
            case '.':case ',':return XK_KP_Decimal; case '=':return XK_KP_Equal;
            case Qt::Key_Return:case Qt::Key_Enter:return XK_KP_Enter;
        }
    }
    if (key>=Qt::Key_F1 && key<=Qt::Key_F24) return XK_F1+(key-Qt::Key_F1);
    if (key>=Qt::Key_A && key<=Qt::Key_Z) return XK_a+key-Qt::Key_A;
    if (key>=32 && key<=126) return key;
    switch (key) {
        case Qt::Key_Control:return XK_Control_L;
        case Qt::Key_Meta:return XK_Super_L;
        case Qt::Key_Alt:return XK_Alt_L;
        case Qt::Key_Shift:return XK_Shift_L;
        case Qt::Key_Return:return XK_Return;
        case Qt::Key_Enter:return XK_KP_Enter;
        case Qt::Key_Insert:return XK_Insert;
        case Qt::Key_AltGr:return XK_ISO_Level3_Shift;
        case Qt::Key_NumLock:return XK_Num_Lock;
        case Qt::Key_ScrollLock:return XK_Scroll_Lock;
        case Qt::Key_CapsLock:return XK_Caps_Lock;
        case Qt::Key_Print:return XK_Print;
        case Qt::Key_Pause:return XK_Pause;
        case Qt::Key_Menu:return XK_Menu;
        case Qt::Key_Escape:return XK_Escape;
        case Qt::Key_Delete:return XK_Delete;
        case Qt::Key_Backspace:return XK_BackSpace;
        case Qt::Key_Tab:case Qt::Key_Backtab:return XK_Tab;
        case Qt::Key_Home:return XK_Home;
        case Qt::Key_End:return XK_End;
        case Qt::Key_PageUp:return XK_Page_Up;
        case Qt::Key_PageDown:return XK_Page_Down;
        case Qt::Key_Left:return XK_Left;
        case Qt::Key_Right:return XK_Right;
        case Qt::Key_Up:return XK_Up;
        case Qt::Key_Down:return XK_Down;
        default:return NoSymbol;
    }
}
thread_local Connection input;
// SharedInput serializes injection across the participants' X connections.
QSet<int> buttons,keys;
}
bool waylandDesktop() {return wayland();} // See coverparts.h.
QVector<Display> displays() {
    if (Kernel::serving()) return Kernel::displays();
    if (wayland()) return {{"portal","Wayland screen picker",{0,0,1920,1080},{1920,1080},true}};
    if (!x11()) return {};
    // Hosts ask twice each second. A new connection every time takes the X
    // server and this computer longer than the answer.
    static std::mutex guard;
    // Never closed, as that is not safe while the app ends.
    static auto &one=*new Connection;
    std::lock_guard lock(guard);
    return one.monitors();
}
void wakeDisplays() {
    if (Kernel::serving()) {Kernel::wake(2500);return;}
    if (auto *x=openX11()) {XResetScreenSaver(x);XCloseDisplay(x);}
}
VirtualScreen createVirtualScreen(const CancelScreen &cancelled) {
    if (cancelled->load()) return {};
    if (Kernel::serving()) return VirtualScreen::failed("Sign in to a desktop that supports virtual screens.");
#ifndef FLUX_X11_ONLY
    if (wayland()) {
        if (!portalVirtualAvailable())
            return VirtualScreen::failed("This Wayland desktop does not offer virtual monitors through its screen picker.");
        // The capture asks the desktop for it. Each has a place of its own, so
        // that the pointer shows on the right one.
        static std::atomic<int> made{0};
        const int x=100000*(1+made++%1000);
        return {{"virtual-portal-"+QUuid::createUuid().toString(QUuid::Id128),"Virtual screen",{x,0,1920,1080},{1920,1080},true},cancelled,{}};
    }
#endif
    if (!x11()) return VirtualScreen::failed("Sign in to a desktop that supports virtual screens.");
    static std::mutex first;
    static std::weak_ptr<RandrDesk> known;
    std::lock_guard lock(first);
    auto desk=known.lock();
    if (!desk) {
        desk=std::make_shared<RandrDesk>();
        if (const auto error=desk->open();!error.isEmpty()) return VirtualScreen::failed(error);
        known=desk;
    }
    return RandrDesk::add(desk,cancelled);
}
bool requestPermissions(bool control,QString &why) {
    if (Kernel::serving()) return true;
#ifndef FLUX_X11_ONLY
    if (wayland()) {
        if (!control) return true;
        usePortal();
        // Nobody waits for a portal that takes its time after signing in. The visit asks it again.
        if (PortalDesk::canUseIfTold().value_or(true)) return true;
        why="This Wayland desktop lets others watch its screen, but not use it. Choose view only, or sign in to GNOME, KDE Plasma or an X11 session.";
        return false;
    }
#endif
    if (!x11()) {
#ifdef FLUX_X11_ONLY
        why="This build requires X11 to share a screen. You can still join as a viewer.";
#else
        why="Sign in to a desktop to share its screen. You can still join as a viewer.";
#endif
        return false;
    }
    if (control && !Connection().input()) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) qCWarning(lcInput)<<"The X server has no XTEST extension, so remote input is off.";
        why="XTEST is unavailable. Choose view only.";return false;
    }
    return true;
}
std::unique_ptr<Capture> capture(const Display &d,int,Sound) {
    if (Kernel::serving()) return Kernel::capture(d);
#ifndef FLUX_X11_ONLY
    if (d.portal && wayland()) return portalCapture(d);
#endif
    if (d.portal || !x11()) throw std::runtime_error("Display session changed. Start a new share.");
    return std::make_unique<Desktop>(d);
}
PointerShape pointerShape(quint64 known) {
#ifndef FLUX_X11_ONLY
    if (wayland()) return PortalDesk::pointer().shape;
#endif
    return x11()?x11Pointer(input.display,known):PointerShape{};
}
PointerState pointerState() {return PointerState::Shown;}
QPoint cursorPosition() {
#ifndef FLUX_X11_ONLY
    if (wayland()) return PortalDesk::pointer().at;
#endif
    if (!x11()) return {-1,-1};
    Window root,child;int x,y,wx,wy;unsigned mask;
    if (!input.display || !XQueryPointer(input.display,input.root,&root,&child,&x,&y,&wx,&wy,&mask)) return {-1,-1};
    return {x,y};
}
int nativeKey(int value) {
    if (Kernel::serving()) return Kernel::nativeKey(value);
#ifndef FLUX_X11_ONLY
    if (wayland()) {usePortal();return PortalDesk::keyId(value);}
#endif
    const auto sym=symbol(value);
    const int key=input.display && sym?XKeysymToKeycode(input.display,sym):0;
    return key?key:-1;
}
// The character a key makes now, with the group and locks of this moment.
std::optional<char32_t> keyMakes(int code,bool shift) {
    if (Kernel::serving()) return Kernel::keyMakes(code,shift);
#ifndef FLUX_X11_ONLY
    if (wayland()) {usePortal();return portalMakes(PortalDesk::board(),code,shift);}
#endif
    const int key=nativeKey(code);
    XkbStateRec state{};
    if (key<0 || XkbGetState(input.display,XkbUseCoreKbd,&state)!=Success) return std::nullopt;
    const bool caps=state.locked_mods&LockMask;
    auto sym=XkbKeycodeToKeysym(input.display,KeyCode(key),state.group,shift);
    if (caps) {
        // Caps Lock turns letters only.
        KeySym small=0,large=0;XConvertCase(sym,&small,&large);
        if (small!=large) sym=sym==small?large:small;
    }
    if ((sym>=0x20 && sym<=0x7e) || (sym>=0xa0 && sym<=0xff)) return char32_t(sym);
    if (sym>=0x01000100 && sym<=0x0110ffff) return char32_t(sym-0x01000000);
    return char32_t(0); // Another script, or an accent that waits.
}
QRect activeWindow() {
    if (!x11() || !input.display) return {};
    // The window may close meanwhile, and Xlib ends the program over that.
    std::lock_guard errors(x11Errors());
    const auto before=XSetErrorHandler([](::Display *,XErrorEvent *){return 0;});
    QRect found;
    Atom type=0;int format=0;unsigned long count=0,rest=0;unsigned char *data=nullptr;
    if (XGetWindowProperty(input.display,input.root,XInternAtom(input.display,"_NET_ACTIVE_WINDOW",False),0,1,False,XA_WINDOW,
                           &type,&format,&count,&rest,&data)==Success && data) {
        const auto window=count && format==32?*reinterpret_cast<Window *>(data):0;
        XFree(data);
        XWindowAttributes a{};
        Window child=0;
        int x=0,y=0;
        if (window && XGetWindowAttributes(input.display,window,&a) && XTranslateCoordinates(input.display,window,input.root,0,0,&x,&y,&child))
            found=QRect(x,y,a.width,a.height);
    }
    XSync(input.display,False);
    XSetErrorHandler(before);
    return found;
}
bool terminalInFront() {
    if (!input.display) return false;
    // The window may close meanwhile, and Xlib ends the program over that.
    std::lock_guard errors(x11Errors());
    const auto before=XSetErrorHandler([](::Display *,XErrorEvent *){return 0;});
    static const char *const names[]{"terminal","konsole","xterm","alacritty","kitty","ghostty","wezterm","terminator","tilix","rxvt","ptyxis","kgx","foot","rio"};
    bool found=false;
    Atom type=0;int format=0;unsigned long count=0,rest=0;unsigned char *data=nullptr;
    if (XGetWindowProperty(input.display,input.root,XInternAtom(input.display,"_NET_ACTIVE_WINDOW",False),0,1,False,XA_WINDOW,
                           &type,&format,&count,&rest,&data)==Success && data) {
        const auto window=count && format==32?*reinterpret_cast<Window *>(data):0;
        XFree(data);
        XClassHint hint{};
        if (window && XGetClassHint(input.display,window,&hint)) {
            const auto name=QByteArray(hint.res_class).toLower();
            found=std::any_of(std::begin(names),std::end(names),[&](const char *n){return qstrlen(n)>4?name.contains(n):name==n;});
            if (hint.res_name) XFree(hint.res_name);
            if (hint.res_class) XFree(hint.res_class);
        }
    }
    XSync(input.display,False);
    XSetErrorHandler(before);
    return found;
}
std::optional<bool> textSelected() {return std::nullopt;}
std::optional<bool> editingText() {return std::nullopt;}
bool textSupported() {
#ifndef FLUX_X11_ONLY
    if (wayland()) {usePortal();return PortalDesk::canUse();}
#endif
    return Kernel::serving() || (x11() && textReady(input.display));
}
bool penSupported() {return x11() && tabletReady();}
void keepPen() {
    if (Kernel::serving()) return;
    settleText(input.display,false);settleTablet(false);
}
void releaseInput() {
    if (Kernel::serving()) return Kernel::releaseInput();
#ifndef FLUX_X11_ONLY
    if (wayland()) return PortalDesk::release();
#endif
    settleTablet(true);
    if (!input.display) return;
    settleText(input.display,true);
    for (int k:std::as_const(keys)) XTestFakeKeyEvent(input.display,k,False,0);
    for (int b:std::as_const(buttons)) XTestFakeButtonEvent(input.display,b,False,0);
    keys.clear();buttons.clear();XFlush(input.display);
}
void inject(const Display &d,Input e) {
    if (Kernel::serving()) return Kernel::inject(d,e);
#ifndef FLUX_X11_ONLY
    if (wayland()) return PortalDesk::inject(d,e);
#endif
    if (d.portal || !x11() || e.action==Action::WindowsSecurity) return;
    auto *x=input.display;
    if (!x) return;
    if (e.action==Action::Release) return releaseInput();
    if (e.action==Action::Text) return typeText(x,e.code);
    if (e.action==Action::Locks) {
        for (const auto &[bit,mask]:{std::pair{int(CapsLock),unsigned(LockMask)},{int(NumLock),XkbKeysymToModifiers(x,XK_Num_Lock)}})
            if (e.code>>8&bit) XkbLockModifiers(x,XkbUseCoreKbd,mask,e.code&bit?mask:0);
        XFlush(x);
        return;
    }
    if (e.action==Action::Pen) {
        // The tablet spans the whole X screen, which virtual screens can widen.
        XWindowAttributes root{};
        if (!XGetWindowAttributes(x,input.root,&root)) return;
        return moveTablet(spotOn(d.bounds,e.x,e.y),{root.width,root.height},e.pen);
    }
    if (e.action==Action::KeyDown || e.action==Action::KeyUp) {
        const bool down=e.action==Action::KeyDown;
        // A key goes up as it went down, also when the layout changed meanwhile.
        static QHash<int,int> pressed;
        const auto sym=symbol(e.code);
        int key=down?0:pressed.take(e.code);
        if (!key && sym) key=XKeysymToKeycode(x,sym);
        if (!key) return;
        if (down) pressed.insert(e.code,key);
        if (down) keys.insert(key);else if (!keys.remove(key)) return;
        XTestFakeKeyEvent(x,key,down,0);
    } else {
        const auto at=spotOn(d.bounds,e.x,e.y);
        if (!e.free) XTestFakeMotionEvent(x,DefaultScreen(x),at.x(),at.y(),0);
        else if (e.action==Action::Move) XTestFakeRelativeMotionEvent(x,e.distance().x(),e.distance().y(),0);
        if ((e.action==Action::Scroll || e.action==Action::Pan) && e.code) {
            // X11 knows whole notches only. A trackpad sends many small turns, which add up to them.
            static int rest[2]{};
            int &sum=rest[e.action==Action::Pan];
            if ((sum<0)!=(e.code<0)) sum=0;
            sum+=qBound(-2400,e.code,2400);
            const int button=(e.action==Action::Pan?6:4)+(e.code<0),notches=qAbs(sum)/120;
            sum%=120;
            for (int n=0;n<notches;++n) {
                XTestFakeButtonEvent(x,button,True,0);XTestFakeButtonEvent(x,button,False,0);
            }
        }
        if ((e.action==Action::Down || e.action==Action::Up) && e.code>=1 && e.code<=mouseButtons) {
            // Four to seven are the wheel.
            int button=e.code==1?1:e.code==2?3:e.code==3?2:e.code+4;
            bool down=e.action==Action::Down;
            if (down) buttons.insert(button);else if (!buttons.remove(button)) return;
            XTestFakeButtonEvent(x,button,down,0);
        }
    }
    XFlush(x);
}
}
