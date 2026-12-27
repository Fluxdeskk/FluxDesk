#include "linuxhands.h"
#include "log.h"
#include <QThread>
#include <cerrno>
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>

namespace flux {
namespace {
constexpr int span=65535;
constexpr char path[]="/dev/uinput";
bool put(int fd,int type,int code,int value) {
    input_event e{};
    e.type=__u16(type);e.code=__u16(code);e.value=value;
    return ::write(fd,&e,sizeof(e))==sizeof(e);
}
void flush(int fd) {put(fd,EV_SYN,SYN_REPORT,0);}
int make(const char *name,const std::function<void(int)> &abilities) {
    const int fd=::open(path,O_RDWR|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return -1;
    abilities(fd);
    uinput_setup setup{};
    setup.id={BUS_VIRTUAL,KernelHands::vendor,KernelHands::product,1};
    qstrncpy(setup.name,name,sizeof(setup.name));
    if (ioctl(fd,UI_DEV_SETUP,&setup)<0 || ioctl(fd,UI_DEV_CREATE)<0) {::close(fd);return -1;}
    return fd;
}
}
bool KernelHands::possible() {return ::access(path,R_OK|W_OK)==0;}
// Devices of its own, so that keys that someone holds here are not mixed up with these.
bool KernelHands::open() {
    if (keyboard>=0) {
        // Whatever draws the screen has to notice them first.
        if (const auto wait=ready-micros();wait>0) QThread::usleep(ulong(wait));
        return true;
    }
    if (failed) return false;
    keyboard=make("FluxDesk keyboard",[](int fd){
        for (const int type:{EV_KEY,EV_REP,EV_LED}) ioctl(fd,UI_SET_EVBIT,type);
        for (int key=KEY_ESC;key<=KEY_MICMUTE;++key) ioctl(fd,UI_SET_KEYBIT,key);
        for (const int led:{LED_NUML,LED_CAPSL,LED_SCROLLL}) ioctl(fd,UI_SET_LEDBIT,led);
    });
    const auto wheels=[](int fd){
        for (const int type:{EV_KEY,EV_REL}) ioctl(fd,UI_SET_EVBIT,type);
        for (const int button:{BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA}) ioctl(fd,UI_SET_KEYBIT,button);
        for (const int axis:{REL_WHEEL,REL_HWHEEL,REL_WHEEL_HI_RES,REL_HWHEEL_HI_RES}) ioctl(fd,UI_SET_RELBIT,axis);
    };
    pointer=make("FluxDesk pointer",[&](int fd){
        wheels(fd);
        ioctl(fd,UI_SET_EVBIT,EV_ABS);
        for (const int axis:{ABS_X,ABS_Y}) {
            uinput_abs_setup setup{};
            setup.code=__u16(axis);setup.absinfo.maximum=span;
            ioctl(fd,UI_SET_ABSBIT,axis);ioctl(fd,UI_ABS_SETUP,&setup);
        }
    });
    mouse=make("FluxDesk mouse",[&](int fd){
        wheels(fd);
        for (const int axis:{REL_X,REL_Y}) ioctl(fd,UI_SET_RELBIT,axis);
    });
    if (keyboard<0 || pointer<0 || mouse<0) {
        const int error=errno;
        close();
        failed=true;
        qCWarning(lcInput).noquote()<<"No keyboard and mouse for the visitor, as /dev/uinput is not available:"<<Log::systemError(error);
        return false;
    }
    ready=micros()+600000;
    QThread::usleep(600000);
    return true;
}
void KernelHands::close() {
    for (int *fd:{&keyboard,&pointer,&mouse}) if (*fd>=0) ::close(std::exchange(*fd,-1));
    forget();wheel[0]=wheel[1]=lit=0;
}
int KernelHands::locks() {
    input_event e{};
    while (keyboard>=0 && ::read(keyboard,&e,sizeof(e))==sizeof(e)) if (e.type==EV_LED) {
        const int bit=e.code==LED_CAPSL?int(CapsLock):e.code==LED_NUML?int(NumLock):0;
        lit=e.value?lit|bit:lit&~bit;
    }
    return lit;
}
void KernelHands::key(int code,bool down) {
    if (keyboard<0) return;
    put(keyboard,EV_KEY,code,down);flush(keyboard);
}
void KernelHands::button(int code,bool down,bool free) {
    const int fd=free?mouse:pointer;
    if (fd<0) return;
    put(fd,EV_KEY,code,down);flush(fd);
}
void KernelHands::go(const QPointF &share) {
    if (pointer<0) return;
    // A position means the middle of its pixel, which the width of the desktop decides.
    put(pointer,EV_ABS,ABS_X,qBound(0,qRound(share.x()*(span+1)),span));
    put(pointer,EV_ABS,ABS_Y,qBound(0,qRound(share.y()*(span+1)),span));
    flush(pointer);
}
void KernelHands::by(QPoint distance) {
    if (mouse<0) return;
    put(mouse,EV_REL,REL_X,distance.x());put(mouse,EV_REL,REL_Y,distance.y());flush(mouse);
}
void KernelHands::nudge(int pixels) {by({pixels,0});}
void KernelHands::turn(bool side,int amount,bool free) {
    const int fd=free?mouse:pointer;
    if (fd<0) return;
    // Whole notches for programs that know nothing finer.
    auto &rest=wheel[side];
    rest+=amount;
    const int notches=rest/120;
    rest-=notches*120;
    put(fd,EV_REL,side?REL_HWHEEL_HI_RES:REL_WHEEL_HI_RES,amount);
    if (notches) put(fd,EV_REL,side?REL_HWHEEL:REL_WHEEL,notches);
    flush(fd);
}
// ------------------------------------------------------------- what they all do
void Hands::press(int code,bool down) {
    if (down) held.insert(code);else held.remove(code);
    key(code,down);
}
void Hands::tap(const Keyboard::Stroke &s) {
    // Shift and AltGr as this letter needs them, whatever is held.
    const std::pair<int,bool> with[]{{KEY_LEFTSHIFT,s.shift},{KEY_RIGHTALT,s.third}};
    const auto before=held;
    for (const auto &[code,on]:with) if (held.contains(code)!=on) press(code,on);
    press(s.key,true);press(s.key,false);
    for (const auto &[code,on]:with) if (held.contains(code)!=before.contains(code)) press(code,before.contains(code));
}
void Hands::lift() {
    const auto keysDown=held;
    const auto buttonsDown=buttons;
    for (const int code:keysDown) press(code,false);
    for (auto it=buttonsDown.cbegin();it!=buttonsDown.cend();++it) button(it.key(),false,it.value());
    forget();
}
void Hands::act(const Input &e,const Keyboard::Keys &keys,const std::function<QPointF()> &place) {
    if (e.action==Action::Release) return lift();
    if (e.action==Action::Text) {
        const auto list=Keyboard::strokes(keys,char32_t(e.code));
        if (list.isEmpty() && !std::exchange(told,true)) qCInfo(lcInput)<<"A character that the layout at the screen does not have was left out.";
        const bool caps=!list.isEmpty() && (locks()&CapsLock);
        for (auto s:list) {
            // Caps Lock turns letters only.
            const auto row=keys.makes.value(s.key);
            if (caps && !s.third && row[0]!=row[1] && QChar::toUpper(row[0])==row[1]) s.shift=!s.shift;
            tap(s);
        }
        return;
    }
    if (e.action==Action::Locks) {
        const int now=locks();
        for (const auto &[bit,code]:{std::pair{int(CapsLock),KEY_CAPSLOCK},{int(NumLock),KEY_NUMLOCK}})
            if ((e.code>>8&bit) && bool(e.code&bit)!=bool(now&bit)) {press(code,true);press(code,false);}
        return;
    }
    if (e.action==Action::KeyDown || e.action==Action::KeyUp) {
        const bool down=e.action==Action::KeyDown;
        // A key goes up as it went down, also when the layout changed meanwhile.
        int code=down?pressed.value(e.code):pressed.take(e.code);
        if (!code) code=Keyboard::place(keys,e.code);
        // One that stays down repeats by itself.
        if (!code || down==held.contains(code)) return;
        if (down) pressed.insert(e.code,code);
        return press(code,down);
    }
    if (e.action!=Action::Move && e.action!=Action::Down && e.action!=Action::Up && e.action!=Action::Scroll && e.action!=Action::Pan) return;
    if (!e.free) go(place());
    else if (e.action==Action::Move) by(e.distance());
    if ((e.action==Action::Scroll || e.action==Action::Pan) && e.code) {
        const bool side=e.action==Action::Pan;
        turn(side,(side?-1:1)*qBound(-2400,e.code,2400),e.free);
    }
    if ((e.action==Action::Down || e.action==Action::Up) && e.code>=1 && e.code<=mouseButtons) {
        static constexpr int codes[]{0,BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA};
        const bool down=e.action==Action::Down;
        const int code=codes[e.code];
        if (down==buttons.contains(code)) return;
        // It goes up on the device where it went down.
        const bool free=down?e.free:buttons.take(code);
        if (down) buttons.insert(code,free);
        button(code,down,free);
    }
}
}
