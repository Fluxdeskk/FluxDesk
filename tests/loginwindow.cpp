// Access before sign-in on macOS and Linux (src/loginwindow.h), without root and
// without a sign-in screen: the request and store formats, the ownership and
// permission checks on every file the agent reads, the rule that a device
// needs both the administrator's store and the person's own list, and real
// saved-access visits to the agent with generated displays. The person takes
// a device away during a visit, gives it back, and removes access. With a
// Python interpreter and team/service.py as arguments, also people of a workspace.
//
// Needs a private IPv4 adapter, like the other saved-access tests. Exit 77 without.
#include "knock.h"
#include "loginwindow.h"
#include "teamunattended.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QProcess>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

using namespace flux;
namespace {
int failures=0;
void check(bool ok,const char *what) {
    if (!ok) {std::fprintf(stderr,"FAIL: %s\n",what);++failures;}
}
QByteArray random32() {
    QByteArray value(32,0);
    for (auto &c:value) c=char(QRandomGenerator::system()->generate());
    return value;
}
bool until(int ms,const std::function<bool()> &done) {
    QElapsedTimer t;t.start();
    while (!done() && t.elapsed()<ms) QCoreApplication::processEvents(QEventLoop::AllEvents,20);
    return done();
}
mode_t modeOf(const QString &path) {
    struct stat st{};
    return ::lstat(QFile::encodeName(path).constData(),&st)?0:st.st_mode&07777;
}
void writeAllowed(const QString &home,const QList<Saved::Device> &devices) {
    QJsonArray list;
    for (const auto &d:devices) {
        QJsonObject one{{"key",QString::fromLatin1(d.key.toHex())},{"flags",int(LoginWindow::flags(d))}};
        if (d.until) one.insert("until",d.until);
        list.append(one);
    }
    const auto path=LoginWindow::allowedPath(home);
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly|QIODevice::Truncate)) throw std::runtime_error("allowed list");
    f.write(QJsonDocument(QJsonObject{{"devices",list}}).toJson(QJsonDocument::Compact));
    f.close();
    f.setPermissions(QFile::ReadOwner|QFile::WriteOwner);
}

struct Pattern final : Capture {
    QImage frame{640,360,QImage::Format_RGB32};
    Pattern() {
        for (int y=0;y<frame.height();++y) for (int x=0;x<frame.width();++x) frame.setPixel(x,y,qRgb(x&255,y&255,(x*y)&255));
    }
    bool acquire(int) override {return true;}
    QImage pixels() override {return frame;}
    void release() override {}
};
struct Visit {
    Link link;
    bool live=false,ended=false,control=false;
    int frames=0;
    QString why;
    Visit(const QByteArray &secret,const QByteArray &host) {
        QObject::connect(&link,&Link::started,&link,[this](const Config &c,bool){live=true;control=c.control;});
        QObject::connect(&link,&Link::finished,&link,[this](const QString &reason){ended=true;why=reason;});
        QObject::connect(&link,&Link::frame,&link,[this](int id,const Picture &p){
            if (p.image().size()==QSize(640,360)) ++frames;
            link.presented(id,p.sequence);
        });
        link.openSaved(0,secret,host,RelayAccess::Disabled);
    }
    ~Visit() {link.stop();}
};
// People of a workspace, for which this computer answers with its own key.
void people(const QString &python,const QString &service,const QString &database,const QString &home,const LoginWindow::Places &places,
            LoginWindow::Store store,LoginWindow::Agent &agent) {
    QProcess server;
    const QStringList run{"-B",service,"--db",database};
    server.start(python,run+QStringList{"--init","Studio","--owner","Sam"});
    if (!server.waitForFinished(8000) || server.exitCode()) return check(false,"a workspace");
    const auto master=server.readAllStandardOutput().trimmed();
    server.start(python,run+QStringList{"--port","0"});
    if (!server.waitForReadyRead(8000)) return check(false,"the workspace starts");
    const QUrl url("http://127.0.0.1:"+QString::fromUtf8(server.readLine()).trimmed().section(':',-1));
    QObject keep;
    const auto ask=[](Team &team,const QString &action,const QJsonObject &body={}) {
        QJsonObject result;bool ready=false;
        team.call(action,body,&team,[&](QJsonObject data,QString error){
            result=data;ready=true;
            if (!error.isEmpty()) std::fprintf(stderr,"%s: %s\n",qPrintable(action),qPrintable(error));
        });
        until(8000,[&]{return ready;});
        return result;
    };
    const auto enter=[&](Team &team,const QByteArray &key) {
        team.signIn(url,key,[](QJsonObject,QString){});
        check(until(8000,[&]{return team.signedIn();}),"signed in");
    };
    Team owner(&keep),desk(&keep),elsewhere(&keep);
    enter(owner,master);
    const auto key=ask(owner,"issue",{{"name","Hana"},{"role","member"},{"team","Desk"},{"days",30}})["key"].toString().toLatin1();
    auto rules=owner.rules();rules["allow"]=511;rules["lan"]=true;
    ask(owner,"policy",rules);ask(owner,"unattended-policy",{{"enabled",true},{"mfa",false}});
    enter(desk,key);
    UnattendedConsent list;
    list.name="Hana Mac";list.own=list.control=list.files=true;list.owner=ask(desk,"directory")["me"].toInt();
    TeamUnattended consent(&desk);
    bool told=false;
    QObject::connect(&consent,&TeamUnattended::enrolled,&keep,[&](bool on){told|=on;});
    consent.allow(list,{});
    if (!until(8000,[&]{return told;})) return check(false,"this computer has a key of its own");
    const auto computer=TeamUnattended::enrollment();
    // The person signs out here. What the administrator's step gets has all that it takes.
    desk.signOut();
    const auto asked=LoginWindow::parse(LoginWindow::request({},{}),false);
    check(computer && asked && asked->devices.isEmpty() && asked->teamKey==computer->key && asked->teamInfo==computer->pack(),"the request for a computer without allowed devices");
    const auto say=[&](const QByteArray &mark) {
        QFile file(LoginWindow::allowedPath(home));
        check(file.open(QIODevice::WriteOnly|QIODevice::Truncate) && file.write("{\"devices\":[],\"team\":\""+mark+"\"}")>0,"the person's list");
        file.close();file.setPermissions(QFile::ReadOwner|QFile::WriteOwner);
    };
    store.devices.clear();store.entrance={};store.teamKey=computer->key;store.teamInfo=computer->pack();
    say(computer->mark());
    check(LoginWindow::install(store,places,"/opt/FluxDesk",getuid()),"set up for a workspace");
    const auto kept=LoginWindow::load(places,getuid());
    check(kept && LoginWindow::teamHolds(*kept) && !LoginWindow::entranceHolds(*kept),"the workspace is there");
    enter(elsewhere,key);
    QJsonObject row;
    const bool online=until(15000,[&]{
        until(500,[]{return false;});
        const auto found=ask(elsewhere,"directory")["features"].toObject()["unattended"].toObject()["computers"].toArray();
        row=found.isEmpty()?QJsonObject():found[0].toObject();
        return row["online"].toBool();
    });
    if (!online) return check(false,"the sign-in screen answers the workspace");
    QString invitation,trouble;
    TeamUnattended::visit(&elsewhere,row["id"].toInt(),true,{},&keep,[&](QString link,QString error){invitation=link;trouble=error;});
    until(20000,[&]{return !invitation.isEmpty() || !trouble.isEmpty();});
    if (invitation.isEmpty()) {std::fprintf(stderr,"%s\n",qPrintable(trouble));return check(false,"it lets the person in");}
    Link link;
    int frames=0,tools=-1;bool control=false,ended=false,marked=false;
    const auto plain=Pattern().frame;
    QObject::connect(&link,&Link::started,&link,[&](const Config &c,bool){control=c.control;tools=c.options.tools;});
    QObject::connect(&link,&Link::finished,&link,[&]{ended=true;});
    QObject::connect(&link,&Link::frame,&link,[&](int id,const Picture &p){
        ++frames;link.presented(id,p.sequence);
        // The policy of a new workspace asks for the person's name on the picture.
        const auto shown=p.image();
        if (shown.size()==plain.size()) marked=shown.copy(500,330,140,30).convertToFormat(QImage::Format_RGB32)!=plain.copy(500,330,140,30);
    });
    link.joinWithOptions(invitation,RelayAccess::Disabled);
    check(until(15000,[&]{return frames>=2;}) && agent.visiting(),"the person sees the sign-in screen");
    // Nobody is signed in who could take a file, whatever the list allows.
    check(control && !tools,"with control and nothing that takes someone here");
    check(marked,"the watermark of the workspace is on the picture");
    // Another list, which no administrator approved here yet.
    say(QByteArray(64,'0'));
    check(until(5000,[&]{return ended;}) && until(5000,[&]{return !agent.visiting();}),"the visit ends when the person changes the list");
    check(!LoginWindow::teamHolds(*kept),"and nobody else comes in that way");
    TeamUnattended::forget();
    server.kill();server.waitForFinished(5000);
}
}

#ifdef Q_OS_LINUX
// By hand, for the real service: --real-request FOLDER allows a made-up device
// that leaves this computer locked and writes what "sudo FluxDesk
// --login-window-setup FOLDER/request.json" takes. --real-visit FOLDER is that device.
static int real(const QString &what,const QString &folder) {
    QDir().mkpath(folder);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,folder+"/settings");
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("FluxDesk");QCoreApplication::setApplicationName("LoginWindowTest");
    const auto hostId=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    QFile kept(folder+"/viewer"),request(folder+"/request.json");
    if (what=="--real-request") {
        Config shown;
        shown.screens.append({"any","Any",{0,0,640,360},{640,360}});
        const auto secret=Saved::viewerSecret(random32(),hostId);
        auto device=Saved::fromViewer(Saved::viewerInfo(secret,"a"),"a",true,shown);
        device.name="Made up";device.control=device.lockAfter=device.everyDisplay=true;
        writeAllowed(QDir::homePath(),{device});
        const auto text=LoginWindow::request({},{device});
        const bool well=kept.open(QIODevice::WriteOnly) && kept.write(secret)==secret.size() && request.open(QIODevice::WriteOnly) && request.write(text)==text.size();
        request.setPermissions(QFile::ReadOwner|QFile::WriteOwner);
        return well?0:1;
    }
    if (!kept.open(QIODevice::ReadOnly)) return 1;
    Visit visit(kept.readAll(),hostId+Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses())).routes);
    bool picture=false;
    QObject::connect(&visit.link,&Link::frame,&visit.link,[&](int,const Picture &){picture=true;});
    const bool came=until(20000,[&]{return picture || visit.ended;}) && picture;
    std::printf("The visit %s, %s control. %s\n",came?"sees the screen":"sees nothing",visit.control?"with":"without",qPrintable(visit.why));
    std::fflush(stdout);
    visit.link.stop();
    until(1000,[]{return false;});
    return came?0:1;
}
#endif
int main(int argc,char **argv) {
#ifdef Q_OS_LINUX
    if (argc==3 && !std::strncmp(argv[1],"--real-",7)) {
        qputenv("QT_QPA_PLATFORM","offscreen");
        QGuiApplication app(argc,argv);
        return real(argv[1],argv[2]);
    }
#endif
    // Root is nobody who could allow devices, so nearly everything below would fail.
    if (!::getuid()) {std::fprintf(stderr,"FAIL: this needs an ordinary account, not root\n");return 1;}
    Front::port=quint16(20000+QRandomGenerator::global()->bounded(20000));
    ::umask(022); // Folders that a group can change are none that root trusts.
#ifdef Q_OS_LINUX
    // As the service, which draws the watermark of a workspace with the fonts of Qt.
    qputenv("QT_QPA_PLATFORM","offscreen");
    QGuiApplication app(argc,argv);
#else
    QCoreApplication app(argc,argv);
#endif
#ifdef Q_OS_LINUX
    // Nobody else may change a folder above the files, and anyone can add to /tmp.
    QTemporaryDir temp(QDir::homePath()+"/.fluxdesk-test-XXXXXX");
#else
    QTemporaryDir temp;
#endif
    if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.filePath("settings"));
    app.setOrganizationName("FluxDesk");app.setApplicationName("LoginWindowTest");
    const uid_t me=getuid();
    const QString home=temp.filePath("home");
    QDir().mkpath(home);

    // The host keys of this test profile, and two viewers.
    const auto hostSecret=Saved::seed(Saved::Identity::LocalHost,true);
    const auto hostId=Saved::publicKey(hostSecret);
    check(hostSecret.size()==32 && !Saved::seed(Saved::Identity::InternetHost,true).isEmpty(),"host keys");
    const auto contact=Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses()));
    if (contact.routes.isEmpty()) {std::printf("No private IPv4 adapter. Skipped.\n");return 77;}
    Config shown;
    shown.screens.append({"generated","Generated",{0,0,640,360},{640,360}});
    const auto viewerA=Saved::viewerSecret(random32(),hostId),viewerB=Saved::viewerSecret(random32(),hostId);
    auto a=Saved::fromViewer(Saved::viewerInfo(viewerA,"a"),"a",true,shown);
    auto b=Saved::fromViewer(Saved::viewerInfo(viewerB,"b"),"b",true,shown);
    a.name="Studio";a.control=true;a.displayChanges=true;
    b.name="Laptop";b.control=false;
    check(a.key.size()==32 && b.key.size()==32 && a.key!=b.key,"viewer grants");

    // The request the app writes, and what the administrator's step reads.
    const auto request=LoginWindow::request({Mode::Weave,30,40,0,RelayAccess::Disabled},{a,b});
    auto parsed=LoginWindow::parse(request,false);
    check(parsed && parsed->devices.size()==2 && parsed->local==hostSecret && parsed->settings.fps==30 &&
          parsed->devices[0].control && parsed->devices[0].displayChanges && !parsed->devices[1].control &&
          parsed->devices[0].name=="Studio" && parsed->owner.size()==64,"request round trip");
    check(!LoginWindow::parse(request,true),"a request is no store: no person and home");
    {
        auto o=QJsonDocument::fromJson(request).object();
        auto broken=o;broken["local"]="AAAA";
        check(!LoginWindow::parse(QJsonDocument(broken).toJson(),false),"short host key refused");
        broken=o;auto list=broken["devices"].toArray();
        auto first=list[0].toObject();first["key"]="zz"+first["key"].toString().mid(2);list[0]=first;broken["devices"]=list;
        check(!LoginWindow::parse(QJsonDocument(broken).toJson(),false),"damaged device key refused");
        broken=o;QJsonArray many;for (int i=0;i<65;++i) many.append(o["devices"].toArray()[0]);broken["devices"]=many;
        check(!LoginWindow::parse(QJsonDocument(broken).toJson(),false),"more than 64 devices refused");
        broken=o;broken["format"]=2;
        check(!LoginWindow::parse(QJsonDocument(broken).toJson(),false),"another format refused");
        check(!LoginWindow::parse("{",false) && !LoginWindow::parse("[]",false),"not JSON refused");
    }

    // The administrator's step, in a folder of this test instead of /Library.
    LoginWindow::Places places{temp.filePath("system/Library/Application Support/x/LoginWindow"),
                               temp.filePath("system/Library/LaunchAgents"),temp.filePath("system/Library/Logs")};
    QDir().mkpath(temp.filePath("system"));
    for (const auto &dir:{temp.path(),temp.filePath("system")}) QFile::setPermissions(dir,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
    auto store=*parsed;
    store.uid=me;store.home=home;
    QString why;
    const QString program="/Library/Application Support/x/LoginWindow/FluxDesk & Co.app/Contents/MacOS/FluxDesk";
    check(LoginWindow::install(store,places,program,me,&why),"install");
    check(modeOf(places.store())==0600 && modeOf(places.status())==0644,"store private, status readable");
    const auto starter=LoginWindow::servicePath(places);
    {
        QFile f(starter);
        f.open(QIODevice::ReadOnly);
        const auto text=f.readAll();
#ifdef Q_OS_MACOS
        check(modeOf(starter)==0644 && text.contains("<string>LoginWindow</string>") && text.contains("--login-window") &&
              text.contains("FluxDesk &amp; Co.app") && text.contains("<key>RunAtLoad</key><true/>"),"LaunchAgent for the login window");
        QProcess lint;
        lint.start("/usr/bin/plutil",{"-lint",starter});
        check(lint.waitForFinished(10000) && lint.exitCode()==0,"LaunchAgent is a valid property list");
#else
        check(modeOf(starter)==0644 && starter.endsWith("-login.service") && text.contains("\nExecStart=\""+program.toUtf8()+"\" --login-window\n") &&
              text.contains("\nRestart=always\n") && text.contains("\nConditionPathExists="+places.store().toUtf8()+"\n") &&
              text.contains("\nWantedBy=multi-user.target\n"),"the service for the system");
        check(LoginWindow::serviceText(places,"/opt/50% \"off\"/$x").contains("ExecStart=\"/opt/50%% \\\"off\\\"/$$x\" --login-window"),"names that systemd would read otherwise");
#endif
    }
    auto loaded=LoginWindow::load(places,me,&why);
    check(loaded && loaded->uid==me && loaded->home==home && loaded->devices.size()==2,"store loads");
    check(!LoginWindow::load(places,me+1),"store of another owner refused");
    // Others could read the host keys, or change the folder.
    QFile::setPermissions(places.store(),QFile::ReadOwner|QFile::WriteOwner|QFile::ReadOther);
    check(!LoginWindow::load(places,me),"store readable by others refused");
    QFile::setPermissions(places.store(),QFile::ReadOwner|QFile::WriteOwner);
    ::chmod(QFile::encodeName(places.base).constData(),0777);
    check(!LoginWindow::load(places,me),"folder writable by others refused");
    ::chmod(QFile::encodeName(places.base).constData(),0755);
    {
        const auto real=places.store()+".real";
        QFile::rename(places.store(),real);
        QFile::link(real,places.store());
        check(!LoginWindow::load(places,me),"store behind a link refused");
        QFile::remove(places.store());QFile::rename(real,places.store());
        check(LoginWindow::load(places,me).has_value(),"store back");
    }

    // Both lists: the person can take away and narrow, never add.
    check(LoginWindow::effective(*loaded).isEmpty(),"no list of the person, nobody");
    auto narrowed=a;narrowed.control=false;
    Saved::Device stranger=b;stranger.key=Saved::publicKey(random32());
    writeAllowed(home,{narrowed,stranger});
    auto now=LoginWindow::effective(*loaded);
    check(now.size()==1 && now[0].key==a.key && !now[0].control && now[0].displayChanges,"narrowed by the person");
    auto wider=b;wider.control=true;
    writeAllowed(home,{a,wider});
    now=LoginWindow::effective(*loaded);
    check(now.size()==2 && now[0].control && now[0].displayChanges && !now[1].control,"the person cannot add permissions");
    auto otherListener=a;otherListener.local=false;
    writeAllowed(home,{otherListener});
    check(LoginWindow::effective(*loaded).isEmpty(),"a grant for the other listener is another grant");
    // Access for one visit ends by itself, and no administrator is asked to make it last.
    auto brief=a;brief.until=QDateTime::currentSecsSinceEpoch()+900;
    const auto wanted=LoginWindow::parse(LoginWindow::request({},{brief,b}),false);
    check(wanted && wanted->devices.size()==1 && wanted->devices[0].key==b.key,"access for one visit was asked for as if it lasts");
    writeAllowed(home,{brief});check(LoginWindow::effective(*loaded).size()==1,"during the visit");
    brief.until=1;writeAllowed(home,{brief});check(LoginWindow::effective(*loaded).isEmpty(),"after the visit");
    writeAllowed(home,{a,b});
    QFile::setPermissions(LoginWindow::allowedPath(home),QFile::ReadOwner|QFile::WriteOwner|QFile::WriteOther|QFile::ReadOther);
    check(LoginWindow::effective(*loaded).isEmpty(),"a list others can change counts for nothing");
    QFile::setPermissions(LoginWindow::allowedPath(home),QFile::ReadOwner|QFile::WriteOwner);

    // Visits to the agent, as macOS would start it, with generated displays.
    std::atomic<int> moves{0};
    LoginWindow::Agent agent(places,me,[](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Pattern>();},
                             [&moves](const flux::Display &,Input e){if (e.action==Action::Move) ++moves;});
    agent.setDisplays([&]{return shown.screens;});
    writeAllowed(home,{a});
    agent.listen();
    {
        Visit visit(viewerA,hostId+contact.routes);
        check(until(15000,[&]{return visit.frames>=2;}),"allowed device sees the login window");
        check(visit.live && visit.control && agent.visiting(),"with control");
        check(until(3000,[&]{return moves>=2;}),"the displays were woken with the pointer");
        // The person takes the device away during the visit.
        writeAllowed(home,{});
        check(until(5000,[&]{return visit.ended;}),"the visit ends when the device is taken away");
        std::printf("Visit ended after the device was taken away: %s\n",qPrintable(visit.why));
    }
    check(until(5000,[&]{return !agent.visiting();}),"agent waits again");
    {
        Visit refused(viewerB,hostId+contact.routes);
        until(4000,[&]{return refused.ended || refused.frames>0;});
        check(!refused.live && refused.frames==0,"a device the person did not allow is refused");
    }
    // Given back with fewer permissions.
    writeAllowed(home,{narrowed});
    QCoreApplication::processEvents();
    until(1500,[]{return false;});
    {
        Visit visit(viewerA,hostId+contact.routes);
        check(until(15000,[&]{return visit.frames>=1;}),"given back, the device sees the login window again");
        check(visit.live && !visit.control,"now without control");
        visit.link.stop();
        until(3000,[&]{return !agent.visiting();});
    }
    // Two at the same time, each with permissions of its own.
    writeAllowed(home,{a,b});
    until(1500,[]{return false;});
    {
        Visit first(viewerA,hostId+contact.routes),second(viewerB,hostId+contact.routes);
        check(until(15000,[&]{return first.frames>=2 && second.frames>=2;}) && agent.visiting()==2,"two devices see the login window at the same time");
        check(first.control && !second.control,"each with its own permissions");
        writeAllowed(home,{b});
        check(until(5000,[&]{return first.ended && agent.visiting()==1;}),"the one that was taken away leaves");
        check(!until(1500,[&]{return second.ended;}) && agent.visiting()==1,"the other one stays");
        writeAllowed(home,{a,b});
        until(1500,[]{return false;});
        Visit again(viewerA,hostId+contact.routes);
        check(until(15000,[&]{return again.frames>=2;}) && agent.visiting()==2 && !second.ended,"and it comes back beside the other one");
        again.link.stop();second.link.stop();
        check(until(5000,[&]{return !agent.visiting();}),"both have left");
    }
    // Someone who only knows the address and the password of this Mac.
    {
        auto open=*loaded;
        open.entrance.password=Pake::record("olive-train-49 moon");open.entrance.files=false;
        const auto say=[&](const QByteArray &mark) {
            QFile file(LoginWindow::allowedPath(home));
            check(file.open(QIODevice::WriteOnly|QIODevice::Truncate) && file.write("{\"devices\":[],\"entrance\":\""+mark+"\"}")>0,"the person's list");
            file.close();file.setPermissions(QFile::ReadOwner|QFile::WriteOwner);
        };
        const auto mark=Unattended::mark(open.entrance);
        say(mark);
        check(LoginWindow::install(open,places,"/Applications/FluxDesk.app/Contents/MacOS/FluxDesk",me),"set up with a password");
        const auto kept=LoginWindow::load(places,me);
        check(kept && LoginWindow::entranceHolds(*kept) && LoginWindow::welcomed(*kept,places,me).isEmpty(),"the password is there, and nobody came yet");
        until(1200,[]{return false;});
        Knock knock;
        bool answered=false,failed=false;
        std::optional<Saved::Device> got;
        QObject::connect(&knock,&Knock::answered,&knock,[&]{answered=true;});
        QObject::connect(&knock,&Knock::failed,&knock,[&]{failed=true;});
        QObject::connect(&knock,&Knock::admitted,&knock,[&](Saved::Device d){got=d;});
        const auto ask=[&]{answered=failed=false;knock.start(*Places::typed("127.0.0.1"));until(8000,[&]{return answered || failed;});};
        ask();
        check(answered && knock.wantsPassword() && knock.is(hostId),"the login window asks for the password");
        knock.enter("something else",true);until(8000,[&]{return failed;});
        check(failed && !got && LoginWindow::welcomed(*kept,places,me).isEmpty(),"a wrong password opens nothing");
        knock.enter("olive-train-49 moon",true);until(8000,[&]{return got.has_value();});
        check(got && got->key==hostId,"the password lets someone in");
        const auto came=LoginWindow::welcomed(*kept,places,me);
        if (came.size()!=1) {check(false,"who came in is not there. Does something else use port 43133 here?");return 1;}
        check(came[0].control && !came[0].files && came[0].powerControls,"with what the password allows");
        {
            // The person took something away from that one since.
            auto less=came[0];less.powerControls=false;
            QFile file(LoginWindow::allowedPath(home));
            check(file.open(QIODevice::WriteOnly|QIODevice::Truncate) && file.write("{\"devices\":[{\"key\":\""+less.key.toHex()+"\",\"flags\":"+
                  QByteArray::number(LoginWindow::flags(less))+"}],\"entrance\":\""+mark+"\"}")>0,"a narrower list");
            file.close();
            const auto now=LoginWindow::welcomed(*kept,places,me);
            check(now.size()==1 && now[0].control && !now[0].powerControls,"what the person took away is back");
            say(mark);LoginWindow::welcome(came[0],*kept,places,me);
        }
        {
            Visit visit(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),hostId),hostId+contact.routes);
            check(until(15000,[&]{return visit.frames>=2;}) && visit.control,"and it sees the login window");
            ask();check(answered && !knock.busy() && knock.wantsPassword(),"someone else can come while a visit is on");
            visit.link.stop();
            until(3000,[&]{return !agent.visiting();});
        }
        // Another password in FluxDesk, before an administrator approved it here.
        say("0000");
        check(!LoginWindow::entranceHolds(*kept) && LoginWindow::welcomed(*kept,places,me).isEmpty(),"the old password no longer counts");
        until(1200,[]{return false;});
        ask();check(!answered || !knock.wantsPassword(),"and it is not asked for");
    }
    if (argc>2) people(argv[1],argv[2],temp.filePath("workspace.sqlite"),home,places,*loaded,agent);
    // Removing access ends the agent.
    QEventLoop loop;
    bool exited=false;
    QTimer::singleShot(0,&loop,[&]{
        QFile::remove(places.store());QFile::remove(places.status());QFile::remove(starter);
    });
    QTimer::singleShot(8000,&loop,&QEventLoop::quit);
    QElapsedTimer clock;clock.start();
    loop.exec();
    exited=clock.elapsed()<7500;
    check(exited,"the agent ends when access is removed");

    if (failures) {std::printf("%d login window checks failed\n",failures);return 1;}
    std::printf("Login window checks passed\n");
    return 0;
}
