// The cover on desktops with Wayland that are not GNOME. Sway and others built
// on wlroots let a program set the color tables of the monitors for as long as
// it stays connected. The notice is a window above all others, there and on
// KDE Plasma. All of it goes away by itself with this program.
#include "coverparts.h"
#include "log.h"
#include "waylandlib.h"
#include <QMap>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

namespace flux {
namespace {
using namespace Wayland;
// wlr-layer-shell and wlr-gamma-control, as far as they are used here.
extern const Interface layerSurface,gammaControl;
const Interface *none[]={nullptr,nullptr,nullptr,nullptr};
const Interface **surfaceTypes() {
    static const Interface *all[]={&layerSurface,library().surface,library().output,nullptr,nullptr};
    return all;
}
const Message surfaceRequests[]={{"set_size","uu",none},{"set_anchor","u",none},{"set_exclusive_zone","i",none},{"set_margin","iiii",none},
    {"set_keyboard_interactivity","u",none},{"get_popup","o",none},{"ack_configure","u",none},{"destroy","",none}};
const Message surfaceEvents[]={{"configure","uuu",none},{"closed","",none}};
const Interface layerSurface{"zwlr_layer_surface_v1",1,8,surfaceRequests,2,surfaceEvents};
const Interface *layerShell() {
    static const Message requests[]={{"get_layer_surface","no?ous",surfaceTypes()}};
    static const Interface one{"zwlr_layer_shell_v1",1,1,requests,0,nullptr};
    return &one;
}
const Message controlRequests[]={{"set_gamma","h",none},{"destroy","",none}};
const Message controlEvents[]={{"gamma_size","u",none},{"failed","",none}};
const Interface gammaControl{"zwlr_gamma_control_v1",1,2,controlRequests,2,controlEvents};
const Interface *gammaManager() {
    static const Interface *types[]={&gammaControl,library().output};
    static const Message requests[]={{"get_gamma_control","no",types},{"destroy","",none}};
    static const Interface one{"zwlr_gamma_control_manager_v1",1,2,requests,0,nullptr};
    return &one;
}
int memory(const void *data,size_t size) {
    const int fd=::memfd_create("cover",MFD_CLOEXEC);
    if (fd<0) return -1;
    for (size_t at=0;at<size;) {
        const auto wrote=::write(fd,static_cast<const char *>(data)+at,size-at);
        if (wrote<=0) {::close(fd);return -1;}
        at+=size_t(wrote);
    }
    ::lseek(fd,0,SEEK_SET);
    return fd;
}
// A connection of its own, used by one thread only.
class Desk {
public:
    struct Output {Proxy *proxy=nullptr;QSize size;int scale=1;};
    const Library &w=library();
    Wayland::Display *display=w.ready?w.connect(nullptr):nullptr;
    Proxy *registry=nullptr,*compositor=nullptr,*shm=nullptr,*layers=nullptr,*gamma=nullptr;
    QMap<quint32,Output> outputs;
    Desk() {
        if (!display) return;
        registry=w.make(reinterpret_cast<Proxy *>(display),1,w.registry,nullptr);
        static void (*news[])()={
            plain(+[](void *data,Proxy *registry,quint32 name,const char *interface,quint32 version){
                auto &d=*static_cast<Desk *>(data);
                const auto is=[interface](const char *what){return !std::strcmp(interface,what);};
                const auto bind=[&](const Interface *type,quint32 most){return d.w.bind(registry,0,type,qMin(version,most),name,interface,qMin(version,most),nullptr);};
                if (is("wl_compositor")) d.compositor=bind(d.w.compositor,1);
                else if (is("wl_shm")) {d.shm=bind(d.w.shm,1);static void (*formats[])()={plain(+[](void *,Proxy *,quint32){})};d.w.listen(d.shm,formats,nullptr);}
                else if (is("zwlr_layer_shell_v1")) d.layers=bind(layerShell(),1);
                else if (is("zwlr_gamma_control_manager_v1")) d.gamma=bind(gammaManager(),1);
                else if (is("wl_output")) {
                    auto &o=d.outputs[name];
                    o.proxy=bind(d.w.output,2);
                    // Its place in the map stays while others come and go.
                    static void (*about[])()={
                        plain(+[](void *,Proxy *,int,int,int,int,int,const char *,const char *,int){}),
                        plain(+[](void *data,Proxy *,quint32 flags,int w,int h,int){if (flags&1) static_cast<Output *>(data)->size=QSize(w,h);}),
                        plain(+[](void *,Proxy *){}),
                        plain(+[](void *data,Proxy *,int scale){static_cast<Output *>(data)->scale=scale;})};
                    d.w.listen(o.proxy,about,&o);
                }
            }),
            plain(+[](void *data,Proxy *,quint32 name){
                auto &d=*static_cast<Desk *>(data);
                if (const auto it=d.outputs.find(name);it!=d.outputs.end()) {
                    if (d.gone) d.gone(name);
                    d.w.destroy(it->proxy);d.outputs.erase(it);
                }
            })};
        w.listen(registry,news,this);
        w.roundtrip(display);w.roundtrip(display);
    }
    ~Desk() {if (display) w.disconnect(display);} // It takes everything along.
    std::function<void(quint32)> gone;
    bool well() const {return display && !w.error(display);}
    // Takes what the desktop says, without waiting for it.
    bool hear() {
        while (w.prepare(display)) if (w.pending(display)<0) return false;
        w.flush(display);
        pollfd ready{w.file(display),POLLIN,0};
        if (::poll(&ready,1,0)>0) {if (w.read(display)<0) return false;}
        else w.cancel(display);
        return w.pending(display)>=0 && well();
    }
};
class WlrShade final : public Shade {
    struct Control {Proxy *proxy=nullptr;quint32 size=0;bool failed=false;int shown=-1;qint64 since=0;};
    Desk d;
    QMap<quint32,Control> controls;
    bool bright=false;
    bool settle() {
        for (auto it=d.outputs.cbegin();it!=d.outputs.cend();++it) if (!controls.contains(it.key())) {
            auto &c=controls[it.key()];
            c.proxy=d.w.make(d.gamma,0,&gammaControl,nullptr,it->proxy);
            static void (*news[])()={plain(+[](void *data,Proxy *,quint32 size){static_cast<Control *>(data)->size=size;}),
                                     plain(+[](void *data,Proxy *){static_cast<Control *>(data)->failed=true;})};
            d.w.listen(c.proxy,news,&c);
        }
        for (auto &c:controls) {
            // This also comes shortly before a monitor goes.
            if (c.failed) {
                if (!c.since) c.since=micros();
                if (micros()-c.since>700000) return false;
                continue;
            }
            if (!c.size || c.shown==int(bright)) continue;
            if (c.size>65536) return false;
            QList<quint16> table(qsizetype(c.size)*3);
            // Straight lines are what a monitor without a table shows.
            if (bright) for (qsizetype i=0;i<table.size();++i) table[i]=quint16(i%c.size*65535/qMax(1u,c.size-1));
            const int fd=memory(table.constData(),size_t(table.size())*2);
            if (fd<0) return false;
            d.w.send(c.proxy,0,fd);
            d.w.flush(d.display);::close(fd);
            c.shown=int(bright);
        }
        return true;
    }
    void leave(quint32 name) {
        const auto it=controls.find(name);
        if (it==controls.end()) return;
        d.w.send(it->proxy,1);d.w.destroy(it->proxy);
        controls.erase(it);
    }
public:
    WlrShade() {d.gone=[this](quint32 name){leave(name);};}
    static bool possible() {Desk one;return one.well() && one.gamma && !one.outputs.isEmpty();}
    bool begin(QString *why) override {
        const auto fail=[why](const char *text){if (why) *why=text;return false;};
        if (!d.well() || !d.gamma || d.outputs.isEmpty()) return fail("the desktop does not let programs set the colors of its monitors.");
        settle();
        d.w.roundtrip(d.display);
        for (const auto &c:std::as_const(controls)) if (c.failed) return fail("another program, such as one for warm colors at night, sets the colors of a monitor.");
        settle();
        d.w.roundtrip(d.display); // A graphics driver can refuse.
        for (const auto &c:std::as_const(controls)) if (c.failed || c.shown!=0) return fail("a monitor here cannot be darkened.");
        return d.well();
    }
    bool step() override {return d.hear() && settle();}
    bool lift() override {return true;} // It comes with the end of the connection.
    void peek(bool on) override {bright=on;settle();d.w.roundtrip(d.display);}
    QJsonObject before() override {return {};} // The desktop puts them back once this connection ends.
};
// Windows above everything else, also above the panels. Clicks go through them.
class Panes {
public:
    struct Pane {
        Panes *all=nullptr;
        Proxy *surface=nullptr,*layer=nullptr,*buffer=nullptr;
        QSize size,monitor;
        bool ready=false,closed=false;
        int painted=-1; // Which picture it shows.
    };
    Desk d;
    QMap<quint32,Pane> panes;
    bool whole=false;
    Panes() {d.gone=[this](quint32 name){remove(name);};}
    static bool possible() {Desk one;return one.well() && one.layers && one.compositor && one.shm && !one.outputs.isEmpty();}
    void remove(quint32 name) {
        const auto it=panes.find(name);
        if (it==panes.end()) return;
        d.w.send(it->layer,7);d.w.destroy(it->layer);
        d.w.send(it->surface,0);d.w.destroy(it->surface);
        if (it->buffer) {d.w.send(it->buffer,0);d.w.destroy(it->buffer);}
        panes.erase(it);
    }
    void clear() {
        for (const auto name:panes.keys()) remove(name);
        if (d.display) d.w.flush(d.display);
    }
    // One on each monitor that has none yet.
    void open(const char *kind) {
        for (auto it=d.outputs.cbegin();it!=d.outputs.cend();++it) if (!panes.contains(it.key()) && !it->size.isEmpty()) {
            auto &p=panes[it.key()];
            p.all=this;p.monitor=it->size/qMax(1,it->scale);
            p.surface=d.w.make(d.compositor,0,d.w.surface,nullptr);
            auto *nothing=d.w.make(d.compositor,1,d.w.region,nullptr);
            d.w.send(p.surface,5,nothing);
            d.w.send(nothing,0);d.w.destroy(nothing);
            p.layer=d.w.make(d.layers,0,&layerSurface,nullptr,p.surface,it->proxy,3u,kind);
            static void (*news[])()={
                plain(+[](void *data,Proxy *layer,quint32 serial,quint32 w,quint32 h){
                    auto &p=*static_cast<Pane *>(data);
                    p.all->d.w.send(layer,6,serial);
                    if (const QSize size(static_cast<int>(w),static_cast<int>(h));!size.isEmpty() && size!=p.size && w<=16384 && h<=16384) {p.size=size;p.painted=-1;}
                    p.ready=true;
                }),
                plain(+[](void *data,Proxy *){static_cast<Pane *>(data)->closed=true;})};
            d.w.listen(p.layer,news,&p);
            if (whole) {d.w.send(p.layer,1,15u);d.w.send(p.layer,2,-1);}
            else {
                p.size=coverSign({},p.monitor,false).size();
                d.w.send(p.layer,0,quint32(p.size.width()),quint32(p.size.height()));
                d.w.send(p.layer,1,1u);d.w.send(p.layer,2,-1);
                d.w.send(p.layer,3,p.monitor.height()/40,0,0,0);
            }
            d.w.send(p.surface,6);
        }
    }
    bool paint(Pane &p,const QImage &image,int which) {
        const int stride=image.width()*4,size=stride*image.height();
        const auto argb=image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const int fd=memory(argb.constBits(),size_t(size));
        if (fd<0) return false;
        auto *pool=d.w.make(d.shm,0,d.w.pool,nullptr,fd,size);
        auto *buffer=d.w.make(pool,0,d.w.buffer,nullptr,0,image.width(),image.height(),stride,0u);
        d.w.send(pool,1);d.w.destroy(pool);
        d.w.send(p.surface,1,buffer,0,0);
        d.w.send(p.surface,2,0,0,image.width(),image.height());
        d.w.send(p.surface,6);
        d.w.flush(d.display);::close(fd);
        if (p.buffer) {d.w.send(p.buffer,0);d.w.destroy(p.buffer);}
        p.buffer=buffer;p.painted=which;
        return true;
    }
    bool everywhere(int which) const {
        if (panes.size()<d.outputs.size()) return false;
        for (const auto &p:panes) if (p.closed || p.painted!=which) return false;
        return true;
    }
};
class LayerSign final : public Sign {
    const QString who;
    std::unique_ptr<Panes> all;
    int number=0,seconds=-1;
public:
    explicit LayerSign(QString name):who(std::move(name)) {}
    bool show(bool everything,int countdown) override {
        const bool fresh=!all || all->whole!=everything;
        if (fresh) {all.reset();all=std::make_unique<Panes>();all->whole=everything;seconds=-1;}
        auto &p=*all;
        if (!p.d.well() || !p.d.layers || !p.d.compositor || !p.d.shm) return false;
        if (seconds!=countdown) {++number;seconds=countdown;}
        const auto lines=coverLines(who,everything,countdown);
        p.open("overlay");
        for (int i=0;i<4 && !p.everywhere(number);++i) {
            if (p.d.w.roundtrip(p.d.display)<0) return false;
            for (auto &pane:p.panes) if (pane.ready && !pane.closed && pane.painted!=number) {
                auto picture=coverSign(lines,everything?pane.size:pane.monitor,everything);
                p.paint(pane,picture,number);
            }
        }
        p.d.w.roundtrip(p.d.display);
        // It takes the desktop a frame or two to show it, and longer where windows
        // fade in, as with Hyprland. Nothing tells when they are there.
        if (everything && fresh) ::usleep(qgetenv("XDG_CURRENT_DESKTOP").toLower().contains("sway")?100000:800000);
        return p.everywhere(number);
    }
    void hide() override {if (all && all->d.display) {all->clear();all->d.w.roundtrip(all->d.display);}all.reset();}
};
}
bool wlrShadePossible() {return WlrShade::possible();}
bool layerSignPossible() {return Panes::possible();}
std::unique_ptr<Shade> wlrShade() {return std::make_unique<WlrShade>();}
std::unique_ptr<Sign> layerSign(const QString &who) {return std::make_unique<LayerSign>(who);}
}
