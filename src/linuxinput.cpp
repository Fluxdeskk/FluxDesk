#include "linuxinput.h"
#include "log.h"
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

namespace flux {
namespace {
// Characters on spare keys, as xdotool types them. The mapping belongs to the
// X server, so one set of keys serves every connection of this process.
struct Typing {
    std::mutex lock;
    ScratchKeys keys;
    TextBudget budget;
    qint64 looked=0;
    // The keyboard map of a moment ago, for the next characters of the same text.
    std::vector<KeySym> map;
    int low=0,per=0;
    qint64 mapped=0;
};
Typing &typing() {static Typing one;return one;}
void look(::Display *x,Typing &t) {
    int low=0,high=0,per=0;
    XDisplayKeycodes(x,&low,&high);
    const bool had=!t.looked || !t.keys.empty();
    t.looked=micros();
    if (high<low) return;
    KeySym *map=XGetKeyboardMapping(x,KeyCode(low),high-low+1,&per);
    if (!map) return;
    t.keys.reset(spareKeycodes(map,low,high-low+1,per,10));
    XFree(map);
    if (had && t.keys.empty())
        qCInfo(lcInput)<<"Typing characters that the keyboard layout lacks is off: none of the key codes"<<low<<"to"<<high<<"is free.";
}
// A key of the layout that makes the character changes nothing for anyone, so any
// number of them arrives, also at a program that is late. Not while something is
// held or locked that would make another character of it, or in a second layout.
bool pressPlain(::Display *x,Typing &t,KeySym sym) {
    XkbStateRec state{};
    if (XkbGetState(x,XkbUseCoreKbd,&state)!=Success || state.group || (state.mods&~XkbKeysymToModifiers(x,XK_Num_Lock))) return false;
    if (const auto now=micros();!t.mapped || now-t.mapped>250000) {
        int high=0;
        XDisplayKeycodes(x,&t.low,&high);
        KeySym *map=high<t.low?nullptr:XGetKeyboardMapping(x,KeyCode(t.low),high-t.low+1,&t.per);
        t.map.clear();
        if (map) {t.map.assign(map,map+(high-t.low+1)*t.per);XFree(map);}
        t.mapped=now;
    }
    const int count=t.per>0?int(t.map.size())/t.per:0;
    const auto use=plainKey(t.map.data(),t.low,count,t.per,sym);
    const int shift=use.shift?plainKey(t.map.data(),t.low,count,t.per,KeySym(XK_Shift_L)).key:0;
    if (!use.key || (use.shift && !shift)) return false;
    if (shift) XTestFakeKeyEvent(x,unsigned(shift),True,0);
    XTestFakeKeyEvent(x,unsigned(use.key),True,0);
    XTestFakeKeyEvent(x,unsigned(use.key),False,0);
    if (shift) XTestFakeKeyEvent(x,unsigned(shift),False,0);
    XFlush(x);
    return true;
}
void bind(::Display *x,int key,KeySym sym) {
    KeySym both[2]{sym,sym}; // Shift and Caps Lock change nothing.
    XChangeKeyboardMapping(x,key,2,both,1);
}
}
bool textReady(::Display *x) {
    if (!x) return false;
    auto &t=typing();
    std::lock_guard guard(t.lock);
    if (!t.looked) look(x,t);
    return !t.keys.empty();
}
void typeText(::Display *x,qint32 scalar) {
    if (!x || !textScalar(scalar)) return;
    auto &t=typing();
    std::lock_guard guard(t.lock);
    const auto sym=keysymFor(char32_t(scalar));
    if (!t.keys.has(sym) && pressPlain(x,t,sym)) return;
    const auto now=micros();
    // Someone may switch the layout. Look again between bursts.
    if (!t.looked || (t.keys.idle() && now-t.looked>10000000)) look(x,t);
    if (t.keys.empty() || !t.budget.take(now)) return;
    const auto use=t.keys.pick(sym,now);
    if (use.wait) std::this_thread::sleep_for(std::chrono::microseconds(use.wait));
    if (use.remap) {bind(x,use.key,sym);XSync(x,False);t.mapped=0;}
    XTestFakeKeyEvent(x,unsigned(use.key),True,0);
    XTestFakeKeyEvent(x,unsigned(use.key),False,0);
    XFlush(x);
    t.keys.used(use.key,sym,micros());
}
void settleText(::Display *x,bool all) {
    if (!x) return;
    auto &t=typing();
    std::lock_guard guard(t.lock);
    const auto wait=all?t.keys.unsettled(micros()):0;
    if (wait>0) std::this_thread::sleep_for(std::chrono::microseconds(wait));
    const auto keys=t.keys.expired(micros(),all);
    for (int key:keys) bind(x,key,NoSymbol);
    if (!keys.empty()) {XFlush(x);t.mapped=0;}
}

namespace {
constexpr char uinputPath[]="/dev/uinput";
// The viewer's pen as a tablet of its own, which X spreads over the whole
// screen. Like gamepads, it needs access to /dev/uinput.
struct Tablet {
    std::mutex lock;
    int fd=-1;
    TabletReport sent;
    qint64 used=0;
    bool failing=false; // Making the device failed, and was logged.
    ~Tablet() {close();}
    void close() {
        if (fd>=0) ::close(std::exchange(fd,-1));
        sent={};
    }
    bool open() {
        if (fd>=0) return true;
        const int file=::open(uinputPath,O_WRONLY|O_NONBLOCK|O_CLOEXEC);
        if (file<0) return refused("open /dev/uinput");
        ioctl(file,UI_SET_EVBIT,EV_KEY);ioctl(file,UI_SET_EVBIT,EV_ABS);
        for (int key:{BTN_TOOL_PEN,BTN_TOOL_RUBBER,BTN_TOUCH,BTN_STYLUS}) ioctl(file,UI_SET_KEYBIT,key);
        ioctl(file,UI_SET_PROPBIT,INPUT_PROP_DIRECT);
        const auto axis=[&](int code,int low,int high,int resolution){
            uinput_abs_setup setup{};
            setup.code=__u16(code);
            setup.absinfo.minimum=low;setup.absinfo.maximum=high;setup.absinfo.resolution=resolution;
            ioctl(file,UI_SET_ABSBIT,code);ioctl(file,UI_ABS_SETUP,&setup);
        };
        // libinput ignores a tablet without a size. Tilt counts per radian.
        axis(ABS_X,0,tabletRange,100);axis(ABS_Y,0,tabletRange,100);
        axis(ABS_PRESSURE,0,65535,0);
        axis(ABS_TILT_X,-90,90,57);axis(ABS_TILT_Y,-90,90,57);
        uinput_setup setup{};
        setup.id={BUS_VIRTUAL,0,0,1};
        qstrncpy(setup.name,"FluxDesk pen",sizeof(setup.name));
        if (ioctl(file,UI_DEV_SETUP,&setup)<0 || ioctl(file,UI_DEV_CREATE)<0) {refused("create a uinput device");::close(file);return false;}
        if (std::exchange(failing,false)) qCInfo(lcInput)<<"The virtual pen device works again.";
        fd=file;
        return true;
    }
    // The pen moves many times a second and each move tries again. A failure
    // is logged once until the device works again.
    bool refused(const char *what) {
        const int error=errno;
        if (!std::exchange(failing,true)) qCWarning(lcInput).noquote()<<"Could not"<<what<<"for the viewer's pen:"<<Log::systemError(error);
        return false;
    }
    void put(int type,int code,int value) {
        input_event e{};
        e.type=__u16(type);e.code=__u16(code);e.value=value;
        if (::write(fd,&e,sizeof(e))!=ssize_t(sizeof(e))) return;
    }
    // The kernel passes on only what changed.
    void send(const TabletReport &r) {
        put(EV_KEY,BTN_TOOL_PEN,r.pen);put(EV_KEY,BTN_TOOL_RUBBER,r.rubber);
        put(EV_ABS,ABS_X,r.x);put(EV_ABS,ABS_Y,r.y);put(EV_ABS,ABS_PRESSURE,r.pressure);
        put(EV_ABS,ABS_TILT_X,r.tiltX);put(EV_ABS,ABS_TILT_Y,r.tiltY);
        put(EV_KEY,BTN_TOUCH,r.touch);put(EV_KEY,BTN_STYLUS,r.stylus);
        put(EV_SYN,SYN_REPORT,0);
        sent=r;
    }
};
Tablet &tablet() {static Tablet one;return one;}
}
bool tabletReady() {
    if (::access(uinputPath,R_OK|W_OK)==0) return true;
    // Asked again for each session. Once per run is enough.
    const int error=errno;
    static std::atomic_bool told{false};
    if (!told.exchange(true)) qCInfo(lcInput).noquote()<<"Pen input is off: no access to /dev/uinput:"<<Log::systemError(error);
    return false;
}
void moveTablet(QPoint at,QSize desktop,const PenState &pen) {
    auto &t=tablet();
    std::lock_guard guard(t.lock);
    const auto next=tabletReport(pen,at,desktop);
    if ((!next.near_() && !t.sent.near_()) || !t.open()) return;
    for (const auto &frame:tabletSteps(t.sent,next)) t.send(frame);
    t.used=micros();
}
void settleTablet(bool lift) {
    auto &t=tablet();
    std::lock_guard guard(t.lock);
    if (t.fd<0) return;
    if (lift) for (const auto &frame:tabletSteps(t.sent,{})) t.send(frame);
    // A tablet nobody used for a minute leaves the list of devices.
    else if (!t.sent.near_() && micros()-t.used>60000000) t.close();
}
}
