#include "loopguard.h"
#include "link.h"
#include "language.h"
#include "log.h"
#include <QtEndian>
#include <openssl/crypto.h>

// Requests about the host computer itself: another display mode, a restart or
// shutdown, and coming back after a lost connection. Both sides state the
// abilities first, so earlier versions never see a Machine message. Each
// request waits for the person at the host unless the device was allowed in
// advance, and nobody answering means no.
namespace flux {
namespace {
namespace W=HostWire;
using Asking=HostControls::Asking;
QByteArray op(quint8 code,const QByteArray &rest={}) {return QByteArray(1,char(code))+rest;}
QByteArray byte(int value) {return QByteArray(1,char(value));}
bool oneAction(int action) {return action==Restart || action==ShutDown || action==SafeMode;}
}

void Link::enableDisplayModes(std::shared_ptr<Resolutions> modes,bool granted) {
    auto &c=*controls;
    c.modes=std::move(modes);c.modesGranted=granted;
    stateAbilities();
    offerHostControls();
}
void Link::enablePower(std::shared_ptr<Power> power,bool granted) {
    auto &c=*controls;
    c.power=std::move(power);c.powerGranted=granted;
    c.actions=c.power?c.power->actions()&(Restart|ShutDown|SafeMode):0;
    stateAbilities();
    offerHostControls();
}
void Link::grantPower(bool on,bool asks) {
    if (asks) controls->powerGranted=on;
    else if (on!=bool(controls->power)) enablePower(on?powerControl():nullptr,on);
}
void Link::allowResume(int seconds) {
    controls->resumeSeconds=qBound(0,seconds,3600);
    stateAbilities();
}
Abilities Link::hostWithheld() const {
    const auto &c=*controls;
    Abilities bits=0;
    // Teams sessions have their own rules, and none of these.
    const bool personal=!cfg.options.managed;
    if (!c.modes || c.withdrawn || !personal) bits|=DisplayModes;
    if (!c.power || !c.actions || c.withdrawn || !personal) bits|=PowerControl;
    if (!c.arranger || !cfg.control || revoked || c.withdrawn || !personal) bits|=ArrangeDisplays;
    if (c.shellKey.size()!=32 || !cfg.control || revoked || c.withdrawn || !personal) bits|=SecureShell;
    if (!offersPicture()) bits|=PictureChoice;
    if (!(saved || c.kept) || !cfg.control || revoked || c.withdrawn || !personal) bits|=Wakes|Brings;
    if (!c.sides || c.withdrawn || !personal) bits|=SideSwitch;
    if (!c.peopleOffered || !saved || c.withdrawn || !personal) bits|=OtherSessions;
    if (c.ownShell.size()!=32 || !cfg.control || revoked || c.withdrawn || !personal) bits|=OwnShell;
    if (c.resumeSeconds<10 || !net || !personal || (saved && !c.resuming) || c.resumeWithdrawn) bits|=ResumeVisit;
    return bits;
}
bool Link::asking() const {return controls->asking!=Asking::Nothing;}

// Host: what the viewer may ask for, once it said it understands.
void Link::offerHostControls() {
    if (!hosting || phase!=Phase::Live) return;
    if (can(DisplayModes)) for (int i=0;i<cfg.screens.size() && phase==Phase::Live;++i) if (present(i)) sendModes(i);
    if (can(PowerControl) && phase==Phase::Live) send(Machine,0,op(W::PowerOffer,byte(controls->actions)));
    if (can(SecureShell) && phase==Phase::Live) send(Machine,0,op(W::Shell,controls->shellKey+controls->shellAccount.toUtf8().left(64)));
    if (can(OwnShell) && phase==Phase::Live) send(Machine,0,op(W::OwnShell,controls->ownShell+controls->shellAccount.toUtf8().left(64)));
    if (phase==Phase::Live) tellLayout();
    tellPicture();
    tellCards();
    tellBring();
    tellPhone();
    tellPeople();
    if (!std::exchange(controls->introduced,can(Introduces))) askComputer(LoopGuard::question());
}
void Link::sendModes(int i) {
    auto &c=*controls;
    auto &s=c.screens[i];
    s.modes.clear();s.current=-1;
    if (c.modes && !cfg.screens[i].virtualScreen && !cfg.screens[i].portal) {
        int current=-1;
        auto list=c.modes->modes(cfg.screens[i],current);
        const auto now=current>=0 && current<list.size() ? list[current] : DisplayMode{};
        // Only what one session can carry.
        list.removeIf([&](const DisplayMode &m){Config next=cfg;next.screens[i].pixels=m.pixels;return !next.supportedDisplays();});
        current=int(list.indexOf(now));
        s.modes=W::usable(list,current);s.current=current;
    }
    const int original=s.changed?int(s.modes.indexOf(s.original)):-1;
    for (const auto &part:W::modeList(i,s.modes,s.current,original)) if (phase==Phase::Live) send(Machine,0,part);
}
void Link::modeAnswer(int id,quint8 answer,const DisplayMode &mode) {
    send(Machine,0,op(W::ModeResult,byte(id)+byte(answer)+(mode.valid()?W::mode(mode):QByteArray())));
}
void Link::powerAnswer(int action,quint8 answer) {
    send(Machine,0,op(W::PowerResult,byte(action)+byte(answer)));
}
void Link::askMode(int id,const DisplayMode &mode) {
    auto &c=*controls;
    if (!can(DisplayModes) || cfg.screens[id].virtualScreen) return modeAnswer(id,W::Unavailable,mode);
    if (asking() || c.applying || stalledAt || micros()<c.quietUntil) return modeAnswer(id,W::Busy,mode);
    int current=-1;
    const auto list=c.modes->modes(cfg.screens[id],current);
    Config next=cfg;next.screens[id].pixels=mode.pixels;
    if (!list.contains(mode) || !next.supportedDisplays()) {
        qCInfo(lcCapture).noquote()<<tag()<<"refused"<<describe(mode)<<"for"<<cfg.displayName(id)<<"because the display does not offer it.";
        return modeAnswer(id,W::Unavailable,mode);
    }
    if (current>=0 && list[current]==mode) return modeAnswer(id,W::Done,mode);
    c.display=id;c.mode=mode;
    qCInfo(lcCapture).noquote()<<tag()<<"got a request for"<<describe(mode)<<"on"<<cfg.displayName(id)
                               <<(c.modesGranted?"and changes it, as allowed in advance.":"and asks the person here.");
    if (c.modesGranted) return changeMode();
    c.asking=Asking::Mode;c.deadline=micros()+c.patience;
    // The viewer must not answer the question for the person here.
    if (cfg.control) inputSink(cfg.screens.first(),{Action::Release});
    modeAnswer(id,W::Asking,mode);
    if (phase==Phase::Live) emit displayModeRequested(id,mode);
}
void Link::answerRequest(bool allow) {
    auto &c=*controls;
    if (!hosting || !asking()) return;
    const auto what=std::exchange(c.asking,Asking::Nothing);
    c.deadline=0;
    // A viewer that keeps asking must not keep the person here from working:
    // after each question not allowed, in time or at all, it waits twice as
    // long, from 3 seconds up to 3 minutes.
    if (allow) c.refused=0;
    else c.quietUntil=micros()+qMin<qint64>(3000000LL<<qMin(c.refused++,6),180000000);
    qCInfo(lcAccess).noquote()<<tag()<<(what==Asking::Mode?"display mode":what==Asking::Sides?"switch sides":powerName(c.action))<<"request"
                              <<(allow?"allowed here.":"not allowed here, or nobody answered.");
    emit requestSettled();
    if (phase!=Phase::Live) return;
    if (what==Asking::Mode) {
        if (!allow || !can(DisplayModes) || !present(c.display)) return modeAnswer(c.display,W::Declined,c.mode);
        return changeMode();
    }
    if (what==Asking::Sides) {
        c.sidesAgreed=allow;
        return sidesAnswer(allow?W::SidesAgreed:W::SidesDeclined);
    }
    if (!allow || !can(PowerControl)) return powerAnswer(c.action,W::Declined);
    startPower();
}
void Link::changeMode() {
    auto &c=*controls;
    const int id=c.display;
    auto &s=c.screens[id];
    int current=-1;
    const auto list=c.modes->modes(cfg.screens[id],current);
    if (current<0 || !list.contains(c.mode)) {
        qCWarning(lcCapture).noquote()<<tag()<<"can't change"<<cfg.displayName(id)<<"to"<<describe(c.mode)<<"because the display no longer offers it.";
        return modeAnswer(id,W::Failed,c.mode);
    }
    if (!s.changed) {
        // Written down before anything changes, in case this app ends first.
        s.original=list[current];s.before=cfg.screens[id];s.changed=true;
        ModeRecord::remember(cfg.screens[id],s.original);
    }
    c.applying=true;
    c.modes->apply(cfg.screens[id],c.mode,[this,anchor=c.anchor,id,mode=c.mode](QVector<Display> now){
        later(anchor,[this,id,mode,now]{modeApplied(id,mode,now,false);});
    });
}
void Link::restoreDisplayModes() {
    if (!hosting) return;
    controls->restoreAll=true;
    nextRestore();
}
void Link::nextRestore() {
    auto &c=*controls;
    if (c.applying || phase!=Phase::Live) return;
    for (int i=0;i<cfg.screens.size();++i) if (present(i) && c.screens[i].changed) return restoreMode(i,false);
    c.restoreAll=false;
}
void Link::restoreMode(int id,bool tell) {
    auto &c=*controls;
    auto &s=c.screens[id];
    if (!s.changed || !c.modes) {if (tell) modeAnswer(id,W::Restored,{});return;}
    if (c.applying) {if (tell) modeAnswer(id,W::Busy,{});return;}
    c.applying=true;
    c.modes->apply(cfg.screens[id],s.original,[this,anchor=c.anchor,id,mode=s.original](QVector<Display> now){
        later(anchor,[this,id,mode,now]{modeApplied(id,mode,now,true);});
    });
}
void Link::modeApplied(int id,const DisplayMode &mode,const QVector<Display> &now,bool restoring) {
    auto &c=*controls;
    auto &s=c.screens[id];
    c.applying=false;
    if (phase!=Phase::Live || !present(id)) return;
    const auto at=[&](const QString &key){
        return std::find_if(now.begin(),now.end(),[&](const Display &d){return d.id==key;});
    };
    if (at(cfg.screens[id].id)==now.end()) {
        // It did not change, or the display went away. A mode that could not
        // be put back stays written down, and the next start tries again.
        qCWarning(lcCapture).noquote()<<tag()<<"could not"<<(restoring?"put back":"change")<<cfg.displayName(id)<<"to"<<describe(mode)
                                      <<"(it did not change, or it went away).";
        int current=-1;
        const auto list=c.modes->modes(cfg.screens[id],current);
        if (restoring) s.changed=false;
        else if (current>=0 && list[current]==s.original) {s.changed=false;ModeRecord::forget(cfg.screens[id].id);}
        modeAnswer(id,W::Failed,mode);
    } else {
        qCInfo(lcCapture).noquote()<<tag()<<(restoring?"put back":"changed")<<cfg.displayName(id)<<"to"<<describe(mode)+".";
        if (restoring) {s.changed=false;ModeRecord::forget(cfg.screens[id].id);}
        // The others can move when one changes size, and clicks follow them.
        for (int i=0;i<cfg.screens.size() && phase==Phase::Live;++i) {
            if (!present(i) || cfg.screens[i].virtualScreen) continue;
            const auto found=at(cfg.screens[i].id);
            if (found==now.end()) continue;
            if (found->pixels!=cfg.screens[i].pixels) refitDisplay(i,*found);
            else moveTo(i,found->bounds);
        }
        if (phase!=Phase::Live) return;
        modeAnswer(id,restoring?W::Restored:W::Done,mode);
    }
    if (phase!=Phase::Live) return;
    if (can(DisplayModes)) sendModes(id);
    emit displayModesChanged(changedModes());
    if (c.withdrawn || c.restoreAll) {c.restoreAll=true;nextRestore();}
}
QString Link::changedModes() const {
    QStringList parts;
    for (int i=0;i<cfg.screens.size();++i) {
        const auto &s=controls->screens[i];
        if (!present(i) || !s.changed) continue;
        parts.append(QString("Display %1 at %2").arg(i+1).arg(s.current>=0?describe(s.modes[s.current]):QString("another resolution")));
    }
    return parts.join(", ");
}
// The existing path for a display that changes: the old capture stops, the
// new size travels on the display's own ordered stream ahead of the new
// pictures, and capture starts again.
void Link::refitDisplay(int i,const Display &now) {
    auto &d=cfg.screens[i];
    Config next=cfg;next.screens[i].pixels=now.pixels;
    if (!next.supportedDisplays()) return stop(tr("A display changed to a size this session cannot carry."));
    qCInfo(lcCapture).noquote()<<tag()<<"restarts capture of"<<cfg.displayName(i)<<"at its new size"
                               <<QString("%1x%2.").arg(now.pixels.width()).arg(now.pixels.height());
    d.bounds=now.bounds;d.pixels=now.pixels;
    controls->screens[i].lost.clear();controls->screens[i].next={};
    ++places[i].serial;senders[i].reset();
    const auto size=cfg.streamSize(i);
    QByteArray marker("FXSIZE");
    char wh[4];qToBigEndian(quint16(size.width()),wh);qToBigEndian(quint16(size.height()),wh+2);
    marker.append(wh,4);
    send(Video,i,marker);
    if (phase!=Phase::Live) return;
    startDisplay(i);
    if (stalledAt) senders[i]->setFrameRate(0);
    else senders[i]->setFrameRate(rateOf(i));
    emit displayChanged(i,d);
}
bool Link::resizeView(int i,const QByteArray &b) {
    if (!((abilities()&DisplayModes && controls->modesOffered) || can(Introduces)) || cfg.screens[i].virtualScreen) return false;
    const QSize size(qFromBigEndian<quint16>(b.constData()+6),qFromBigEndian<quint16>(b.constData()+8));
    Config next=cfg;next.screens[i].pixels=size;
    if (!supported(size) || !next.supportedDisplays()) return false;
    qCInfo(lcCapture).noquote()<<tag()<<"shows"<<cfg.displayName(i)<<"at its new size"<<QString("%1x%2.").arg(size.width()).arg(size.height());
    cfg.screens[i].pixels=size;
    ++places[i].serial;receivers[i].reset();
    latest[i]={};received[i]=submitted[i]=acknowledged[i]=0;
    startDisplay(i);
    emit displayResized(i,cfg.screens[i]);
    return true;
}

void Link::askPower(int action) {
    auto &c=*controls;
    if (!can(PowerControl) || !(c.actions&action)) return powerAnswer(action,W::Unavailable);
    if (asking() || c.applying || stalledAt || micros()<c.quietUntil) return powerAnswer(action,W::Busy);
    c.action=action;
    qCInfo(lcAccess).noquote()<<tag()<<"got a request to"<<powerName(action)<<"this computer"
                              <<(c.powerGranted?"and does it, as allowed in advance.":"and asks the person here.");
    if (c.powerGranted) return startPower();
    c.asking=Asking::Power;c.deadline=micros()+c.patience;
    if (cfg.control) inputSink(cfg.screens.first(),{Action::Release});
    powerAnswer(action,W::Asking);
    if (phase==Phase::Live) emit powerRequested(action);
}
void Link::startPower() {
    auto &c=*controls;
    c.applying=true;
    c.power->act(PowerAction(c.action),[this,anchor=c.anchor,action=c.action](QString error){
        later(anchor,[this,action,error]{powerStarted(action,error);});
    });
}
void Link::powerStarted(int action,const QString &error) {
    controls->applying=false;
    if (phase!=Phase::Live) return;
    if (!error.isEmpty()) {
        qCWarning(lcAccess).noquote()<<tag()<<"could not"<<powerName(action)<<"this computer:"<<error;
        powerAnswer(action,W::Failed);
        if (phase==Phase::Live) emit warning(error);
        return;
    }
    // There is nothing to come back to before the computer is up again.
    withdrawResume();
    if (phase==Phase::Live) powerAnswer(action,W::Done);
    if (phase!=Phase::Live) return;
    comingBack=action!=ShutDown;
    qCInfo(lcAccess).noquote()<<tag()<<"lets this computer"<<powerName(action)<<"for the viewer.";
    // Closing at once would drop the answer, which the viewer needs to know
    // why the connection ends.
    QTimer::singleShot(400,this,[this,action]{
        routine=true;
        if (phase==Phase::Live) stop(action==ShutDown?tr("This computer shuts down for the viewer."):tr("This computer restarts for the viewer."));
    });
}

void Link::requestDisplayMode(int id,DisplayMode mode) {
    if (hosting || phase!=Phase::Live || !can(DisplayModes) || !present(id) || !mode.valid()) return;
    send(Machine,0,op(W::AskMode,byte(id)+W::mode(mode)));
}
void Link::restoreDisplayMode(int id) {
    if (hosting || phase!=Phase::Live || !can(DisplayModes) || !present(id)) return;
    send(Machine,0,op(W::RestoreMode,byte(id)));
}
void Link::requestPower(int action) {
    if (hosting || phase!=Phase::Live || !can(PowerControl) || !oneAction(action) || !(controls->actions&action)) return;
    send(Machine,0,op(W::AskPower,byte(action)));
}
// Viewer: what changed in the host's offer.
void Link::viewerControls() {
    auto &c=*controls;
    if (hosting || phase!=Phase::Live) return;
    if (can(DisplayModes)) c.modesOffered=true;
    else for (int i=0;i<maxDisplays;++i) if (!c.arriving[i].modes.isEmpty() || c.arriving[i].next) {
        c.arriving[i]={};
        emit displayModes(i,{},-1,false);
    }
    if (!can(PowerControl) && c.actions) {c.actions=0;emit powerOffered(0);}
    if (!can(OtherSessions) && !c.people.isEmpty()) {c.people.clear();emit signedInTold({});}
    if (!can(ArrangeDisplays) && !c.spots.isEmpty()) {c.spots.clear();c.nextSpots=0;emit displayLayout(0,{});}
    if (!std::exchange(c.introduced,can(Introduces))) {
        askComputer(LoopGuard::question());
        if (!c.avoided.isEmpty()) askComputer(c.avoided.left(LoopGuard::size));
    }
    if (c.following) followPlace(true); // Asked for before it was known that this host can.
    if (can(ResumeVisit) && c.viewerSeed.isEmpty() && !c.resumeWithdrawn) {
        c.viewerSeed=randomBytes(32);
        const auto key=publicKeyOf(c.viewerSeed);
        if (key.size()==32) send(Machine,0,op(W::ResumeKey,key));
    }
}
void Link::offerShell(QByteArray key,QString account) {
    if (!hosting || (controls->shellKey==key && controls->shellAccount==account)) return;
    controls->shellKey=std::move(key);controls->shellAccount=std::move(account);
    stateAbilities();
    offerHostControls();
}
void Link::offerOwnShell(QByteArray key,QString account) {
    if (!hosting) return;
    auto &c=*controls;
    if (c.ownShell==key && (key.isEmpty() || c.shellAccount==account)) return;
    // The viewer hears that it is gone while it still listens for this.
    if (key.size()!=32 && c.ownShell.size()==32 && can(OwnShell) && phase==Phase::Live) send(Machine,0,op(W::OwnShell,{}));
    c.ownShell=std::move(key);c.shellAccount=std::move(account);
    stateAbilities();
    offerHostControls();
}
bool Link::machineMessage(const QByteArray &b) {
    auto &c=*controls;
    if (b.isEmpty() || b.size()>128) return false;
    const auto code=quint8(b[0]);
    if (hosting) {
        // Permission can end while a request is on its way. Only the form counts.
        switch (code) {
        case W::AskMode: {
            const int id=b.size()==9?quint8(b[1]):-1;
            const auto mode=W::readMode(b,2);
            if (id<0 || id>=maxDisplays || !mode) return false;
            if (present(id)) askMode(id,*mode);
            return true;
        }
        case W::RestoreMode:
            if (b.size()!=2 || quint8(b[1])>=maxDisplays) return false;
            if (present(quint8(b[1])) && can(DisplayModes)) restoreMode(quint8(b[1]),true);
            return true;
        case W::AskPower:
            if (b.size()!=2 || !oneAction(quint8(b[1]))) return false;
            askPower(quint8(b[1]));
            return true;
        case W::ResumeKey:
            if (b.size()!=33) return false;
            armResume(b.mid(1));
            return true;
        case W::AskLayout: return layoutMessage(b);
        case W::ViewerComputer: return computerMessage(b);
        case W::FollowPointer:
            if (b.size()!=2 || quint8(b[1])>1) return false;
            if (can(PointerPlace)) watchPlace(b[1]);
            return true;
        case W::WakeOther: return askedToWake(b);
        case W::BringDevice: return askedToBring(b);
        case W::AskSides: return askedForSides(b);
        case W::AskSession: return askedForSession(b);
        case W::AskInputBlock:
            if (b.size()!=2 || quint8(b[1])>1) return false;
            if (!can(InputBlock)) return true;
            if (b[1]) {if (!cover) coverDisplays(Cover::Clear);} // In privacy mode they are blocked already.
            else if (cover && coverStyle==Cover::Clear) uncover(Uncovered::Asked);
            return true;
        case W::AskPhone: return phoneMessage(b);
        case W::AskPicture: {
            const auto wish=W::readPictureWish(b);
            if (!wish) return false;
            askPicture(*wish);
            return true;
        }
        }
        return false;
    }
    switch (code) {
    case W::Modes: {
        const auto part=W::readPart(b);
        if (!part || !(abilities()&DisplayModes)) return false;
        // The host may have taken them back while this was on its way.
        if (!can(DisplayModes)) return true;
        auto &a=c.arriving[part->display];
        if (part->part==0) a={};
        else if (part->part!=a.next) return false;
        for (const auto &m:part->modes) if (a.modes.contains(m)) return false;
        if (part->current>=0) {if (a.current>=0) return false;a.current=int(a.modes.size())+part->current;}
        if (part->original>=0) {if (a.original>=0) return false;a.original=int(a.modes.size())+part->original;}
        a.modes+=part->modes;
        a.next=part->part+1;
        c.modesOffered=true;
        if (a.next==part->parts) {
            a.next=0;
            if (present(part->display)) emit displayModes(part->display,a.modes,a.current,a.original>=0);
        }
        return true;
    }
    case W::ModeResult: {
        if ((b.size()!=3 && b.size()!=10) || quint8(b[1])>=maxDisplays || quint8(b[2])>W::Asking) return false;
        const auto mode=b.size()==10?W::readMode(b,3):std::optional<DisplayMode>(DisplayMode{});
        if (!mode) return false;
        emit warning(W::answerText(quint8(b[1]),quint8(b[2]),*mode));
        return true;
    }
    case W::Layout: case W::LayoutResult: return layoutMessage(b);
    case W::Cards: return heardCards(b);
    case W::DesktopAsks: return heardDesktop(b);
    case W::Sessions: return heardPeople(b);
    case W::MayBring: case W::Brought: return heardBring(b);
    case W::Sides: return heardSides(b);
    case W::Shell: case W::OwnShell: {
        const bool own=code==W::OwnShell;
        const int system=cfg.keyboardHost==KeyboardHost::Legacy?0:int(cfg.keyboardHost);
        if (own && b.size()==1) {emit ownShellOffered({},{},system);return true;}
        const auto account=QString::fromUtf8(b.mid(33));
        if (b.size()<33 || b.size()>97 || std::any_of(account.begin(),account.end(),[](QChar c){return !c.isPrint();})) return false;
        if (own) emit ownShellOffered(b.mid(1,32),account,system);
        else emit shellOffered(b.mid(1,32),account);
        return true;
    }
    case W::Computer: return computerMessage(b);
    case W::Reached:
        if (b.size()!=2 || (b[1]!=char(W::Barred) && b[1]!=char(W::Elsewhere))) return false;
        emit outOfReach(int(b[1]));
        return true;
    case W::PointerOn:
        if (b.size()!=3 || quint8(b[1])>maxDisplays || quint8(b[2])>maxDisplays) return false;
        if (c.following) emit placeChanged(int(quint8(b[1]))-1,int(quint8(b[2]))-1);
        return true;
    case W::InputBlocked:
        if (b.size()!=3 || quint8(b[1])>1 || quint8(b[2])>quint8(Uncovered::EndedThere)) return false;
        emit inputBlockChanged(b[1],Uncovered(quint8(b[2])));
        return true;
    case W::PhoneTold: return phoneMessage(b);
    case W::PictureOffered: {
        const auto offer=W::readPictureOffer(b);
        if (!offer) return false;
        c.pictureOffered=c.pictureOffered || offer->modes;
        emit pictureOffered(*offer);
        return true;
    }
    case W::PowerOffer:
        if (b.size()!=2 || quint8(b[1])>7) return false;
        c.actions=quint8(b[1]);
        emit powerOffered(c.actions);
        return true;
    case W::PowerResult: {
        if (b.size()!=3 || !oneAction(quint8(b[1])) || quint8(b[2])>W::Asking) return false;
        const int action=quint8(b[1]),answer=quint8(b[2]);
        if (answer==W::Done) {
            c.going=action;c.ticket={};c.resumeWithdrawn=true;
            emit hostGoing(action);
            return true;
        }
        emit warning(answer==W::Asking?(action==ShutDown?tr("Waiting for the host to allow the shutdown…"):tr("Waiting for the host to allow the restart…")):
                     answer==W::Declined?tr("The host did not allow it."):
                     answer==W::Busy?tr("The host is answering another request. Try again in a moment."):
                     answer==W::Unavailable?(action==ShutDown?tr("The host cannot shut down now."):tr("The host cannot restart now.")):
                     action==ShutDown?tr("The host could not shut down."):tr("The host could not restart."));
        return true;
    }
    case W::Ticket: {
        if (b.size()==1) {c.ticket={};c.resumeWithdrawn=true;return true;}
        Resume t;
        if (!W::readTicket(b,t.seconds,t.secret,t.peer,t.routes) || c.viewerSeed.size()!=32) return false;
        if (c.resumeWithdrawn) return true;
        t.seed=c.viewerSeed;t.relays=cfg.relays;
        c.ticket=t;
        return true;
    }
    }
    return false;
}

// Host: the viewer's key for coming back, answered with a secret that works once.
void Link::armResume(const QByteArray &key) {
    auto &c=*controls;
    // Once per session. Asking again would only make the host answer again.
    if (!can(ResumeVisit) || c.resumeWithdrawn || key.size()!=32 || c.ticket.secret.size()) return;
    if (c.addresses.isEmpty())
        for (int i=49;i+6<=invite.internet.size() && c.addresses.size()<16;i+=6) c.addresses+=invite.internet.mid(i,4);
    const auto seed=randomBytes(32),secret=randomBytes(32),host=publicKeyOf(seed);
    if (host.size()!=32 || secret.size()!=32) return;
    QByteArray routes;
    char port[2];qToBigEndian(resumePort(host),port);
    for (int i=0;i+4<=c.addresses.size();i+=4) routes+=c.addresses.mid(i,4)+QByteArray(port,2);
    Resume t;
    t.secret=secret;t.seed=seed;t.peer=key;t.routes=routes;t.relays=cfg.relays;t.seconds=c.resumeSeconds;
    c.ticket=t;
    send(Machine,0,W::ticket(t.seconds,secret,host,routes));
}
void Link::withdrawResume() {
    auto &c=*controls;
    if (c.resumeWithdrawn) return;
    const bool told=can(ResumeVisit) && phase==Phase::Live;
    c.resumeWithdrawn=true;c.ticket={};
    if (!hosting) return;
    if (told) send(Machine,0,op(W::Ticket));
    stateAbilities();
}
void Link::withdrawRequests() {
    if (hosting && phase==Phase::Live) withdrawHostControls();
}
// Host: the viewer loses control, and with it everything it could do to this computer.
void Link::withdrawHostControls() {
    auto &c=*controls;
    if (c.withdrawn) return;
    c.withdrawn=true;
    if (asking()) answerRequest(false);
    withdrawResume();
    restoreDisplayModes();
    stateAbilities();
}
void Link::hostTick(qint64 now) {
    if (asking() && now>=controls->deadline) answerRequest(false);
}
// Called as the session ends, before anything else goes.
void Link::endHostControls(QString &message) {
    auto &c=*controls;
    if (asking()) {c.asking=Asking::Nothing;emit requestSettled();}
    if (hosting && c.modes) for (int i=0;i<maxDisplays;++i) if (c.screens[i].changed) {
        // Nobody is left to tell. A crash before this is undone at the next start.
        auto &s=c.screens[i];
        s.changed=false;
        const auto id=s.before.id;
        c.modes->apply(i<cfg.screens.size()?cfg.screens[i]:s.before,s.original,[id](QVector<Display> after){
            if (std::any_of(after.begin(),after.end(),[&](const Display &d){return d.id==id;})) ModeRecord::forget(id);
        });
    }
    // Only a lost connection opens the way back. An end on either side closes it.
    const bool lost=how==Parting::Lost || how==Parting::Returning || comingBack;
    if (c.ticket.secret.size()==32 && lost && !c.resumeWithdrawn && !c.going) {
        auto &t=c.ticket;
        t.until=micros()+qint64(t.seconds)*1000000;
        if (hosting) {
            // Coming back ends when the visit would have: neither its time
            // limit nor the time without anyone using it starts over.
            const auto &o=cfg.options;
            t.started=startedAt;t.active=activeAt;
            if (o.durationSeconds) t.until=qMin(t.until,startedAt+qint64(o.durationSeconds)*1000000);
            if (o.idleSeconds) t.until=qMin(t.until,activeAt+qint64(o.idleSeconds)*1000000);
            t.cfg=cfg;
            t.cfg.screens.resize(qMin<qsizetype>(originals,t.cfg.screens.size()));
            for (int i=0;i<t.cfg.screens.size();++i) if (!c.screens[i].before.id.isEmpty()) t.cfg.screens[i]=c.screens[i].before;
        }
        if (!t.valid()) t={};
        else qCInfo(lcSession).noquote()<<tag()<<"may continue within"<<t.seconds<<"seconds after the lost connection.";
    } else c.ticket={};
    if (!hosting && c.going) message=c.going==ShutDown?tr("The host is shutting down."):tr("The host is restarting.");
}
Resume Link::resumption() const {
    return controls->ticket.valid()?controls->ticket:Resume{};
}
void Link::awaitResume(Resume t) {
    auto &c=*controls;
    if (phase!=Phase::Idle) return;
    hosting=true;
    if (!t.valid() || !t.started || !t.cfg.supportedDisplays() || t.cfg.options.managed) return stop(tr("This visit can no longer continue."));
    c.resuming=true;c.resumeSeconds=t.seconds;
    for (int i=0;i+6<=t.routes.size();i+=6) c.addresses+=t.routes.mid(i,4);
    cfg=t.cfg;
    const auto port=resumePort(publicKeyOf(t.seed));
    c.awaiting=std::move(t);
    openSaved(port,c.awaiting.seed,c.awaiting.peer,c.awaiting.relays);
    if (phase!=Phase::Listening) return;
    limit=c.awaiting.until;
    timer->start(1000);
}
void Link::resume(Resume t) {
    auto &c=*controls;
    if (phase!=Phase::Idle) return;
    if (!t.valid()) return stop(tr("This visit can no longer continue. Ask for a new invitation."));
    c.resuming=true;
    c.awaiting=std::move(t);
    openSaved(0,c.awaiting.seed,c.awaiting.peer+c.awaiting.routes,c.awaiting.relays);
    if (phase==Phase::Rendezvous) limit=qMin(limit,qMin(c.awaiting.until,micros()+20000000));
}
// Host: only the viewer it was for gets this far, because the transport
// checked its key. Its secret comes next.
bool Link::resumeHello() {
    limit=micros()+15000000;
    return authenticatedPeer==controls->awaiting.peer;
}
bool Link::resumeProof(const QByteArray &b) {
    auto &c=*controls;
    if (b.size()!=33 || quint8(b[0])!=W::Proof) return false;
    const auto &t=c.awaiting;
    const bool good=t.secret.size()==32 && authenticatedPeer==t.peer && micros()<t.until &&
        CRYPTO_memcmp(b.constData()+1,t.secret.constData(),32)==0;
    // Right or wrong, it works once.
    c.awaiting.secret.clear();
    if (!good) {
        qCWarning(lcSession).noquote()<<tag()<<"refused the returning viewer"<<Log::fingerprint(authenticatedPeer)
                                      <<(micros()>=t.until?"because it came back too late.":"because its proof did not match.");
        stop(tr("The viewer could not prove the earlier approval. Send a new invitation."));
        return true;
    }
    settleMode();
    emit resumed();
    if (phase==Phase::Approval) approve();
    return true;
}
void Link::proveResume() {
    send(Machine,0,op(W::Proof,controls->awaiting.secret));
}
bool Link::resumeArmed() const {
    return controls->ticket.secret.size()==32 && !controls->resumeWithdrawn;
}
}
