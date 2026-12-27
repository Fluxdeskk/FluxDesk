#include "agent.h"
#include "guard.h"
#include "awake.h"
#include "endlock.h"
#include "halls.h"
#include "log.h"
#include "loopguard.h"
#include "reception.h"
#include "relays.h"
#include "teamhost.h"
#include "webcam.h"
#include "../packaging/servicelink.h"
#include <wtsapi32.h>
#include <QCoreApplication>
#include <QDateTime>
#include <QFutureWatcher>
#include <QLocalServer>
#include <QSslSocket>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QWinEventNotifier>
#include <QtConcurrentRun>
#include <algorithm>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/log.h>
}
#endif

namespace flux {
namespace {
// Every display that fits into one session. The main one comes first.
QVector<Display> usable() {
    Config cfg;
    for (const auto &screen:displays()) {
        if (!supported(screen.pixels) || cfg.screens.size()==maxDisplays) continue;
        cfg.screens.append(screen);
        if (!cfg.supportedDisplays()) cfg.screens.removeLast();
    }
    return cfg.screens;
}
QString personName() {
    LPWSTR name=nullptr;
    DWORD size=0;
    // On the screen of this process, which is not always that of the computer.
    const bool some=WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,WTS_CURRENT_SESSION,WTSUserName,&name,&size) && size>sizeof(wchar_t);
    const auto result=some?QString::fromWCharArray(name):QString();
    if (name) WTSFreeMemory(name);
    return result;
}
bool personHere() {return !personName().isEmpty();}
// The agent asks for a companion every two seconds until one comes, so what
// stands in its way is noted once until that changes.
void companionTrouble(const QString &problem) {
    static QString told;
    if (std::exchange(told,problem)!=problem && !problem.isEmpty()) qCWarning(lcAccess).noquote()<<problem;
}
QString answerText(const QByteArray &answer) {
    return answer.isEmpty()?QString("no answer."):"\""+QString::fromUtf8(answer.left(40))+"\".";
}
}
Agent::Agent(void *leaveEvent,bool other):reception(new Reception(this)),chosen(other),halls(new Halls(this)),reload(new QTimer(this)) {
    errands.setMaxThreadCount(1);
    reception->admit=[this](const Saved::Device &device){return admit(device);};
    connect(halls,&Halls::arrived,this,&Agent::arrived);
    connect(halls,&Halls::ended,this,[this](int way,const QString &error){
        if (!error.isEmpty()) qCWarning(lcAccess).noquote()<<"Saved access over the"<<(way==0?"local network":"internet")
                                                          <<"is unavailable. Listening again in 5 s:"<<error;
        QTimer::singleShot(error.isEmpty()?0:5000,this,&Agent::listen);
    });
    auto *go=new QWinEventNotifier(leaveEvent,this);
    connect(go,&QWinEventNotifier::activated,this,[this,go]{go->setEnabled(false);leave();});
    // Access can end at any time. Windows tells us when the settings change.
    HKEY key=nullptr;
    changed=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if (const auto opened=RegOpenKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,KEY_NOTIFY|KEY_WOW64_64KEY,&key);opened==ERROR_SUCCESS) watched=key;
    else qCWarning(lcAccess).noquote()<<"Could not watch the service's store, so changes to access apply after a visit:"<<Log::systemError(opened);
    auto *people=new QTimer(this);
    connect(people,&QTimer::timeout,this,[this]{
        if (!leaving && deskOpen!=personHere()) {receive();offerShells();}
        // Whoever was over Remote Desktop sat down at the computer, and everyone may come in again.
        if (const bool now=elsewhere();!leaving && std::exchange(away,now)!=now) receive();
        offerPeople();
        // On the screen of someone else this decides when it goes back, so one that got lost must not count.
        if (chosen && !leaving) tellVisits();
        // Another try once the service answers again.
        if (blind && !personHere()) blind=false;
        else if (blind && !leaving) tellService("status",[this](const QByteArray &answer){if (!answer.isEmpty()) blind=false;});
    });
    people->start(3000);
    reload->setSingleShot(true);reload->setInterval(300);
    connect(reload,&QTimer::timeout,this,&Agent::storeChanged);
    auto *look=new QWinEventNotifier(changed,this);
    const auto watch=[this]{
        return watched && RegNotifyChangeKeyValue(HKEY(watched),TRUE,REG_NOTIFY_CHANGE_NAME|REG_NOTIFY_CHANGE_LAST_SET|
                                                  REG_NOTIFY_THREAD_AGNOSTIC,changed,TRUE)==ERROR_SUCCESS;
    };
    watch();
    connect(look,&QWinEventNotifier::activated,this,[this,watch,look]{
        if (!watch()) look->setEnabled(false); // The whole key is gone.
        reload->start();
    });
}
Agent::~Agent() {
    for (auto *v:std::exchange(visits,{})) {
        auto *l=v->link;
        l->disconnect(this);
        delete v;
        QMetaObject::invokeMethod(l,[l]{l->leave();l->deleteLater();},Qt::QueuedConnection);
    }
    halls->close();
    finishTransports(this);
    if (watched) RegCloseKey(HKEY(watched));
    CloseHandle(changed);
}
AgentVisit *Agent::visitOf(const Link *l) const {
    for (auto *v:visits) if (v->link==l) return v;
    return nullptr;
}
bool Agent::full() const {
    if (blind && personHere()) return true; // Whichever way someone comes.
    if (visits.size()<=3) return false;
    qint64 pixels=0;
    for (const auto &screen:displays()) pixels+=qint64(screen.pixels.width())*screen.pixels.height();
    return visits.size()>Halls::most(pixels);
}
// The first one gets every picture, and the others share what this computer makes beside that.
void Agent::shareOut() {
    const int most=Halls::share(int(visits.size())-1);
    bool first=true;
    for (const auto &v:std::as_const(visits)) QMetaObject::invokeMethod(v->link,[l=v->link,rate=std::exchange(first,false)?0:most]{l->limitRate(rate);});
}
// On a computer under management, only its workspace decides who comes in.
std::optional<Unattended::Store> Agent::read() const {
    auto store=Unattended::store();
    if (store && onlyWorkspace) {store->devices.clear();store->entrance={};}
    return store;
}
// Someone who came for one visit. This process wrote that, so it is no news to it.
void Agent::keep(const Saved::Device &device) {
    Unattended::welcome(device);
    if (const auto store=read()) known=store->digest();
}
void Agent::receive() {
    Reception::House house;
    if (const auto store=leaving?std::nullopt:read()) {
        house.rules=store->entrance;
        house.local=Saved::publicKey(store->local);house.internet=Saved::publicKey(store->internet);
        house.known=!store->devices.isEmpty();house.busy=full() || elsewhere();house.trusted=true;
        // Someone who is signed in may show a code in the app, which leads there and not here.
        house.code=deskOpen=personHere();
    }
    reception->update(house);
}
bool Agent::admit(const Saved::Device &device) {
    if (full() || leaving || elsewhere() || !halls->open(0)) return false;
    // Whoever someone allowed here keeps that, whatever they come with now.
    const auto before=read();
    const bool byHand=before && std::ranges::any_of(before->devices,[&](const Saved::Device &d){return d.key==device.key && d.local && !d.byItself;});
    auto guest=device;
    // Nor does one that may no longer record get that back with the password.
    if (before) for (const auto &d:before->devices) if (d.key==device.key && d.local) guest.recording=guest.recording && d.recording;
    if (!byHand && !Unattended::welcome(guest)) return false;
    const auto store=read();
    if (!store) return false;
    known=store->digest();
    QByteArray keys;
    for (const auto &d:store->devices) if (d.local) keys+=d.key;
    return halls->allow(0,keys);
}
void Agent::answerWorkspace(const Unattended::Store &store) {
    const auto computer=leaving?std::nullopt:TeamUnattended::Enrolled::unpack(store.teamInfo,store.teamKey);
    if (workspace && computer && workspace->same(*computer)) return workspace->use(store.settings);
    delete std::exchange(workspace,nullptr);
    if (!computer) return;
    workspace=new TeamHost(*computer,store.settings,this);
    connect(workspace,&TeamHost::gone,this,[]{(void)QtConcurrent::run([]{Unattended::leaveTeam();});});
    workspace->screens=[this](Link *l,std::function<void(QVector<Display>)> ready){findScreens(l,std::move(ready));};
    workspace->take=[this](const Saved::Device &device)->Link * {
        if (full() || leaving || elsewhere()) return nullptr;
        // It asks for the screens itself, and for what else it may offer.
        auto *visit=enter(device);
        begin(visit,device);
        return visit->link;
    };
}
void Agent::listen() {
    if (leaving) return;
    auto store=read();
    if (!std::exchange(settled,true) && store) {
        Unattended::showVisitors({});
        // Nobody visits yet. Who did when the last process ended without a word has a while to come back, and no more.
        const auto soon=QDateTime::currentSecsSinceEpoch()+Saved::comeBackSeconds;
        for (auto device:store->devices) if (device.until>soon) {device.until=soon;Unattended::welcome(device);}
        store=read();
    }
    if (!store || (store->devices.isEmpty() && !store->entrance.open() && store->teamKey.isEmpty())) {
        halls->close();
        if (!visits.isEmpty()) return; // After the last visit.
        qCInfo(lcAccess)<<(store?"No device is allowed before sign-in anymore, so the agent ends.":
                                 "Access before sign-in is off or its store can't be read, so the agent ends.");
        return QCoreApplication::quit();
    }
    settings=store->settings;known=store->digest();
    // Nobody else keeps the computer awake at the sign-in screen.
    Awake::keep(settings.awake);
    receive();
    answerWorkspace(*store);
    Relays::Carried::unpack(store->ways).use();
    Guard::enforce(store->guards);
    for (int way=0;way<2;++way) {
        const bool local=way==0;
        QByteArray keys;
        for (const auto &d:store->devices) if (d.local==local) keys+=d.key;
        if (!halls->use(way,!keys.isEmpty() || (local && store->entrance.open()),keys,local?RelayAccess::Disabled:settings.relays,
                        [&]{return local?store->local:store->internet;}) && !keys.isEmpty())
            qCWarning(lcAccess)<<"Saved access over the"<<(local?"local network":"internet")<<"is unavailable: the store has no usable host key for it.";
    }
}
// Everyone who comes gets a session of their own, on a thread of its own.
AgentVisit *Agent::enter(const Saved::Device &device) {
    if (!input) input=std::make_shared<SharedInput>();
    std::function<QString(const Display &)> others;
    auto *l=new Link(&capture,{},input->participant(Saved::nameOf(device),&others));
    l->displayUsers=std::move(others);
    startTransport(l,this);
    connect(l,&Link::finished,this,[this,l](const QString &error){finished(l,error);});
    connect(l,&Link::visitorIntroduced,this,[]{Unattended::showVisitors(LoopGuard::visitors());});
    int place=0;
    while (std::ranges::any_of(visits,[place](const AgentVisit *v){return v->place==place;})) ++place;
    auto *visit=new AgentVisit(l,device,place,this);
    visit->remote=elsewhere();
    connect(l,&Link::sessionChosen,this,[this,l](quint32 id){choose(l,id);});
    connect(visit,&AgentVisit::unseen,this,[this]{blind=true;});
    connect(visit,&AgentVisit::recordingEnded,this,[this,visit]{if (TeamHost::visits(visit->visitor)) endTeamRecording();});
    visits.append(visit);shareOut();
    return visit;
}
// The list by which people of the workspace come in says so from now on. That
// of the person who made it does as well, which the companion changes.
void Agent::endTeamRecording() {
    const auto list=workspace?workspace->endRecording():std::nullopt;
    if (!list) return;
    if (!Unattended::keepTeam(list->pack(),list->mark())) qCWarning(lcAccess)<<"Could not keep that people of the workspace may no longer record. It holds until this process ends.";
    if (const auto store=read()) known=store->digest();
}
void Agent::arrived(int way,quint64 visitor,const QByteArray &peer) {
    const bool local=way==0;
    const auto allowed=[this,local](const QByteArray &key)->std::optional<Saved::Device> {
        const auto store=read();
        if (!store || leaving) return {};
        settings=store->settings;
        for (const auto &d:store->devices) if (d.key==key && d.local==local) return d;
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(key)<<"because it is no longer allowed.";
        return {};
    };
    const auto device=allowed(peer);
    if (!device) return Link::turnAway(visitor);
    if (elsewhere() && !device->everySession) {
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because this shows the session of someone else, which it may not see.";
        Link::turnAway(visitor,true);
        return turnBack();
    }
    if (blind && personHere()) {
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because no window could show the last visit to whoever is signed in.";
        return Link::turnAway(visitor,true);
    }
    if (full()) {
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because"<<visits.size()<<"others are connected.";
        return Link::turnAway(visitor,true);
    }
    auto *l=enter(*device)->link;
    halls->enter(way,l);
    connect(l,&Link::returning,this,[this,l,allowed](const QByteArray &peer){
        auto *visit=visitOf(l);
        if (!visit) return;
        // Look again. Access may have ended since this connection began.
        const auto device=allowed(peer);
        if (!device) return visit->stop();
        begin(visit,*device);
        findScreens(l,[this,l](const QVector<Display> &screens){if (auto *visit=visitOf(l)) accept(visit,screens);});
    });
    QMetaObject::invokeMethod(l,[l,visitor,peer]{l->adoptSaved(visitor,peer);});
}
void Agent::begin(AgentVisit *visit,const Saved::Device &device) {
    qCInfo(lcAccess).noquote()<<"Visit from"<<device.name<<"("+Log::fingerprint(device.key)+")"<<(device.control?"with control":"view only")
                              <<(device.local?"over the local network.":"over the internet.");
    companionTrouble({});
    visit->begin(device);
    tellVisits();
    receive();
    if (visit->visitor.until) {
        // For one visit, however long. A week, in case this process ends before it can say more.
        visit->visitor.until=QDateTime::currentSecsSinceEpoch()+7*86400;
        keep(visit->visitor);
    }
    connect(visit->link,&Link::started,this,[this,l=visit->link](const Config &cfg,bool){
        auto *visit=visitOf(l);
        if (!visit) return;
        // The sign-in screen turns the displays off after a minute, and then
        // there is no picture. Moving the pointer turns them on.
        SetThreadExecutionState(ES_CONTINUOUS|ES_SYSTEM_REQUIRED|ES_DISPLAY_REQUIRED);
        for (int step:{1,-1}) inject(cfg.screens.first(),Input::moveBy({step,0}));
        visit->live(cfg);
        lead();offerShells();offerPeople();
    });
}
void Agent::findScreens(Link *l,Ready ready) {
    auto *visit=visitOf(l);
    if (!visit) return;
    // The virtual screen of someone else here stays for this one too.
    for (const auto *v:std::as_const(visits)) if (v->onlyScreen) visit->onlyScreen=v->onlyScreen;
    if (const auto screens=usable();!screens.isEmpty()) return ready(screens);
    // A virtual screen would show up at the computer and not over Remote Desktop. The service moves on in a moment.
    if (elsewhere()) return visit->leave();
    // There is no monitor, or its lid is closed. The viewer waits a minute.
    waiting.append({l,std::move(ready)});
    if (!making) makeScreen();
}
void Agent::makeScreen() {
    qCInfo(lcAccess)<<"No display is on, so the visit gets a virtual screen.";
    making=std::make_shared<std::atomic_bool>(false);
    auto *work=new QFutureWatcher<VirtualScreen>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work]{
        work->deleteLater();
        const bool given=!std::exchange(making,{})->load();
        const auto screen=work->result();
        if (waiting.isEmpty() || leaving) return;
        // Whoever it was for left, and someone else came since.
        if (!screen.lease && !given) return makeScreen();
        for (const auto &[l,ready]:std::exchange(waiting,{})) {
            auto *visit=visitOf(l);
            if (!visit) continue;
            if (!screen.lease) {
                qCWarning(lcAccess).noquote()<<"No display for the visit from"<<visit->visitor.name+":"<<screen.error;
                visit->stop();
                continue;
            }
            visit->onlyScreen=screen.lease;
            ready({screen.display});
        }
    });
    work->setFuture(QtConcurrent::run([stop=making]{return createVirtualScreen(stop);}));
}
void Agent::accept(AgentVisit *visit,QVector<Display> screens) {
    const auto &visitor=visit->visitor;
    Config cfg;
    cfg.screens=std::move(screens);
    cfg.mode=settings.mode;cfg.fps=settings.fps;cfg.mbps=settings.mbps;cfg.resolution=settings.resolution;cfg.pictureChoice=settings.picture;
#ifdef FLUX_LITE
    if (cfg.mode<Mode::Exact) cfg.mode=Mode::Weave;
#endif
    cfg.relays=visitor.local?RelayAccess::Disabled:settings.relays;
    cfg.control=visitor.control;cfg.gamepads=visitor.gamepads;cfg.privacy=visitor.privacy;
    // For the window after sign-in. Only recording goes on without one.
    cfg.options.tools=(visitor.files?Files:0)|(visitor.clipboard?Clipboard:0)|(visitor.recording?Recording:0);
    cfg.options.durationSeconds=visitor.duration;cfg.options.idleSeconds=visitor.idle;
    cfg.options.watermark=visitor.watermark;
    // Someone works on the screen of a session over Remote Desktop. It is not left behind for others.
    cfg.unattended=true;cfg.lockAfter=visitor.lockAfter && !elsewhere();
    // Two of them must not take the camera from each other.
    if (visits.size()==1) lending::allow(cfg,settings.lend);
    QMetaObject::invokeMethod(visit->link,[l=visit->link,cfg]{l->acceptSaved(cfg);});
}
// The app of whoever set this up has a terminal, files and ports for those who
// may use them, once someone is signed in. This process only tells the way,
// and answers none of it itself, as it runs as the system.
void Agent::offerShells() {
    // The way leads to the app of whoever set this up, whose name is not the one here.
    if (elsewhere()) return;
    const auto store=read();
    const auto person=personName();
    const bool open=store && store->doors.size()==64 && !person.isEmpty();
    for (const auto *v:std::as_const(visits)) if (v->connected && v->visitor.control) {
        const auto key=open && v->visitor.terminal?store->doors.mid(v->visitor.local?0:32,32):QByteArray();
        QMetaObject::invokeMethod(v->link,[l=v->link,key,person]{l->offerOwnShell(key,person);});
    }
}
bool Agent::elsewhere() const {return chosen && Sessions::own()!=Sessions::screen();}
bool Agent::mayChoose(const Unattended::Store &store,const QByteArray &key) {
    return std::ranges::any_of(store.devices,[&](const Saved::Device &d){return d.key==key && d.everySession;});
}
// Who else is signed in, for those who may see everyone. Nobody else hears a name.
void Agent::offerPeople() {
    if (leaving || std::ranges::none_of(visits,[](const AgentVisit *v){return v->connected && v->visitor.everySession;})) return;
    const auto found=Sessions::found();
    for (const auto *v:std::as_const(visits)) if (v->connected && v->visitor.everySession)
        QMetaObject::invokeMethod(v->link,[l=v->link,people=Sessions::listed(found,Sessions::screen(),Sessions::own(),v->config.control)]{l->offerPeople(people);});
}
void Agent::tellService(const QString &word,std::function<void(QByteArray)> then) {
    errands.start([this,word,then=std::move(then)]{
        const auto answer=Unattended::request(word);
        if (then) QMetaObject::invokeMethod(this,[then,answer]{then(answer);},Qt::QueuedConnection);
    });
}
void Agent::tellVisits() {
    tellService("visits "+QString::number(std::ranges::count_if(visits,[](const AgentVisit *v){return v->begun;})));
}
void Agent::turnBack() {if (elsewhere() && visits.isEmpty()) tellService("show screen");}
// The service moves this to another screen by starting it anew there. Whoever
// is connected comes back by itself, so it goes only where they may be.
void Agent::choose(Link *l,quint32 id) {
    auto *visit=visitOf(l);
    if (!visit || !visit->connected || leaving || choosing) return;
    const auto say=[l](Sessions::Answer answer){QMetaObject::invokeMethod(l,[l,answer]{l->answerSession(answer);});};
    const auto store=read(); // As it is now.
    const bool control=visit->config.control;
    const auto plan=Sessions::plan(Sessions::listed(Sessions::found(),Sessions::screen(),Sessions::own(),control),id,
                                   store && mayChoose(*store,visit->visitor.key),control,int(visits.size()));
    say(plan.answer);
    if (plan.step==Sessions::Step::Nothing) return;
    qCInfo(lcAccess).noquote()<<visit->visitor.name<<"wants to see"<<(plan.step==Sessions::Step::Screen?"the screen of this computer.":
        plan.step==Sessions::Step::SignIn?"the sign-in screen, for someone who is signed in but on no screen.":"the session of someone over Remote Desktop.");
    choosing=true;
    const auto device=QString::fromLatin1(visit->visitor.key.toHex());
    const auto word=plan.step==Sessions::Step::Screen?QString("show screen"):plan.step==Sessions::Step::SignIn?"show signin "+device:QString("show %1 ").arg(id)+device;
    // A moment later, so that the answer arrives before the connection closes.
    QTimer::singleShot(300,this,[this,l,word,say]{
        if (visits.size()!=1 || !visitOf(l)) { // Someone came or left meanwhile.
            choosing=false;
            if (visitOf(l)) say(Sessions::Others);
            return;
        }
        // The visit goes on elsewhere, so nothing would lock what it leaves open here for whoever walks by.
        if (!elsewhere() && visitOf(l)->visitor.lockAfter) EndLock::lockScreen();
        tellService(word,[this,l,say](const QByteArray &answer){
            if (answer!="ok") {
                choosing=false;
                qCWarning(lcAccess).noquote()<<"The service did not change the screen:"<<answerText(answer);
                if (visitOf(l)) say(answer=="gone"?Sessions::Gone:answer=="refused"?Sessions::Refused:Sessions::Failed);
                return;
            }
            // It ends this process now. If not, Windows kept the screen as it is.
            QTimer::singleShot(10000,this,[this,l,say]{
                if (!std::exchange(choosing,false) || leaving) return;
                qCWarning(lcAccess)<<"The screen stayed the same, although the service agreed to change it.";
                if (visitOf(l)) say(Sessions::Failed);
            });
        });
    });
}
// One visitor at a time darkens the screen and changes the size of displays,
// so that they end up as they were. The next one can once that one has left.
void Agent::lead() {
    if (std::ranges::any_of(visits,[](const AgentVisit *v){return v->leads;})) return;
    for (auto *v:std::as_const(visits)) if (v->wantsLead()) return v->lead();
}
void Agent::finished(Link *l,const QString &error) {
    auto *visit=visitOf(l);
    if (!visit) return;
    visits.removeOne(visit);shareOut();
    waiting.removeIf([l](const auto &one){return one.first==l;});
    if (making && waiting.isEmpty()) making->store(true);
    const bool begun=visit->begun;
    const auto visitor=visit->visitor;
    Unattended::showVisitors(LoopGuard::visitors());
    delete visit; // With its window, and the virtual screen if nobody else sees it.
    l->deleteLater();
    if (visits.isEmpty()) {
        SetThreadExecutionState(ES_CONTINUOUS);
        input.reset();
    }
    if (begun && visitor.until) {
        // Unless someone took the access away meanwhile, it may come back for a while.
        // Its permissions are those of now, as some may be gone since it came.
        if (const auto store=read()) for (auto device:store->devices) if (device.key==visitor.key && device.until) {
            device.until=QDateTime::currentSecsSinceEpoch()+Saved::comeBackSeconds;
            keep(device);
            break;
        }
    }
    if (begun) qCInfo(lcAccess).noquote()<<"Visit from"<<visitor.name<<"ended"+(error.isEmpty()?QString("."):": "+error);
    if (leaving) {if (visits.isEmpty()) QCoreApplication::quit();return;}
    tellVisits();
    lead();
    QTimer::singleShot(0,this,&Agent::listen);
}
void Agent::leave() {
    if (std::exchange(leaving,true)) return;
    qCInfo(lcAccess)<<"The service asked the agent to leave, as Windows shuts down or someone else signs in.";
    halls->close();receive();
    if (visits.isEmpty()) return QCoreApplication::quit();
    for (auto *v:std::as_const(visits)) v->leave();
    QTimer::singleShot(3000,this,&QCoreApplication::quit);
}
void Agent::storeChanged() {
    if (leaving) return;
    const auto store=read();
    for (auto *v:std::as_const(visits)) if (v->begun) {
        // The rest is read again for the next visit. This one ends now if what let it in is gone.
        const auto &visitor=v->visitor;
        bool holds=true;
        if (TeamHost::visits(visitor)) {
            const auto computer=store?TeamUnattended::Enrolled::unpack(store->teamInfo,store->teamKey):std::nullopt;
            holds=workspace && computer && workspace->same(*computer);
        } else if (visitor.byItself) holds=store && store->entrance.open() &&
            std::ranges::any_of(store->devices,[&](const Saved::Device &d){return d.key==visitor.key;});
        // It may be recording right now, and nothing else would end that. See also WithdrawRecording.
        if (visitor.recording) holds=holds && store &&
            std::ranges::any_of(store->devices,[&](const Saved::Device &d){return d.key==visitor.key && d.recording;});
        // It may no longer see everyone who is signed in. On the screen of someone else it leaves, and may come back at the computer's own.
        if (visitor.everySession && (!store || !mayChoose(*store,visitor.key))) {
            v->visitor.everySession=false;
            QMetaObject::invokeMethod(v->link,[l=v->link]{l->offerPeople(std::nullopt);});
            if (holds && elsewhere()) {
                qCInfo(lcAccess).noquote()<<visitor.name<<"may no longer see the sessions of others, so it leaves this one.";
                v->leave();
                continue;
            }
        }
        if (holds) continue;
        qCInfo(lcAccess).noquote()<<"What let"<<visitor.name<<"in has changed. The visit ends.";
        v->stop();
    }
    // This process writes there too, when someone comes in with the password.
    if (store && store->digest()==known) return;
    halls->close();
    listen();
}

AgentVisit::AgentVisit(Link *l,const Saved::Device &device,int where,QObject *parent)
    : QObject(parent),link(l),place(where),visitor(device),calling(new QTimer(this)) {
    calling->setInterval(2000);
    connect(calling,&QTimer::timeout,this,&AgentVisit::callCompanion);
}
AgentVisit::~AgentVisit() {
    if (companion) {companion->disconnect(this);companion->close();companion->setParent(nullptr);companion->deleteLater();}
}
void AgentVisit::stop() {QMetaObject::invokeMethod(link,[l=link]{l->stop();});}
void AgentVisit::leave() {
    calling->stop();
    QMetaObject::invokeMethod(link,&Link::leave);
}
void AgentVisit::begin(const Saved::Device &device) {
    visitor=device;begun=true;
    connect(link,&Link::route,this,[this](const QString &path){
        route=path;
        if (companion) companion->send(Courier::Route,path.toUtf8());
    });
    // Windows adds no screen to a session over Remote Desktop, and changes none there.
    QMetaObject::invokeMethod(link,[l=link,remote=remote]{
        if (!remote) l->enableVirtualScreen(&createVirtualScreen);
        l->holdTools(true); // Until a companion can deal with files.
    });
    // Whoever controls the whole desktop may extend it.
    connect(link,&Link::virtualScreenRequested,this,[this]{
        QMetaObject::invokeMethod(link,[l=link,yes=config.control]{l->answerVirtualScreen(yes);});
    });
    const auto shown=[this](int id,const Display &screen){
        if (id==config.screens.size()) config.screens.append(screen);
        else if (id>=0 && id<config.screens.size()) config.screens[id]=screen;
        if (companion) companion->send(Courier::ScreenAdded,packScreen(id,screen));
    };
    connect(link,&Link::displayAdded,this,shown);
    connect(link,&Link::displayMoved,this,shown); // Somewhere else on the desktop.
    connect(link,&Link::displayRemoved,this,[this](int id){
        if (id>=0 && id<config.screens.size()) config.screens[id].removed=true;
        if (companion) companion->send(Courier::ScreenRemoved,QByteArray(1,char(id)));
    });
    connect(link,&Link::controlRevoked,this,[this]{
        config.control=config.gamepads=config.privacy=false;
        if (companion) companion->send(Courier::ControlRevoked);
    });
    connect(link,&Link::extendedTools,this,[this]{
        extended=true;
        if (companion) companion->send(Courier::ExtendedTools);
    });
    connect(link,&Link::toolsChanged,this,[this](int mask){
        tools=mask;
        if (companion) companion->send(Courier::ToolsChanged,QByteArray(1,char(mask)));
    });
    connect(link,&Link::toolReceived,this,[this](const QByteArray &message){
        noteRecording(message);
        if (companion) companion->send(Courier::ToolReceived,message);
        else QMetaObject::invokeMethod(link,&Link::toolConsumed); // Nobody is signed in anymore.
    });
    connect(link,&Link::documentsReady,this,[this](bool on,const QByteArray &mark){if (companion) companion->send(Courier::DocumentsReady,on?'1'+mark:QByteArray("0"));});
    connect(link,&Link::documentReceived,this,[this](const QByteArray &message){
        if (companion) companion->send(Courier::DocumentReceived,message);
        else QMetaObject::invokeMethod(link,[l=link,n=message.size()]{l->documentConsumed(n);});
    });
    connect(link,&Link::padsChanged,this,[this](int count){
        pads=count;
        if (companion) companion->send(Courier::PadCount,QByteArray(1,char(count)));
    });
}
void AgentVisit::live(const Config &cfg) {
    config=cfg;connected=true;
    if (cfg.gamepads) offerGamepads();
    // Nobody may be here to answer, so only what the owner allowed in advance.
    QMetaObject::invokeMethod(link,[l=link,power=visitor.powerControls,remote=remote]{
        if (power) l->enablePower(powerControl(),true);
        if (!remote) l->enableArranging(arranger());
    });
    calling->start();callCompanion();
}
void AgentVisit::lead() {
    leads=true;
    QMetaObject::invokeMethod(link,[l=link,who=visitor.name,privacy=config.privacy,modes=visitor.displayChanges && !remote]{
        if (privacy) l->enablePrivacy([who](Cover::Style style,std::function<void(Cover::Event)> tell){return coverDisplays(who,style,std::move(tell));});
        if (modes) l->enableDisplayModes(resolutions(),true);
    });
}
void AgentVisit::offerGamepads() {
    auto cancel=std::make_shared<std::atomic_bool>(false);
    auto *work=new QFutureWatcher<PadBus>(this);
    connect(link,&Link::finished,work,[cancel]{cancel->store(true);});
    connect(work,&QFutureWatcherBase::finished,this,[this,work]{
        work->deleteLater();
        const auto bus=work->result();
        if (!bus.ready) {qCWarning(lcAccess).noquote()<<"Gamepads are unavailable for this visit:"<<bus.error;return;}
        QMetaObject::invokeMethod(link,[l=link,lease=bus.lease]{
            l->enableGamepads([lease](VirtualPads::Rumble rumble){return createVirtualPads(std::move(rumble));});
        });
    });
    work->setFuture(QtConcurrent::run([cancel]{return openPadBus(false,cancel);}));
}
// Whether it records pictures or sound now, and that it can end that when told.
void AgentVisit::noteRecording(const QByteArray &message) {
    if (message.size()!=2 || message[0]!=char(Recording)) return;
    const char code=message[1],about=code=='E'?'R':code=='Z'?'A':code;
    if (!QByteArrayView("2RA").contains(about)) return;
    recordings.replace(QByteArray(1,about),{});
    if (code==about) recordings+=code;
}
// People here should see that someone is connected and be able to end it. That
// takes a window in the desktop of whoever is signed in.
void AgentVisit::callCompanion() {
    // Whoever signed out is gone once nobody is here. The next one gets a window as well.
    if (signingOut && !companion && !personHere()) signingOut=false;
    // Whoever is signed in has to see a visit. Something may keep the service or its answer away, also on purpose.
    if (!connected || companion || signingOut || !calling->isActive() || !personHere()) hidden=0;
    else if (!hidden) hidden=micros();
    else if (micros()-hidden>60000000) {
        qCWarning(lcAccess)<<"Someone is signed in, and for a minute no window could show them this visit. It ends.";
        calling->stop();
        emit unseen();
        return stop();
    }
    if (!connected || companion || asking || signingOut || !calling->isActive()) return;
    if (door && micros()<companionId) return;
    if (door && door->isListening()) companionTrouble("The companion window did not connect within 20 s.");
    delete std::exchange(door,nullptr);
    const auto name=QUuid::createUuid().toString(QUuid::Id128);
    door=new QLocalServer(this);
    door->setSocketOptions(QLocalServer::WorldAccessOption);
    if (!door->listen("FluxDesk.Visit."+name)) return companionTrouble("Could not open the pipe for the companion window: "+door->errorString());
    asking=true;
    auto *work=new QFutureWatcher<QByteArray>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,at=door]{
        work->deleteLater();asking=false;
        const auto answer=work->result();
        if (door!=at) return;
        if (!answer.startsWith("ok ")) { // Nobody is signed in yet, or the service could not start it.
            companionTrouble(answer=="nobody"?QString():"The service did not start the companion window: "+answerText(answer));
            delete std::exchange(door,nullptr);return;
        }
        // Only the process that the service just started may come in.
        const auto expected=answer.mid(3).toULongLong();
        auto enter=[this,expected]{
            while (auto *socket=door?door->nextPendingConnection():nullptr) {
                ULONG id=0;
                if (companion || !GetNamedPipeClientProcessId(HANDLE(socket->socketDescriptor()),&id) || id!=expected) {
                    qCWarning(lcAccess).noquote()<<QString("Refused process %1 on the pipe of the companion window, which expects process %2.")
                                                   .arg(id).arg(expected);
                    socket->abort();socket->deleteLater();
                    continue;
                }
                companion=new Courier(socket,this);
                companionTrouble({});
                qCInfo(lcAccess).noquote()<<QString("The companion window (process %1) shows the visit in the signed-in desktop.").arg(id);
                greet();
            }
        };
        connect(door,&QLocalServer::newConnection,this,enter);
        companionId=micros()+20000000; // Time to start on a slow disk.
        enter();
    });
    work->setFuture(QtConcurrent::run([name]{return Unattended::request("companion "+name);}));
}
void AgentVisit::greet() {
    connect(companion,&Courier::received,this,&AgentVisit::fromCompanion);
    connect(companion,&Courier::closed,this,[this]{
        std::exchange(companion,nullptr)->deleteLater();
        qCInfo(lcAccess)<<(signingOut?"The companion window closed as the person signs out. The visit goes on.":
                                      "The companion window closed, so the visit ends.");
        // Closing that window ends the visit. Signing out does not, because
        // the sign-in screen comes next. Nobody has documents there.
        if (!signingOut) return stop();
        QMetaObject::invokeMethod(link,[l=link]{l->shareDocuments(false);});
    });
    VisitInfo info{visitor.key,visitor.name,route,visitor.local,config,place};
    companion->send(Courier::Started,info.pack());
    if (pads) companion->send(Courier::PadCount,QByteArray(1,char(pads)));
    if (extended) companion->send(Courier::ExtendedTools);
    if (tools>=0) companion->send(Courier::ToolsChanged,QByteArray(1,char(tools)));
    // It said so to a window that is gone, or to nobody.
    if (tools>0 && (tools&Recording)) for (const char code:std::as_const(recordings)) companion->send(Courier::ToolReceived,QByteArray(1,char(Recording))+code);
    QMetaObject::invokeMethod(link,[l=link]{l->holdTools(false);});
}
void AgentVisit::fromCompanion(int kind,const QByteArray &body) {
    switch (kind) {
    case Courier::SendTool: QMetaObject::invokeMethod(link,[l=link,body]{l->sendTool(body);});break;
    case Courier::ToolConsumed: QMetaObject::invokeMethod(link,&Link::toolConsumed);break;
    // Off and on again for a new window, which has to say hello itself.
    case Courier::ShareDocuments: QMetaObject::invokeMethod(link,[l=link,on=body=="\1"]{l->shareDocuments(false);l->shareDocuments(on);});break;
    case Courier::SendDocument: if (body.size()>1) QMetaObject::invokeMethod(link,[l=link,body]{l->sendDocument(body.mid(1),body[0]);});break;
    case Courier::DocumentConsumed: QMetaObject::invokeMethod(link,[l=link,n=body.toLongLong()]{l->documentConsumed(n);});break;
    case Courier::RevokeTools: QMetaObject::invokeMethod(link,&Link::revokeTools);break;
    case Courier::WithdrawRecording:
        qCInfo(lcAccess)<<"The person here ended recording for the visit.";
        if (tools>0) tools&=~Recording;
        visitor.recording=false;
        QMetaObject::invokeMethod(link,&Link::withdrawRecording);
        emit recordingEnded();break;
    case Courier::ViewOnly:
        qCInfo(lcAccess)<<"The person here switched the visit to view only.";
        QMetaObject::invokeMethod(link,&Link::revokeControl);break;
    case Courier::Stop:
        qCInfo(lcAccess)<<"The person here stopped the visit.";
        stop();break;
    case Courier::SigningOut: signingOut=true;break;
    }
}

int runAgent(int argc,char **argv) {
    // This runs as the system. Load nothing from anywhere but its own folder,
    // which only administrators can change, and Windows.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOOPENFILEERRORBOX|SEM_NOGPFAULTERRORBOX);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    QCoreApplication app(argc,argv);
    QCoreApplication::setOrganizationName("FluxDesk");
    QCoreApplication::setApplicationName("FluxDesk");
    QCoreApplication::setApplicationVersion(FLUX_VERSION);
    // Nobody sees this process. Its log is in the system's own profile, where
    // only administrators can look.
    Log::start(Log::Role::Agent);
    auto event=OpenEventW(SYNCHRONIZE,FALSE,(L"Global\\FluxDesk.Leave."+app.arguments().value(2).toStdWString()).c_str());
    if (!event) {
        qCCritical(lcAccess).noquote()<<"The service's leave event is missing:"<<Log::systemError(GetLastError());
        return Log::finish(2);
    }
    QSslSocket::setActiveBackend("openssl");
    if (QSslSocket::activeBackend()!="openssl") {
        qCCritical(lcAccess).noquote()<<"The Qt OpenSSL plugin is missing. TLS backends found:"<<QSslSocket::availableBackends().join(", ");
        return Log::finish(2);
    }
    // A computer under management accepts only people signed in to its team.
    const auto kept=Unattended::store();
    bool onlyWorkspace=false;
    HKEY policy=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Policies\\FluxDesk",0,KEY_QUERY_VALUE|KEY_WOW64_64KEY,&policy)==ERROR_SUCCESS) {
        const bool managed=RegQueryValueExW(policy,L"WorkspaceOrigin",nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS;
        RegCloseKey(policy);
        onlyWorkspace=managed;
        if (managed && (!kept || kept->teamKey.isEmpty())) {
            qCInfo(lcAccess)<<"A workspace manages this computer, so access before sign-in stays off.";
            return Log::finish(3);
        }
    }
    Log::environment();
#ifndef FLUX_LITE
    av_log_set_level(AV_LOG_ERROR);
#endif
    followInputDesktop([]{(void)QtConcurrent::run([]{
        if (const auto answer=Unattended::request("attention");answer!="ok")
            qCWarning(lcAccess).noquote()<<"The service did not send Ctrl+Alt+Del:"<<answerText(answer);
    });});
    // A resolution a visit changed comes back if this process ended first.
    if (!ModeRecord::entries().isEmpty()) if (auto modes=resolutions()) ModeRecord::restore(*modes,displays());
    Agent agent(event,app.arguments().value(3)=="other");
    agent.onlyWorkspace=onlyWorkspace;
    QTimer::singleShot(0,&agent,&Agent::listen);
    const int code=app.exec();
    CloseHandle(event);
    return Log::finish(code);
}
}
