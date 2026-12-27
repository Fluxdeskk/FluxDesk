#include "eihands.h"
#include "log.h"
#include <QHash>
#include <algorithm>
#include <dlfcn.h>
#include <sys/mman.h>
#include <type_traits>
#include <unistd.h>
#include <vector>

namespace flux {
namespace {
struct Ei;struct Seat;struct Device;struct Event;struct Region;struct Keymap;
// From libei.h. The library keeps these numbers.
enum Can { Relative=1,Absolute=2,Keys=4,Scrolls=16,Presses=32 };
enum Told { Connected=1,Disconnected,SeatAdded,SeatRemoved,DeviceAdded,DeviceRemoved,DevicePaused,DeviceResumed,Modifiers };
struct Library {
    Ei *(*create)(void *)=nullptr;
    Ei *(*release)(Ei *)=nullptr;
    void (*name)(Ei *,const char *)=nullptr;
    int (*open)(Ei *,int)=nullptr;
    int (*descriptor)(Ei *)=nullptr;
    void (*dispatch)(Ei *)=nullptr;
    Event *(*next)(Ei *)=nullptr;
    quint64 (*now)(Ei *)=nullptr;
    void (*disconnect)(Ei *)=nullptr;
    int (*bind)(Seat *,...)=nullptr;
    Event *(*done)(Event *)=nullptr;
    int (*what)(Event *)=nullptr;
    Seat *(*seatOf)(Event *)=nullptr;
    Device *(*deviceOf)(Event *)=nullptr;
    quint32 (*locked)(Event *)=nullptr;
    quint32 (*group)(Event *)=nullptr;
    Device *(*keep)(Device *)=nullptr;
    Device *(*drop)(Device *)=nullptr;
    bool (*can)(Device *,int)=nullptr;
    Region *(*region)(Device *,size_t)=nullptr;
    quint32 (*x)(Region *)=nullptr;
    quint32 (*y)(Region *)=nullptr;
    quint32 (*width)(Region *)=nullptr;
    quint32 (*height)(Region *)=nullptr;
    const char *(*mapping)(Region *)=nullptr;
    Keymap *(*keymap)(Device *)=nullptr;
    size_t (*mapSize)(Keymap *)=nullptr;
    int (*mapType)(Keymap *)=nullptr;
    int (*mapFile)(Keymap *)=nullptr;
    void (*begin)(Device *,quint32)=nullptr;
    void (*frame)(Device *,quint64)=nullptr;
    void (*by)(Device *,double,double)=nullptr;
    void (*to)(Device *,double,double)=nullptr;
    void (*button)(Device *,quint32,bool)=nullptr;
    void (*notches)(Device *,qint32,qint32)=nullptr;
    void (*smooth)(Device *,double,double)=nullptr;
    void (*rest)(Device *,bool,bool)=nullptr;
    void (*key)(Device *,quint32,bool)=nullptr;
    bool ready=false;
    Library() {
        auto *library=dlopen("libei.so.1",RTLD_NOW|RTLD_LOCAL);
        if (!library) return;
        const auto find=[library](const char *name,auto &to){to=reinterpret_cast<std::remove_reference_t<decltype(to)>>(dlsym(library,name));return to!=nullptr;};
        find("ei_disconnect",disconnect);find("ei_region_get_mapping_id",mapping); // Both came later.
        ready=find("ei_new_sender",create) && find("ei_unref",release) && find("ei_configure_name",name) && find("ei_setup_backend_fd",open) &&
              find("ei_get_fd",descriptor) && find("ei_dispatch",dispatch) && find("ei_get_event",next) && find("ei_now",now) &&
              find("ei_seat_bind_capabilities",bind) && find("ei_event_unref",done) && find("ei_event_get_type",what) && find("ei_event_get_seat",seatOf) &&
              find("ei_event_get_device",deviceOf) && find("ei_event_keyboard_get_xkb_mods_locked",locked) && find("ei_event_keyboard_get_xkb_group",group) &&
              find("ei_device_ref",keep) && find("ei_device_unref",drop) && find("ei_device_has_capability",can) && find("ei_device_get_region",region) &&
              find("ei_region_get_x",x) && find("ei_region_get_y",y) && find("ei_region_get_width",width) && find("ei_region_get_height",height) &&
              find("ei_device_keyboard_get_keymap",keymap) && find("ei_keymap_get_size",mapSize) && find("ei_keymap_get_type",mapType) &&
              find("ei_keymap_get_fd",mapFile) && find("ei_device_start_emulating",begin) && find("ei_device_frame",frame) &&
              find("ei_device_pointer_motion",by) && find("ei_device_pointer_motion_absolute",to) && find("ei_device_button_button",button) &&
              find("ei_device_scroll_discrete",notches) && find("ei_device_scroll_delta",smooth) &&
              find("ei_device_scroll_stop",rest) && find("ei_device_keyboard_key",key);
    }
};
const Library &library() {static const Library one;return one;}
class EiHands final : public PortalDevices {
    struct One {Device *device=nullptr;int can=0;bool awake=false;};
    const Library &l=library();
    Ei *ei=nullptr;
    std::vector<One> devices;
    quint32 sequence=0;
    bool gone=false;
    QString mapping;
    QRectF screen;
    QList<Keyboard::Keys> layouts;
    int lit=0,used=0; // Locks that are on, and the layout in use.
    // KDE Plasma passes parts of a notch on. GNOME drops them, but takes smooth turns.
    const bool parts=qgetenv("XDG_CURRENT_DESKTOP").toUpper().contains("KDE");
    bool turned=false;
    One *last=nullptr; // Where the pointer moved last.
    QHash<int,Device *> held; // What each button went down on. GNOME takes it up only from there.

    One *with(int can) {
        if (last && last->awake && (last->can&can)==can) return last;
        const auto it=std::find_if(devices.begin(),devices.end(),[can](const One &d){return d.awake && (d.can&can)==can;});
        return it==devices.end()?nullptr:&*it;
    }
    One *find(Device *device) {
        const auto it=std::find_if(devices.begin(),devices.end(),[device](const One &d){return d.device==device;});
        return it==devices.end()?nullptr:&*it;
    }
    void end(One *d) {l.frame(d->device,l.now(ei));}
    void readKeys(Device *device) {
        auto *map=l.keymap(device);
        if (!map || l.mapType(map)!=1) return;
        const auto size=l.mapSize(map);
        if (size<2 || size>4*1024*1024) return;
        auto *at=mmap(nullptr,size,PROT_READ,MAP_PRIVATE,l.mapFile(map),0);
        if (at==MAP_FAILED) return;
        const auto *text=static_cast<const char *>(at);
        layouts=Keyboard::read(QByteArray(text,qsizetype(std::find(text,text+size,'\0')-text)));
        munmap(at,size);
        qCInfo(lcInput)<<"The desktop has"<<layouts.size()<<"keyboard layout(s).";
    }
protected:
    void key(int code,bool down) override {
        if (auto *d=with(Keys)) {l.key(d->device,quint32(code),down);end(d);}
    }
    void button(int code,bool down,bool free) override {
        One *d=nullptr;
        if (!down && held.contains(code)) {
            // One that is gone or asleep has let go by itself.
            d=find(held.take(code));
            if (!d || !d->awake) return;
        } else {
            const int way=Presses|(free?Relative:Absolute);
            const auto it=std::find_if(devices.begin(),devices.end(),[way](const One &o){return o.awake && (o.can&way)==way;});
            d=last && last->awake && (last->can&way)==way?last:it!=devices.end()?&*it:with(Presses);
            if (!d) return;
            if (down) held.insert(code,d->device);
        }
        l.button(d->device,quint32(code),down);end(d);
    }
    void go(const QPointF &place) override {
        // Each screen is a part of such a device. The portal names ours.
        for (auto &d:devices) {
            if (!d.awake || !(d.can&Absolute)) continue;
            Region *fits=nullptr,*first=nullptr;
            for (size_t i=0;auto *r=l.region(d.device,i);++i) {
                if (!first) first=r;
                const auto *id=l.mapping?l.mapping(r):nullptr;
                if (mapping.isEmpty()?QRectF(l.x(r),l.y(r),l.width(r),l.height(r))==screen:id && mapping==QString::fromUtf8(id)) {fits=r;break;}
            }
            // One that is no part of it would take the pointer to another screen.
            if (!fits && mapping.isEmpty() && first && !l.region(d.device,1)) fits=first;
            if (!fits) continue;
            const auto on=[](double at,quint32 size){return qBound(0.,at,qMax(0.,double(size)-1./64));};
            l.to(d.device,l.x(fits)+on(place.x(),l.width(fits)),l.y(fits)+on(place.y(),l.height(fits)));
            end(&d);last=&d;
            return;
        }
    }
    void by(QPoint distance) override {
        const auto it=std::find_if(devices.begin(),devices.end(),[](const One &d){return d.awake && (d.can&Relative);});
        if (it==devices.end()) return;
        l.by(it->device,distance.x(),distance.y());
        end(&*it);last=&*it;
    }
    void turn(bool side,int amount,bool) override {
        auto *d=with(Scrolls);
        if (!d) return;
        // Down and to the right here.
        const int x=side?amount:0,y=side?0:-amount;
        if (parts || (amount%120==0 && !turned)) l.notches(d->device,x,y);
        else {
            // As under a finger: a notch is as far as 60 pixels of a trackpad.
            l.smooth(d->device,x/2.,y/2.);
            turned=true;
        }
        end(d);
    }
public:
    explicit EiHands(int remote) {
        ei=l.create(nullptr);
        if (!ei) {::close(remote);gone=true;return;}
        l.name(ei,"FluxDesk");
        if (const int error=l.open(ei,remote);error) {
            qCWarning(lcInput).noquote()<<"The desktop's input channel does not open:"<<Log::systemError(-error);
            gone=true;
        }
    }
    ~EiHands() override {
        lift();
        for (const auto &d:devices) l.drop(d.device);
        if (!ei) return;
        if (l.disconnect && !gone) l.disconnect(ei);
        while (auto *event=l.next(ei)) l.done(event);
        l.release(ei);
    }
    bool ready() const override {
        return !gone && std::any_of(devices.begin(),devices.end(),[](const One &d){return d.awake;});
    }
    int descriptor() const override {return ei?l.descriptor(ei):-1;}
    bool turning() const override {return turned;}
    void settle() override {
        if (auto *d=std::exchange(turned,false)?with(Scrolls):nullptr) {l.rest(d->device,true,true);end(d);}
    }
    bool heed() override {
        if (!ei || gone) return false;
        l.dispatch(ei);
        while (auto *event=l.next(ei)) {
            const int what=l.what(event);
            if (what==SeatAdded) l.bind(l.seatOf(event),int(Relative),int(Absolute),int(Keys),int(Scrolls),int(Presses),nullptr);
            else if (what==DeviceAdded) {
                One d{l.keep(l.deviceOf(event))};
                for (const int can:{Relative,Absolute,Keys,Scrolls,Presses}) if (l.can(d.device,can)) d.can|=can;
                last=nullptr;
                devices.push_back(d);
                if (d.can&Keys) readKeys(d.device);
            } else if (what==DeviceResumed) {
                if (auto *d=find(l.deviceOf(event))) {l.begin(d->device,++sequence);d->awake=true;}
            } else if (what==DevicePaused || what==DeviceRemoved) {
                // Whatever was held on it is up by then.
                if (auto *d=find(l.deviceOf(event))) {
                    if (d->can&Keys) forget();
                    d->awake=false;
                    if (what==DeviceRemoved) {last=nullptr;l.drop(d->device);devices.erase(devices.begin()+(d-devices.data()));}
                }
            } else if (what==Modifiers) {
                const auto on=l.locked(event);
                lit=(on&2?int(CapsLock):0)|(on&16?int(NumLock):0); // The usual places of both in XKB.
                used=int(l.group(event));
            } else if (what==Disconnected) gone=true;
            l.done(event);
        }
        return !gone;
    }
    void aim(const QString &id,const QRectF &on) override {mapping=id;screen=on;}
    int locks() override {return lit;}
    PortalBoard board() const override {
        PortalBoard now;
        now.placed=true;now.locks=lit;now.known=CapsLock|NumLock;
        if (!layouts.isEmpty()) now.layouts={layouts[qBound(0,used,int(layouts.size())-1)]};
        return now;
    }
};
}
bool eiPossible() {return library().ready;}
std::unique_ptr<PortalDevices> eiHands(int remote) {
    if (!eiPossible()) {::close(remote);return {};}
    return std::make_unique<EiHands>(remote);
}
}
