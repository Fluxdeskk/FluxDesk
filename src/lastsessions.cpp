#include "home.h"
#include "participants.h"
#include "language.h"
#include "log.h"
#include "managed.h"
#include "startup.h"
#include "tabwindow.h"
#include "teamvisit.h"
#include "viewer.h"
#include "viewingsession.h"
#include "virtualscreen.h"
#include <QApplication>
#include <QDialog>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QStackedWidget>
#include <QThreadPool>
#include <QtConcurrentRun>

// The sessions that are open are written down all the time, and open again when
// FluxDesk starts: after a restart, a power cut or an update, with their
// windows, displays and virtual screens. It works with the lid closed and the
// monitor off as well. Until a computer answers, this one can be used and
// reached as usual.
namespace flux {
namespace {
constexpr auto openKey="openSessions";
QJsonObject write(const WindowPlace &p) {
    QJsonObject o{{"x",p.area.x()},{"y",p.area.y()},{"w",p.area.width()},{"h",p.area.height()},{"shown",p.shown},{"full",p.full},{"max",p.maximized},
            {"extra",p.extra},{"pw",p.pixels.width()},{"ph",p.pixels.height()}};
    if (p.tab>=0) {o["tab"]=p.tab;o["front"]=p.front;}
    return o;
}
WindowPlace read(const QJsonObject &o) {
    return {{o["x"].toInt(),o["y"].toInt(),qBound(160,o["w"].toInt(),20000),qBound(120,o["h"].toInt(),20000)},o["shown"].toBool(true),o["full"].toBool(),
            o["max"].toBool(),o["extra"].toBool(),{o["pw"].toInt(),o["ph"].toInt()},qBound(-1,o["tab"].toInt(-1),100000),o["front"].toBool()};
}
}
bool Home::reopens() {return QSettings().value("reopenSessions",true).toBool();}
void Home::setReopens(bool on) {
    QSettings().setValue("reopenSessions",on);
    if (!on) {
        waiting.clear();QSettings().remove(openKey);
        if (notice->text()==waitingText) showWaiting();
    }
    else keepSessions();
}
void Home::watchSessions() {
    keeping=new QTimer(this);
    connect(keeping,&QTimer::timeout,this,&Home::keepSessions);
    keeping->start(3000);
    // The system closes one window after the other when it goes off, just as a
    // person would. What is open at that moment is what opens again.
    connect(qApp,&QGuiApplication::commitDataRequest,this,[this]{beforeQuit();farewell();},Qt::DirectConnection);
    connect(qApp,&QCoreApplication::aboutToQuit,this,[this]{going=true;});
    qApp->installEventFilter(this);
    rejoining=new QTimer(this);rejoining->setSingleShot(true);
    connect(rejoining,&QTimer::timeout,this,&Home::rejoin);
    connect(qApp,&QGuiApplication::screenAdded,this,[this]{
        // Once Qt knows where the new monitor lies.
        QTimer::singleShot(600,this,[this]{
            for (auto *client:sessions) for (auto *w:client->windows()) w->lookForMonitor();
            // Its computers may all be away at the moment.
            if (auto *tabs=TabWindow::here()) tabs->lookForMonitor();
        });
    });
}
void Home::beforeQuit() {
    if (going) return;
    keepSessions();going=true;
    TabWindow::quits();
    // Something may still object to it, or the person changes their mind.
    QTimer::singleShot(10000,this,[this]{going=false;});
}
// The computer restarts, or someone signs out. Whoever can open the session
// again by themselves waits for that instead of taking the end for final.
void Home::farewell() {
#ifdef Q_OS_MACOS
    if (!Startup::systemQuits()) return; // Someone chose Quit here.
#endif
    if (link && hosting && sharing && comesBack()) QMetaObject::invokeMethod(link,&Link::leave);
    if (participants) participants->leave();
}
void Home::keepSessions() {
    settleTabs();
    if (going || !reopens()) return;
    QJsonArray list;
    const auto add=[&](const QByteArray &key,const QList<WindowPlace> &windows,bool privacy){
        QJsonArray places;
        for (const auto &w:windows) places.append(write(w));
        list.append(QJsonObject{{"key",QString::fromLatin1(key.toBase64())},{"privacy",privacy},{"windows",places}});
    };
    // Computers of the workspace, which leads there again once this app is signed in to it.
    const auto addTeam=[&](int computer,bool control,const QString &name,const QList<WindowPlace> &windows,const QString &origin){
        QJsonArray places;
        for (const auto &w:windows) places.append(write(w));
        list.append(QJsonObject{{"team",computer},{"control",control},{"name",name},{"windows",places},{"origin",origin}});
    };
    for (const auto *client:std::as_const(sessions)) if (!client->ending()) {
        if (client->teamComputer) addTeam(client->teamComputer,client->teamControl,client->teamName,client->places(),team->origin().toString());
        else if (!client->computer.isEmpty()) add(client->computer,client->places(),client->privacyWanted);
    }
    if (comeback && comeback->team) addTeam(comeback->team,comeback->teamControl,comeback->device.name,comeback->windows,team->origin().toString());
    else if (comeback && comeback->resume.secret.isEmpty()) add(comeback->device.key,comeback->windows,comeback->privacy);
    for (const auto &w:std::as_const(teamWaiting)) addTeam(w.team,w.teamControl,w.device.name,w.windows,w.origin);
    for (const auto &w:std::as_const(waiting)) add(w.device.key,w.windows,w.privacy);
    const auto text=QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact));
    QSettings settings;
    if (settings.value(openKey).toString()==text) return;
    if (list.isEmpty()) settings.remove(openKey);
    else settings.setValue(openKey,text);
    settings.sync(); // The power may be gone the next moment.
}
// Whoever was signed in to the workspace when the app ended is so again after
// the start. Later, if there is no network yet.
void Home::resumeTeam() {
    if (team->signedIn()) return;
    const QSettings prefs;
    const QUrl origin(team->managed()?team->managedOrigin():prefs.value("teamOrigin").toString(),QUrl::StrictMode);
    if ((!team->managed() && !prefs.value("teamOpen").toBool()) || !Team::remembered(origin)) return teamWaiting.clear();
    const auto later=[this]{QTimer::singleShot(10000,this,&Home::resumeTeam);};
    if (busy() || workspaceDialog || !sessions.isEmpty()) return later();
    team->resume(origin,[this,origin,later](QJsonObject,QString error){
        if (error.isEmpty()) QTimer::singleShot(0,this,&Home::nextTeamSession);
        else if (Team::remembered(origin)) later();
        else {teamWaiting.clear();QSettings().remove("teamOpen");showNotice(error);}
    });
}
// One after the other, as each takes this window until it is open.
void Home::nextTeamSession() {
    teamWaiting.removeIf([this](const Comeback &c){return c.origin!=team->origin().toString();});
    if (teamWaiting.isEmpty()) return;
    const auto rules=team->directory()["features"].toObject()["unattended"].toObject();
    // With an authenticator, someone has to be here each time.
    if (!reopens() || rules["mfa"].toBool() || team->directory()["stepUp"].toBool()) return teamWaiting.clear();
    if (busy() || workspaceDialog || QApplication::activeModalWidget() || QApplication::screens().isEmpty()) return void(QTimer::singleShot(3000,this,&Home::nextTeamSession));
    comeback=teamWaiting.takeFirst();
    comeback->until=micros()+3*60*1000000ll;
    qCInfo(lcSession)<<"Opens a session with a computer of the workspace again that was open when FluxDesk ended.";
    showReturn();
}
void Home::reopenSessions() {
    if (reopens()) for (const auto &entry:QJsonDocument::fromJson(QSettings().value(openKey).toString().toUtf8()).array()) {
        const auto o=entry.toObject();
        if (o["team"].toInt()<=0 || teamWaiting.size()>=8) continue;
        Comeback next;
        next.team=o["team"].toInt();next.teamControl=o["control"].toBool();next.device.name=o["name"].toString().left(80);next.announced=true;next.origin=o["origin"].toString();
        for (const auto &w:o["windows"].toArray()) next.windows.append(read(w.toObject()));
        teamWaiting.append(std::move(next));
    }
    resumeTeam();
    if (!reopens() || team->signedIn() || team->managed() || Managed::denied("savedAccess")) return;
    const auto list=QJsonDocument::fromJson(QSettings().value(openKey).toString().toUtf8()).array();
    const auto known=Saved::devices(false);
    for (const auto &entry:list) {
        const auto o=entry.toObject();
        if (o.contains("team")) continue;
        const auto key=QByteArray::fromBase64(o["key"].toString().toLatin1());
        QList<WindowPlace> windows;
        for (const auto &w:o["windows"].toArray()) windows.append(read(w.toObject()));
        if (comeback && comeback->device.key==key) {
            // The one that was open during an update is on its way already.
            comeback->windows=windows;comeback->privacy=o["privacy"].toBool();
            continue;
        }
        const auto device=std::find_if(known.begin(),known.end(),[&](const Saved::Device &d){return d.key==key;});
        if (device==known.end() || waiting.size()>=8) continue;
        Comeback next;
        next.device=*device;next.windows=windows;next.privacy=o["privacy"].toBool();next.quiet=true;
        waiting.append(std::move(next));
    }
    if (waiting.isEmpty()) return;
    qCInfo(lcSession)<<"Opening"<<waiting.size()<<"sessions again that were open when FluxDesk ended.";
    asked.start();
    showWaiting();
    rejoin();
}
// For as long as any of them is still to come, and nothing else is to say.
void Home::showWaiting() {
    if (waiting.isEmpty()) {waitingText.clear();return showNotice({});}
    QStringList names;
    for (const auto &w:std::as_const(waiting)) names<<Saved::nameOf(w.device);
    names.sort(Qt::CaseInsensitive); // They take turns.
    waitingText=tr("Opens again as soon as it answers: %1").arg(names.join(", "));
    showNotice(waitingText,true);
    offerRemedy(tr("Do not open"),[this]{waiting.clear();keepSessions();showWaiting();});
}
// Asks one computer after the other whether it would accept, which disturbs
// nobody there. This one stays ready for its own visitors meanwhile.
void Home::rejoin() {
    const auto known=Saved::devices(false);
    const auto left=waiting.removeIf([&](const Comeback &c){
        const auto same=[&](const QByteArray &key){return key==c.device.key;};
        // Opened by hand, or removed from the list.
        return std::any_of(sessions.begin(),sessions.end(),[&](const ViewingSession *s){return same(s->computer);}) ||
            std::none_of(known.begin(),known.end(),[&](const Saved::Device &d){return same(d.key);});
    });
    if (left) {
        keepSessions();
        if (notice->text()==waitingText) showWaiting();
    }
    if (waiting.isEmpty() || team->signedIn() || team->managed()) return;
    // Often at first, as the network may need a moment after the start. Never
    // in step with a computer that waits for this one in the same way.
    const auto later=[this]{
        const int pause=asked.elapsed()<90000?2000:asked.elapsed()<900000?6000:20000;
        rejoining->start(pause+QRandomGenerator::global()->bounded(pause/2));
    };
    const auto now=micros();
    const auto next=std::find_if(waiting.begin(),waiting.end(),[&](const Comeback &c){return c.notBefore<=now;});
    // Not while someone uses this window or is being let in, or without a
    // monitor to show it on.
    const auto inUse=[this]{
        return busy() || admitting || QApplication::activeModalWidget() || (field->hasFocus() && !field->text().isEmpty()) ||
            (isActiveWindow() && pages->currentIndex()!=0);
    };
    if (next==waiting.end() || inUse() || QApplication::screens().isEmpty()) return later();
    const auto device=next->device;
    waiting.move(next-waiting.begin(),waiting.size()-1);
    auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
    auto *work=new QFutureWatcher<Link::Answer>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,device,later,inUse]{
        work->deleteLater();
        const auto it=std::find_if(waiting.begin(),waiting.end(),[&](const Comeback &c){return c.device.key==device.key;});
        if (it==waiting.end()) return later();
        if (work->result()==Link::Answer::Revoked) {
            waiting.erase(it);keepSessions();
            showNotice(tr("%1 no longer allows this computer. Ask for a new code.").arg(Saved::nameOf(device)));
            return later();
        }
        if (work->result()!=Link::Answer::Ready || inUse()) return later();
        comeback=waiting.takeAt(it-waiting.begin());
        comeback->until=micros()+15*60*1000000ll;
        reconnect(device);
        if (!link) {waiting.append(std::move(*comeback));comeback.reset();}
        later();
    });
    work->setFuture(QtConcurrent::run([secret,peer=device.key+device.routes,place=device.place,relays=device.local?RelayAccess::Disabled:relayAccess()]{
        const std::atomic<quint8> go{0};
        return Link::askSaved(secret,peer,relays,go,place);
    }));
}
// It answered and then could not be opened after all, such as while a question
// is open there. Each time it waits longer, and in the end it says why.
bool Home::waitOn(const QString &reason) {
    if (!comeback || !comeback->quiet) return false;
    auto next=std::move(*comeback);comeback.reset();
    const auto name=Saved::nameOf(next.device);
    if (++next.refusals<8) {
        const int pause=qMin(300000,4000<<next.refusals);
        next.notBefore=micros()+(pause+QRandomGenerator::global()->bounded(pause/2))*1000ll;
        waiting.append(std::move(next));
    } else {
        qCWarning(lcSession).noquote()<<"Not opening saved computer"<<Log::fingerprint(next.device.key)<<"again, as it turned this one away eight times.";
        const auto text=tr("Could not connect to %1").arg(name);
        QTimer::singleShot(0,this,[this,text=reason.isEmpty()?text:text+QString::fromUtf8(" · ")+reason]{showNotice(text);});
    }
    rejoining->start(4000);
    return true;
}
// The computer of the person who connects has no display that this device was
// allowed to see. With control it gets what there is, or else a virtual screen.
void Home::admitWithoutDisplays(const Saved::Device &device,std::shared_ptr<std::atomic_bool> left,
                                std::function<bool(Config)> admit,std::function<void()> refuse) {
    qCInfo(lcAccess)<<"No display is on, so a virtual screen takes its place if none wakes up.";
    ++admitting;
    auto *work=new QFutureWatcher<VirtualScreen>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,device,admit=std::move(admit),refuse=std::move(refuse)]{
        work->deleteLater();--admitting;
        auto screen=work->result();
        Config cfg;
        const auto present=screen.lease?QVector<Display>{screen.display}:displays();
        if (!device.restore(cfg,present) && !device.settle(cfg,present)) {
            qCWarning(lcAccess).noquote()<<"No display for the visit:"<<screen.error;
            return refuse();
        }
        // It goes away with the visit, see releaseScreen(), or right now.
        if (admit(cfg)) onlyScreen=std::move(screen.lease);
    });
    work->setFuture(QtConcurrent::run([left]{
        wakeDisplays();
        for (int i=0;i<25 && !*left;++i) {
            if (!displays().isEmpty()) return VirtualScreen{};
            QThread::msleep(100);
        }
        return createVirtualScreen(left);
    }));
}
// The windows on it go to the display that is on by then, which takes a moment.
void Home::releaseScreen() {
    if (onlyScreen) QThreadPool::globalInstance()->start([lease=std::exchange(onlyScreen,{})]{});
}
}
