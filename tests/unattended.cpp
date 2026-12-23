// Unattended support between a computer, two members and a private loopback workspace,
// with generated frames, temporary settings and no access to the real screen or input.
#include "teamunattended.h"
#include "managed.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
template<class Pred> bool until(Pred pred,int timeout=8000) {
    QElapsedTimer timer;timer.start();
    while (!pred() && timer.elapsed()<timeout) {
        QApplication::processEvents(QEventLoop::AllEvents,10);
        QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(2);
    }
    return pred();
}
struct Pattern final : Capture {
    QImage img{320,180,QImage::Format_RGB32};
    Pattern(){img.fill(Qt::darkCyan);}
    bool acquire(int) override {return true;}
    void release() override {}
    QImage pixels() override {return img;}
};
std::unique_ptr<Capture> source(const flux::Display &,int,Sound) {return std::make_unique<Pattern>();}
struct Server {
    QProcess process;
    QByteArray key;
    QUrl url;
    Server(const QString &root,const QProcessEnvironment &environment) {
        process.setProcessEnvironment(environment);
        const auto args=qApp->arguments();
        const QStringList service{"-B",args.last(),"--db",root+"/unattended.sqlite"};
        process.start(args.at(args.size()-2),service+QStringList{"--init","Studio","--owner","Sam"});
        check(process.waitForFinished(6000) && !process.exitCode(),"workspace init");
        key=process.readAllStandardOutput().trimmed();
        process.start(args.at(args.size()-2),service+QStringList{"--port","0"});
        check(process.waitForReadyRead(6000),"workspace startup");
        url=QUrl("http://127.0.0.1:"+QString::fromUtf8(process.readLine()).trimmed().section(':',-1));
    }
    ~Server() {process.kill();process.waitForFinished(10000);}
};
QJsonObject request(Team &team,const QString &action,const QJsonObject &body={}) {
    bool ready=false;QJsonObject result;QString failure;
    team.call(action,body,&team,[&](QJsonObject data,QString error){result=data;failure=error;ready=true;});
    check(until([&]{return ready;}),"API timed out");
    if (!failure.isEmpty()) qWarning()<<action<<failure;
    check(failure.isEmpty(),"API error");
    return result;
}
void login(Team &team,const QUrl &url,const QByteArray &key) {
    bool ready=false;
    team.signIn(url,key,[&](QJsonObject,QString error){if (!error.isEmpty()) qWarning()<<error;ready=true;});
    check(until([&]{return ready;}) && team.signedIn(),"login");
}
QStringList actions(Team &owner) {
    QStringList list;
    for (const auto &event:request(owner,"audit")["events"].toArray()) list.append(event.toObject()["action"].toString());
    return list;
}
QWidget *notice() {
    for (auto *w:QApplication::topLevelWidgets()) if (w->objectName()=="unattendedNotice" && w->isVisible()) return w;
    return nullptr;
}
Config settings(bool control) {
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;cfg.control=control;
    cfg.screens.append({"synthetic","Display",{},{320,180}});
    cfg.options.tools=Chat;cfg.options.invitationSeconds=120;
    return cfg;
}
// The host side as Home sets it up for a request, with a generated screen.
struct Hosting {
    Link link{source};
    QPointer<TeamShare> share;
    bool started=false,ended=false;
    QString reason;
    Hosting(Team &team,TeamUnattended &computer,const UnattendedRequest &request,bool control) {
        auto cfg=settings(control);
        check(team.apply(cfg,request.viewer,false).isEmpty(),"team policy for the visit");
        share=new TeamShare(&team,&link,request.viewer,cfg,&team);
        computer.attach(share,&link,request);
        QObject::connect(&link,&Link::invitation,share,&TeamShare::publish);
        QObject::connect(&link,&Link::started,&link,[this]{started=true;});
        QObject::connect(&link,&Link::finished,&link,[this](QString why){
            ended=true;reason=why;
            if (share) share->finish();
        });
        link.host(cfg,QHostAddress::LocalHost,0);
    }
    ~Hosting() {if (share) share->finish();}
};
struct Viewing {
    Link link;
    int frames=0;
    Viewing() {
        QObject::connect(&link,&Link::frame,&link,[this](int i,Picture p){++frames;link.presented(i,p.sequence);});
    }
};
void parsing() {
    const QJsonObject good{{"id","0123456789abcdef"},{"viewer",7},{"name","Tess"},{"team","IT"},{"control",false}};
    check(UnattendedRequest::parse(good).has_value(),"valid request refused");
    for (const auto &[field,value]:std::initializer_list<std::pair<const char *,QJsonValue>>{
             {"id","0123456789ABCDEF"},{"id",""},{"id",5},{"viewer",0},{"viewer",-3},{"viewer",2.5},{"viewer","7"},
             {"name",""},{"name","a<b"},{"name",QString(49,'a')},{"team"," IT"},{"team",QJsonValue()},{"control","yes"}}) {
        auto bad=good;bad[field]=value;
        check(!UnattendedRequest::parse(bad),"malformed request accepted");
    }
    UnattendedConsent list;list.groups={"IT"};list.name="Desk";
    check(list.valid() && list.admits(7,"IT") && !list.admits(7,"it") && !list.admits(7,"Sales") && !list.admits(0,"IT"),"group check");
    list.members={9};
    check(!list.admits(7,"IT") && list.admits(9,"IT") && !list.admits(9,"Sales"),"named members narrow the groups");
    for (auto change:std::initializer_list<std::function<void(UnattendedConsent &)>>{
             [](UnattendedConsent &c){c.groups.clear();},[](UnattendedConsent &c){c.groups={"IT","IT"};},
             [](UnattendedConsent &c){c.groups={"I/T"};},[](UnattendedConsent &c){c.name="";},
             [](UnattendedConsent &c){c.members={0};},[](UnattendedConsent &c){c.members={4,4};}}) {
        auto bad=list;change(bad);
        check(!bad.valid() && !bad.save(QUrl("http://127.0.0.1:1")),"invalid list saved");
    }
}
void run(const QString &root) {
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.insert("FLUX_GROUP_ROUTES",R"([["Desk","IT"],["Desk","Sales"]])");
    Server server(root,environment);
    Team owner(nullptr);
    login(owner,server.url,server.key);
    request(owner,"unattended-policy",{{"enabled",true},{"mfa",false}});
    auto rules=owner.rules();rules["allow"]=Chat|Board|32;
    request(owner,"policy",rules);
    auto issue=[&](const QString &name,const QString &group){
        return request(owner,"issue",{{"name",name},{"role","member"},{"team",group},{"days",1}});
    };
    const auto hana=issue("Hana","Desk"),tess=issue("Tess","IT"),omar=issue("Omar","Sales");
    const int tessId=tess["id"].toInt(),omarId=omar["id"].toInt();
    Team host(nullptr),technician(nullptr),outsider(nullptr);
    login(host,server.url,hana["key"].toString().toLatin1());
    login(technician,server.url,tess["key"].toString().toLatin1());
    login(outsider,server.url,omar["key"].toString().toLatin1());

    auto *computer=new TeamUnattended(&host);
    check(TeamUnattended::of(&host)==computer && !computer->consent() && !computer->admits({{"id",tessId},{"name","Tess"},{"team","IT"}},tessId),
          "no list means no access");
    QList<UnattendedRequest> asked;
    QObject::connect(computer,&TeamUnattended::requested,computer,[&](UnattendedRequest r){asked.append(r);});
    UnattendedConsent consent;consent.groups={"IT"};consent.name="Front desk";consent.control=true;
    QString result="pending";
    computer->allow(consent,[&](QString error){result=error;});
    check(until([&]{return result!="pending";}) && result.isEmpty() && computer->consent() && computer->consent()->groups==QStringList{"IT"},"opt in");
    // A list changed outside FluxDesk counts as off.
    {
        QSettings prefs;QString key;
        for (const auto &k:prefs.allKeys()) if (k.startsWith("teamUnattended/")) key=k;
        const auto original=prefs.value(key).toByteArray();
        auto wider=QJsonDocument::fromJson(original).object();wider["groups"]=QJsonArray{"IT","Sales"};
        prefs.setValue(key,QJsonDocument(wider).toJson(QJsonDocument::Compact));
        check(!key.isEmpty() && !UnattendedConsent::load(host.origin()),"a changed list was accepted");
        prefs.setValue(key,original);
        check(UnattendedConsent::load(host.origin()).has_value(),"saved list");
    }
    for (const auto &claimer:{QJsonObject{},QJsonObject{{"id",tessId},{"name","Tess"}},QJsonObject{{"id",QString::number(tessId)},{"name","Tess"},{"team","IT"}},
                              QJsonObject{{"id",tessId+0.5},{"name","Tess"},{"team","IT"}},QJsonObject{{"id",tessId},{"name","Tess"},{"team","Sales"}},
                              QJsonObject{{"id",tessId},{"name","Te<ss"},{"team","IT"}},QJsonObject{{"id",omarId},{"name","Omar"},{"team","IT"}}})
        check(!computer->admits(claimer,tessId),"malformed or outside claimer admitted");
    check(computer->admits({{"id",tessId},{"name","Tess"},{"team","IT"}},tessId),"allowed claimer refused");

    // The workspace's copy now says more than this computer allows, as a compromised server could.
    const auto place=Managed::installation(host.origin());
    request(host,"unattended-report",{{"installation",place},{"enabled",true},{"name","Front desk"},
                                      {"groups",QJsonArray{"IT","Sales"}},{"members",QJsonArray{}},{"control",true}});
    request(outsider,"directory");request(host,"directory");
    const auto listed=outsider.directory()["features"].toObject()["unattended"].toObject()["computers"].toArray();
    check(listed.size()==1 && listed[0].toObject()["online"].toBool(),"the workspace lists the computer");
    const int id=listed[0].toObject()["id"].toInt();
    request(technician,"directory");
    {
        Workspace mine(&host,true,nullptr),theirs(&technician,true,nullptr);
        auto *allow=mine.findChild<QCheckBox *>("allowUnattended");
        auto *computers=theirs.findChild<QTableWidget *>("unattendedComputers");
        check(allow && allow->isChecked() && computers && computers->rowCount()==1 && computers->item(0,0)->text()=="Front desk"
              && computers->item(0,1)->text()=="Hana" && computers->item(0,2)->text()=="Online","Unattended tab");
    }
    QString invitation,failure;bool done=false;
    auto ask=[&](Team &who,bool control){
        invitation.clear();failure.clear();done=false;
        TeamUnattended::visit(&who,id,control,{},&who,[&](QString link,QString error){invitation=link;failure=error;done=true;});
    };
    QElapsedTimer pace;
    auto drive=[&]{if (!pace.isValid() || pace.elapsed()>200) {computer->poll();pace.restart();}};

    // 1. The workspace forwards an outsider. The computer refuses before anything starts.
    ask(outsider,false);
    check(until([&]{drive();return done;},10000) && invitation.isEmpty() && failure.contains("declined") && asked.isEmpty(),
          "the computer did not refuse an outsider");
    qInfo()<<"Refused at the request:"<<failure;

    // 2. Even a request that gets past that check, as a lying workspace could arrange, ends at the lease.
    // The computer's own poll may still be on its way, and would take the request first.
    check(until([&]{return !computer->polling();}),"a poll that does not end");
    ask(outsider,false);
    QJsonArray pending;
    check(until([&]{pending=request(host,"unattended-poll",{{"installation",place}})["requests"].toArray();return !pending.isEmpty();}),"request");
    const auto forged=UnattendedRequest::parse(pending[0].toObject());
    check(forged && forged->viewer==omarId,"forwarded request");
    {
        Hosting visit(host,*computer,*forged,false);
        Viewing viewer;
        check(until([&]{return done;},10000) && !invitation.isEmpty(),"the workspace let the outsider claim");
        viewer.link.join(invitation);
        check(until([&]{return visit.ended;},10000) && !visit.started && !viewer.frames && visit.reason.contains("does not allow"),
              "the lease check did not refuse the outsider");
        qInfo()<<"Refused at the lease:"<<visit.reason;
    }
    check(until([&]{return request(owner,"directory")["sessions"].toArray().isEmpty();}),"refused visit still listed");

    // 3. An allowed member starts without a prompt, and the person here sees who it is and can end it.
    ask(technician,true);
    check(until([&]{drive();return !asked.isEmpty();},10000),"no request for an allowed member");
    const auto allowed=asked.takeFirst();
    check(allowed.viewer==tessId && allowed.group=="IT" && allowed.control,"request fields");
    {
        Hosting visit(host,*computer,allowed,true);
        Viewing viewer;
        check(until([&]{return done;},10000) && !invitation.isEmpty(),"claim");
        viewer.link.join(invitation);
        check(until([&]{return visit.started && viewer.frames>0 && notice();},10000),"the visit did not start by itself");
        QString text;
        for (auto *l:notice()->findChildren<QLabel *>()) text+=l->text()+"\n";
        check(text.contains("Tess is connected through Studio") && text.contains("see and control"),"notice text");
        QPushButton *end=nullptr;
        for (auto *b:notice()->findChildren<QPushButton *>()) if (b->text()=="End") end=b;
        check(end,"End button");
        end->click();
        check(until([&]{return visit.ended && !notice();}) && visit.reason=="Ended on this computer.","End did not end the visit");
    }
    check(until([&]{return request(owner,"directory")["sessions"].toArray().isEmpty();}),"ended visit still listed");
    auto log=actions(owner);
    check(log.contains("unattended started") && log.contains("unattended ended") && log.contains("unattended refused"),"audit");

    // 4. Local revocation ends a visit in progress at once, without waiting for the workspace.
    ask(technician,false);
    check(until([&]{drive();return !asked.isEmpty();},10000),"second request");
    {
        Hosting visit(host,*computer,asked.takeFirst(),false);
        Viewing viewer;
        check(until([&]{return done;},10000) && !invitation.isEmpty(),"second claim");
        viewer.link.join(invitation);
        check(until([&]{return visit.started && viewer.frames>0 && notice();},10000),"second visit");
        QPushButton *off=nullptr;
        for (auto *b:notice()->findChildren<QPushButton *>()) if (b->text()=="Turn off unattended support") off=b;
        check(off,"Turn off button");
        QElapsedTimer clock;clock.start();
        off->click();
        check(until([&]{return visit.ended && !notice();},3000) && visit.reason.contains("turned off"),"local revocation did not end the visit");
        qInfo()<<"Visit ended"<<clock.elapsed()<<"ms after turning it off";
        check(clock.elapsed()<2500 && !computer->consent() && !UnattendedConsent::load(host.origin()),"revocation");
    }
    check(until([&]{
        return request(technician,"directory")["features"].toObject()["unattended"].toObject()["computers"].toArray().isEmpty();
    }),"computer still listed");
    computer->poll();
    ask(technician,false);
    check(until([&]{return done;}) && failure=="Computer not found.","a computer that turned it off was reachable");
    log=actions(owner);
    check(log.contains("unattended opt-in") && log.contains("unattended opt-out"),"opt-in and opt-out audit");
    for (const auto &event:request(owner,"audit")["events"].toArray())
        check(!event.toObject()["detail"].toString().contains("flux://"),"invitation in the audit log");
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    QTemporaryDir temp;
    if (!temp.isValid() || app.arguments().size()<3) return 2;
    // Settings and saved-access keys stay in temporary and test locations.
    QStandardPaths::setTestModeEnabled(true);
#ifdef Q_OS_LINUX
    qputenv("XDG_DATA_HOME",temp.path().toUtf8());
#endif
    app.setOrganizationName("FluxDesk");app.setApplicationName("UnattendedTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    QSslSocket::setActiveBackend("openssl");
    try {
        parsing();run(temp.path());
        qInfo()<<"Unattended support: local list, refusals, prompt-free start, notice, End and local revocation passed";
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
}
