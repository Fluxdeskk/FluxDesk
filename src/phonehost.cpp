#include "phonehost.h"
#include "link.h"
#include "log.h"

namespace flux {
namespace W=HostWire;
namespace {
constexpr int eachSecond=20; // More than a person presses, also with a key held down.
}
QByteArray W::phoneState(const PhoneState &s) {
    return QByteArray(1,char(PhoneTold))+char(s.acts)+char(s.locked);
}
std::optional<PhoneState> W::readPhoneState(const QByteArray &b) {
    if (b.size()!=3 || quint8(b[0])!=PhoneTold || quint8(b[1])>=1<<phoneActs || quint8(b[2])>1) return {};
    return PhoneState{quint8(b[1]),b[2]!=0};
}
QByteArray W::phoneAct(PhoneAct act) {return QByteArray(1,char(AskPhone))+char(act);}
std::optional<PhoneAct> W::readPhoneAct(const QByteArray &b) {
    if (b.size()!=2 || quint8(b[0])!=AskPhone || !b[1] || quint8(b[1])>phoneActs) return {};
    return PhoneAct(quint8(b[1]));
}

void Link::enablePhone(PhoneState state,std::function<void(PhoneAct)> press) {
    if (!hosting && phase!=Phase::Idle) return;
    auto &p=controls->phone;
    p.here=true;p.state=state;p.press=std::move(press);
    // Its owner reads what someone gets before they say yes. That is no control
    // now, also if they turn it on again later.
    if (state.locked && phase<Phase::Starting) {cfg.control=false;cfg.options.tools&=~Clipboard;}
    stateAbilities();
    tellPhone();
}
void Link::tellPhone() {
    auto &p=controls->phone;
    if (!hosting || phase!=Phase::Live || !p.here || !can(PhoneHost)) return;
    // Whoever only watches has no use for the buttons.
    auto now=p.state;
    if (!cfg.control || revoked) now.acts=0;
    if (std::exchange(p.told,now)!=now) send(Machine,0,W::phoneState(now));
}
void Link::requestPhone(PhoneAct act) {
    if (!hosting && phase==Phase::Live && cfg.control && !revoked && can(PhoneHost)) send(Machine,0,W::phoneAct(act));
}
bool Link::phoneMessage(const QByteArray &b) {
    if (!hosting) {
        const auto state=W::readPhoneState(b);
        if (!state) return false;
        emit phoneOffered(*state);
        return true;
    }
    const auto act=W::readPhoneAct(b);
    if (!act) return false;
    auto &p=controls->phone;
    // Permission can end while a request is on its way. Only the form counts.
    if (!can(PhoneHost) || !cfg.control || revoked || stalledAt || asking() || !p.press || !(p.state.acts&phoneBit(*act))) return true;
    const auto now=micros();
    if (now-p.second>=1000000) {p.second=now;p.asked=0;}
    if (++p.asked>eachSecond) return true;
    activeAt=now;
    qCDebug(lcInput).noquote()<<tag()<<"presses button"<<int(*act)<<"of this phone.";
    p.press(*act);
    return true;
}
}
