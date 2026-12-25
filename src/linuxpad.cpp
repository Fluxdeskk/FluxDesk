#include "gamepad.h"
#include "log.h"
#include <QDir>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <linux/uinput.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

// Controllers through the kernel's own interfaces. Reading one needs access to
// /dev/input, which desktops give to the person signed in. Making one needs
// access to /dev/uinput, which many game launchers already ask for.
namespace flux {
namespace {
constexpr char uinputPath[]="/dev/uinput";
struct File {
    int fd=-1;
    explicit File(int f=-1):fd(f) {}
    File(File &&other) noexcept:fd(std::exchange(other.fd,-1)) {}
    File &operator=(File &&other) noexcept {std::swap(fd,other.fd);return *this;}
    ~File() {if (fd>=0) ::close(fd);}
};
constexpr std::pair<quint16,int> buttonKeys[]{{PadState::A,BTN_A},{PadState::B,BTN_B},{PadState::X,BTN_X},{PadState::Y,BTN_Y},
    {PadState::LeftShoulder,BTN_TL},{PadState::RightShoulder,BTN_TR},{PadState::Back,BTN_SELECT},{PadState::Start,BTN_START},
    {PadState::Guide,BTN_MODE},{PadState::LeftStick,BTN_THUMBL},{PadState::RightStick,BTN_THUMBR}};

// Games see the pad the kernel's xpad driver would show.
class UinputPads final : public VirtualPads {
    struct Pad {
        File file;
        PadState sent;
        QMap<int,std::pair<quint8,quint8>> effects;
    };
    Rumble rumble;
    std::mutex mutex;
    std::array<Pad,maxPads> pads;
    std::atomic_bool stopping{false};
    std::thread listener;
    static bool put(int fd,int type,int code,int value) {
        input_event e{};
        e.type=__u16(type);e.code=__u16(code);e.value=value;
        return ::write(fd,&e,sizeof(e))==sizeof(e);
    }
    static File create() {
        // Pads change many times a second and each change tries again. A
        // failure is logged once until a pad works again.
        static std::atomic_bool failing{false};
        const auto fail=[](const char *what) {
            const int error=errno;
            if (!failing.exchange(true)) qCWarning(lcInput).noquote()<<"Could not"<<what<<"for a virtual controller:"<<Log::systemError(error);
        };
        File file(::open(uinputPath,O_RDWR|O_NONBLOCK|O_CLOEXEC));
        if (file.fd<0) {fail("open /dev/uinput");return file;}
        for (int type:{EV_KEY,EV_ABS,EV_FF}) ioctl(file.fd,UI_SET_EVBIT,type);
        for (auto [bit,key]:buttonKeys) ioctl(file.fd,UI_SET_KEYBIT,key);
        ioctl(file.fd,UI_SET_FFBIT,FF_RUMBLE);
        auto axis=[&](int code,int low,int high,int fuzz,int flat){
            uinput_abs_setup setup{};
            setup.code=__u16(code);setup.absinfo.minimum=low;setup.absinfo.maximum=high;
            setup.absinfo.fuzz=fuzz;setup.absinfo.flat=flat;
            ioctl(file.fd,UI_SET_ABSBIT,code);ioctl(file.fd,UI_ABS_SETUP,&setup);
        };
        for (int code:{ABS_X,ABS_Y,ABS_RX,ABS_RY}) axis(code,-32768,32767,16,128);
        for (int code:{ABS_Z,ABS_RZ}) axis(code,0,255,0,0);
        for (int code:{ABS_HAT0X,ABS_HAT0Y}) axis(code,-1,1,0,0);
        uinput_setup setup{};
        setup.id={BUS_USB,0x045e,0x028e,0x0110};setup.ff_effects_max=16;
        qstrncpy(setup.name,"Microsoft X-Box 360 pad",sizeof(setup.name));
        if (ioctl(file.fd,UI_DEV_SETUP,&setup)<0 || ioctl(file.fd,UI_DEV_CREATE)<0) {fail("create a uinput device");return File();}
        failing=false;
        return file;
    }
    // Programs upload a vibration first and play it later.
    void feedback(int index,Pad &pad) {
        input_event e{};
        while (::read(pad.file.fd,&e,sizeof(e))==sizeof(e)) {
            if (e.type==EV_UINPUT && e.code==UI_FF_UPLOAD) {
                uinput_ff_upload up{};
                up.request_id=__u32(e.value);
                if (ioctl(pad.file.fd,UI_BEGIN_FF_UPLOAD,&up)<0) continue;
                if (up.effect.type==FF_RUMBLE)
                    pad.effects[up.effect.id]={quint8(up.effect.u.rumble.strong_magnitude>>8),quint8(up.effect.u.rumble.weak_magnitude>>8)};
                up.retval=0;
                ioctl(pad.file.fd,UI_END_FF_UPLOAD,&up);
            } else if (e.type==EV_UINPUT && e.code==UI_FF_ERASE) {
                uinput_ff_erase erase{};
                erase.request_id=__u32(e.value);
                if (ioctl(pad.file.fd,UI_BEGIN_FF_ERASE,&erase)<0) continue;
                pad.effects.remove(int(erase.effect_id));erase.retval=0;
                ioctl(pad.file.fd,UI_END_FF_ERASE,&erase);
            } else if (e.type==EV_FF && e.code<FF_GAIN) {
                const auto motors=e.value?pad.effects.value(e.code):std::pair<quint8,quint8>{};
                rumble(index,motors.first,motors.second);
            }
        }
    }
    void listen() {
        while (!stopping) {
            pollfd waits[maxPads]{};
            {
                std::lock_guard lock(mutex);
                for (int i=0;i<maxPads;++i) waits[i]={pads[size_t(i)].file.fd,POLLIN,0};
            }
            // Closing a pad does not wake this, so look again soon.
            if (::poll(waits,maxPads,100)<=0) continue;
            std::lock_guard lock(mutex);
            for (int i=0;i<maxPads;++i) if ((waits[i].revents&POLLIN) && pads[size_t(i)].file.fd==waits[i].fd) feedback(i,pads[size_t(i)]);
        }
    }
public:
    explicit UinputPads(Rumble r):rumble(std::move(r)) {
        try {listener=std::thread([this]{listen();});}
        catch (const std::system_error &) {} // Then they do not rumble.
    }
    ~UinputPads() override {
        stopping=true;
        if (listener.joinable()) listener.join();
    }
    void set(int index,bool connected,const PadState &s) override {
        std::lock_guard lock(mutex);
        auto &pad=pads[size_t(index)];
        if (!connected) {
            if (pad.file.fd>=0) qCInfo(lcInput)<<"Unplugged virtual controller"<<index+1;
            pad.file=File();pad.sent={};pad.effects.clear();return;
        }
        if (pad.file.fd<0) {
            pad.file=create();pad.sent={};
            if (pad.file.fd>=0) qCInfo(lcInput)<<"Plugged in virtual controller"<<index+1<<"through uinput.";
        }
        const int fd=pad.file.fd;
        if (fd<0) return;
        const auto &old=pad.sent;
        for (auto [bit,key]:buttonKeys) if ((s.buttons^old.buttons)&bit) put(fd,EV_KEY,key,bool(s.buttons&bit));
        const auto hat=[](quint16 b,quint16 less,quint16 more){return int(bool(b&more))-int(bool(b&less));};
        put(fd,EV_ABS,ABS_HAT0X,hat(s.buttons,PadState::Left,PadState::Right));
        put(fd,EV_ABS,ABS_HAT0Y,hat(s.buttons,PadState::Up,PadState::Down));
        put(fd,EV_ABS,ABS_Z,s.left);put(fd,EV_ABS,ABS_RZ,s.right);
        put(fd,EV_ABS,ABS_X,s.leftX);put(fd,EV_ABS,ABS_Y,~s.leftY);
        put(fd,EV_ABS,ABS_RX,s.rightX);put(fd,EV_ABS,ABS_RY,~s.rightY);
        put(fd,EV_SYN,SYN_REPORT,0);
        pad.sent=s;
    }
};

class EvdevSource final : public PadSource {
    struct Device {
        QString path;
        File file;
        bool positions=false;       // Names its buttons by where they are.
        PadState state;
        QMap<int,input_absinfo> axes;
        int effect=-1;
    };
    std::vector<std::unique_ptr<Device>> devices;
    std::array<Device *,maxPads> place{};
    QSet<QString> others;
    qint64 looked=0;
    template<size_t N> static bool has(const unsigned long (&bits)[N],int bit) {
        constexpr int word=8*sizeof(unsigned long);
        return bits[bit/word]>>(bit%word)&1;
    }
    void look() {
        QSet<QString> present;
        for (const auto &name:QDir("/dev/input").entryList({"event*"},QDir::System)) {
            const auto path="/dev/input/"+name;
            present.insert(path);
            if (others.contains(path) || std::any_of(devices.begin(),devices.end(),[&](const auto &d){return d->path==path;})) continue;
            auto d=std::make_unique<Device>();
            d->path=path;
            const auto file=QFile::encodeName(path);
            d->file=File(::open(file.constData(),O_RDWR|O_NONBLOCK|O_CLOEXEC));
            if (d->file.fd<0) d->file=File(::open(file.constData(),O_RDONLY|O_NONBLOCK|O_CLOEXEC));
            if (d->file.fd<0) continue; // Access can come a moment after the device.
            unsigned long keys[KEY_CNT/(8*sizeof(unsigned long))+1]{};
            input_id id{};
            if (ioctl(d->file.fd,EVIOCGBIT(EV_KEY,sizeof(keys)),keys)<0 || !has(keys,BTN_GAMEPAD) ||
                ioctl(d->file.fd,EVIOCGID,&id)<0) {others.insert(path);continue;}
            // Sony and Nintendo pads follow the kernel's compass names. Pads
            // of the Xbox kind keep the older letters on the same numbers.
            d->positions=id.vendor==0x054c || id.vendor==0x057e;
            for (int code:{ABS_X,ABS_Y,ABS_RX,ABS_RY,ABS_Z,ABS_RZ}) {
                input_absinfo info{};
                if (ioctl(d->file.fd,EVIOCGABS(code),&info)>=0 && info.maximum>info.minimum) d->axes[code]=info;
            }
            devices.push_back(std::move(d));
        }
        others.intersect(present); // A number can belong to another device later.
    }
    static void apply(Device &d,const input_event &e) {
        auto &s=d.state;
        if (e.type==EV_KEY) {
            quint16 bit=0;
            for (auto [button,key]:buttonKeys) if (key==e.code) bit=button;
            if (d.positions && (bit==PadState::X || bit==PadState::Y)) bit^=PadState::X|PadState::Y;
            if (bit) s.buttons=e.value?s.buttons|bit:s.buttons&~bit;
            if (e.code==BTN_TL2 && !d.axes.contains(ABS_Z)) s.left=e.value?255:0;
            if (e.code==BTN_TR2 && !d.axes.contains(ABS_RZ)) s.right=e.value?255:0;
            return;
        }
        if (e.type!=EV_ABS) return;
        const auto hat=[&](quint16 less,quint16 more){
            s.buttons&=~(less|more);
            if (e.value) s.buttons|=e.value<0?less:more;
        };
        if (e.code==ABS_HAT0X) return hat(PadState::Left,PadState::Right);
        if (e.code==ABS_HAT0Y) return hat(PadState::Up,PadState::Down);
        const auto range=d.axes.constFind(e.code);
        if (range==d.axes.constEnd()) return;
        const double part=qBound(0.,double(e.value-range->minimum)/(range->maximum-range->minimum),1.);
        const auto stick=qint16(qRound(part*65535)-32768);
        switch (e.code) {
        case ABS_X: s.leftX=stick;break;
        case ABS_Y: s.leftY=~stick;break;
        case ABS_RX: s.rightX=stick;break;
        case ABS_RY: s.rightY=~stick;break;
        case ABS_Z: s.left=quint8(qRound(part*255));break;
        case ABS_RZ: s.right=quint8(qRound(part*255));break;
        }
    }
public:
    void poll(std::array<Pad,maxPads> &pads) override {
        if (const auto now=micros();!looked || now-looked>2000000) {looked=now;look();}
        std::erase_if(devices,[&](const auto &d){
            input_event e{};
            ssize_t size=0;
            while ((size=::read(d->file.fd,&e,sizeof(e)))==sizeof(e)) apply(*d,e);
            if (size<0 && (errno==EAGAIN || errno==EINTR)) return false;
            for (auto &p:place) if (p==d.get()) p=nullptr;
            return true;
        });
        for (const auto &d:devices) {
            auto mine=std::find(place.begin(),place.end(),d.get());
            if (mine==place.end()) mine=std::find(place.begin(),place.end(),nullptr);
            if (mine==place.end()) continue;
            *mine=d.get();
            pads[size_t(mine-place.begin())]={true,d->state};
        }
    }
    void rumble(int index,quint8 strong,quint8 weak) override {
        auto *d=place[size_t(index)];
        if (!d) return;
        ff_effect effect{};
        effect.type=FF_RUMBLE;effect.id=__s16(d->effect);effect.replay.length=5000;
        effect.u.rumble.strong_magnitude=__u16(strong*257);effect.u.rumble.weak_magnitude=__u16(weak*257);
        if (ioctl(d->file.fd,EVIOCSFF,&effect)<0) return;
        d->effect=effect.id;
        input_event play{};
        play.type=EV_FF;play.code=__u16(effect.id);play.value=strong || weak;
        if (::write(d->file.fd,&play,sizeof(play))<0) return;
    }
};
}
std::vector<std::unique_ptr<PadSource>> padSources() {
    std::vector<std::unique_ptr<PadSource>> list;
    list.push_back(std::make_unique<EvdevSource>());
    return list;
}
bool padsSupported() {return true;}
bool padsReady() {return ::access(uinputPath,R_OK|W_OK)==0;}
std::unique_ptr<VirtualPads> createVirtualPads(VirtualPads::Rumble rumble) {
    if (!padsReady()) {
        const int error=errno;
        qCWarning(lcInput).noquote()<<"Could not create virtual controllers: no access to /dev/uinput:"<<Log::systemError(error);
        return {};
    }
    return std::make_unique<UinputPads>(std::move(rumble));
}
PadBus openPadBus(bool,const CancelScreen &) {
    if (padsReady()) return {true,{},{}};
    const int error=errno;
    qCWarning(lcInput).noquote()<<"Gamepads are off: no access to /dev/uinput:"<<Log::systemError(error);
    return {false,{},"Gamepads need access to /dev/uinput. Ask your distribution how to allow it for your account."};
}
}
