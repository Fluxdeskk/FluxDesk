#include "viewingsession.h"
#include "saveddevices.h"
#ifndef FLUX_MOBILE
#include "screenmap.h"
#endif
#include "language.h"
#include "collaboration.h"
#ifndef FLUX_MOBILE
#include "sessionrecorder.h"
#include "tabwindow.h"
#endif
#include "log.h"
#include <QCursor>
#include <QEvent>
#include <QMenu>
#include <QPainter>
#include <utility>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QApplication>
#include <QToolTip>
#include <QMessageBox>
#include <QPushButton>

namespace flux {
namespace {constexpr char micComputers[]="microphoneComputers";}
ViewingSession::ViewingSession(Link *link,QString path,QObject *parent)
    : QObject(parent),transport(link),route(std::move(path)) {
#ifndef FLUX_MOBILE
    // Before the tools connect to it. They end every recording once they hear of it.
    connect(link,&Link::finished,this,[this]{if (tools && tools->recordings()) recorded=tools->recordings()->byHand();});
#endif
    tools=std::make_unique<Collaboration>(link,false);
    if (!QSettings().value("hdrColor",true).toBool()) QMetaObject::invokeMethod(link,[link]{link->setDeepColor(false);});
    matchColors=QSettings().value("matchColors",false).toBool();
    if (matchColors) QMetaObject::invokeMethod(link,[link]{link->setColorMatching(true);});
    connect(link,&Link::colorProfile,this,[this](int id,const QByteArray &icc){
        hostColors[id]=icc;
        if (auto v=views.value(id)) v->setHostColors(icc);
        if (icc.isEmpty() && matchColors && !std::exchange(colorsUnknown,true)) {
            qCInfo(lcVideo)<<"Display"<<id+1<<"of the other computer reports no color profile. Its colors stay unmatched.";
            tell(tr("Some colors stay as they are. The other computer does not report a color profile for every display."));
        }
    });
    connect(link,&Link::displayRemoved,this,[this](int id){
        hostColors.remove(id);
        if (id>=0 && id<maxDisplays) pictures[size_t(id)]={};
    });
    connect(tools.get(),&Collaboration::recorded,this,[this](int id){if (auto v=views.value(id)) v->attend(5);});
    connect(tools.get(),&Collaboration::notice,this,[this](const QString &message){
        if (auto *v=voice()) v->say(message,4500);
    });
    connect(link,&Link::soundBegan,this,[this]{if (auto *v=voice()) emit v->happened();});
    connect(link,&Link::route,this,[this](QString path){
        route=path;
        for (auto &v:views) if (v) v->setRoute(path);
    });
    connect(link,&Link::controlRevoked,this,[this]{
        config.control=control=false;emit stopMirroring();
        for (auto &v:views) if (v) v->revokeControl();
    });
    connect(link,&Link::microphonesChanged,this,[this](bool sending,bool listening,bool revoked){
        micsRevoked=revoked;
        microphones.send=sending;microphones.listen=listening;
        for (auto &v:views) if (v) v->setMicrophones(microphones,revoked);
    });
    connect(link,&Link::virtualScreenRefused,this,[this](bool person){
        if (!std::exchange(owing,false)) return;
        // Windows refuses while its displays still change. Nobody who said no
        // is asked again.
        refusals=person?4:refusals+1;
        if (refusals<4) QTimer::singleShot(7000*refusals,this,&ViewingSession::askOwed);
        else dropWaiting();
    });
    connect(link,&Link::virtualScreenAction,this,[this](const QString &label,bool enabled){
        for (auto &v:views) if (v) v->setVirtualAction(label,enabled);
        auto *origin=voice();
        offered=enabled;
        if (!refusals) askOwed();
        if (origin && !enabled) origin->say(label,4000);
    });
    connect(link,&Link::abilitiesChanged,this,[this](Abilities allowed){
        const bool dark=!(abilities&PrivacyMode) && (allowed&PrivacyMode) && privacyWanted,block=!(abilities&InputBlock) && (allowed&InputBlock) && blockWanted;
        abilities=allowed;
        for (int i=0;i<maxDisplays;++i) if (pointerAt[size_t(i)].x()>=0) recordPointer(i);
        hdrOffered|=bool(allowed&DeepColor);
        for (auto &v:views) if (v) v->setAbilities(allowed);
        if (webcam) webcam->allow(allowed&Webcams);
        settleGamepads();
        settleFollowing();
        if (dark) setPrivacy(true); // It was on before a break.
        else if (block) setInputBlock(true);
    });
    connect(link,&Link::placeChanged,this,[this](int pointer,int window){
        const int target=QSettings().value("followDisplay",0).toInt()==2?window:pointer;
        const auto open=windows();
        // Only for someone who looks at one display at a time, and not in the middle of a drag.
        const auto shown=std::count_if(open.begin(),open.end(),[](const Viewer *v){return !v->isHidden();});
        if (stopping || target<0 || shown!=1 || QApplication::mouseButtons() || QApplication::activePopupWidget()) return;
        const auto at=std::find_if(open.begin(),open.end(),[target](const Viewer *v){return v->displayIndex()==target;});
        const auto from=std::find_if(open.begin(),open.end(),[](const Viewer *v){return !v->isHidden();});
        if (at==open.end() || !(*at)->isHidden() || (*from)->window()->isMinimized()) return;
        // Beside something else that is in use, only the display changes.
        const bool quietly=!(*from)->inFront();
        const QPointer<QWidget> typing=quietly?QApplication::activeWindow():nullptr;
        Viewer::arrange(open,*from,Viewer::Focus,int(at-open.begin()),nullptr,quietly);
        if (typing) {typing->raise();typing->activateWindow();} // Some systems give it to every new window.
    });
    connect(link,&Link::inputBlockChanged,this,[this](bool on,Link::Uncovered why){
        const bool was=std::exchange(blocked,on);
        if (on) return tell(tr("The keyboard and mouse there are blocked. People there still see the screen."));
        blockWanted=false;
        if (why==Link::Uncovered::Unavailable) tell(config.keyboardHost==KeyboardHost::Apple
            ? tr("The keyboard and mouse there could not be blocked. That Mac must allow FluxDesk under Accessibility and Screen Recording.")
            : config.keyboardHost==KeyboardHost::X11
            ? tr("The keyboard and mouse there could not be blocked. The log on that computer says why.")
            : tr("The keyboard and mouse there could not be blocked. Set it up again under Settings, Startup and sign-in on that computer."));
        else if (why==Link::Uncovered::EndedThere) tell(tr("Someone there took the keyboard and mouse back."));
        else if (was && !privacy && !privacyWanted) tell(tr("The keyboard and mouse there work again."));
    });
    connect(link,&Link::desktopNews,this,[this](int,Link::DesktopNews what){
        if (what==Link::DesktopNews::Asks) tell(tr("The desktop there asks someone which screen to share. The picture comes once they answer."));
    });
    connect(link,&Link::privacyChanged,this,[this](bool on,Link::Uncovered why){
        const bool was=std::exchange(privacy,on);
        if (on) return tell(tr("Privacy mode is on. The displays there are dark, and the keyboard and mouse there are blocked."));
        privacyWanted=false;
        // The host logs why in its own log. Here it says what the viewer was told.
        if (why==Link::Uncovered::Unavailable || why==Link::Uncovered::Lost)
            qCWarning(lcInput)<<(why==Link::Uncovered::Lost?"Privacy mode ended on the other computer. Its displays can be seen there again.":
                                 "Privacy mode did not start on the other computer. Its displays can be seen there.");
        if (why==Link::Uncovered::Unavailable) tell(config.keyboardHost==KeyboardHost::Apple
            ? tr("Privacy mode did not start. People there can see the screen. That Mac must allow FluxDesk under Accessibility and Screen Recording.")
            : config.keyboardHost==KeyboardHost::X11
            ? tr("Privacy mode did not start. People there can see the screen. The log on that computer says why.")
            : tr("Privacy mode did not start. People there can see the screen. Set it up again under Settings, Startup and sign-in on that computer."));
        else if (why==Link::Uncovered::Lost) tell(tr("Privacy mode has ended. People there can see the screen."));
        else if (was && why==Link::Uncovered::Asked) tell(tr("Privacy mode is off. People there can see the screen."));
    });
    watchElevation();
    watchPeople();
    watchLayout();
    connect(link,&Link::displayAdded,this,[this](int id,const Display &screen){
        if (stopping || views.isEmpty() || id>config.screens.size()) return;
        emit stopMirroring();
        if (id==config.screens.size()) {config.screens.append(screen);views.append(nullptr);}
        else config.screens[id]=screen;
        for (auto &v:views) if (v) v->setDisplays(config);
        auto *w=addView(id);
        w->setMuted(muted);
        w->setMicrophones(microphones,micsRevoked);
        placeNew(w);
    });
    connect(link,&Link::displayRemoved,this,[this](int id){
        if (stopping || id<1 || id>=config.screens.size() || !config.screens[id].virtualScreen) return;
        emit stopMirroring();
        const bool front=isFront();
        // Other windows keep their number, so an empty place can stay behind.
        auto old=std::exchange(views[id],nullptr);
        config.screens[id].removed=true;
        while (config.screens.last().removed) {config.screens.removeLast();views.removeLast();}
        if (old) {
#ifndef FLUX_MOBILE
            // Another tab of this computer comes first. Otherwise the next one does, which can be another computer.
            if (old->inFront() && TabWindow::of(old)) for (auto &v:views) if (v && v->isOpen()) {v->comeForward();break;}
#endif
            if (active==old) active=nullptr;
            old->removeEventFilter(this);old->disconnect(this);old->close();
        }
        // The other windows stay where they are.
        for (auto &v:views) if (v) v->setDisplays(config);
        // Someone may work in another session. That one stays in front.
        if (!front && std::any_of(views.begin(),views.end(),[](const QPointer<Viewer> &v){return v && v->isOpen();})) return;
#ifndef FLUX_MOBILE
        if (!front) {
            // Without any window nobody could end the session here. One opens behind what is in use.
            const QPointer<QWidget> typing=QApplication::activeWindow();
            const auto first=views.value(0);
            if (first && first->place().tab>=0) TabWindow::add(first,TabWindow::Behind);
            else focus();
            if (typing) {typing->raise();typing->activateWindow();}
            return;
        }
#endif
        focus();
    });
    connect(link,&Link::displayModes,this,[this](int id,QVector<DisplayMode> list,int current,bool changed){
        if (auto v=views.value(id)) v->setModes(list,current,changed);
    });
    // The host's display changed size. Its window shows the new one.
    connect(link,&Link::displayResized,this,[this](int id,const Display &screen){
        if (stopping || id<0 || id>=config.screens.size()) return;
        config.screens[id].pixels=screen.pixels;
        if (auto v=views.value(id)) v->resizeSource(screen.pixels);
        for (auto &v:views) if (v) v->setDisplays(config);
    });
    connect(link,&Link::powerOffered,this,[this](int actions){powerActions=actions;});
    connect(link,&Link::phoneOffered,this,[this](const PhoneState &state){
        phone=state;
        for (auto &v:views) if (v) v->setPhone(state);
        if (state.locked && !control) tell(tr("You can only watch this phone. To let you use it, its owner turns on control in FluxDesk there."));
    });
    connect(link,&Link::pictureOffered,this,[this](const PictureOffer &offer){
        choices=offer;
        for (auto &v:views) if (v) v->setPicture(offer);
        // As someone chose it the last time with this computer.
        if (!offer.modes || std::exchange(pictureRecalled,true) || stopping || computer.isEmpty()) return;
        const auto last=QSettings().value(remembers("pictures")).toString().split(',');
        if (last.size()!=3) return;
        const auto wish=offer.within({Mode(qBound(0,last[0].toInt(),3)),last[1].toInt(),last[2].toInt()});
        if (wish!=offer.now) QMetaObject::invokeMethod(transport,[l=transport,wish]{l->requestPicture(wish);});
    });
    connect(link,&Link::warning,this,[this](const QString &message){
        if (auto *v=voice()) v->say(message,4500);
    });
    connect(link,&Link::stalled,this,[this](bool on,bool resumes){
        const bool back=on && (returns?returns(resumes):resumes);
        for (auto &v:views) if (v) v->setStalled(on,back);
    });
    connect(link,&Link::frame,this,[this](int id,Picture img){
        if (id>=0 && id<maxDisplays) pictures[size_t(id)]=img;
        tools->frame(id,img);
        if (auto v=views.value(id)) v->receive(std::move(img));
    });
    pointerAt.fill({-1,-1});
    connect(link,&Link::cursor,this,[this](int id,QPoint p){
        if (id>=0 && id<maxDisplays) {pointerAt[size_t(id)]=p;recordPointer(id);}
        if (auto v=views.value(id)) v->cursorAt(p);
    });
    connect(link,&Link::pointerShape,this,[this](int system,QImage image,QPoint hot){
        pointer={true,system,image,hot};
        for (int i=0;i<maxDisplays;++i) if (pointerAt[size_t(i)].x()>=0) recordPointer(i);
        for (auto &v:views) if (v) v->setPointer(system,image,hot);
    });
    connect(link,&Link::pointerHeld,this,[this](bool held){for (auto &v:views) if (v) v->setPointerHeld(held);});
    connect(link,&Link::displayUser,this,[this](int id,QString name){if (auto v=views.value(id)) v->setDisplayUser(name);});
    connect(link,&Link::ping,this,[this](double ms){for (auto &v:views) if (v) v->setPing(ms);});
    connect(link,&Link::timing,this,[this](int id,int median,int p95,int mbps){
        if (auto v=views.value(id)) v->setTiming(median,p95,mbps);
    });
}
// The pictures leave the host's pointer out, as it is drawn here. Recordings
// keep it. Only a Mac draws it into them, until this side has its shape.
void ViewingSession::recordPointer(int id) {
    const bool apart=config.keyboardHost==KeyboardHost::Windows || config.keyboardHost==KeyboardHost::X11 || (pointer.known && (abilities&HostPointer));
    tools->pointer(id,apart?pointerAt[size_t(id)]:QPoint(-1,-1),pointer.known?pointer.system:int(Qt::ArrowCursor),pointer.image,pointer.hot);
}
void ViewingSession::setPrivacy(bool on) {
    if (stopping) return;
    privacyWanted=on;
    QMetaObject::invokeMethod(transport,[l=transport,on]{l->setPrivacy(on);});
}
void ViewingSession::settleFollowing() {
    const bool on=(abilities&PointerPlace) && config.screens.size()>1 && QSettings().value("followDisplay",0).toInt()>0;
    if (std::exchange(following,on)!=on || on) QMetaObject::invokeMethod(transport,[l=transport,on]{l->followPlace(on);});
}
void ViewingSession::setInputBlock(bool on) {
    if (stopping) return;
    blockWanted=on;
    QMetaObject::invokeMethod(transport,[l=transport,on]{l->setInputBlock(on);});
}
void ViewingSession::setColorMatching(bool on) {
    if (stopping) return;
    matchColors=on;
    QSettings().setValue("matchColors",on);
    QMetaObject::invokeMethod(transport,[l=transport,on]{l->setColorMatching(on);});
    for (auto &v:views) if (v) v->setColorMatching(on);
}
// Asked here first, because the other computer goes away for a while.
void ViewingSession::confirmPower(Viewer *origin,int action) {
    if (stopping) return;
    auto *box=new QMessageBox(QMessageBox::Question,qApp->applicationName(),
        action==ShutDown?tr("Shut down the other computer?"):action==SafeMode?tr("Restart the other computer in safe mode with networking?"):
        tr("Restart the other computer?"),QMessageBox::Yes|QMessageBox::Cancel,origin);
    box->setObjectName("confirmPower");
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setDefaultButton(QMessageBox::Cancel);
    box->button(QMessageBox::Yes)->setText(action==ShutDown?tr("Shut down"):tr("Restart"));
    box->setInformativeText(tr("The person there has to allow it. Programs there may lose unsaved work.")+" "+
        (action==ShutDown?tr("Nobody can connect until it is turned on again."):
         action==SafeMode?tr("Safe mode starts only basic drivers. The restart after it is normal again."):
         tr("A saved computer opens this session again when it is back.")));
    connect(box,&QDialog::finished,this,[this,action](int result){
        if (result==QMessageBox::Yes && !stopping) QMetaObject::invokeMethod(transport,[l=transport,action]{l->requestPower(action);});
    });
    box->open();
}
void ViewingSession::tell(const QString &message) {
    if (auto *v=voice()) v->say(message,5000);
}
Viewer *ViewingSession::voice() const {
    if (active && active->isOpen()) return active;
    for (const auto &v:views) if (v && v->isOpen()) return v;
    return views.value(0);
}
bool ViewingSession::isFront() const {
    return std::any_of(views.begin(),views.end(),[](const QPointer<Viewer> &v){return v && v->inFront();});
}
void ViewingSession::settleGamepads() {
    const bool use=(abilities&Gamepads) && !stopping && QSettings().value("useGamepads",true).toBool();
    if (use && !gamepads) {
        gamepads=std::make_unique<PadReader>();
        connect(gamepads.get(),&PadReader::changed,transport,&Link::pad);
        connect(transport,&Link::padRumble,gamepads.get(),&PadReader::rumble);
        connect(gamepads.get(),&PadReader::changed,this,[this,seen=0](int index,bool connected,PadState) mutable {
            const int bit=1<<index;
            if (bool(seen&bit)==connected) return;
            seen^=bit;
            if (auto *v=voice();connected && v) v->say(tr("Gamepad %1 plays on the other computer.").arg(index+1),3500);
        });
    }
    if (!gamepads) return;
    const auto shown=windows();
    gamepads->setActive(use && std::any_of(shown.begin(),shown.end(),[](Viewer *v){return v->inFront();}));
}
ViewingSession::~ViewingSession() {
    // The windows go a moment later, and may still get the end of a drag.
    for (auto &v:views) if (v) {v->removeEventFilter(this);v->disconnect(this);v->setCarry({});v->close();}
}
// A screen added during the session opens on the monitor that was chosen for
// it, or on the one with the fewest windows. Open windows keep their place and
// full screen. On a monitor of its own it is shown like the window it was asked
// from, full screen too.
QList<WindowPlace> ViewingSession::places() const {
    QList<WindowPlace> all;
    for (const auto &v:views) if (v) {
        auto p=v->home();
        const auto &shown=config.screens[v->displayIndex()];
        p.extra=shown.virtualScreen;p.pixels=shown.pixels;
        all.append(p);
    }
    // Those that are still to come, so that none is lost by a restart meanwhile.
    for (auto p:owed) {p.extra=true;all.append(p);}
    return all;
}
#ifdef FLUX_MOBILE // A phone records nothing.
void ViewingSession::record(const QMap<int,int> &) {}
#else
void ViewingSession::record(const QMap<int,int> &what) {
    if (auto *films=tools?tools->recordings():nullptr) films->goOn(what);
}
#endif
void ViewingSession::addScreens(const QList<WindowPlace> &screens) {
    owed=screens;owing=false;refusals=0;
    askOwed();
    // The computer may not offer them any more.
    if (!awaited().isEmpty()) QTimer::singleShot(120000,this,&ViewingSession::dropWaiting);
}
// No tab says any longer that a virtual screen is on its way. It can still come.
void ViewingSession::dropWaiting() {
#ifndef FLUX_MOBILE
    for (auto &p:owed) if (const int kept=std::exchange(p.kept,0)) if (auto *tabs=TabWindow::here()) tabs->drop(kept);
#endif
}
QList<int> ViewingSession::awaited() const {
    QList<int> kept;
    for (const auto &p:owed) if (p.kept) kept.append(p.kept);
    return kept;
}
void ViewingSession::giveUp(int kept) {
    owed.removeIf([kept](const WindowPlace &p){return p.kept==kept;});
}
void ViewingSession::askOwed() {
    if (owed.isEmpty() || owing || refusals>3 || !offered || stopping) return;
    owing=true;
    QMetaObject::invokeMethod(transport,[l=transport,wish=owed.first().pixels]{l->requestVirtualScreen(wish);});
}
void ViewingSession::placeNew(Viewer *w) {
    // Also one that is added by hand after the computer there had refused. If a
    // monitor was picked for that one, it goes there.
    if (!owed.isEmpty()) {
        const bool picked=!owing && screenTarget && micros()-targetAt<180000000;
        owing=false;refusals=0;
        const auto place=owed.takeFirst();
        QTimer::singleShot(0,this,&ViewingSession::askOwed);
        if (!picked) return w->restore(place);
#ifndef FLUX_MOBILE
        if (auto *tabs=TabWindow::here()) tabs->drop(place.kept);
#endif
    }
#ifdef FLUX_MOBILE
    // One display fills a phone, so the new one takes the place of the last.
    screenTarget=nullptr;screenOrigin=nullptr;
    const auto all=windows();
    Viewer *before=active && active!=w?active.data():nullptr;
    for (auto *v:all) if (v!=w && !v->isHidden() && (!before || before->isHidden())) before=v;
    if (before) return Viewer::arrange(all,before,Viewer::Focus,int(all.indexOf(w)));
    w->show();w->raise();w->activateWindow();w->setFocus();
    return;
#endif
    const bool chosen=screenTarget && micros()-targetAt<180000000;
    QScreen *target=chosen?screenTarget.data():Viewer::freeMonitors({w}).value(0);
    const QPointer<Viewer> origin=screenOrigin?screenOrigin:active;
    // The host may have wanted it while someone here works in another session.
    const bool quietly=!isFront() && !(screenOrigin && micros()-targetAt<180000000);
    screenTarget=nullptr;screenOrigin=nullptr;
#ifndef FLUX_MOBILE
    // Beside the tab it was asked from, unless someone picked a monitor for it.
    if (!chosen && (origin?TabWindow::of(origin)!=nullptr:TabWindow::wanted())) {
        TabWindow::add(w,quietly?TabWindow::Behind:TabWindow::Front);
        if (quietly) emit w->happened();else w->comeForward();
        return;
    }
#endif
    const QPointer<QWidget> typing=quietly?QApplication::activeWindow():nullptr;
    const bool alone=target && !Viewer::windowsOn(target,{w});
    w->openOn(target,alone && origin && origin->isFullScreen());
    w->raise();w->activateWindow();w->setFocus();
    if (typing && typing->isVisible()) {typing->raise();typing->activateWindow();}
}
void ViewingSession::start(const Config &cfg,int id,QScreen *destination) {
    number=id;control=cfg.control;begun=micros();
    tools->setWindowTitle(tr("FluxDesk · Session %1 tools").arg(number));
#ifndef FLUX_MOBILE
    tools->setPeer(name(),name()!=tr("Session %1").arg(number));
#endif
    tools->setComputer(teamName.isEmpty()?name():teamName);
    QList<Viewer *> windows;
    config=cfg;
    if (WebcamSource::supported()) {
        webcam=new WebcamShare(transport,computer,this);
        connect(webcam,&WebcamShare::changed,this,[this]{for (auto &v:views) if (v) showWebcam(v);});
        connect(webcam,&WebcamShare::notice,this,&ViewingSession::tell);
        connect(transport,&Link::finished,webcam,[this]{webcam->allow(false);});
    }
    views.resize(cfg.screens.size());
    for (int i=0;i<cfg.screens.size();++i) windows.append(addView(i));
#ifndef FLUX_MOBILE
    const bool tabs=TabWindow::wanted() || TabWindow::had(computer);
    // Those that come back go to their places in a moment.
    if (placed) {
    } else if (tabs) {
        for (auto *w:windows) TabWindow::add(w,w==windows.first()?TabWindow::Front:TabWindow::Behind,destination);
        TabWindow::tidy(computer);
    } else
#endif
    if (windows.size()>1) Viewer::arrange(windows,windows.first(),destination?Viewer::Tile:Viewer::Spread,0,destination);
    else if (destination) windows.first()->moveToMonitor(destination);
    else windows.first()->show();
#ifndef FLUX_MOBILE
    ScreenMap::here().add(this);
    if (!placed)
#endif
    focus();
    if (webcam) webcam->allow(abilities&Webcams);
    // As it was the last time with this computer. A badge shows it.
    if (cfg.viewerMic && WebcamShare::remembered(micComputers,computer))
        QMetaObject::invokeMethod(transport,[l=transport]{l->selectMicrophones(true,false,{});});
}
void ViewingSession::showWebcam(Viewer *w) {
    if (webcam) w->setWebcam(webcam->offered(),webcam->on(),webcam->live());
}
QString ViewingSession::remembers(const char *what) const {
    return computer.isEmpty()?QString():QString("%1/%2").arg(QString::fromLatin1(what),QString::fromLatin1(computer.toHex().left(32)));
}
Viewer *ViewingSession::addView(int i) {
    const int profile=QSettings().value("keyboardProfile",0).toInt();
    auto *w=new Viewer(i,config,number);
#ifndef FLUX_MOBILE
    w->setComputer(title(),computer);
#endif
    w->setKeyboard(profile);
    w->setAbilities(abilities);w->setPicture(choices);w->setPhone(phone);
    w->setHostColors(hostColors.value(i));w->setColorMatching(matchColors);
    views[i]=w;
    if (pointer.known) w->setPointer(pointer.system,pointer.image,pointer.hot);
    connect(w,&Viewer::pointerRefused,this,[this,w]{for (auto &v:views) if (v && v!=w) v->refusePointerHold();});
    connect(w,&Viewer::virtualScreenRequested,this,[this,w](QScreen *target){
        if (stopping) return;
        screenTarget=target;screenOrigin=w;targetAt=micros();
        // Made to measure for the monitor that will show it.
        const auto *shown=target?target:Viewer::freeMonitors().value(0,w->screen());
        const auto wish=shown && QSettings().value("fittingScreens",true).toBool()?fittingScreen(shown->size()*shown->devicePixelRatio(),shown->devicePixelRatio()):QSize();
        QMetaObject::invokeMethod(transport,[l=transport,wish]{l->requestVirtualScreen(wish);});
    });
    if (const int last=remembers("pictureRates").isEmpty()?0:QSettings().value(remembers("pictureRates")).toInt()) QTimer::singleShot(0,w,[w,last]{w->setRate(last);});
    connect(w,&Viewer::rateChosen,this,[this](int perSecond){if (!remembers("pictureRates").isEmpty()) QSettings().setValue(remembers("pictureRates"),perSecond);});
    connect(w,&Viewer::pictureChosen,this,[this](PictureChoiceNow choice){
        if (stopping) return;
        if (!remembers("pictures").isEmpty()) QSettings().setValue(remembers("pictures"),QString("%1,%2,%3").arg(int(choice.mode)).arg(choice.height).arg(choice.mbps));
        QMetaObject::invokeMethod(transport,[l=transport,choice]{l->requestPicture(choice);});
    });
    connect(w,&Viewer::modeRequested,this,[this,i](DisplayMode mode){
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,i,mode]{l->requestDisplayMode(i,mode);});
    });
    connect(w,&Viewer::phonePressed,this,[this](PhoneAct act){
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,act]{l->requestPhone(act);});
    });
    connect(w,&Viewer::modeRestore,this,[this,i]{
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,i]{l->restoreDisplayMode(i);});
    });
    connect(w,&Viewer::virtualScreenRemoval,this,[this](int id){
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,id]{l->removeVirtualScreen(id);});
    });
    w->installEventFilter(this);w->setRoute(route);
    tools->attachDropTarget(w);
    connect(w,&Viewer::ended,this,&ViewingSession::end);
    connect(w,&Viewer::reconnectWanted,this,[this]{if (!stopping) QMetaObject::invokeMethod(transport,&Link::giveUp);});
    w->setFileAction(tools->fileAction());
    connect(tools.get(),&Collaboration::fileActionChanged,w,&Viewer::setFileAction);
    connect(w,&Viewer::fileRequested,this,&ViewingSession::sendFile);
    connect(w,&Viewer::toolsRequested,tools.get(),[this]{if (tools->enabled()) tools->present();else tell(tr("The host allows no clipboard, files or messages in this session."));});
#ifndef FLUX_MOBILE
    connect(w,&Viewer::codeRequested,this,[this]{tools->openCode();});
    const auto code=[t=tools.get(),w]{w->setCode(t->canCode(),t->codeNews());};
    connect(tools.get(),&Collaboration::codeChanged,w,code);code();
#endif
    connect(w,&Viewer::keyboardChanged,this,&ViewingSession::keyboardChanged);
    connect(w,&Viewer::gamepadsChanged,this,&ViewingSession::settleGamepads);
    connect(w,&Viewer::ink,this,[this,i](int mode,quint16 x,quint16 y){tools->mark(i,mode,x,y);});
    connect(tools.get(),&Collaboration::available,w,[w](bool on){if (!on) w->setInk(0);});
    connect(w,&Viewer::sessionsRequested,this,[this,w](QMenu *menu){
        if (tools->enabled()) {
#ifndef FLUX_MOBILE // There the session menu itself has them.
            menu->addAction(tr("Session tools"),tools.get(),&Collaboration::present)->setObjectName("sessionTools");
            if (auto *films=tools->recordings();films && films->allowed()) {
                const int id=w->displayIndex();
                const bool on=films->active(id);
                auto *film=menu->addAction(on?tr("Stop and save video"):tr("Record video"),this,[this,id]{
                    if (auto *films=tools->recordings()) {if (films->active(id)) films->stop(id);else films->start(id);}
                });
                film->setObjectName("recordVideo");film->setEnabled(on || !films->busy(id));
            }
            if (const auto copied=tools->copiesAction();!copied.isEmpty()) {
                const bool stop=tools->copiesUnderway();
                menu->addAction(copied,tools.get(),[t=tools.get(),stop]{if (stop) t->stopCopies();else t->fetchCopies();})->setObjectName("copiedFiles");
            }
#endif
            if (tools->canBrowseFiles()) menu->addAction(tr("Browse shared files"),tools.get(),&Collaboration::browseFiles);
            if (tools->canMark()) {
                auto *ink=menu->addMenu(tr("Mark this display"));
                QStringList labels{tr("Off"),tr("Laser pointer"),tr("Fading pen")};
                for (int i=0;i<labels.size();++i) {
                    // The menu may still be open when the session has ended.
                    auto *a=ink->addAction(labels[i],this,[this,w=QPointer(w),i]{if (w && tools->canMark()) w->setInk(i);});
                    a->setCheckable(true);a->setChecked(w->inkMode()==i);
                }
            }
            menu->addSeparator();
        }
        w->inputMenu(menu);
        if (abilities&PrivacyMode) {
            auto *dark=menu->addAction(tr("Privacy mode"));
            dark->setObjectName("privacyMode");
            dark->setToolTip(tr("Darkens the displays there and blocks the keyboard and mouse there. The computer locks when this session ends."));
            dark->setCheckable(true);dark->setChecked(privacy);dark->setProperty("asks",true);
            connect(dark,&QAction::triggered,this,&ViewingSession::setPrivacy);
        }
        if (abilities&InputBlock) {
            auto *block=menu->addAction(tr("Block the keyboard and mouse there"));
            block->setObjectName("blockInput");
            block->setToolTip(tr("People there still see the screen. They can take their keyboard and mouse back by holding Esc for three seconds."));
            block->setCheckable(true);block->setChecked(blocked || privacy);block->setEnabled(!privacy);block->setProperty("asks",true);
            connect(block,&QAction::triggered,this,&ViewingSession::setInputBlock);
        }
        elevationMenu(menu);
        peopleMenu(menu);
        if (hdrOffered) {
            auto *hdr=menu->addAction(tr("HDR color"));
            hdr->setObjectName("hdrColor");
            hdr->setToolTip(tr("Displays that show HDR there arrive with 10-bit color. This computer shows it as HDR where it can."));
            hdr->setCheckable(true);hdr->setChecked(QSettings().value("hdrColor",true).toBool());
            connect(hdr,&QAction::triggered,this,[this](bool on){
                QSettings().setValue("hdrColor",on);
                QMetaObject::invokeMethod(transport,[l=transport,on]{l->setDeepColor(on);});
            });
        }
        if (abilities&ColorProfiles) {
            auto *match=menu->addAction(tr("Match host colors"));
            match->setObjectName("matchColors");
            match->setToolTip(tr("Shows the colors of the other computer's displays the way they look there, with their color profiles. "
                              "Costs processor time for every picture."));
            match->setCheckable(true);match->setChecked(matchColors);
            connect(match,&QAction::triggered,this,&ViewingSession::setColorMatching);
        }
        if ((abilities&PowerControl) && powerActions) {
            auto *power=menu->addMenu(tr("Power"));
            power->setObjectName("powerMenu");
            const QList<std::pair<int,QString>> choices{{Restart,tr("Restart…")},{ShutDown,tr("Shut down…")},
                                                        {SafeMode,tr("Restart in Safe Mode with Networking…")}};
            for (const auto &[action,text]:choices) if (powerActions&action)
                power->addAction(text,this,[this,w,action]{confirmPower(w,action);})->setObjectName(QString("power%1").arg(action));
        }
        if (abilities&SideSwitch) {
            auto *sides=menu->addAction(tr("Switch sides…"),this,&ViewingSession::sidesRequested);
            sides->setObjectName("switchSides");
            sides->setToolTip(tr("Show this computer to the person there instead."));
        }
        emit sessionsRequested(menu,w);
    });
    connect(w,&Viewer::stopMirroring,this,&ViewingSession::stopMirroring);
    connect(w,&Viewer::computerStep,this,&ViewingSession::computerStep);
    connect(w,&Viewer::followChanged,this,&ViewingSession::settleFollowing);
    connect(w,&Viewer::displaysRequested,this,[this,w]{
        QList<int> visible;
        for (auto &v:views) if (v && v->isOpen() && !v->window()->isMinimized()) visible.append(v->displayIndex());
        w->setVisibleDisplays(visible);
    });
    connect(w,&Viewer::microphoneRequested,this,[this](MicSelection state){
        if (stopping) return;
        microphones.output=state.output;
        WebcamShare::remember(micComputers,computer,state.send);
        QMetaObject::invokeMethod(transport,[l=transport,state]{l->selectMicrophones(state.send,state.listen,state.output.id);});
    });
    connect(w,&Viewer::webcamMenu,this,[this](QMenu *menu){if (webcam) webcam->fill(menu);});
    connect(w,&Viewer::webcamStopped,this,[this]{if (webcam) webcam->choose(false);});
    showWebcam(w);
    connect(w,&Viewer::displayed,transport,[l=transport,i](quint32 seq){l->presented(i,seq);});
    connect(w,&Viewer::input,this,[this,i](Input event){if (canControl()) emit input(i,event);});
    w->setCarry([this,i](Action action,QPoint global,QPointF part,int button,bool held){return carry(i,action,global,part,button,held);});
    w->setArrangeable(layout.size()>1);
    connect(w,&Viewer::arrangeRequested,this,[this,w]{openArrange(w);});
    connect(w,&Viewer::frameRate,transport,[l=transport,i](int fps){l->requestRate(i,fps);});
    connect(w,&Viewer::layoutRequested,this,[this,w](Viewer::Layout layout,int display){
        if (stopping) return;
        const auto windows=this->windows();
        int target=0;
        if (layout==Viewer::Focus || layout==Viewer::ToggleDisplay) {
            while (target<windows.size() && windows[target]->displayIndex()!=display) ++target;
        }
        Viewer::arrange(windows,w,layout,target);
    });
    connect(w,&Viewer::muted,transport,&Link::mute);
    connect(w,&Viewer::muted,this,[this](bool on){muted=on;for (auto &v:views) if (v) v->setMuted(on);});
    return w;
}
QList<Viewer *> ViewingSession::windows() const {
    QList<Viewer *> result;
    for (const auto &v:views) if (v) result.append(v.data());
    return result;
}
void ViewingSession::setMirrored(int peers) {
    mirrored=peers;
    if (canControl()) deliver(0,{Action::Release});
    for (auto &v:views) if (v) v->setMirrored(canControl()?peers:0);
}
// Whether a shortcut that copies, cuts or pastes goes down.
ViewingSession::Clip ViewingSession::clip(const Input &event) {
    if (event.action==Action::Release) {shortcut.clear();return Clip::No;}
    if (event.action!=Action::KeyDown && event.action!=Action::KeyUp) return Clip::No;
    const int key=event.code&~keypadFlag;
    if (key==Qt::Key_Control || key==Qt::Key_Meta || key==Qt::Key_Shift) {
        if (event.action==Action::KeyDown) shortcut.insert(key);else shortcut.remove(key);
        return Clip::No;
    }
    if (event.action!=Action::KeyDown) return Clip::No;
    const bool main=shortcut.contains(Qt::Key_Control) || shortcut.contains(Qt::Key_Meta),shift=shortcut.contains(Qt::Key_Shift);
    if ((main && key==Qt::Key_V) || (shift && !main && key==Qt::Key_Insert)) return Clip::Paste;
    return main && (key==Qt::Key_C || key==Qt::Key_X || key==Qt::Key_Insert)?Clip::Copy:Clip::No;
}
void ViewingSession::release() {
    if (waiting) waiting->stop();
    const auto events=std::exchange(late,{});
    for (const auto &[id,event]:events) send(id,event);
}
void ViewingSession::deliver(int id,Input event) {
    if (!canControl() || views.isEmpty()) {late.clear();return;}
    if (event.action==Action::Release || (event.action==Action::KeyUp && event.code==taken)) taken=0;
    if (taken && event.action==Action::KeyDown && event.code==taken) return;
    const auto what=clip(event);
#ifndef FLUX_MOBILE
    if (event.action==Action::Down) tools->clicked();
#endif
    if (what==Clip::Copy) tools->expectCopy();
    if (!late.isEmpty()) {
        // The end of a run of moves is enough.
        if (event.action==Action::Move && !event.free && late.last().event.action==Action::Move && !late.last().event.free && late.last().id==id)
            late.last().event=event;
        else late.append({id,event});
        if (late.size()>4000) release();
        return;
    }
    if (what==Clip::Paste) {
        QWidget *window=active && !active->isHidden() ? active.data() : nullptr;
        const auto ready=tools->preparePaste(window,window?window->mapFromGlobal(QCursor::pos()):QPoint());
        if (ready==Collaboration::Paste::Taken) {taken=event.code;return;}
        if (ready==Collaboration::Paste::Wait) {
            if (!waiting) {
                waiting=new QTimer(this);waiting->setSingleShot(true);
                connect(waiting,&QTimer::timeout,this,&ViewingSession::release);
                connect(tools.get(),&Collaboration::pasteReady,this,&ViewingSession::release);
            }
            waiting->start(1500);
            late.append({id,event});
            return;
        }
    }
    send(id,event);
}
void ViewingSession::send(int id,Input event) {
    if (!canControl() || views.isEmpty()) return;
    // Send once per machine. Map to the corresponding display when possible.
    // A drag may go to a display whose window is hidden.
    if (id!=drag.on && (!views.value(id) || !views[id]->isOpen()))
        id=active && active->isOpen() ? active->displayIndex() : 0;
    // Consecutive moves can share a transport wakeup. A key, click, wheel or
    // release ends that run so later motion cannot overtake it. The last of
    // several positions is enough, but distances add up.
    if (event.action==Action::Move) {
        if (motion) {
            std::unique_lock lock(motion->mutex);
            if (motion->event.free!=event.free || motion->display!=id) {lock.unlock();motion.reset();}
        }
        if (!motion) motion=std::make_shared<Motion>();
        {
            std::lock_guard lock(motion->mutex);
            if (event.free && motion->queued) {
                const auto sum=motion->event.distance()+event.distance();
                event=Input::moveBy({qBound(-32767,sum.x(),32767),qBound(-32767,sum.y(),32767)});
            }
            motion->event=event;motion->display=id;
            if (motion->queued) return;
            motion->queued=true;
        }
        QMetaObject::invokeMethod(transport,[l=transport,m=motion]{
            std::unique_lock lock(m->mutex);
            auto e=m->event;int display=m->display;
            m->queued=false;
            lock.unlock();
            l->input(display,e);
        },Qt::QueuedConnection);
        return;
    }
    motion.reset();
    QMetaObject::invokeMethod(transport,[l=transport,id,event]{l->input(id,event);});
    if (event.action==Action::KeyDown || event.action==Action::Text) {
        ++keysSent;
        if (auto v=views.value(id)) v->keySent(keysSent);
    }
}
bool ViewingSession::eventFilter(QObject *object,QEvent *event) {
    if (event->type()==QEvent::WindowActivate) {
        active=static_cast<Viewer *>(object);tools->setFront(true);
        if (peopleWait) QTimer::singleShot(0,this,&ViewingSession::askPeople);
    }
    if (event->type()==QEvent::WindowDeactivate) QTimer::singleShot(0,this,[this]{
        const auto open=windows();
        if (std::none_of(open.begin(),open.end(),[](Viewer *v){return v->inFront();})) tools->setFront(false);
    });
    // Another window of this session may be next.
    if (event->type()==QEvent::WindowActivate || event->type()==QEvent::WindowDeactivate)
        QTimer::singleShot(0,this,&ViewingSession::settleGamepads);
    if (event->type()==QEvent::Close && !stopping) {
        auto *closing=static_cast<Viewer *>(object);
        for (auto &v:views) if (v && v!=closing && v->isOpen()) {
            event->ignore();closing->putAway();return true;
        }
    }
    return false;
}
QString ViewingSession::fileAction() const {
    return stopping?QString():tools->fileAction();
}
void ViewingSession::sendFile() {
    if (!stopping) tools->sendFile();
}
QString ViewingSession::name() const {
    if (!computer.isEmpty()) for (const auto &d:Saved::devices(false)) if (d.key==computer) return d.name;
    return tr("Session %1").arg(number);
}
// As the person here calls that computer.
QString ViewingSession::title() const {
    if (!teamName.isEmpty()) return teamName;
    if (!computer.isEmpty()) for (const auto &d:Saved::devices(false)) if (d.key==computer) return Saved::nameOf(d);
    return name();
}
QString ViewingSession::label() const {
    const int count=int(windows().size());
    return tr("Session %1").arg(number)+"    ·    "+route+"    ·    "
        +(count==1?tr("1 display"):tr("%1 displays").arg(count))+
        "    ·    "+(control?tr("Control"):tr("View only"))+(microphones.send?"    ·    "+tr("Mic on"):QString());
}
void ViewingSession::focus() {
    if (stopping) return;
    // Focus mode hides the other displays. Restore only visible or minimized
    // windows, preserving full screen and tile bounds.
    auto target=active;
    for (auto &v:views) if (v && !v->isHidden()) {
        if (!target || target->isHidden()) target=v;
        if (auto *w=v->window();w->isMinimized()) w->setWindowState(w->windowState() & ~Qt::WindowMinimized);
        v->raise();
#ifndef FLUX_MOBILE
        ScreenMap::here().raised(v);
#endif
    }
#ifndef FLUX_MOBILE
    // The last one that was open may be gone, and the others closed.
    if (std::none_of(views.begin(),views.end(),[](const QPointer<Viewer> &v){return v && v->isOpen();}))
        for (auto &v:views) if (v) return v->comeForward();
    // Nothing of it is in view when other tabs are in front of all its own.
    if (!target || target->isHidden()) for (auto &v:views) if (v && v->isOpen() && (!target || !target->isOpen())) target=v;
    if (target && TabWindow::of(target)) return target->comeForward();
#endif
#ifdef FLUX_MOBILE
    // The one in front went away, and the others were hidden behind it.
    if (!target || target->isHidden()) {
        for (auto &v:views) if (v) {target=v;break;}
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
        if (target) target->showFullScreen();
#else
        if (target) target->show();
#endif
    }
#endif
    if (target) {target->raise();target->activateWindow();target->setFocus();}
}
void ViewingSession::end() {
    if (stopping) return;
    stopping=true;
    settleGamepads();
    emit stopMirroring();
    QMetaObject::invokeMethod(transport,[l=transport]{l->stop();});
}
}
