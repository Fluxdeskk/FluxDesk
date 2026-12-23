#include "gamepad.h"
#include "log.h"
#include <QtEndian>
#include <chrono>

namespace flux {
QByteArray packPad(int index,bool connected,const PadState &s) {
    QByteArray b(14,0);
    auto *p=b.data();
    p[0]=char(index);p[1]=char(connected);
    qToBigEndian(s.buttons,p+2);
    p[4]=char(s.left);p[5]=char(s.right);
    const qint16 sticks[]{s.leftX,s.leftY,s.rightX,s.rightY};
    for (int i=0;i<4;++i) qToBigEndian(sticks[i],p+6+2*i);
    return b;
}
bool unpackPad(const QByteArray &b,int &index,bool &connected,PadState &s) {
    if (b.size()!=14 || quint8(b[0])>=maxPads || quint8(b[1])>1) return false;
    const auto *p=b.constData();
    index=p[0];connected=p[1];
    s.buttons=qFromBigEndian<quint16>(p+2)&0xf7ff; // One bit has no button.
    s.left=quint8(p[4]);s.right=quint8(p[5]);
    qint16 *sticks[]{&s.leftX,&s.leftY,&s.rightX,&s.rightY};
    for (int i=0;i<4;++i) *sticks[i]=qFromBigEndian<qint16>(p+6+2*i);
    return true;
}
bool parsePlayStation(quint16 product,bool wireless,QByteArrayView r,PadState &s) {
    const bool sense=product==0x0ce6 || product==0x0df2;
    const auto id=r.isEmpty()?0:quint8(r[0]);
    // Where the sticks begin, then the triggers and buttons after them. A pad
    // sends short reports over Bluetooth until something asks for long ones.
    int sticks=1,triggers=8,buttons=5;
    if (sense && !wireless && id==0x01) {triggers=5;buttons=8;}
    else if (sense && wireless && id==0x31) {sticks=2;triggers=6;buttons=9;}
    else if (!sense && wireless && id==0x11) {sticks=3;triggers=10;buttons=7;}
    else if (id!=0x01) return false;
    if (r.size()<qMax(triggers+2,buttons+3)) return false;
    const auto at=[&](int i){return quint8(r[i]);};
    const auto axis=[&](int i){return qint16(at(i)*257-32768);};
    const auto turned=[&](int i){return qint16(32767-at(i)*257);};
    s={};
    s.leftX=axis(sticks);s.leftY=turned(sticks+1);
    s.rightX=axis(sticks+2);s.rightY=turned(sticks+3);
    s.left=at(triggers);s.right=at(triggers+1);
    // Eight directions clockwise from up, or none.
    static constexpr quint8 pad[]{PadState::Up,PadState::Up|PadState::Right,PadState::Right,PadState::Right|PadState::Down,
        PadState::Down,PadState::Down|PadState::Left,PadState::Left,PadState::Left|PadState::Up};
    const auto face=at(buttons),more=at(buttons+1),rest=at(buttons+2);
    if ((face&15)<8) s.buttons|=pad[face&15];
    static constexpr std::pair<quint8,quint16> faces[]{{0x10,PadState::X},{0x20,PadState::A},{0x40,PadState::B},{0x80,PadState::Y}},
        others[]{{0x01,PadState::LeftShoulder},{0x02,PadState::RightShoulder},{0x10,PadState::Back},{0x20,PadState::Start},
                 {0x40,PadState::LeftStick},{0x80,PadState::RightStick}};
    for (auto [bit,button]:faces) if (face&bit) s.buttons|=button;
    for (auto [bit,button]:others) if (more&bit) s.buttons|=button;
    if (rest&1) s.buttons|=PadState::Guide;
    return true;
}
PadReader::PadReader(QObject *parent):QThread(parent) {qRegisterMetaType<PadState>();}
PadReader::~PadReader() {
    {
        std::lock_guard lock(mutex);
        stopping=true;wake.notify_one();
    }
    wait();
}
void PadReader::setActive(bool on) {
    std::lock_guard lock(mutex);
    if (active==on) return;
    active=on;wake.notify_one();
    if (on && !isRunning()) start(QThread::HighPriority);
}
void PadReader::rumble(int index,quint8 strong,quint8 weak) {
    if (index<0 || index>=maxPads) return;
    std::lock_guard lock(mutex);
    motors[index]={strong,weak,true};
}
void PadReader::run() {
    const auto sources=padSources();
    std::array<PadSource::Pad,maxPads> known;
    std::array<Clock::time_point,maxPads> told{};
    std::array<bool,maxPads> shaking{};
    auto shake=[&](int i,quint8 strong,quint8 weak){
        shaking[i]=strong || weak;
        for (const auto &source:sources) source->rumble(i,strong,weak);
    };
    for (;;) {
        bool on;
        std::array<Motors,maxPads> now;
        {
            std::unique_lock lock(mutex);
            if (stopping) break;
            on=active;now=motors;
            for (auto &m:motors) m.changed=false;
        }
        std::array<PadSource::Pad,maxPads> pads;
        if (on) for (const auto &source:sources) source->poll(pads);
        for (int i=0;i<maxPads;++i) {
            auto next=pads[i];
            // Let go of everything before looking away.
            if (!on) next={known[i].connected,{}};
            const auto time=Clock::now();
            const bool press=next.connected!=known[i].connected || next.state.buttons!=known[i].state.buttons;
            // Buttons at once. Sticks never rest, so they take turns.
            if (press || (!(next.state==known[i].state) && (!on || time-told[i]>=std::chrono::milliseconds(7)))) {
                if (next.connected!=known[i].connected) qCInfo(lcInput)<<"Gamepad"<<i+1<<(next.connected?"connected.":"disconnected.");
                known[i]=next;told[i]=time;
                emit changed(i,next.connected,next.state);
            }
            if (on && now[i].changed) shake(i,now[i].strong,now[i].weak);
            else if (!on && shaking[i]) shake(i,0,0);
        }
        std::unique_lock lock(mutex);
        if (stopping) break;
        // Controllers report every four to eight milliseconds.
        if (active) wake.wait_for(lock,std::chrono::milliseconds(4),[&]{return stopping;});
        else if (!on) wake.wait(lock,[&]{return stopping || active;});
    }
    for (int i=0;i<maxPads;++i) if (shaking[i]) shake(i,0,0);
}
QString padsUnsupported() {
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    return {};
#elif defined(Q_OS_MACOS)
    // Virtual HID devices and DriverKit both need an entitlement that Apple
    // grants on request. Without it macOS refuses the device.
    return "macOS lets only apps with a special permission from Apple add game controllers, and FluxDesk does not have it. "
           "Gamepads of this Mac still work when you connect to Windows or Linux.";
#else
    return "Gamepads are not available on this system.";
#endif
}
#if !defined(Q_OS_WIN) && !defined(Q_OS_LINUX)
std::unique_ptr<VirtualPads> createVirtualPads(VirtualPads::Rumble) {return {};}
bool padsSupported() {return false;}
bool padsReady() {return false;}
PadBus openPadBus(bool,const CancelScreen &) {return {false,{},padsUnsupported()};}
#ifndef Q_OS_MACOS
std::vector<std::unique_ptr<PadSource>> padSources() {return {};}
#endif
#endif
}
