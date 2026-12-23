// Access at the login window on macOS (src/loginwindow.h), without root and
// without the login window: the request and store formats, the ownership and
// permission checks on every file the agent reads, the rule that a device
// needs both the administrator's store and the person's own list, and real
// saved-access visits to the agent with generated displays. The person takes
// a device away during a visit, gives it back, and removes access.
//
// Needs a private IPv4 adapter, like the other saved-access tests. Exit 77 without.
#include "loginwindow.h"
#include <QCoreApplication>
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
    for (const auto &d:devices) list.append(QJsonObject{{"key",QString::fromLatin1(d.key.toHex())},{"flags",int(LoginWindow::flags(d))}});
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
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir temp;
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
    const auto plist=places.agents+"/"+LoginWindow::label()+".loginwindow.plist";
    {
        QFile f(plist);
        f.open(QIODevice::ReadOnly);
        const auto text=f.readAll();
        check(modeOf(plist)==0644 && text.contains("<string>LoginWindow</string>") && text.contains("--login-window") &&
              text.contains("FluxDesk &amp; Co.app") && text.contains("<key>RunAtLoad</key><true/>"),"LaunchAgent for the login window");
        QProcess lint;
        lint.start("/usr/bin/plutil",{"-lint",plist});
        check(lint.waitForFinished(10000) && lint.exitCode()==0,"LaunchAgent is a valid property list");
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
    writeAllowed(home,{a,b});
    QFile::setPermissions(LoginWindow::allowedPath(home),QFile::ReadOwner|QFile::WriteOwner|QFile::WriteOther|QFile::ReadOther);
    check(LoginWindow::effective(*loaded).isEmpty(),"a list others can change counts for nothing");
    QFile::setPermissions(LoginWindow::allowedPath(home),QFile::ReadOwner|QFile::WriteOwner);

    // Visits to the agent, as macOS would start it, with generated displays.
    std::atomic<int> moves{0};
    LoginWindow::Agent agent(places,me,[](const Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Pattern>();},
                             [&moves](const Display &,Input e){if (e.action==Action::Move) ++moves;});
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
    // Removing access ends the agent.
    QEventLoop loop;
    bool exited=false;
    QTimer::singleShot(0,&loop,[&]{
        QFile::remove(places.store());QFile::remove(places.status());QFile::remove(plist);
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
