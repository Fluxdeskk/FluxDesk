// Switching sides, as far as a session goes. A session has one direction, so
// the other one is a new session: whoever watches offers to show their own
// computer instead, and the person at this computer agrees, or asks for it
// first. Then an invitation comes through the session, which is encrypted and
// leads to that computer alone, and the session ends. See sides.cpp.
#include "hostcontrol.h"
#include "link.h"
#include "log.h"

namespace flux {
namespace W=HostWire;
using Asking=HostControls::Asking;
namespace {
constexpr int partSize=120,mostParts=8;
// Of W::AskSides. Link has an Offer of its own, which would hide a constant of that name in here.
constexpr char anOffer=1,aPart=2;
}
void Link::allowSides(bool on) {
    if (!hosting) return;
    controls->sides=on;
    stateAbilities();
}
void Link::wantSides() {
    if (!hosting || phase!=Phase::Live || !can(SideSwitch)) return;
    controls->sidesWanted=micros();
    sidesAnswer(W::SidesWanted);
}
void Link::sidesAnswer(int answer) {
    if (phase==Phase::Live && can(SideSwitch)) send(Machine,0,QByteArray(1,char(W::Sides))+char(answer));
}
void Link::offerSides(bool control) {
    if (hosting || phase!=Phase::Live || !can(SideSwitch)) return;
    send(Machine,0,QByteArray(1,char(W::AskSides))+anOffer+char(control));
}
void Link::giveSides(const QString &invitation) {
    const auto text=invitation.toUtf8();
    const int parts=int((text.size()+partSize-1)/partSize);
    if (hosting || phase!=Phase::Live || !can(SideSwitch) || !parts || parts>mostParts) return;
    for (int i=0;i<parts;++i) send(Machine,0,QByteArray(1,char(W::AskSides))+aPart+char(i)+char(parts)+text.mid(i*partSize,partSize));
}
// Host.
bool Link::askedForSides(const QByteArray &b) {
    auto &c=*controls;
    if (b.size()<3) return false;
    if (b[1]==anOffer) {
        if (b.size()!=3 || quint8(b[2])>1) return false;
        // It may have been taken away a moment ago.
        if (!can(SideSwitch)) return true;
        if (asking() || c.applying || micros()<c.quietUntil) {sidesAnswer(W::SidesBusy);return true;}
        c.sidesText.clear();c.sidesParts=0;c.sidesAgreed=false;
        // The person here asked for it, so that is the answer.
        if (c.sidesWanted && micros()-std::exchange(c.sidesWanted,0)<120000000) {c.sidesAgreed=true;sidesAnswer(W::SidesAgreed);return true;}
        c.asking=Asking::Sides;c.deadline=micros()+c.patience;
        if (cfg.control) inputSink(cfg.screens.first(),{Action::Release});
        qCInfo(lcAccess).noquote()<<tag()<<"offers to show its own computer instead, and asks the person here.";
        emit sidesOffered(b[2]==1);
        return true;
    }
    if (b[1]!=aPart || b.size()<5) return false;
    const int part=quint8(b[2]),parts=quint8(b[3]);
    if (!parts || parts>mostParts || part>=parts || (part+1<parts && b.size()!=4+partSize)) return false;
    // Only after a yes, once, and in order.
    if (!can(SideSwitch) || !c.sidesAgreed) return true;
    if (part!=c.sidesParts) return false;
    c.sidesText+=b.mid(4);++c.sidesParts;
    if (part+1<parts) return true;
    c.sidesAgreed=false;c.sidesParts=0;
    sidesAnswer(W::SidesTaken);
    c.sidesTurned=true; // The person here looks at the other screen next, so this one is not locked.
    emit sidesInvited(QString::fromUtf8(std::exchange(c.sidesText,{})));
    return true;
}
// Viewer.
bool Link::heardSides(const QByteArray &b) {
    if (b.size()!=2 || quint8(b[1])>W::SidesWanted || !can(SideSwitch)) return false;
    emit sidesAnswered(b[1]);
    return true;
}
}
