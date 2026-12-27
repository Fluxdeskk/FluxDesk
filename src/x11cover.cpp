// The cover on X11. The server takes each device of the people here from the
// pointer and keyboard that everyone shares and gives its events to nobody but
// us. When this connection ends, for whatever reason, it gives them back.
#include "coverparts.h"
#include "evdevhold.h"
#include "log.h"
#include "x11.h"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QSet>
#include <algorithm>
#include <dlfcn.h>
#include <fcntl.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/XInput2.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>

namespace flux {
namespace {
// Optional, like the other extensions of X11 that not every system has.
struct Input2 {
    decltype(&XIQueryVersion) version=nullptr;
    decltype(&XIQueryDevice) devices=nullptr;
    decltype(&XIFreeDeviceInfo) free=nullptr;
    decltype(&XIGrabDevice) grab=nullptr;
    decltype(&XIUngrabDevice) ungrab=nullptr;
    decltype(&XISelectEvents) select=nullptr;
    decltype(&XIGetProperty) property=nullptr;
    bool ready=false;
    Input2() {
        auto *library=dlopen("libXi.so.6",RTLD_NOW|RTLD_LOCAL);
        if (!library) return;
        const auto find=[library](const char *name,auto &to){to=reinterpret_cast<std::remove_reference_t<decltype(to)>>(dlsym(library,name));return to!=nullptr;};
        ready=find("XIQueryVersion",version) && find("XIQueryDevice",devices) && find("XIFreeDeviceInfo",free) &&
              find("XIGrabDevice",grab) && find("XIUngrabDevice",ungrab) && find("XISelectEvents",select) &&
              find("XIGetProperty",property);
    }
};
const Input2 &input2() {static const Input2 one;return one;}
// Xlib ends the program over a refused request, unless someone listens.
struct Quiet {
    std::lock_guard<std::recursive_mutex> alone{x11Errors()};
    ::Display *display;
    int (*before)(::Display *,XErrorEvent *);
    static inline thread_local bool refused=false;
    explicit Quiet(::Display *x):display(x) {
        XSync(x,False);refused=false;
        before=XSetErrorHandler([](::Display *,XErrorEvent *){refused=true;return 0;});
    }
    bool well() {XSync(display,False);return !refused;}
    ~Quiet() {XSync(display,False);XSetErrorHandler(before);}
};
class X11Hold final : public Hold {
    ::Display *x=openX11();
    Window root=x?DefaultRootWindow(x):0;
    int opcode=0;
    QSet<int> held,failed;
    bool changed=false;
    KeyCode escapeKey=0;
    bool extension() {
        int event,error,major=2,minor=0;
        return x && input2().ready && XQueryExtension(x,"XInputExtension",&opcode,&event,&error) && input2().version(x,&major,&minor)==Success && major>=2;
    }
    // Everything but what this and other programs move the pointer with. The
    // buttons of the computer itself stay with the people in front of it. One
    // that another program holds floats beside the others, and is no less a way in.
    // A keyboard can have any name, so the place that the kernel has it in counts.
    bool person(const XIDeviceInfo &d) const {
        if ((d.use!=XISlavePointer && d.use!=XISlaveKeyboard && d.use!=XIFloatingSlave) || !d.enabled) return false;
        const QByteArray name(d.name?d.name:"");
        const auto event=eventOf(d.deviceid);
        if (event.isEmpty()) return !name.contains("XTEST"); // The server's own have no place.
        const auto place=placeOf(event);
        const bool plugged=place.contains("/usb") || place.contains("/uhid") || place.contains("/bluetooth/") || place.contains("/serio");
        for (const auto *button:{"Power Button","Sleep Button","Lid Switch","Video Bus"}) if (name==button && !plugged) return false;
        return !ofViewers(event,name.constData());
    }
    // Its file in /dev/input, if it has one.
    QString eventOf(int id) const {
        Atom type=0;
        int format=0;
        unsigned long count=0,more=0;
        unsigned char *value=nullptr;
        if (input2().property(x,id,XInternAtom(x,"Device Node",False),0,64,False,XA_STRING,&type,&format,&count,&more,&value)!=Success || !value) return {};
        const auto name=type==XA_STRING && format==8?QFileInfo(QFile::decodeName(QByteArray(reinterpret_cast<const char *>(value),qsizetype(count)))).fileName():QString();
        XFree(value);
        return name;
    }
    // The desktop never hears that what is down now goes up. A key that stays
    // down for it, such as Ctrl, would change what every click of the viewer does.
    void letGo() {
        char keys[32];
        XQueryKeymap(x,keys);
        for (int key=8;key<256;++key) if (keys[key/8]>>(key%8)&1) XTestFakeKeyEvent(x,unsigned(key),False,CurrentTime);
        Window a,b;int i,j,k,l;unsigned mask=0;
        XQueryPointer(x,root,&a,&b,&i,&j,&k,&l,&mask);
        for (const auto &[button,bit]:{std::pair{1u,Button1Mask},{2u,Button2Mask},{3u,Button3Mask}}) if (mask&unsigned(bit)) XTestFakeButtonEvent(x,button,False,CurrentTime);
        XFlush(x);
    }
    bool take() {
        Quiet quiet(x);
        int count=0;
        auto *list=input2().devices(x,XIAllDevices,&count);
        bool all=true;
        for (int i=0;list && i<count;++i) {
            const auto &d=list[i];
            if (held.contains(d.deviceid) || !person(d)) continue;
            unsigned char bits[XIMaskLen(XI_LASTEVENT)]{};
            XIEventMask mask{d.deviceid,sizeof bits,bits};
            for (const int e:{XI_KeyPress,XI_KeyRelease,XI_ButtonPress,XI_ButtonRelease,XI_Motion}) XISetMask(bits,e);
            const int result=input2().grab(x,d.deviceid,root,CurrentTime,None,XIGrabModeAsync,XIGrabModeAsync,False,&mask);
            if (result==XIGrabSuccess) {held.insert(d.deviceid);failed.remove(d.deviceid);continue;}
            // It may have gone meanwhile.
            all=false;
            if (!failed.contains(d.deviceid)) {
                failed.insert(d.deviceid);
                qCWarning(lcInput).noquote()<<"The X server does not let go of"<<d.name<<"(result"<<result<<").";
            }
        }
        if (list) input2().free(list);
        return all;
    }
public:
    ~X11Hold() override {
        if (!x) return;
        // Closing the connection would do it as well.
        {
            Quiet quiet(x);
            for (const int id:std::as_const(held)) input2().ungrab(x,id,CurrentTime);
        }
        XCloseDisplay(x);
    }
    static bool possible(QString *why) {
        X11Hold one;
        if (one.extension()) return true;
        if (why) *why="the X server has no XInput 2.";
        return false;
    }
    bool pressed() override {
        if (!x) return false;
        char keys[32];
        XQueryKeymap(x,keys);
        Window a,b;int i,j,k,l;unsigned mask=0;
        XQueryPointer(x,root,&a,&b,&i,&j,&k,&l,&mask);
        return std::any_of(std::begin(keys),std::end(keys),[](char c){return c!=0;}) || (mask&(Button1Mask|Button2Mask|Button3Mask));
    }
    bool begin(QString *why) override {
        if (!extension()) {if (why) *why="the X server has no XInput 2.";return false;}
        escapeKey=XKeysymToKeycode(x,XK_Escape);
        unsigned char bits[XIMaskLen(XI_LASTEVENT)]{};
        XIEventMask mask{XIAllDevices,sizeof bits,bits};
        XISetMask(bits,XI_HierarchyChanged);
        input2().select(x,root,&mask,1);
        // Another program can have one for a moment, such as a menu that is open.
        for (int i=0;i<25;++i) {
            if (take()) {letGo();return true;}
            usleep(40000);
        }
        if (why) *why="another program keeps one of the devices for itself.";
        return false;
    }
    bool step() override {
        while (XPending(x)) {
            XEvent event;
            XNextEvent(x,&event);
            auto &cookie=event.xcookie;
            if (cookie.type!=GenericEvent || cookie.extension!=opcode || !XGetEventData(x,&cookie)) continue;
            if (cookie.evtype==XI_HierarchyChanged) {
                const auto *h=static_cast<const XIHierarchyEvent *>(cookie.data);
                for (int i=0;i<h->num_info;++i) if (h->info[i].flags&(XISlaveRemoved|XIDeviceDisabled)) held.remove(h->info[i].deviceid);
                changed=true;
            } else if (cookie.evtype==XI_KeyPress || cookie.evtype==XI_KeyRelease || cookie.evtype==XI_ButtonPress) {
                const auto *d=static_cast<const XIDeviceEvent *>(cookie.data);
                const bool key=cookie.evtype!=XI_ButtonPress;
                if (cookie.evtype!=XI_KeyRelease && !(d->flags&XIKeyRepeat)) touched=micros();
                if (key && d->detail==escapeKey) {
                    if (cookie.evtype==XI_KeyRelease) escape=0;
                    else if (!escape) escape=micros();
                }
            }
            XFreeEventData(x,&cookie);
        }
        // A new one works for a moment. One that cannot be taken stays a way in.
        if (!changed) return true;
        changed=false;
        for (int i=0;i<10;++i) {if (take()) return true;usleep(30000);}
        return false;
    }
};
// Some graphics drivers take a table and ignore it. The kernel knows which.
bool everyMonitorHasTables(QString *why) {
    bool all=true;
    for (int n=0;n<8;++n) {
        const auto path="/dev/dri/card"+QByteArray::number(n);
        const int fd=::open(path.constData(),O_RDWR|O_CLOEXEC);
        if (fd<0) continue;
        drm_mode_card_res res{};
        std::vector<quint32> crtcs(64),connectors(64),encoders(64),fbs(256);
        if (!::ioctl(fd,DRM_IOCTL_MODE_GETRESOURCES,&res) && res.count_crtcs) {
            crtcs.resize(res.count_crtcs);
            res=drm_mode_card_res{};
            res.crtc_id_ptr=quint64(reinterpret_cast<uintptr_t>(crtcs.data()));res.count_crtcs=quint32(crtcs.size());
            if (!::ioctl(fd,DRM_IOCTL_MODE_GETRESOURCES,&res)) for (const auto id:crtcs) {
                drm_mode_crtc crtc{};
                crtc.crtc_id=id;
                if (::ioctl(fd,DRM_IOCTL_MODE_GETCRTC,&crtc) || !crtc.mode_valid || crtc.gamma_size) continue;
                all=false;
                if (why) *why=QString("the graphics driver of %1 cannot darken a monitor.").arg(QString::fromLatin1(path));
            }
        }
        ::close(fd);
    }
    return all;
}
struct Tables {
    ::Display *x=openX11();
    Window root=x?DefaultRootWindow(x):0;
    XRRScreenResources *res=nullptr;
    explicit Tables() {
        int major=0,minor=0;
        if (x && XRRQueryVersion(x,&major,&minor) && (major>1 || minor>=2)) res=XRRGetScreenResourcesCurrent(x,root);
    }
    ~Tables() {
        if (res) XRRFreeScreenResources(res);
        if (x) XCloseDisplay(x);
    }
    void again() {
        if (res) XRRFreeScreenResources(res);
        res=XRRGetScreenResourcesCurrent(x,root);
    }
    // The CRTCs that show something now.
    std::vector<RRCrtc> on() const {
        std::vector<RRCrtc> list;
        for (int i=0;res && i<res->ncrtc;++i) if (auto *info=XRRGetCrtcInfo(x,res,res->crtcs[i])) {
            if (info->mode!=None) list.push_back(res->crtcs[i]);
            XRRFreeCrtcInfo(info);
        }
        return list;
    }
    // Red, green and blue after each other.
    QByteArray read(RRCrtc crtc) const {
        const int size=XRRGetCrtcGammaSize(x,crtc);
        if (size<2 || size>65536) return {};
        auto *gamma=XRRGetCrtcGamma(x,crtc);
        if (!gamma) return {};
        QByteArray all;
        for (const auto *part:{gamma->red,gamma->green,gamma->blue}) all.append(reinterpret_cast<const char *>(part),gamma->size*2);
        XRRFreeGamma(gamma);
        return all;
    }
    bool write(RRCrtc crtc,const QByteArray &all) const {
        const int size=XRRGetCrtcGammaSize(x,crtc);
        if (size<2 || all.size()!=size*6) return false;
        auto *gamma=XRRAllocGamma(size);
        if (!gamma) return false;
        auto *from=all.constData();
        for (auto *part:{gamma->red,gamma->green,gamma->blue}) {memcpy(part,from,size_t(size)*2);from+=size*2;}
        XRRSetCrtcGamma(x,crtc,gamma);
        XRRFreeGamma(gamma);
        return true;
    }
};
bool black(const QByteArray &table) {return std::all_of(table.begin(),table.end(),[](char c){return !c;});}
// What a monitor shows without a table of its own.
QByteArray straight(qsizetype bytes) {
    QByteArray table(bytes,'\0');
    auto *to=reinterpret_cast<quint16 *>(table.data());
    const int size=int(bytes/6);
    for (int part=0;part<3;++part) for (int i=0;i<size;++i) *to++=quint16(i*65535/qMax(1,size-1));
    return table;
}
class X11Shade final : public Shade {
    Tables t;
    QHash<quint64,QByteArray> was;
    bool peeking=false;
    QList<qint64> undone; // When another program made them bright.
    bool told=false;
    qint64 looked=0,moved=0,failing=0;
    // Darkens what is bright, whatever else it says.
    bool cover() {
        Quiet quiet(t.x);
        bool well=true,fought=false;
        for (const auto crtc:t.on()) {
            const auto now=t.read(crtc);
            if (now.isEmpty()) {well=false;continue;}
            // Some servers tell of a black table until someone sets one.
            if (!was.contains(crtc)) was.insert(crtc,black(now)?straight(now.size()):now);
            else if (black(now)) continue;
            else fought=!peeking;
            t.write(crtc,QByteArray(now.size(),'\0'));
            well&=black(t.read(crtc));
        }
        // Desktops set them again after each change of the monitors, also when the
        // viewer adds a screen. But a program for warm colors at night does it
        // again and again, and people here see the screen each time.
        const auto now=micros();
        if (fought && now-moved>2000000) undone.append(now);
        undone.removeIf([now](qint64 at){return now-at>60000000;});
        if (undone.size()<3) return quiet.well() && well;
        if (!std::exchange(told,true)) qCWarning(lcInput)<<"Another program keeps setting the colors of the monitors, such as one that makes them warmer at night.";
        return false;
    }
    bool restore() {
        if (!t.x || was.isEmpty()) return true;
        Quiet quiet(t.x);
        bool all=true;
        for (auto it=was.cbegin();it!=was.cend();++it) {
            t.write(RRCrtc(it.key()),it.value());
            const auto now=t.read(RRCrtc(it.key()));
            all&=now.isEmpty() || !black(now);
        }
        return all;
    }
public:
    ~X11Shade() override {lift();}
    bool lift() override {
        const bool light=restore();
        if (light) was.clear();
        return light;
    }
    static bool possible(QString *why) {
        Tables one;
        const auto on=one.on();
        const bool can=!on.empty() && std::all_of(on.begin(),on.end(),[&](RRCrtc c){return XRRGetCrtcGammaSize(one.x,c)>=2;});
        if (!can && why) *why="the X server has no color tables for its monitors.";
        return can && everyMonitorHasTables(why);
    }
    bool begin(QString *why) override {
        if (!possible(why)) return false;
        XRRSelectInput(t.x,t.root,RRScreenChangeNotifyMask|RRCrtcChangeNotifyMask|RROutputChangeNotifyMask);
        if (cover()) return true;
        if (why) *why="the X server did not take the dark color tables.";
        return false;
    }
    bool step() override {
        const auto now=micros();
        // A monitor that comes on is covered at once, and the others stay so.
        bool news=false;
        while (XPending(t.x)) {XEvent event;XNextEvent(t.x,&event);news=true;}
        if (!news && now-looked<40000) return true;
        looked=now;
        if (news) {moved=now;t.again();}
        // While the monitors change, the server may refuse for a moment.
        bool dark=cover();
        if (dark) failing=0;
        else if (!told) {
            if (!failing) failing=now;
            dark=now-failing<1500000;
        }
        QString why;
        if (!news || everyMonitorHasTables(&why)) return dark;
        qCWarning(lcInput).noquote()<<"A new monitor stays bright:"<<why;
        return false;
    }
    void peek(bool on) override {
        peeking=true;
        if (on) restore();else cover();
        peeking=false;
    }
    QJsonObject before() override {
        QJsonObject tables;
        for (const auto crtc:t.on()) if (const auto now=t.read(crtc);!now.isEmpty() && !black(now)) tables.insert(QString::number(crtc),QString::fromLatin1(now.toBase64()));
        return {{"kind","x11"},{"display",QString::fromLocal8Bit(DisplayString(t.x))},{"tables",tables}};
    }
};
// A window over everything, drawn by us. It is part of what viewers see, too.
class X11Sign final : public Sign {
    ::Display *x=openX11();
    const QString who;
    struct Pane {Window window;QRect place;QSize monitor;};
    std::vector<Pane> panes;
    bool whole=false;
    void clear() {
        for (const auto &p:panes) XDestroyWindow(x,p.window);
        panes.clear();
        XFlush(x);
    }
    std::vector<QRect> monitors() const {
        std::vector<QRect> list;
        int count=0;
        auto *all=XRRGetMonitors(x,DefaultRootWindow(x),True,&count);
        for (int i=0;all && i<count;++i) list.push_back({all[i].x,all[i].y,all[i].width,all[i].height});
        if (all) XRRFreeMonitors(all);
        if (list.empty()) list.push_back({0,0,DisplayWidth(x,DefaultScreen(x)),DisplayHeight(x,DefaultScreen(x))});
        return list;
    }
    // A compositor shows the windows a frame or two later, or fades them in. What
    // it makes of the screen can be read, and the monitors follow a moment later.
    // Something that another program puts in front of them counts as well.
    bool settled(const std::vector<QImage> &wanted) {
        const auto there=[&]{
            Quiet quiet(x);
            for (size_t i=0;i<panes.size();++i) for (const int part:{1,2,4,8,16,24,28,30,31}) {
                const auto &at=panes[i].place;
                const int y=at.height()*part/32;
                auto *row=XGetImage(x,DefaultRootWindow(x),at.x(),at.y()+y,unsigned(at.width()),1,AllPlanes,ZPixmap);
                if (!row) return false;
                const auto *line=reinterpret_cast<const QRgb *>(wanted[i].constScanLine(y));
                bool same=true;
                for (int c=0;same && c<at.width();++c) {
                    const auto now=XGetPixel(row,c,0);
                    for (const int shift:{0,8,16}) same&=std::abs(int(now>>shift&255)-int(line[c]>>shift&255))<24;
                }
                XDestroyImage(row);
                if (!same) return false;
            }
            return true;
        };
        for (int i=0;i<75;++i) {
            if (there()) {usleep(60000);return true;}
            usleep(20000);
        }
        return false;
    }
public:
    explicit X11Sign(QString name):who(std::move(name)) {}
    ~X11Sign() override {if (x) {clear();XCloseDisplay(x);}}
    bool show(bool everything,int countdown) override {
        const int screen=x?DefaultScreen(x):0;
        if (!x || DefaultDepth(x,screen)<24) return false;
        const auto lines=coverLines(who,everything,countdown);
        const bool fresh=panes.empty() || whole!=everything;
        if (fresh) {
            clear();
            whole=everything;
            int event=0,error=0;
            const bool shapes=XShapeQueryExtension(x,&event,&error);
            for (const auto &m:monitors()) {
                const auto size=everything?m.size():coverSign(lines,m.size(),false).size();
                const QRect place(QPoint(everything?m.x():m.x()+(m.width()-size.width())/2,everything?m.y():m.y()+m.height()/40),size);
                XSetWindowAttributes a{};
                a.override_redirect=True;a.background_pixel=BlackPixel(x,screen);a.event_mask=ExposureMask;
                const auto window=XCreateWindow(x,DefaultRootWindow(x),place.x(),place.y(),unsigned(size.width()),unsigned(size.height()),
                    0,CopyFromParent,InputOutput,CopyFromParent,CWOverrideRedirect|CWBackPixel|CWEventMask,&a);
                XStoreName(x,window,"FluxDesk");
                // What the viewer clicks goes to what is behind it.
                if (shapes) XShapeCombineRectangles(x,window,ShapeInput,0,0,nullptr,0,ShapeSet,Unsorted);
                XMapRaised(x,window);
                panes.push_back({window,place,m.size()});
            }
        }
        std::vector<QImage> pictures;
        for (const auto &p:panes) {
            pictures.push_back(coverSign(lines,p.monitor,everything).convertToFormat(QImage::Format_RGB32));
            auto &image=pictures.back();
            auto *picture=XCreateImage(x,DefaultVisual(x,screen),unsigned(DefaultDepth(x,screen)),ZPixmap,0,reinterpret_cast<char *>(image.bits()),
                                       unsigned(image.width()),unsigned(image.height()),32,int(image.bytesPerLine()));
            if (!picture) return false;
            XRaiseWindow(x,p.window);
            XPutImage(x,p.window,DefaultGC(x,screen),picture,0,0,0,0,unsigned(image.width()),unsigned(image.height()));
            picture->data=nullptr; // It belongs to the QImage.
            XDestroyImage(picture);
        }
        XSync(x,False);
        while (XPending(x)) {XEvent event;XNextEvent(x,&event);}
        return !everything || !fresh || settled(pictures);
    }
    void hide() override {if (x) {clear();XSync(x,False);}}
};
}
bool x11HoldPossible(QString *why) {return X11Hold::possible(why);}
bool x11ShadePossible(QString *why) {return X11Shade::possible(why);}
std::unique_ptr<Hold> x11Hold() {return std::make_unique<X11Hold>();}
std::unique_ptr<Shade> x11Shade() {return std::make_unique<X11Shade>();}
std::unique_ptr<Sign> x11Sign(const QString &who) {return std::make_unique<X11Sign>(who);}
bool x11PutBack(const QJsonObject &before) {
    // It may be another server than the one of this program.
    qputenv("DISPLAY",before.value("display").toString().toLocal8Bit());
    Tables t;
    if (!t.x || !t.res) return false;
    Quiet quiet(t.x);
    const auto tables=before.value("tables").toObject();
    // Also those of monitors that came later, or are off now.
    for (int i=0;i<t.res->ncrtc;++i) {
        const auto crtc=t.res->crtcs[i];
        const auto now=t.read(crtc);
        if (now.isEmpty() || !black(now)) continue; // Somebody has set it since.
        const auto was=QByteArray::fromBase64(tables.value(QString::number(crtc)).toString().toLatin1());
        t.write(crtc,was.size()==now.size() && !black(was)?was:straight(now.size()));
    }
    return quiet.well();
}
}
