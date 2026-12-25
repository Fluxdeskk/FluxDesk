#include "x11watch.h"
#include "x11.h"
#include "log.h"
#include "pointershape.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <dlfcn.h>
#include <poll.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace flux {
namespace {
// Two libraries that nearly every desktop has, but which nothing should depend
// on. The declarations are those of Xdamage.h and Xfixes.h.
using Region=XID;
using Damage=XID;
struct CursorImage {
    short x,y;
    unsigned short width,height,xhot,yhot;
    unsigned long serial;
    unsigned long *pixels;
    Atom atom;
    const char *name;
};
struct Extras {
    Bool (*fixes)(::Display *,int *,int *)=nullptr;
    Status (*fixesVersion)(::Display *,int *,int *)=nullptr;
    CursorImage *(*cursor)(::Display *)=nullptr;
    void (*selectCursor)(::Display *,Window,unsigned long)=nullptr;
    Region (*newRegion)(::Display *,XRectangle *,int)=nullptr;
    void (*freeRegion)(::Display *,Region)=nullptr;
    XRectangle *(*fetch)(::Display *,Region,int *)=nullptr;
    Bool (*damage)(::Display *,int *,int *)=nullptr;
    Status (*damageVersion)(::Display *,int *,int *)=nullptr;
    Damage (*watch)(::Display *,Drawable,int)=nullptr;
    void (*unwatch)(::Display *,Damage)=nullptr;
    void (*subtract)(::Display *,Damage,Region,Region)=nullptr;
    bool pointer() const {return fixes && fixesVersion && cursor && selectCursor;}
    bool changes() const {return fixes && fixesVersion && newRegion && freeRegion && fetch && damage && damageVersion && watch && unwatch && subtract;}
    Extras() {
        const auto load=[](const char *name){return dlopen(name,RTLD_LAZY|RTLD_LOCAL);};
        const auto find=[](void *from,const char *name,auto &to){if (from) to=reinterpret_cast<std::remove_reference_t<decltype(to)>>(dlsym(from,name));};
        auto *f=load("libXfixes.so.3"),*d=load("libXdamage.so.1");
        find(f,"XFixesQueryExtension",fixes);find(f,"XFixesQueryVersion",fixesVersion);
        find(f,"XFixesGetCursorImage",cursor);find(f,"XFixesSelectCursorInput",selectCursor);
        find(f,"XFixesCreateRegion",newRegion);find(f,"XFixesDestroyRegion",freeRegion);find(f,"XFixesFetchRegion",fetch);
        find(d,"XDamageQueryExtension",damage);find(d,"XDamageQueryVersion",damageVersion);
        find(d,"XDamageCreate",watch);find(d,"XDamageDestroy",unwatch);find(d,"XDamageSubtract",subtract);
    }
};
const Extras &extras() {static const Extras one;return one;}
constexpr int whenAny=3;                    // XDamageReportNonEmpty
constexpr unsigned long whenShape=1;        // XFixesDisplayCursorNotifyMask
// Xlib ends the program over a refused request, unless someone listens.
thread_local bool refused=false;
struct Listening {
    std::lock_guard<std::recursive_mutex> alone{x11Errors()};
    int (*before)(::Display *,XErrorEvent *);
    ::Display *display;
    explicit Listening(::Display *x) : display(x) {XSync(x,False);refused=false;before=XSetErrorHandler([](::Display *,XErrorEvent *){refused=true;return 0;});}
    bool well() {XSync(display,False);return !refused;}
    ~Listening() {XSync(display,False);XSetErrorHandler(before);}
};
// One picture of an area, in memory that the server can write to if possible.
struct Frame {
    ::Display *display;
    XImage *image=nullptr;
    XShmSegmentInfo memory{};
    bool shared=false;
    QSize size;
    Frame(::Display *x,QSize s,bool share) : display(x),size(s) {
        auto *visual=DefaultVisual(x,DefaultScreen(x));
        const auto depth=unsigned(DefaultDepth(x,DefaultScreen(x)));
        if (share && (image=XShmCreateImage(x,visual,depth,ZPixmap,nullptr,&memory,unsigned(s.width()),unsigned(s.height())))) {
            memory.shmid=shmget(IPC_PRIVATE,std::size_t(image->bytes_per_line)*std::size_t(s.height()),IPC_CREAT|0600);
            if (memory.shmid>=0) {
                memory.shmaddr=static_cast<char *>(shmat(memory.shmid,nullptr,0));
                memory.readOnly=False;
                if (memory.shmaddr!=reinterpret_cast<char *>(-1)) {
                    // A server on another computer refuses.
                    Listening listening(x);
                    shared=XShmAttach(x,&memory) && listening.well();
                    if (!shared) shmdt(memory.shmaddr);
                }
                shmctl(memory.shmid,IPC_RMID,nullptr);  // Gone with its last user.
            }
            if (shared) image->data=memory.shmaddr;
            else {image->data=nullptr;XDestroyImage(image);image=nullptr;}
        }
    }
    ~Frame() {
        if (shared) {XShmDetach(display,&memory);XSync(display,False);}
        if (image) {if (shared) image->data=nullptr;XDestroyImage(image);}
        if (shared) shmdt(memory.shmaddr);
    }
    Frame(const Frame &)=delete;
    Frame &operator=(const Frame &)=delete;
    // Reads these lines of the area.
    bool read(Window root,QPoint corner,int first,int lines) {
        if (shared) {
            // The offset in the shared memory follows from where the data is.
            XImage part=*image;
            part.height=lines;part.data=image->data+std::ptrdiff_t(first)*image->bytes_per_line;
            return XShmGetImage(display,root,&part,corner.x(),corner.y()+first,AllPlanes);
        }
        if (!image) image=XGetImage(display,root,corner.x(),corner.y(),unsigned(size.width()),unsigned(size.height()),AllPlanes,ZPixmap);
        else return XGetSubImage(display,root,corner.x(),corner.y()+first,unsigned(size.width()),unsigned(lines),AllPlanes,ZPixmap,image,0,first);
        return image;
    }
    bool usual() const {
        return image && image->bits_per_pixel==32 && image->byte_order==LSBFirst && image->red_mask==0xff0000 &&
               image->green_mask==0xff00 && image->blue_mask==0xff;
    }
    const char *line(int y) const {return image->data+std::ptrdiff_t(y)*image->bytes_per_line;}
};
}
struct X11Screen::State {
    ::Display *display;
    Window root;
    bool mayShare;
    std::unique_ptr<Frame> frame,other;     // As read last, and to compare with.
    QRect area;
    Damage damage=0;
    Region region=0;
    int damageEvent=0;
    qint64 checkedAt=0;                     // When all of it was last compared.
    int missed=0;                           // Changes the server kept to itself.
    bool blind=false;                       // It does so all the time.
    State(::Display *x,bool listen) : display(x),root(DefaultRootWindow(x)),mayShare(XShmQueryExtension(x)) {
        const auto &e=extras();
        int event,error,major=5,minor=0;
        if (!listen || !e.changes() || !e.fixes(x,&event,&error) || !e.damage(x,&damageEvent,&error)) return;
        e.fixesVersion(x,&major,&minor);major=1;minor=1;e.damageVersion(x,&major,&minor);
        Listening listening(x);
        damage=e.watch(x,root,whenAny);region=e.newRegion(x,nullptr,0);
        if (!listening.well()) damage=0;
    }
    ~State() {
        if (region) extras().freeRegion(display,region);
        if (damage) extras().unwatch(display,damage);
    }
    // Something changed somewhere since the last time, or does within that time.
    bool wake(int ms) {
        const auto until=micros()+qint64(ms)*1000;
        for (;;) {
            bool any=false;
            while (XPending(display)) {
                XEvent event;
                XNextEvent(display,&event);
                any|=event.type==damageEvent;
            }
            if (any) return true;
            const auto left=until-micros();
            if (left<=0) return false;
            pollfd wait{ConnectionNumber(display),POLLIN,0};
            poll(&wait,1,int(left/1000+1));
        }
    }
    void collect(std::vector<weave::Box> &to) {
        const auto &e=extras();
        e.subtract(display,damage,None,region);
        int count=0;
        auto *list=e.fetch(display,region,&count);
        for (int i=0;list && i<count;++i) {
            const auto r=QRect(list[i].x,list[i].y,list[i].width,list[i].height).intersected(area).translated(-area.topLeft());
            if (!r.isEmpty()) to.push_back({r.x(),r.y(),r.width(),r.height()});
        }
        if (list) XFree(list);
        // Many small ones take longer to keep apart than to compare.
        if (to.size()>32) {
            QRect all;
            for (const auto &b:to) all|=QRect(b.x,b.y,b.width,b.height);
            to={{all.x(),all.y(),all.width(),all.height()}};
        }
    }
    // Reads the lines that the changes are in, and no line twice.
    bool read(const std::vector<weave::Box> &boxes) {
        std::vector<std::pair<int,int>> bands;
        for (const auto &b:boxes) bands.push_back({b.y,b.y+b.height});
        std::sort(bands.begin(),bands.end());
        std::size_t n=0;
        for (std::size_t i=1;i<bands.size();++i) {
            if (bands[i].first<=bands[n].second+16) bands[n].second=std::max(bands[n].second,bands[i].second);
            else bands[++n]=bands[i];
        }
        if (!bands.empty()) bands.resize(n+1);
        for (const auto &[first,end]:bands) if (!frame->read(root,area.topLeft(),first,end-first)) return false;
        return true;
    }
    // Reads all of it and finds what differs, for servers that don't say.
    bool compare(std::vector<weave::Box> &to) {
        if (!other) other=std::make_unique<Frame>(display,area.size(),mayShare);
        if (!other->read(root,area.topLeft(),0,area.height())) throw std::runtime_error("Unable to capture the selected X11 display.");
        checkedAt=micros();
        const auto bytes=std::size_t(area.width())*4;
        for (int y=0;y<area.height();++y) {
            if (!std::memcmp(other->line(y),frame->line(y),bytes)) continue;
            if (!to.empty() && to.back().y+to.back().height==y) ++to.back().height;
            else to.push_back({0,y,area.width(),1});
        }
        if (to.empty()) return false;
        std::swap(frame,other);
        return true;
    }
};
std::recursive_mutex &x11Errors() {static std::recursive_mutex one;return one;}
X11Screen::X11Screen(::Display *display,bool listen) : s(new State(display,listen)) {}
X11Screen::~X11Screen()=default;
bool X11Screen::shared() const {return s->frame && s->frame->shared;}
bool X11Screen::told() const {return s->damage && !s->blind;}
QImage X11Screen::picture() const {
    const auto *i=s->frame->image;
    return {reinterpret_cast<const uchar *>(i->data),i->width,i->height,i->bytes_per_line,QImage::Format_RGB32};
}
bool X11Screen::read(const QRect &area,int ms) {
    changed.clear();
    if (!s->frame || area!=s->area) {
        const bool first=!s->frame || s->frame->size!=area.size();
        if (first) {s->other.reset();s->frame=std::make_unique<Frame>(s->display,area.size(),s->mayShare);}
        s->area=area;
        if (s->damage) s->collect(changed);
        changed={{0,0,area.width(),area.height()}};
        if (!s->frame->read(s->root,area.topLeft(),0,area.height())) {
            s->frame.reset();
            throw std::runtime_error("Unable to capture the selected X11 display.");
        }
        if (!s->frame->usual()) {
            const auto *raw=s->frame->image;
            qCWarning(lcCapture).noquote()<<QString("The X display has %1 bits per pixel, byte order %2 and masks %3/%4/%5, not 32-bit BGRX.")
                .arg(raw->bits_per_pixel).arg(raw->byte_order).arg(raw->red_mask,0,16).arg(raw->green_mask,0,16).arg(raw->blue_mask,0,16);
            throw std::runtime_error("Use an X11 display with 8-bit RGB channels.");
        }
        s->checkedAt=micros();
        if (first) qCInfo(lcCapture).noquote()<<QString("Captures %1x%2 of the X display %3, and %4.").arg(area.width()).arg(area.height())
            .arg(shared()?"through shared memory":"through its connection",told()?"the server says what changes":"looks for changes itself");
        return true;
    }
    const auto until=micros()+qint64(ms)*1000;
    for (;;) {
        const auto left=int(qMax<qint64>(0,(until-micros())/1000));
        if (!told()) {
            if (s->compare(changed)) return true;
            if (left<=0) return false;
            poll(nullptr,0,qMin(left,16));
            continue;
        }
        if (s->wake(left)) {
            s->collect(changed);
            // It may have been another monitor.
            if (changed.empty()) {
                // Whatever draws there does so again at once. Don't ask for each.
                const auto rest=(until-micros())/1000;
                if (rest<=0) return false;
                poll(nullptr,0,int(qMin<qint64>(rest,8)));
                continue;
            }
            if (!s->read(changed)) throw std::runtime_error("Unable to capture the selected X11 display.");
            return true;
        }
        // Some drivers show a full screen without telling anyone. So look at all
        // of it now and then, and don't rely on them any longer if that happens.
        if (micros()-s->checkedAt<700000) return false;
        if (!s->compare(changed)) return false;
        // A change of this very moment is one that it still tells.
        std::vector<weave::Box> late;
        if (XPending(s->display)) {XEvent event;XPeekEvent(s->display,&event);if (event.type==s->damageEvent) return true;}
        if (++s->missed>=3) {
            s->blind=true;
            qCInfo(lcCapture)<<"The X server does not say everything that changes. All of the display is compared from now on.";
        }
        return true;
    }
}
PointerShape x11Pointer(::Display *display,quint64 known) {
    const auto &e=extras();
    if (!display || !e.pointer()) return {};
    struct Seen {int event=-1;PointerShape shape;};
    // Every thread has a connection of its own.
    thread_local std::unordered_map<::Display *,Seen> all;
    auto [at,fresh]=all.try_emplace(display);
    auto &seen=at->second;
    if (fresh) {
        int error,major=4,minor=0;
        if (e.fixes(display,&seen.event,&error) && e.fixesVersion(display,&major,&minor)) e.selectCursor(display,DefaultRootWindow(display),whenShape);
        else seen.event=-1;
    }
    if (seen.event<0) return {};
    XEvent event;
    bool changed=!seen.shape.key;
    while (XCheckTypedEvent(display,seen.event+1,&event)) changed=true;
    if (changed) if (auto *raw=e.cursor(display)) {
        QImage image(raw->width,raw->height,QImage::Format_ARGB32_Premultiplied);
        // Each pixel comes in a long, whatever its size here.
        if (!image.isNull()) for (int y=0;y<raw->height;++y) {
            auto *row=reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x=0;x<raw->width;++x) row[x]=QRgb(raw->pixels[y*raw->width+x]);
        }
        seen.shape={quint64(raw->serial)|quint64(1)<<62,-1,image,{raw->xhot,raw->yhot}};
        if (const int most=qMax(image.width(),image.height());most>128) {
            seen.shape.image=image.scaled(image.size()*128/most,Qt::KeepAspectRatio,Qt::SmoothTransformation);
            seen.shape.hot=seen.shape.hot*128/most;
        }
        // Programs also hide it this way. It is back when the mouse moves.
        if (!visibleShape(image)) {seen.shape.image={};seen.shape.system=Qt::BlankCursor;}
        else seen.shape.hot={qBound(0,seen.shape.hot.x(),seen.shape.image.width()-1),qBound(0,seen.shape.hot.y(),seen.shape.image.height()-1)};
        XFree(raw);
    }
    if (seen.shape.key==known) return {known};
    return seen.shape;
}
}
