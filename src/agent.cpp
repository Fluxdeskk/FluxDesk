#include "agent.h"
#include "log.h"
#include "../packaging/servicelink.h"
#include <QCoreApplication>
#include <QFutureWatcher>
#include <QLocalServer>
#include <QSslSocket>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QWinEventNotifier>
#include <QtConcurrentRun>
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
Agent::Agent(void *leaveEvent):calling(new QTimer(this)),reload(new QTimer(this)) {
    auto *go=new QWinEventNotifier(leaveEvent,this);
    connect(go,&QWinEventNotifier::activated,this,[this,go]{go->setEnabled(false);leave();});
    calling->setInterval(2000);
    connect(calling,&QTimer::timeout,this,&Agent::callCompanion);
    // Access can end at any time. Windows tells us when the settings change.
    HKEY key=nullptr;
    changed=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if (const auto opened=RegOpenKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,KEY_NOTIFY|KEY_WOW64_64KEY,&key);opened==ERROR_SUCCESS) watched=key;
    else qCWarning(lcAccess).noquote()<<"Could not watch the service's store, so changes to access apply after a visit:"<<Log::systemError(opened);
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
    closeListeners();
    if (link) {
        link->disconnect(this);
        QMetaObject::invokeMethod(link,[l=link]{l->leave();l->deleteLater();},Qt::QueuedConnection);
    }
    for (auto *thread:findChildren<QThread *>(QString(),Qt::FindDirectChildrenOnly)) thread->wait();
    if (watched) RegCloseKey(HKEY(watched));
    CloseHandle(changed);
}
void Agent::startTransport(Link *l) {
    auto *io=new QThread(this);io->setObjectName("Session transport");
    l->moveToThread(io);
    connect(l,&QObject::destroyed,io,&QThread::quit,Qt::DirectConnection);
    connect(io,&QThread::finished,io,&QObject::deleteLater);
    io->start(QThread::HighestPriority);
}
void Agent::closeListeners() {
    for (auto &item:listeners) if (auto *l=std::exchange(item,nullptr)) {
        l->disconnect(this);
        QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();},Qt::QueuedConnection);
    }
}
void Agent::listen() {
    if (link || leaving) return;
    auto store=Unattended::store();
    if (!store || store->devices.isEmpty()) {
        qCInfo(lcAccess)<<(store?"No device is allowed before sign-in anymore, so the agent ends.":
                                 "Access before sign-in is off or its store can't be read, so the agent ends.");
        return QCoreApplication::quit();
    }
    settings=store->settings;
    if (!store->relayUrl.isEmpty()) qputenv("FLUXDESK_RELAY_URL",store->relayUrl.toUtf8());
    for (int index=0;index<2;++index) {
        if (listeners[index]) continue;
        const bool local=index==0;
        auto secret=local?store->local:store->internet;
        const auto port=Saved::port(Saved::publicKey(secret));
        QByteArray keys;
        for (const auto &d:store->devices) if (d.local==local) keys+=d.key;
        if (!keys.isEmpty() && !port)
            qCWarning(lcAccess)<<"Saved access over the"<<(local?"local network":"internet")<<"is unavailable: the store has no usable host key for it.";
        if (keys.isEmpty() || !port) continue;
        auto participant=std::make_shared<SharedInput>();
        auto *l=new Link(&capture,{},participant->participant());
        listeners[index]=l;
        startTransport(l);
        connect(l,&Link::finished,this,[this,l,index](QString error){
            if (link==l) return finished(error);
            if (listeners[index]!=l) return;
            listeners[index]=nullptr;
            l->deleteLater();
            if (!error.isEmpty()) qCWarning(lcAccess).noquote()<<"Saved access over the"<<(index==0?"local network":"internet")
                                                              <<"is unavailable. Listening again in 5 s:"<<error;
            QTimer::singleShot(error.isEmpty()?0:5000,this,&Agent::listen);
        });
        connect(l,&Link::returning,this,[this,l,index,participant,local](QByteArray peer){
            if (listeners[index]!=l) return;
            // Look again. Access may have ended since this connection began.
            const auto now=Unattended::store();
            std::optional<Saved::Device> device;
            if (now && !link && !leaving) for (const auto &d:now->devices) if (d.key==peer && d.local==local) device=d;
            if (!device) {
                if (now && !link && !leaving) qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because it is no longer allowed.";
                QMetaObject::invokeMethod(l,[l]{l->stop();});return;
            }
            settings=now->settings;
            listeners[index]=nullptr;
            begin(l,participant,*device);
        });
        QMetaObject::invokeMethod(l,[l,port,secret,keys,relays=local?RelayAccess::Disabled:settings.relays]() mutable {
            l->openSaved(port,std::move(secret),keys,relays);
        });
    }
}
void Agent::begin(Link *l,std::shared_ptr<SharedInput> participant,const Saved::Device &device) {
    closeListeners();
    link=l;input=std::move(participant);visitor=device;visit={};connected=signingOut=extended=false;tools=-1;pads=0;route.clear();
    qCInfo(lcAccess).noquote()<<"Visit from"<<device.name<<"("+Log::fingerprint(device.key)+")"<<(device.control?"with control":"view only")
                              <<(device.local?"over the local network.":"over the internet.");
    companionTrouble({});
    connect(l,&Link::started,this,[this](const Config &cfg,bool){live(cfg);});
    connect(l,&Link::route,this,[this](const QString &path){
        route=path;
        if (companion) companion->send(Courier::Route,path.toUtf8());
    });
    QMetaObject::invokeMethod(l,[l]{
        l->enableVirtualScreen(&createVirtualScreen);
        l->holdTools(true); // Until a companion can deal with files.
    });
    // Whoever controls the whole desktop may extend it.
    connect(l,&Link::virtualScreenRequested,this,[this,l]{
        QMetaObject::invokeMethod(l,[l,yes=visit.control]{l->answerVirtualScreen(yes);});
    });
    const auto shown=[this](int id,const Display &screen){
        if (id==visit.screens.size()) visit.screens.append(screen);
        else if (id>=0 && id<visit.screens.size()) visit.screens[id]=screen;
        if (companion) companion->send(Courier::ScreenAdded,packScreen(id,screen));
    };
    connect(l,&Link::displayAdded,this,shown);
    connect(l,&Link::displayMoved,this,shown); // Somewhere else on the desktop.
    connect(l,&Link::displayRemoved,this,[this](int id){
        if (id>=0 && id<visit.screens.size()) visit.screens[id].removed=true;
        if (companion) companion->send(Courier::ScreenRemoved,QByteArray(1,char(id)));
    });
    connect(l,&Link::controlRevoked,this,[this]{
        visit.control=visit.gamepads=visit.privacy=false;
        if (companion) companion->send(Courier::ControlRevoked);
    });
    connect(l,&Link::extendedTools,this,[this]{
        extended=true;
        if (companion) companion->send(Courier::ExtendedTools);
    });
    connect(l,&Link::toolsChanged,this,[this](int mask){
        tools=mask;
        if (companion) companion->send(Courier::ToolsChanged,QByteArray(1,char(mask)));
    });
    connect(l,&Link::toolReceived,this,[this,l](const QByteArray &message){
        if (companion) companion->send(Courier::ToolReceived,message);
        else QMetaObject::invokeMethod(l,&Link::toolConsumed); // Nobody is signed in anymore.
    });
    connect(l,&Link::padsChanged,this,[this](int count){
        pads=count;
        if (companion) companion->send(Courier::PadCount,QByteArray(1,char(count)));
    });
    const auto screens=usable();
    if (!screens.isEmpty()) return accept(screens);
    // There is no monitor, or its lid is closed. The viewer waits a minute.
    qCInfo(lcAccess)<<"No display is on, so the visit gets a virtual screen.";
    cancelled=std::make_shared<std::atomic_bool>(false);
    auto *work=new QFutureWatcher<VirtualScreen>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,l]{
        work->deleteLater();
        auto screen=work->result();
        if (link!=l) return;
        if (!screen.lease) {
            qCWarning(lcAccess).noquote()<<"No display for the visit from"<<visitor.name+":"<<screen.error;
            QMetaObject::invokeMethod(l,[l]{l->stop();});
            return;
        }
        onlyScreen=std::move(screen.lease);
        accept({screen.display});
    });
    work->setFuture(QtConcurrent::run([stop=cancelled]{return createVirtualScreen(stop);}));
}
void Agent::accept(QVector<Display> screens) {
    Config cfg;
    cfg.screens=std::move(screens);
    cfg.mode=settings.mode;cfg.fps=settings.fps;cfg.mbps=settings.mbps;cfg.resolution=settings.resolution;
#ifdef FLUX_LITE
    if (cfg.mode<Mode::Exact) cfg.mode=Mode::Weave;
#endif
    cfg.relays=visitor.local?RelayAccess::Disabled:settings.relays;
    cfg.control=visitor.control;cfg.gamepads=visitor.gamepads;cfg.privacy=visitor.privacy;
    cfg.options.tools=(visitor.files?Files:0)|Clipboard; // The window after sign-in shares the clipboard.
    cfg.options.durationSeconds=visitor.duration;cfg.options.idleSeconds=visitor.idle;
    cfg.options.watermark=visitor.watermark;
    cfg.unattended=true;
    QMetaObject::invokeMethod(link,[l=link,cfg]{l->acceptSaved(cfg);});
}
void Agent::live(const Config &cfg) {
    visit=cfg;connected=true;
    // The sign-in screen turns the displays off after a minute, and then
    // there is no picture. Moving the pointer turns them on.
    SetThreadExecutionState(ES_CONTINUOUS|ES_SYSTEM_REQUIRED|ES_DISPLAY_REQUIRED);
    for (int step:{1,-1}) inject(cfg.screens.first(),Input::moveBy({step,0}));
    if (cfg.gamepads) offerGamepads();
    if (cfg.privacy) QMetaObject::invokeMethod(link,[l=link,who=visitor.name]{
        l->enablePrivacy([who](std::function<void(Cover::Event)> tell){return coverDisplays(who,std::move(tell));});
    });
    // Nobody may be here to answer, so only what the owner allowed in advance.
    QMetaObject::invokeMethod(link,[l=link,modes=visitor.displayChanges,power=visitor.powerControls]{
        if (modes) l->enableDisplayModes(resolutions(),true);
        if (power) l->enablePower(powerControl(),true);
        l->enableArranging(arranger());
    });
    callCompanion();calling->start();
}
void Agent::finished(const QString &error) {
    calling->stop();
    if (cancelled) cancelled->store(true);
    if (companion) {auto *c=std::exchange(companion,nullptr);c->disconnect(this);c->close();c->deleteLater();}
    delete std::exchange(door,nullptr);
    companionId=0;connected=false;
    SetThreadExecutionState(ES_CONTINUOUS);
    std::exchange(link,nullptr)->deleteLater();
    input.reset();onlyScreen.reset();
    qCInfo(lcAccess).noquote()<<"Visit from"<<visitor.name<<"ended"+(error.isEmpty()?QString("."):": "+error);
    if (leaving) return QCoreApplication::quit();
    QTimer::singleShot(0,this,&Agent::listen);
}
void Agent::leave() {
    if (std::exchange(leaving,true)) return;
    qCInfo(lcAccess)<<"The service asked the agent to leave, as Windows shuts down or someone else signs in.";
    closeListeners();
    if (!link) return QCoreApplication::quit();
    QMetaObject::invokeMethod(link,&Link::leave);
    QTimer::singleShot(3000,this,&QCoreApplication::quit);
}
void Agent::storeChanged() {
    if (link || leaving) return; // Read again after this visit.
    closeListeners();
    listen();
}
void Agent::offerGamepads() {
    auto cancel=std::make_shared<std::atomic_bool>(false);
    auto *work=new QFutureWatcher<PadBus>(this);
    connect(link,&Link::finished,work,[cancel]{cancel->store(true);});
    connect(work,&QFutureWatcherBase::finished,this,[this,work,l=link]{
        work->deleteLater();
        const auto bus=work->result();
        if (link!=l) return;
        if (!bus.ready) {qCWarning(lcAccess).noquote()<<"Gamepads are unavailable for this visit:"<<bus.error;return;}
        QMetaObject::invokeMethod(l,[l,lease=bus.lease]{
            l->enableGamepads([lease](VirtualPads::Rumble rumble){return createVirtualPads(std::move(rumble));});
        });
    });
    work->setFuture(QtConcurrent::run([cancel]{return openPadBus(false,cancel);}));
}
// People here should see that someone is connected and be able to end it. That
// takes a window in the desktop of whoever is signed in.
void Agent::callCompanion() {
    if (!connected || companion || asking || signingOut || leaving) return;
    if (door && micros()<companionId) return;
    if (door && door->isListening()) companionTrouble("The companion window did not connect within 20 s.");
    delete std::exchange(door,nullptr);
    const auto name=QUuid::createUuid().toString(QUuid::Id128);
    door=new QLocalServer(this);
    door->setSocketOptions(QLocalServer::WorldAccessOption);
    if (!door->listen("FluxDesk.Visit."+name)) return companionTrouble("Could not open the pipe for the companion window: "+door->errorString());
    asking=true;
    auto *work=new QFutureWatcher<QByteArray>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,l=link,at=door]{
        work->deleteLater();asking=false;
        const auto answer=work->result();
        if (link!=l || door!=at || !connected) return;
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
void Agent::greet() {
    connect(companion,&Courier::received,this,&Agent::fromCompanion);
    connect(companion,&Courier::closed,this,[this]{
        std::exchange(companion,nullptr)->deleteLater();
        if (link) qCInfo(lcAccess)<<(signingOut?"The companion window closed as the person signs out. The visit goes on.":
                                                "The companion window closed, so the visit ends.");
        // Closing that window ends the visit. Signing out does not, because
        // the sign-in screen comes next.
        if (!signingOut && link) QMetaObject::invokeMethod(link,[l=link]{l->stop();});
    });
    VisitInfo info{visitor.key,visitor.name,route,visitor.local,visit};
    companion->send(Courier::Started,info.pack());
    if (pads) companion->send(Courier::PadCount,QByteArray(1,char(pads)));
    if (extended) companion->send(Courier::ExtendedTools);
    if (tools>=0) companion->send(Courier::ToolsChanged,QByteArray(1,char(tools)));
    QMetaObject::invokeMethod(link,[l=link]{l->holdTools(false);});
}
void Agent::fromCompanion(int kind,const QByteArray &body) {
    if (!link) return;
    switch (kind) {
    case Courier::SendTool: QMetaObject::invokeMethod(link,[l=link,body]{l->sendTool(body);});break;
    case Courier::ToolConsumed: QMetaObject::invokeMethod(link,&Link::toolConsumed);break;
    case Courier::RevokeTools: QMetaObject::invokeMethod(link,&Link::revokeTools);break;
    case Courier::ViewOnly:
        qCInfo(lcAccess)<<"The person here switched the visit to view only.";
        QMetaObject::invokeMethod(link,&Link::revokeControl);break;
    case Courier::Stop:
        qCInfo(lcAccess)<<"The person here stopped the visit.";
        QMetaObject::invokeMethod(link,[l=link]{l->stop();});break;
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
    HKEY policy=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Policies\\FluxDesk",0,KEY_QUERY_VALUE|KEY_WOW64_64KEY,&policy)==ERROR_SUCCESS) {
        const bool managed=RegQueryValueExW(policy,L"WorkspaceOrigin",nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS;
        RegCloseKey(policy);
        if (managed) {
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
    Agent agent(event);
    QTimer::singleShot(0,&agent,&Agent::listen);
    const int code=app.exec();
    CloseHandle(event);
    return Log::finish(code);
}
}
