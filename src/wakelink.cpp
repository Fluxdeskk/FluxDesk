// Waking computers, as far as a session goes: the host tells a saved viewer
// that may control it which network cards it has, and calls another computer
// in its own network when that viewer asks for it. See wake.h.
#include "hostcontrol.h"
#include "link.h"
#include "log.h"
#include "wake.h"

namespace flux {
namespace W=HostWire;
void Link::tellCards() {
    if (!hosting || phase!=Phase::Live || !can(Wakes) || std::exchange(controls->cardsTold,true)) return;
    const auto cards=Wake::pack(cardSource?cardSource():Wake::own());
    if (!cards.isEmpty()) send(Machine,0,QByteArray(1,char(W::Cards))+cards);
}
void Link::wakeThere(const QByteArray &cards) {
    if (!hosting && phase==Phase::Live && can(Wakes) && Wake::unpack(cards) && !cards.isEmpty()) send(Machine,0,QByteArray(1,char(W::WakeOther))+cards);
}
bool Link::heardCards(const QByteArray &b) {
    const auto cards=Wake::unpack(b.mid(1));
    if (!cards || b.size()<2 || !can(Wakes)) return false;
    if (!cards->isEmpty()) emit cardsTold(Wake::pack(*cards));
    return true;
}
bool Link::askedToWake(const QByteArray &b) {
    const auto cards=Wake::unpack(b.mid(1));
    if (!cards || b.size()<2) return false;
    // It may have been taken away a moment ago.
    if (!can(Wakes) || cards->isEmpty()) return true;
    // One call is enough for a while, and nobody needs hundreds.
    const auto now=micros();
    auto &c=*controls;
    if (now-c.wokeAt<2000000) return true;
    c.wokeAt=now;
    qCInfo(lcSession).noquote()<<tag()<<"calls a sleeping computer in this network, as the viewer asked.";
    if (caller) caller(*cards);
    else Wake::call(*cards);
    return true;
}
}
