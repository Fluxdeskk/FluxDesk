#include "link.h"
#include "log.h"
#include <QTimer>

// The profiles of the host's displays, for a viewer that matches its colors to
// them. The viewer asks with a Profile message of one byte, on or off. The host
// answers with session messages that hold one piece each, one at a time, so
// that input and pictures keep going.
namespace flux {
void Link::setColorMatching(bool on) {
    colorMatching=on;
    askProfiles();
}
void Link::askProfiles() {
    if (hosting || phase!=Phase::Live || !can(ColorProfiles) || profilesAsked==colorMatching) return;
    profilesAsked=colorMatching;
    if (colorMatching) profilesAt=micros();
    send(Profile,0,QByteArray(1,char(colorMatching)));
}
bool Link::wantProfiles(bool on) {
    // Earlier viewers never ask. Nothing is sent without an agreement.
    if (!can(ColorProfiles)) return true;
    profilesWanted=on;
    if (!on) {profilesOut.clear();return true;}
    // Asking again and again reads nothing new, and what is on its way stays.
    const auto now=micros();
    if (profilesAt && now-profilesAt<1000000) return true;
    profilesAt=now;
    profilesOut.clear();
    for (int i=0;i<cfg.screens.size();++i) queueProfile(i);
    return true;
}
void Link::queueProfile(int i) {
    if (!hosting || !profilesWanted || !present(i)) return;
    auto icc=profileSource ? profileSource(cfg.screens[i]) : displayProfile(cfg.screens[i]);
    // Only what a viewer can use. Otherwise it learns that there is none.
    if (!icc.isEmpty() && !profileColors(icc).isValid()) {
        qCInfo(lcCapture).noquote()<<tag()<<"can't use the color profile of"<<cfg.displayName(i)<<QString("(%1 bytes).").arg(icc.size());
        icc.clear();
    }
    const bool idle=profilesOut.empty();
    profilesOut.add(i,places[i].serial,std::move(icc));
    if (idle) QTimer::singleShot(0,this,&Link::sendProfiles);
}
void Link::sendProfiles() {
    if (!hosting || phase!=Phase::Live || profilesOut.empty()) return;
    if (stalledAt) {QTimer::singleShot(200,this,&Link::sendProfiles);return;}
    const auto piece=profilesOut.next([this](int i,quint64 serial){return present(i) && places[i].serial==serial;});
    if (piece.isEmpty() || !send(Collaboration,0,piece)) return;
    profilesOut.sent();
    if (!profilesOut.empty()) QTimer::singleShot(40,this,&Link::sendProfiles);
}
bool Link::receiveProfile(const QByteArray &b) {
    // Never asked: a host that sends them anyway is not to be trusted.
    if (hosting || !can(ColorProfiles) || !profilesAt) return false;
    // Pieces count like the messages of the session tools.
    const auto now=micros();
    if (now-toolWindow>=1000000) {toolWindow=now;toolCount=filePackets=0;}
    if (++toolCount>1024) return false;
    // Asked before, and no longer: what was on its way is of no use now.
    if (!profilesAsked) {profilesIn={};return true;}
    int display=0;
    const auto result=profilesIn.add(b,display);
    if (result==ProfileReceiver::Damaged) {
        qCWarning(lcCapture).noquote()<<tag()<<"got a damaged color profile piece for display"<<display+1<<"from the host.";
        return false;
    }
    // A virtual screen may have gone while its profile was on the way.
    if (!present(display)) {profilesIn.reset(display);return true;}
    if (result==ProfileReceiver::Complete) {
        auto icc=profilesIn.take(display);
        if (!profileColors(icc).isValid()) icc.clear();
        emit colorProfile(display,icc);
    }
    return true;
}
}
