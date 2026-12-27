#include "link.h"
#include "log.h"

// Whose screen of a Windows PC a saved device sees. The host tells who is
// signed in, only to a device that may choose, and moves there if it is asked
// to. The visit then ends as one that comes back. See signedin.h.
namespace flux {
namespace W=HostWire;

// Host: called again as soon as something changed. Only news travels.
void Link::offerPeople(std::optional<QVector<SignedIn>> people) {
    if (!hosting) return;
    auto &c=*controls;
    const bool on=people.has_value(),news=on && c.people!=*people;
    if (news || !on) c.people=on?std::move(*people):QVector<SignedIn>{};
    if (std::exchange(c.peopleOffered,on)!=on) stateAbilities();
    tellPeople(news);
}
void Link::tellPeople(bool news) {
    auto &c=*controls;
    if (!hosting || phase!=Phase::Live) return;
    if (!can(OtherSessions)) {c.peopleTold=false;return;}
    if (std::exchange(c.peopleTold,true) && !news) return;
    for (const auto &part:Sessions::pack(c.people)) if (phase==Phase::Live) send(Machine,0,part);
}
bool Link::askedForSession(const QByteArray &b) {
    const auto id=Sessions::readWish(b);
    if (!id) return false;
    // The permission can end while a request is on its way. Asking again and again brings nothing.
    auto &c=*controls;
    if (!can(OtherSessions) || stalledAt || micros()-c.peopleAskedAt<500000) return true;
    c.peopleAskedAt=micros();
    if (*id) emit sessionChosen(*id);else tellPeople(true);
    return true;
}
void Link::answerSession(int answer) {
    if (hosting && phase==Phase::Live && can(OtherSessions)) send(Machine,0,QByteArray(1,char(W::Sessions))+'\1'+char(answer));
}
void Link::requestSession(quint32 id) {
    if (!hosting && phase==Phase::Live && can(OtherSessions)) send(Machine,0,Sessions::wish(id));
}
// Viewer: the host is not trusted with more than such a list can hold.
bool Link::heardPeople(const QByteArray &b) {
    if (!(abilities()&peerStated&OtherSessions)) return false;
    if (b.size()==3 && b[1]=='\1') {
        if (quint8(b[2])>Sessions::Failed) return false;
        emit sessionAnswered(quint8(b[2]));
        return true;
    }
    const auto part=Sessions::readPart(b);
    auto &c=*controls;
    if (!part) return false;
    if (!can(OtherSessions)) return true; // Taken back while this was on its way.
    if (!part->part) {c.peopleComing.clear();c.peopleNext=0;}
    else if (part->part!=c.peopleNext) return false;
    c.peopleComing+=part->people;
    if (!Sessions::together(c.peopleComing)) return false;
    c.peopleNext=part->part+1;
    if (c.peopleNext<part->parts) return true;
    c.people=std::exchange(c.peopleComing,{});c.peopleNext=0;
    emit signedInTold(c.people);
    return true;
}
}
