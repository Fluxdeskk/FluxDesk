#include "viewingsession.h"
#include "saveddevices.h"
#ifndef FLUX_MOBILE
#include "screenmap.h"
#endif
#include "language.h"
#include "collaboration.h"
#include "log.h"
#include <QCursor>
#include <QEvent>
#include <QMenu>
#include <QPainter>
#include <utility>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QToolTip>
#include <QMessageBox>
#include <QPushButton>

namespace flux {
namespace {constexpr char micComputers[]="microphoneComputers";}
ViewingSession::ViewingSession(Link *link,QString path,QObject *parent)
    : QObject(parent),transport(link),route(std::move(path)) {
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
        auto v=active?active:views.value(0);
        if (v) QToolTip::showText(v->mapToGlobal(QPoint(32,44)),message,v,{},4500);
    });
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
    });
    connect(link,&Link::virtualScreenAction,this,[this](const QString &label,bool enabled){
        for (auto &v:views) if (v) v->setVirtualAction(label,enabled);
        auto origin=active?active:views.value(0);
        offered=enabled;
        if (!refusals) askOwed();
        if (origin && !enabled) QToolTip::showText(origin->mapToGlobal(QPoint(32,44)),label,origin,{},4000);
    });
    connect(link,&Link::abilitiesChanged,this,[this](quint32 allowed){
        const bool dark=!(abilities&PrivacyMode) && (allowed&PrivacyMode) && privacyWanted;
        abilities=allowed;
        hdrOffered|=bool(allowed&DeepColor);
        for (auto &v:views) if (v) v->setAbilities(allowed);
        if (webcam) webcam->allow(allowed&Webcams);
        settleGamepads();
        if (dark) setPrivacy(true); // It was on before a break.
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
            : tr("Privacy mode did not start. People there can see the screen. Set it up again under Settings, Startup and sign-in on that computer."));
        else if (why==Link::Uncovered::Lost) tell(tr("Privacy mode has ended. People there can see the screen."));
        else if (was && why==Link::Uncovered::Asked) tell(tr("Privacy mode is off. People there can see the screen."));
    });
    watchElevation();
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
        // Other windows keep their number, so an empty place can stay behind.
        auto old=std::exchange(views[id],nullptr);
        config.screens[id].removed=true;
        while (config.screens.last().removed) {config.screens.removeLast();views.removeLast();}
        if (old) {
            if (active==old) active=nullptr;
            old->removeEventFilter(this);old->disconnect(this);old->close();
        }
        // The other windows stay where they are.
        for (auto &v:views) if (v) v->setDisplays(config);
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
    connect(link,&Link::warning,this,[this](const QString &message){
        auto v=active ? active : views.value(0);
        if (v) QToolTip::showText(v->mapToGlobal(QPoint(32,44)),message,v,{},4500);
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
        if (id>=0 && id<maxDisplays) pointerAt[size_t(id)]=p;
        if (auto v=views.value(id)) v->cursorAt(p);
    });
    // Pictures of a Mac lose the pointer once it is drawn here. Recordings keep it.
    tools->addPointer=[this](int id,QImage &image){
        const auto at=pointerAt[size_t(id)];
        if (!(abilities&HostPointer) || pointer.image.isNull() || at.x()<0) return;
        image=image.copy(); // Not into the picture on view.
        QPainter(&image).drawImage(at-pointer.hot,pointer.image);
    };
    connect(link,&Link::pointerShape,this,[this](int system,QImage image,QPoint hot){
        pointer={true,system,image,hot};
        for (auto &v:views) if (v) v->setPointer(system,image,hot);
    });
    connect(link,&Link::pointerHeld,this,[this](bool held){for (auto &v:views) if (v) v->setPointerHeld(held);});
    connect(link,&Link::displayUser,this,[this](int id,QString name){if (auto v=views.value(id)) v->setDisplayUser(name);});
    connect(link,&Link::ping,this,[this](double ms){for (auto &v:views) if (v) v->setPing(ms);});
    connect(link,&Link::timing,this,[this](int id,int median,int p95,int mbps){
        if (auto v=views.value(id)) v->setTiming(median,p95,mbps);
    });
}
void ViewingSession::setPrivacy(bool on) {
    if (stopping) return;
    privacyWanted=on;
    QMetaObject::invokeMethod(transport,[l=transport,on]{l->setPrivacy(on);});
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
    if (auto v=active?active:views.value(0)) QToolTip::showText(v->mapToGlobal(QPoint(32,44)),message,v,{},5000);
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
            if (auto v=active?active:views.value(0); connected && v)
                QToolTip::showText(v->mapToGlobal(QPoint(32,44)),tr("Gamepad %1 plays on the other computer.").arg(index+1),v,{},3500);
        });
    }
    if (!gamepads) return;
    const auto shown=windows();
    gamepads->setActive(use && std::any_of(shown.begin(),shown.end(),[](Viewer *v){return v->isActiveWindow();}));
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
void ViewingSession::addScreens(const QList<WindowPlace> &screens) {
    owed=screens;owing=false;refusals=0;
    askOwed();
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
    screenTarget=nullptr;screenOrigin=nullptr;
    const bool alone=target && !Viewer::windowsOn(target,{w});
    w->openOn(target,alone && origin && origin->isFullScreen());
    w->raise();w->activateWindow();w->setFocus();
}
void ViewingSession::start(const Config &cfg,int id,QScreen *destination) {
    number=id;control=cfg.control;begun=micros();
    tools->setWindowTitle(tr("FluxDesk · Session %1 tools").arg(number));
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
    if (windows.size()>1) Viewer::arrange(windows,windows.first(),destination?Viewer::Tile:Viewer::Spread,0,destination);
    else if (destination) windows.first()->moveToMonitor(destination);
    else windows.first()->show();
#ifndef FLUX_MOBILE
    ScreenMap::here().add(this);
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
Viewer *ViewingSession::addView(int i) {
    const int profile=QSettings().value("keyboardProfile",0).toInt();
    auto *w=new Viewer(i,config,number);
    w->setKeyboard(profile);
    w->setAbilities(abilities);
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
    connect(w,&Viewer::modeRequested,this,[this,i](DisplayMode mode){
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,i,mode]{l->requestDisplayMode(i,mode);});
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
    connect(w,&Viewer::keyboardChanged,this,&ViewingSession::keyboardChanged);
    connect(w,&Viewer::gamepadsChanged,this,&ViewingSession::settleGamepads);
    connect(w,&Viewer::ink,this,[this,i](int mode,quint16 x,quint16 y){tools->mark(i,mode,x,y);});
    connect(tools.get(),&Collaboration::available,w,[w](bool on){if (!on) w->setInk(0);});
    connect(w,&Viewer::sessionsRequested,this,[this,w](QMenu *menu){
        if (tools->enabled()) {
#ifndef FLUX_MOBILE // There the session menu itself has them.
            menu->addAction(tr("Session tools"),tools.get(),&Collaboration::present)->setObjectName("sessionTools");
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
        elevationMenu(menu);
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
        emit sessionsRequested(menu,w);
    });
    connect(w,&Viewer::stopMirroring,this,&ViewingSession::stopMirroring);
    connect(w,&Viewer::displaysRequested,this,[this,w]{
        QList<int> visible;
        for (auto &v:views) if (v && !v->isHidden() && !v->isMinimized()) visible.append(v->displayIndex());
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
    if (id!=drag.on && (!views.value(id) || views[id]->isHidden()))
        id=active && !active->isHidden() ? active->displayIndex() : 0;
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
    if (event->type()==QEvent::WindowActivate) {active=static_cast<Viewer *>(object);tools->setFront(true);}
    if (event->type()==QEvent::WindowDeactivate) QTimer::singleShot(0,this,[this]{
        const auto open=windows();
        if (std::none_of(open.begin(),open.end(),[](Viewer *v){return v->isActiveWindow();})) tools->setFront(false);
    });
    // Another window of this session may be next.
    if (event->type()==QEvent::WindowActivate || event->type()==QEvent::WindowDeactivate)
        QTimer::singleShot(0,this,&ViewingSession::settleGamepads);
    if (event->type()==QEvent::Close && !stopping) {
        auto *closing=static_cast<Viewer *>(object);
        for (auto &v:views) if (v && v!=closing && !v->isHidden()) {
            event->ignore();closing->hide();return true;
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
        if (v->isMinimized()) v->setWindowState(v->windowState() & ~Qt::WindowMinimized);
        v->raise();
#ifndef FLUX_MOBILE
        ScreenMap::here().raised(v);
#endif
    }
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
