// The updater against a server on loopback that answers as GitHub does, with
// settings and an installed copy in a temporary folder. The installed program
// and the new version are copies of this program: "role.txt" beside them says
// which version they are and what they do, so the trial start and the
// hand-over run real processes. Nothing contacts GitHub, except with --live:
// then an imagined version 0.9.0 takes the newest published release up to the
// moment before it would be installed.
// --preview <folder> saves pictures of the window.
#include "brandinfo.h"
#include "log.h"
#include "update.h"
#include "takeover.h"
#include "updatefiles.h"
#include "updatewindow.h"
#include "design.h"
#include "home.h"
#include "startup.h"
#include <csignal>
#include <QLockFile>
#include <QLocalServer>
#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cstdio>
#include <stdexcept>
#ifndef FLUX_RELEASE_PACKAGES
#define FLUX_RELEASE_PACKAGES "packaging/release-packages.json"
#endif
using namespace flux;
using State=Update::State;
namespace {
#ifdef Q_OS_WIN
const QString programName="FluxDesk.exe";
#else
const QString programName="bin/FluxDesk";
#endif
void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
void pass(int ms) {QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}
void wait(const std::function<bool()> &done,const QString &why,int ms=30000) {
    QElapsedTimer time;time.start();
    while (!done() && time.elapsed()<ms) pass(5);
    check(done(),why);
}
void write(const QString &path,const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    check(f.open(QIODevice::WriteOnly) && f.write(data)==data.size(),"could not write "+path);
}
QByteArray read(const QString &path) {QFile f(path);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();}
// Every file of a folder with its contents or link, without the updater's own folder.
QMap<QString,QByteArray> contents(const QString &root) {
    QMap<QString,QByteArray> all;
    for (QDirIterator it(root,QDir::Files|QDir::Hidden|QDir::System,QDirIterator::Subdirectories);it.hasNext();) {
        const QFileInfo f=it.nextFileInfo();
        const auto name=QDir(root).relativeFilePath(f.filePath());
        if (!name.startsWith(".fluxdesk-update/")) all[name]=f.isSymLink()?"-> "+f.readSymLink().toUtf8():QCryptographicHash::hash(read(f.filePath()),QCryptographicHash::Md5);
    }
    return all;
}
// A copy of this program that plays a version.
void install(const QString &root,const QByteArray &version,const QByteArray &role) {
    const auto program=root+"/"+programName;
    QDir().mkpath(QFileInfo(program).path());
    QFile::remove(program);
    check(QFile::copy(QCoreApplication::applicationFilePath(),program),"could not copy this program");
    write(QFileInfo(program).path()+"/role.txt",version+"\n"+role);
    write(root+"/share/doc/readme.txt","readme "+version);
    write(root+"/lib/libflux.so",version);
}
// What the last update says it brought.
void brought(const QString &root,const QList<QByteArray> &files) {
    QByteArray list;
    for (const auto &file:files) list+=file+'\0';
    write(root+"/.fluxdesk-files",list);
}
QByteArray packed(const QString &folder,const QByteArray &role,const QByteArray &version="1.1.0") {
    const auto top="FluxDesk-"+version;
    install(folder+"/"+top,version,role);
    write(folder+"/"+top+"/lib/libadded.so","only in the new version");
    const auto file=folder+"/package";
    QProcess p;
    p.setWorkingDirectory(folder);
#if defined(Q_OS_WIN)
    p.start(qEnvironmentVariable("SystemRoot")+"\\System32\\tar.exe",{"-a","-cf","package.zip",QString(top)});
    check(p.waitForFinished(60000) && !p.exitCode() && QFile::rename(file+".zip",file),"could not pack");
#elif defined(Q_OS_MACOS)
    p.start("/usr/bin/ditto",{"-c","-k","--keepParent",QString(top),file});
    check(p.waitForFinished(60000) && !p.exitCode(),"could not pack");
#else
    p.start("tar",{"-czf",file,QString(top)});
    check(p.waitForFinished(60000) && !p.exitCode(),"could not pack");
#endif
    return read(file);
}
class GitHub final : public QTcpServer {
public:
    QString version="1.1.0",sums;
    QByteArray package,digest;
    bool apiLimited=false,prerelease=false,noSums=false,missing=false;
    int cuts=0;              // Downloads that end halfway.
    int slow=0;              // Pieces a download is sent in.
    int whole=0,resumed=0,looks=0;
    QStringList agents;
    GitHub() {
        connect(this,&QTcpServer::newConnection,this,[this]{
            while (auto *peer=nextPendingConnection()) {
                auto data=std::make_shared<QByteArray>();
                connect(peer,&QTcpSocket::disconnected,peer,&QObject::deleteLater);
                connect(peer,&QTcpSocket::readyRead,this,[this,peer,data]{
                    *data+=peer->readAll();
                    if (data->contains("\r\n\r\n")) answer(peer,QString::fromLatin1(std::exchange(*data,{})));
                });
            }
        });
        check(listen(QHostAddress::LocalHost),"no port");
    }
    QString address() const {return "http://127.0.0.1:"+QString::number(serverPort());}
    Update::Source source() const {return {address()+"/api",address()+"/web"};}
    Update::Way way=Update::Way::Files;
    QString packageName() const {return Update::Build::current(way).packages(version).value(0);}
    void serve(const QByteArray &data) {
        package=data;
        digest=QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex();
        sums=digest+"  "+packageName()+"\n";
    }
private:
    void answer(QTcpSocket *peer,const QString &head) {
        const auto path=head.section(' ',1,1);
        agents<<QRegularExpression("user-agent: ([^\r]*)",QRegularExpression::CaseInsensitiveOption).match(head).captured(1);
        const auto reply=[peer](const QByteArray &status,const QByteArray &body,const QByteArray &extra={}) {
            peer->write("HTTP/1.1 "+status+"\r\nContent-Length: "+QByteArray::number(body.size())+"\r\nConnection: close\r\n"+extra+"\r\n"+body);
            peer->disconnectFromHost();
        };
        if (path=="/api/releases/latest") {
            ++looks;
            if (apiLimited) return reply("403 rate limit exceeded","{}");
            QJsonArray assets{QJsonObject{{"name","SHA256SUMS.txt"},{"size",100}}};
            if (!missing) assets.append(QJsonObject{{"name",packageName()},{"size",package.size()},{"digest","sha256:"+QString(digest)}});
            return reply("200 OK",QJsonDocument(QJsonObject{{"tag_name","v"+version},{"draft",false},{"prerelease",prerelease},
                {"body","## What is new\n\n- **Updates inside the app.** Choose *Update now* and keep working.\n- Faster start on a slow disk.\n- Fixes for several displays."},{"assets",assets}}).toJson());
        }
        if (path=="/web/releases/latest") return reply("302 Found",{},"Location: "+address().toLatin1()+"/web/releases/tag/v"+version.toLatin1()+"\r\n");
        const auto base="/web/releases/download/v"+version+"/";
        if (path==base+"SHA256SUMS.txt" && !noSums) return reply("200 OK",sums.toLatin1());
        if (path!=base+packageName()) return reply("404 Not Found","Not Found");
        const auto range=QRegularExpression("range: bytes=(\\d+)-",QRegularExpression::CaseInsensitiveOption).match(head);
        const auto from=range.captured(1).toLongLong();
        ++(range.hasMatch()?resumed:whole);
        peer->write((range.hasMatch()?"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes "+QByteArray::number(from)+"-"+QByteArray::number(package.size()-1)+"/"+QByteArray::number(package.size())+"\r\n":QByteArray("HTTP/1.1 200 OK\r\n"))+
                    "Content-Length: "+QByteArray::number(package.size()-from)+"\r\nConnection: close\r\n\r\n");
        const auto rest=package.mid(from);
        if (cuts>0) {--cuts;peer->write(rest.left(rest.size()/2));peer->disconnectFromHost();return;}
        if (!slow) {peer->write(rest);peer->disconnectFromHost();return;}
        auto *drip=new QTimer(peer);
        connect(drip,&QTimer::timeout,peer,[peer,rest,at=qsizetype(0),step=rest.size()/slow+1]() mutable {
            peer->write(rest.mid(at,step));at+=step;
            if (at>=rest.size()) peer->disconnectFromHost();
        });
        drip->start(40);
    }
};
struct Copy {
    QTemporaryDir folder;
    QString root=folder.path()+"/Installed é copy";
    Update::Place place;
    Copy() {
        install(root,"1.0.0","old");
        write(root+"/lib/libgone.so","only in the old version");
        write(root+"/lib/mine.dll","a library of someone else beside it");
        brought(root,{"lib/libflux.so","lib/libgone.so","lib/libnever.so","../outside.so"});
        write(folder.path()+"/outside.so","not in the folder at all");
        write(root+"/my notes.txt","mine");
        write(root+"/share/mine/data.bin","mine too");
        place.way=Update::Way::Files;place.root=root;place.program=programName;
    }
};
void versions() {
    check(Update::newer("v1.1.0","1.0.0") && Update::newer("1.0.10","1.0.9") && Update::newer("v2.0.0","1.9.9"),"a newer version was missed");
    for (const char *no:{"v1.0.0","0.9.9","v1.1.0-rc1","v1.1","latest","","v1.1.0\n2"}) check(!Update::newer(no,"1.0.0"),QString("offered ")+no);
    // Exactly the packages of the release format. packaging/release-check.py holds every release to it.
    const auto format=QJsonDocument::fromJson(read(QStringLiteral(FLUX_RELEASE_PACKAGES))).object().value("packages").toObject();
    check(format.size()==14,"the release format is not there");
    for (const auto &key:format.keys()) {
        const auto part=key.split('-');
        const bool flatpak=part[2]=="flatpak";
        QStringList names;
        for (const auto &name:format.value(key).toArray()) names<<name.toString().replace("{version}","1.2.3");
        const Update::Build build{"FluxDesk",flatpak?"flatpak":part[0]=="macos"?"mac":part[0],part[1]=="x64"?"x86_64":part[1],part[2]=="lite",false};
        check(build.packages("1.2.3")==names,"the app looks for "+build.packages("1.2.3").join(", ")+" as "+key);
    }
    // The installers that a copy looks for by itself.
    const auto installers=QJsonDocument::fromJson(read(QStringLiteral(FLUX_RELEASE_PACKAGES))).object().value("installers").toObject();
    int looked=0;
    for (const auto &key:installers.keys()) {
        const auto part=key.split('-');
        const Update::Build build{"FluxDesk",part.size()<4?"setup":part[3]=="msi"?"installer":part[3],part[1]=="x64"?"x86_64":part[1],part[2]=="lite",false};
        check(build.packages("1.2.3")==QStringList{installers.value(key).toString().replace("{version}","1.2.3")},"the app looks for "+build.packages("1.2.3").join(", ")+" as "+key);
        ++looked;
    }
    check(looked==18,"the installers are not in the release format");
    // This program is no copy from a release. It must never take itself for one, and says how it goes on.
    const auto own=Update::Place::find();
    check((own.foreign && own.kind()=="other" && own.path()!=QCoreApplication::applicationFilePath() && own.origin==QFileInfo(QCoreApplication::applicationFilePath()).filePath()) ||
          (own.way==Update::Way::ByHand && !own.why.isEmpty()),"it would replace itself in "+own.root);
    Update::Place managed;
    managed.way=Update::Way::Package;managed.root="/usr";managed.program="bin/FluxDesk";managed.package="deb";managed.writable=false;
    check(managed.path()=="/usr/bin/FluxDesk" && managed.kind()=="package" && managed.stage().startsWith(Update::folder()) && managed.owned().stage()=="/var/cache/fluxdesk-update","a deb is not where it is");
    check(Update::Build::current(managed.way,"rpm").packages("1.2.3").value(0).endsWith(".rpm"),"an rpm gets something else");
    const QByteArray a(64,'a'),b(64,'b');
    check(Update::listed(a+"  one.zip\n"+b+" *two.zip\n","two.zip")==QByteArray::fromHex(b),"checksum not found");
    check(Update::listed(a+"  one.zip.sha256\nshort  one.zip\n","one.zip").isEmpty(),"took a wrong checksum");
}
void fileChanges() {
    Copy copy;
    const auto stage=copy.place.stage(),fresh=stage+"/new";
    const auto before=contents(copy.root);
    QString why;
    const auto prepare=[&] {
        UpdateFiles::removeTree(stage);
        install(fresh,"1.1.0","good");
        write(fresh+"/lib/libadded.so","new");write(fresh+"/extra/deep/file","new");
#ifndef Q_OS_WIN
        QFile::link("bin/FluxDesk",fresh+"/FluxDesk");
#endif
    };
    prepare();
    // The program runs while its file changes places.
    QProcess running;
    running.start(copy.place.path(),{"--linger"});
    check(running.waitForStarted(),"the installed program does not start");
    check(running.waitForReadyRead(10000),"the installed program says nothing");
    check(UpdateFiles::replace(stage,copy.root,programName,&why),why);
    auto after=contents(copy.root);
    check(read(copy.root+"/my notes.txt")=="mine" && read(copy.root+"/share/mine/data.bin")=="mine too" &&
          after.contains("lib/mine.dll") && QFile::exists(copy.folder.path()+"/outside.so"),"a file of the person changed");
    check(!after.contains("lib/libgone.so") && after.contains("lib/libadded.so") && after.contains("extra/deep/file"),"the new version is not complete");
    check(read(copy.root+"/lib/libflux.so")=="1.1.0" && !UpdateFiles::interrupted(stage),"the files are not the new ones");
    check(running.state()==QProcess::Running,"the running program ended");
    check(UpdateFiles::restore(stage,copy.root,&why),why);
    check(contents(copy.root)==before,"the way back differs from the start");
    running.kill();running.waitForFinished();
    // Something in the way: everything goes back.
    prepare();
    write(copy.root+"/extra","a file where the new version has a folder");
    const auto blocked=contents(copy.root);
    check(!UpdateFiles::replace(stage,copy.root,programName,&why) && !why.isEmpty(),"replaced what it could not");
    check(contents(copy.root)==blocked && !UpdateFiles::interrupted(stage),"a failed change left something: "+why);
    QFile::remove(copy.root+"/extra");
    // The power goes halfway.
    prepare();
    write(stage+"/added",QByteArray("lib/libadded.so",15)+'\0');write(stage+"/moving","");
    QDir().mkpath(stage+"/old/lib");
    check(QFile::rename(copy.root+"/lib/libflux.so",stage+"/old/lib/libflux.so") && QFile::rename(fresh+"/lib/libflux.so",copy.root+"/lib/libflux.so") &&
          QFile::rename(copy.root+"/lib/libgone.so",stage+"/old/lib/libgone.so") && QFile::rename(fresh+"/lib/libadded.so",copy.root+"/lib/libadded.so"),"setup");
    check(UpdateFiles::interrupted(stage) && UpdateFiles::restore(stage,copy.root,&why),"no way back: "+why);
    check(contents(copy.root)==before && !UpdateFiles::interrupted(stage),"an interrupted change stayed");
    // A way back that stops halfway keeps what it needs, and the next one ends it.
    prepare();
    check(UpdateFiles::replace(stage,copy.root,programName,&why),why);
    UpdateFiles::removeTree(stage+"/new");write(stage+"/new","a file where the files of the new version should go");
    check(!UpdateFiles::restore(stage,copy.root,&why) && UpdateFiles::interrupted(stage),"a way back that failed counts as done");
    UpdateFiles::tidy(stage);
    check(!UpdateFiles::clear(stage) && !UpdateFiles::replace(stage,copy.root,programName,&why) && QFileInfo::exists(stage+"/old"),
          "the only copy of the earlier files is gone");
    QFile::remove(stage+"/new");
    check(UpdateFiles::restore(stage,copy.root,&why) && !UpdateFiles::interrupted(stage) && contents(copy.root)==before,"no second way back: "+why);
    // Leftovers of a program that still runs don't stop the next update.
    prepare();
    write(stage+".left-1/0","old");
    check(UpdateFiles::clear(stage) && !QFileInfo::exists(stage),"could not clear the stage");
    UpdateFiles::tidy(stage);
    check(!QFileInfo::exists(stage+".left-1"),"leftovers stay for ever");
    // A whole folder, such as a Mac app.
    QTemporaryDir apps;
    const auto app=apps.path()+"/Flux.app",hidden=apps.path()+"/.Flux-update";
    write(app+"/Contents/v","1.0.0");write(hidden+"/new/Flux.app/Contents/v","1.1.0");
    check(UpdateFiles::replaceWhole(hidden,app,&why) && read(app+"/Contents/v")=="1.1.0",why);
    check(UpdateFiles::restoreWhole(hidden,app,&why) && read(app+"/Contents/v")=="1.0.0",why);
    UpdateFiles::removeTree(app);UpdateFiles::removeTree(hidden);
    write(hidden+"/new/Flux.app/Contents/v","1.1.0");
    check(UpdateFiles::replaceWhole(hidden,app,&why) && read(app+"/Contents/v")=="1.1.0",why);
    check(UpdateFiles::restoreWhole(hidden,app,&why) && !QFileInfo::exists(app),"the first copy in a new place stayed");
}
void grab(UpdateWindow &window,const QString &folder,const QString &name) {
    if (folder.isEmpty()) return;
    pass(30);window.grab().save(folder+"/"+name+".png");
}
void wholeUpdate(const QString &pictures) {
    Copy copy;
    QTemporaryDir made;
    GitHub server;server.serve(packed(made.path(),"good"));
    server.cuts=1;server.slow=12;
    QSettings().setValue("somebody's setting",42);
    Update update(nullptr,server.source(),copy.place);
    update.setPause(20);
    bool quiet=false,ended=false;
    int found=0;
    QList<State> states;
    QObject::connect(&update,&Update::changed,&update,[&]{if (states.isEmpty() || states.last()!=update.state()) states<<update.state();});
    QObject::connect(&update,&Update::found,&update,[&]{++found;});
    QObject::connect(&update,&Update::restarting,&update,[&]{ended=true;});
    update.start([]{return false;},[&]{return quiet;});
    UpdateWindow window(&update);window.show();
    grab(window,pictures,"0-start");
    const auto before=contents(copy.root);
    update.check();
    wait([&]{return update.state()==State::Available;},"no new version: "+update.problem());
    check(found==1 && update.release().version=="1.1.0" && update.release().size==server.package.size(),"the release is not right");
    grab(window,pictures,"1-available");
    update.install();
    wait([&]{return update.percent()>60;},"no progress");
    check(contents(copy.root)==before,"the download changed the installed copy");
    grab(window,pictures,"2-downloading");
    wait([&]{return update.state()==State::Ready || update.state()==State::Failed;},"never ready");
    check(update.state()==State::Ready,update.problem());
    check(server.whole==1 && server.resumed==1,QString("the cut download did not continue: %1 whole, %2 resumed").arg(server.whole).arg(server.resumed));
    grab(window,pictures,"3-ready");
    pass(2600);
    check(update.state()==State::Ready && !ended && contents(copy.root)==before,"did not wait for the end of a session");
    quiet=true;
    wait([&]{return ended;},"never restarted: "+update.problem());
    check(read(copy.root+"/lib/libflux.so")=="1.1.0" && read(copy.root+"/my notes.txt")=="mine","the new version is not in place");
    check(QSettings().value("somebody's setting").toInt()==42 && QSettings().value("updateFrom").toString()=="1.0.0","settings changed");
    check(states==QList<State>{State::Checking,State::Available,State::Downloading,State::Verifying,State::Preparing,State::Ready,State::Installing,State::Restarting},"unexpected steps");
    for (const auto &agent:server.agents) check(agent==QString::fromUtf8(brand::name)+"/" FLUX_VERSION,"a request says more than the version: "+agent);
    // The next start knows what happened, once.
    check(Update(nullptr,server.source(),copy.place).outcome().updatedFrom.isEmpty(),"this version was not updated from itself");
    check(!QSettings().contains("updateFrom"),"the note stayed");
}
// One attempt that must fail without a trace.
void refused(const QByteArray &package,const std::function<void(GitHub &)> &spoil,const QString &says,int downloads,const QString &pictures={}) {
    Copy copy;
    GitHub server;server.serve(package);
    spoil(server);
    Update update(nullptr,server.source(),copy.place);
    update.setPause(5);
    const auto before=contents(copy.root);
    update.check();
    wait([&]{return update.state()==State::Available;},"no new version: "+update.problem());
    update.install();
    wait([&]{return update.state()==State::Failed || update.state()==State::Ready;},"no end");
    check(update.state()==State::Failed && update.problem().contains(says),"expected \""+says+"\", got: "+update.problem());
    check(server.whole+server.resumed==downloads,QString("%1 downloads").arg(server.whole+server.resumed));
    check(contents(copy.root)==before,"a refused update changed the installed copy");
    if (!pictures.isEmpty()) {UpdateWindow window(&update);window.show();grab(window,pictures,"4-failed");}
}
void refusals(const QString &pictures) {
    QTemporaryDir a,b;
    const auto good=packed(a.path(),"good"),broken=packed(b.path(),"broken");
    refused(good,[](GitHub &s){s.package[s.package.size()/2]=char(s.package[s.package.size()/2]^1);},"checksum",2);
    refused(good,[](GitHub &s){s.sums=QByteArray(64,'0')+"  "+s.packageName();},"contradict",0);
    refused(good,[](GitHub &s){s.noSums=true;},"no checksum",0);
    refused(broken,[](GitHub &){},"does not start",1,pictures);
    refused("not an archive",[](GitHub &){},"unpack",1);
}
void looking(const QString &pictures) {
    Copy copy;
    QTemporaryDir made;
    GitHub server;server.serve(packed(made.path(),"good"));
    {   // Without the API, the website says enough.
        server.apiLimited=true;
        Update update(nullptr,server.source(),copy.place);
        update.setPause(5);update.check();
        wait([&]{return update.state()==State::Available;},"the website was not asked");
        check(update.release().version=="1.1.0" && !update.release().size,"wrong release");
        update.install();
        wait([&]{return update.state()==State::Ready || update.state()==State::Failed;},"no end");
        check(update.state()==State::Ready,update.problem());
        update.cancel();
        check(update.state()==State::Available,"could not cancel");
        server.apiLimited=false;
    }
    {   // What was downloaded is used again. A cancelled download continues.
        const int before=server.whole;
        Update update(nullptr,server.source(),copy.place);
        update.setPause(5);update.check();
        wait([&]{return update.state()==State::Available;},"no version");
        update.install();
        wait([&]{return update.state()==State::Ready || update.state()==State::Failed;},"no end");
        check(update.state()==State::Ready && server.whole==before,"downloaded again: "+update.problem());
        update.cancel();
        QDir(Update::folder()).removeRecursively();
        server.slow=20;
        update.install();
        wait([&]{return update.percent()>=30;},"no progress");
        update.cancel();
        const auto kept=QFileInfo(update.packageFile()+".part").size();
        check(update.state()==State::Available && kept>0,"the download was thrown away");
        const int resumed=server.resumed;
        update.install();
        wait([&]{return update.state()==State::Ready || update.state()==State::Failed;},"no end");
        check(update.state()==State::Ready && server.resumed==resumed+1,"did not continue: "+update.problem());
        update.cancel();server.slow=0;
    }
    {   // Test versions and old ones are not offered.
        server.version="1.0.0";
        Update update(nullptr,server.source(),copy.place);
        update.check();
        wait([&]{return update.state()==State::Current;},"offered the same version");
        UpdateWindow window(&update);window.show();grab(window,pictures,"5-current");
        server.version="1.1.0";
    }
    {   // An offer stands when a newer release has nothing for this computer.
        Update update(nullptr,server.source(),copy.place);
        update.check();
        wait([&]{return update.state()==State::Available;},"no version");
        server.missing=true;server.version="1.2.0";
        update.check(false);
        const int looks=server.looks;
        wait([&]{return server.looks>looks-1 && server.looks>0;},"no look");pass(300);
        check(update.state()==State::Available && update.release().version=="1.1.0" && !update.release().package.isEmpty(),"the offer is gone or does nothing");
        server.missing=false;server.version="1.1.0";
    }
    {   // In a protected folder nobody is asked during a session.
        auto place=copy.place;place.writable=false;
        Update update(nullptr,server.source(),place);
        update.start([]{return false;},[]{return false;});
        update.check();
        wait([&]{return update.state()==State::Available;},"no version");
        update.install();
        wait([&]{return update.state()==State::Ready || update.state()==State::Failed;},"no end");
        pass(2600);
        check(update.state()==State::Ready,"asked for an administrator during a session: "+update.problem());
        UpdateWindow window(&update);window.show();grab(window,pictures,"7-protected");
        update.cancel();
    }
    {   // A held copy offers to go back, and nothing else.
        auto place=copy.place;place.held=true;place.writable=false;
        Update update(nullptr,server.source(),place);
        UpdateWindow window(&update);window.show();grab(window,pictures,"8-held");
        check(UpdateWindow::summary(update)=="Restore version","a held copy says nothing");
    }
    {   // A copy that can't replace itself points to the release.
        auto place=copy.place;place.way=Update::Way::ByHand;place.why="This copy was not installed from a release package, so it can't replace itself.";
        Update update(nullptr,server.source(),place);
        update.check();
        wait([&]{return update.state()==State::Available;},"no version");
        update.install();
        check(update.state()==State::Available,"tried to replace it anyway");
        UpdateWindow window(&update);window.show();grab(window,pictures,"6-by-hand");
    }
    server.close();
    Update alone(nullptr,server.source(),copy.place);
    alone.check(false);pass(700);
    check(alone.state()==State::Idle,"a look nobody asked for made noise");
    alone.check();
    wait([&]{return alone.state()==State::Failed;},"no answer without a server");
    check(alone.problem().contains("Could not reach"),alone.problem());
}
#ifndef Q_OS_WIN
// An AppImage is one file, which changes places as it is and keeps its name.
void image(const QString &) {
    QTemporaryDir folder;
    const auto file=folder.path()+"/My FluxDesk.AppImage";
    const auto program=[](const char *version){return "#!/bin/sh\necho \""+QCoreApplication::applicationName().toUtf8()+" "+version+" cpu\"\n";};
    write(file,program("1.0.0"));write(folder.path()+"/notes.txt","mine");
    QFile::setPermissions(file,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner|QFile::ExeOther);
    GitHub server;server.way=Update::Way::Image;server.serve(program("1.1.0"));
    Update::Place place;
    place.way=Update::Way::Image;place.root=file;
    check(place.path()==file && place.kind()=="AppImage" && QFileInfo(place.stage()).path()==folder.path(),"an AppImage is not where it is");
    for (const bool good:{false,true}) {
        server.serve(good?program("1.1.0"):QByteArray("#!/bin/sh\nexit 1\n"));
        Update update(nullptr,server.source(),place);
        bool ended=false;
        QObject::connect(&update,&Update::restarting,&update,[&]{ended=true;});
        update.setPause(5);update.start([]{return false;},[]{return true;});update.check();
        wait([&]{return update.state()==State::Available;},"no new version: "+update.problem());
        check(update.release().package.endsWith(".AppImage"),"it looks for another package: "+update.release().package);
        update.install();
        wait([&]{return ended || update.state()==State::Failed;},"no end");
        check(ended==good,good?update.problem():QString("a version that does not start took the place"));
        check(read(file)==program(good?"1.1.0":"1.0.0") && (QFile::permissions(file)&QFile::ExeOwner) && read(folder.path()+"/notes.txt")=="mine","the file is not the right one");
    }
    QString why;
    check(UpdateFiles::restoreWhole(place.stage(),file,&why) && read(file)==program("1.0.0"),"no way back: "+why);
}
#endif
// Someone built this copy, so it stays as it is. The installer puts the official version into its
// own place, and that one goes on. This program plays the installer, too: see main().
void beside(const QString &) {
    QTemporaryDir folder;
    const auto old=folder.path()+"/my build",fresh=folder.path()+"/Programs/FluxDesk";
    install(old,"1.0.0","good");
    const auto before=contents(old);
    Update::Place place;
    place.way=Update::Way::Setup;place.foreign=true;place.origin=old+"/"+programName;place.root=fresh;place.program=programName;
    check(place.kind()=="other","tools take it for a copy from a release");
    for (const QByteArray role:{"refuse","broken","good"}) {
        qputenv("FLUX_UPDATE_ROLE",role);
        GitHub server;server.way=Update::Way::Setup;server.serve(read(QCoreApplication::applicationFilePath()));
        Update update(nullptr,server.source(),place);
        UpdateWindow window(&update);window.show();
        bool ended=false;
        QObject::connect(&update,&Update::restarting,&update,[&]{ended=true;});
        update.setPause(5);update.start([]{return false;},[]{return true;});update.check();
        wait([&]{return update.state()==State::Available;},"no new version: "+update.problem());
        check(update.release().package.contains("-Setup-win"),"it looks for another package: "+update.release().package);
        const auto *go=window.findChild<QPushButton *>("primary");
        check(go && go->text()=="Update now","there is no way to update: "+(go?go->text():QString()));
        update.install();
        wait([&]{return ended || update.state()==State::Failed;},"no end",60000);
        check(ended==(role=="good"),role+": "+update.problem());
        if (role=="refuse") check(update.problem().contains("code 3") && !QFileInfo::exists(fresh),update.problem());
        if (role=="broken") check(update.problem().contains("does not start"),update.problem());
        check(contents(old)==before,"the copy that someone built is not as it was");
    }
    QSettings().remove("updateFrom");
    // The new one appears, or the old one goes on.
    for (const QByteArray role:{"good","crash"}) {
        install(fresh,"1.1.0",role);
        const auto diary=folder.path()+"/diary-"+role;
        qputenv("FLUX_UPDATE_DIARY",diary.toUtf8());
        Handover::setPatience(20000);
        {
            Handover end;
            Handover::arm(place,"1.1.0",false);
        }
        const QByteArray expected=role=="good"?"1.1.0":"1.1.0\n1.0.0";
        wait([&]{return read(diary).trimmed()==expected;},role+": "+read(diary),10000);
        check(contents(old)==before && QSettings().value("updateFailed").toString()==(role=="good"?"":"1.1.0"),"nobody hears about it");
        QSettings().remove("updateFailed");
        pass(600);
    }
}
// Ends as main() does, and tells which versions started.
// The badge in the smallest main window, with the longest words and beside the one for AI agents.
void badge(const QString &pictures) {
    Home home;
    home.resize(home.minimumSize());home.show();pass(50);
    auto *update=home.findChild<QPushButton *>("updates"),*agents=home.findChild<QPushButton *>("agents");
    check(update && agents && !update->isVisible(),"there is no badge, or it shows without an update");
    const auto bar=update->parentWidget();
    for (bool both:{false,true}) {
        agents->setText("AI agents on");agents->setVisible(both);
        update->setProperty("words","Restart to update");update->show();
        home.resize(home.minimumSize()+QSize(1,1));home.resize(home.minimumSize()); // As someone would.
        pass(50);
        if (!pictures.isEmpty()) home.grab().save(pictures+(both?"/8-badges.png":"/7-badge.png"));
        for (int i=0;i<60 && update->width()<update->sizeHint().width();++i) pass(50); // A busy computer lays it out later.
        QList<QWidget *> shown;
        for (auto *w:bar->findChildren<QWidget *>(QString(),Qt::FindDirectChildrenOnly)) if (w->isVisible()) shown<<w;
        for (auto *a:shown) {
            check(bar->rect().contains(a->geometry()),"the toolbar is too narrow for "+a->objectName());
            for (auto *b:shown) check(a==b || !a->geometry().intersects(b->geometry()),a->objectName()+" covers "+b->objectName());
        }
        check(update->width()>=update->sizeHint().width(),"the badge is cut off");
    }
}
QByteArray handOver(const QByteArray &role,int patience,bool hidden=false,bool writable=true) {
    Copy copy;
    install(copy.place.stage()+"/new","1.1.0",role);
    QString why;
    const auto before=contents(copy.root);
    check(UpdateFiles::replace(copy.place.stage(),copy.root,programName,&why),why);
    const auto diary=copy.folder.path()+"/diary";
    qputenv("FLUX_UPDATE_DIARY",diary.toUtf8());
    QSettings().setValue("updateFrom","1.0.0");QSettings().sync();
    Handover::setPatience(patience);
    {
        Handover end;
        auto place=copy.place;place.writable=writable;
        Handover::arm(place,"1.1.0",hidden);
        check(Handover::armed(),"not armed");
    }
    const bool back=!read(copy.root+"/lib/libflux.so").startsWith("1.1");
    if (!writable) {
        // Not back in its place, but it runs, and the files wait for an administrator.
        check(!back && QSettings().value("updateFailed").toString()=="1.1.0" && !QSettings().contains("updateFrom"),"nobody hears about it");
        QSettings().remove("updateFailed");
        wait([&]{return read(diary).contains("1.0.0");},"nothing runs in the protected folder",10000);
        check(UpdateFiles::restore(copy.place.stage(),copy.root,&why) && contents(copy.root)==before,"no way back later: "+why);
    } else if (back) {
        check(contents(copy.root)==before,"the earlier version is not complete");
        check(QSettings().value("updateFailed").toString()=="1.1.0" && !QSettings().contains("updateFrom"),"nobody hears about it");
        QSettings().remove("updateFailed");
        wait([&]{return read(diary).contains("1.0.0");},"the earlier version did not start again",10000);
    } else check(QSettings().value("updateFrom").toString()=="1.0.0","the new version can't tell");
    // Until every program of the copy has ended, also one that comes late.
    pass(role=="late"?3500:600);
    return read(diary).trimmed();
}
void handOvers() {
    check(handOver("good",20000)=="1.1.0","a good version did not stay");
    check(handOver("good",20000,true)=="1.1.0 hidden","it did not stay in the background");
    QElapsedTimer time;time.start();
    check(handOver("crash",20000)=="1.1.0\n1.0.0","no way back from a crash");
    // A container whose first process never collects others keeps the copy that ended, as if it still ran.
    check(time.elapsed()<15000,"took too long to notice a crash (in a container, start it with --init)");
    check(handOver("crash",20000,true,false)=="1.1.0 hidden\n1.0.0 hidden","a protected folder leaves nothing running");
    check(handOver("mute",1500).endsWith("1.0.0"),"no way back from a version that never appears");
    check(handOver("late",2000)=="1.0.0","a version that came too late started anyway");
    check(handOver("hang",2500)=="1.1.0\n1.0.0","no way back from a version that hangs");
}
void live() {
    QTemporaryDir folder;
    Update::Place place;
#ifdef Q_OS_MACOS
    place.way=Update::Way::App;place.root=folder.path()+"/FluxDesk.app";place.program="Contents/MacOS/FluxDesk";
#else
    place.way=Update::Way::Files;place.root=folder.path()+"/FluxDesk";place.program=programName;
#endif
    write(place.root+"/mine","mine");
    for (bool api:{true,false}) {
        auto source=Update::Source::built();
        if (!api) source.api=source.web+"/no-such-page"; // As when the API has had enough of this network.
        Update update(nullptr,source,place);
        update.start([]{return false;},[]{return false;});
        update.check();
        wait([&]{return update.state()>State::Checking;},"no answer");
        check(update.state()==State::Available,update.problem());
        std::printf("%s says %s, %s, %lld bytes\n",api?"The API":"The website",qPrintable(update.release().version),qPrintable(update.release().package),static_cast<long long>(update.release().size));
        QElapsedTimer time;time.start();
        update.install();
        wait([&]{return update.state()==State::Ready || update.state()==State::Failed;},"no end",300000);
        check(update.state()==State::Ready,update.problem());
        std::printf("Downloaded, checked and tried in %lld ms\n",static_cast<long long>(time.elapsed()));
        check(contents(place.root).size()==1,"something was installed");
        update.cancel();
    }
}
// An earlier version still runs in the background when someone opens a new one. This program is 1.0.0.
void takeOver(const QString &) {
    const struct {const char *mode,*version;bool replace,due;} cases[]{
        {"old","0.9.0",false,true},        // Up to 1.0.1: it writes nothing down and hears no request.
        {"stubborn","0.9.0",false,true},   // It does not end when asked.
        {"polite","0.9.0",false,true},{"polite","1.0.0",false,false},{"polite","1.0.0",true,true},
        {"polite","1.1.0",false,false},{"polite","1.1.0",true,false}};
    for (const auto &c:cases) {
        const auto what=QString("%1 %2 %3").arg(c.mode,c.version).arg(c.replace);
        QTemporaryDir folder;
        const auto root=folder.path()+"/copy",profile=folder.path()+"/profile",name=QString("FluxTake-%1-%2").arg(QCoreApplication::applicationPid()).arg(&c-cases);
        install(root,c.version,QByteArray("hold-")+c.mode);QDir().mkpath(profile);
        QProcess p;
        p.start(root+"/"+programName,{profile,name});
        check(p.waitForStarted(20000) && p.waitForReadyRead(20000) && p.readAll().trimmed()=="held",what+": it does not run");
        QLockFile lock(profile+"/instance.lock");
        check(!lock.tryLock(0),what+": the profile is free");
        const auto other=TakeOver::running(lock,profile);
        check(other.pid==p.processId() && QFileInfo(other.program).canonicalFilePath()==QFileInfo(root+"/"+programName).canonicalFilePath(),what+": found "+other.program);
        check(TakeOver::due(other,c.replace)==c.due,what+(c.due?": it would go on with the earlier one":": it would end the one that runs"));
        if (c.due) {
            QElapsedTimer time;time.start();
            check(TakeOver::end(lock,name,other) && lock.isLocked(),what+": it did not take its place");
            check(p.waitForFinished(5000) && time.elapsed()<20000,what+": the earlier one still runs");
            if (!qstrcmp(c.mode,"polite")) check(p.exitStatus()==QProcess::NormalExit && !p.exitCode(),what+": it was not asked");
            TakeOver::note(profile);
            check(QString::fromUtf8(read(profile+"/instance.version")).contains("\n1.0.0\n"),"nobody knows what runs");
        } else {p.kill();p.waitForFinished(5000);}
    }
    // Only a released copy in one of the folders where downloads lie around, and only when nothing else is in it.
    QTemporaryDir folder;
    const auto downloads=folder.path()+"/Downloads";
    const auto made=[&](const QString &to,bool official=true) {
#if defined(Q_OS_MACOS)
        const auto root=to+".app",program=root+"/Contents/MacOS/FluxDesk";
        if (official) write(root+"/Contents/Resources/LICENSE","AGPL");
#elif defined(Q_OS_WIN)
        const auto root=to,program=root+"/FluxDesk.exe";
        if (official) {write(root+"/licenses/Qt.txt","LGPL");write(root+"/qt.conf","[Paths]");write(root+"/Old.dll","library");}
        QDir().mkpath(QCoreApplication::applicationDirPath());
#else
        const auto root=to,program=root+"/bin/FluxDesk";
        if (official) write(root+"/share/licenses/"+QString::fromUtf8(brand::id)+"/LICENSE","AGPL");
#endif
        write(program,"program");
        return std::pair{root,program};
    };
#ifndef Q_OS_WIN // There it compares the folder with the one of this program, which is no released one.
    const auto mine=made(downloads+"/FluxDesk 1");
    check(TakeOver::loose(mine.second,{downloads,{}})==mine.first,"a copy in Downloads stays: "+TakeOver::loose(mine.second,{downloads}));
#endif
    check(TakeOver::loose(made(folder.path()+"/Programs/FluxDesk").second,{downloads}).isEmpty(),"an installed copy would go");
    check(TakeOver::loose(made(downloads+"/build",false).second,{downloads}).isEmpty(),"a copy that someone built would go");
    check(TakeOver::loose(made(downloads).second,{downloads}).isEmpty() || !QFileInfo(downloads).isDir(),"the whole folder would go");
    check(TakeOver::loose({},{downloads}).isEmpty() && TakeOver::loose(downloads+"/none",{downloads}).isEmpty(),"nothing would go");
#ifndef Q_OS_MACOS
    const auto shared=made(downloads+"/FluxDesk 2");
    write(shared.first+"/my notes.txt","mine");
    check(TakeOver::loose(shared.second,{downloads}).isEmpty(),"somebody's notes would go");
#endif
}
// The official version of the real release beside a copy that someone built, in a folder that goes again.
void liveBeside() {
    QTemporaryDir folder;
    Update::Place place;
    place.foreign=true;place.origin=QCoreApplication::applicationFilePath();
#if defined(Q_OS_MACOS)
    place.way=Update::Way::App;place.root=folder.path()+"/FluxDesk.app";place.program="Contents/MacOS/FluxDesk";
#elif defined(Q_OS_WIN)
    place.way=Update::Way::Setup;place.root=folder.path()+"/Programs/FluxDesk";place.program="FluxDesk.exe";
#else
    place.way=Update::Way::Image;place.root=folder.path()+"/Applications/FluxDesk.AppImage";
#endif
    Update update(nullptr,Update::Source::built(),place);
    bool ended=false;
    QObject::connect(&update,&Update::restarting,&update,[&]{ended=true;});
    update.start([]{return false;},[]{return true;});
    update.check();
    wait([&]{return update.state()>State::Checking;},"no answer");
    check(update.state()==State::Available,update.problem());
    std::printf("%s, page %s\n",qPrintable(update.release().package),qPrintable(update.page()));std::fflush(stdout);
    QElapsedTimer time;time.start();
    update.install();
    wait([&]{return ended || update.state()==State::Failed;},"no end",300000);
    check(ended,update.problem());
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(place.path(),{"--check-runtime"});
    check(p.waitForFinished(60000) && !p.exitCode(),"the installed version does not start: "+p.errorString());
    std::printf("Installed in %lld ms: %s\n",static_cast<long long>(time.elapsed()),p.readAll().trimmed().constData());
#ifdef Q_OS_WIN
    // Setup wrote its entry for this account. It goes with the program.
    p.start(place.root+"/unins000.exe",{"/VERYSILENT","/SUPPRESSMSGBOXES","/NORESTART"});
    check(p.waitForFinished(120000) && !p.exitCode(),"it does not uninstall");
#endif
}
int play(int argc,char **argv,const QString &version,const QString &role) {
    const QByteArray first=argc>1?argv[1]:"";
    if (role.startsWith("hold-") && argc==3) { // The launch that owns the profile, as main() makes it.
        QCoreApplication app(argc,argv);
        QCoreApplication::setApplicationVersion(version);
        const auto profile=app.arguments().at(1);
        QLockFile lock(profile+"/instance.lock");
        if (!lock.tryLock(0)) return 4;
        QLocalServer leaving;
        if (role=="hold-polite") {
            TakeOver::note(profile);
            if (!leaving.listen(app.arguments().at(2)+"-quit")) return 5;
            QObject::connect(&leaving,&QLocalServer::newConnection,&app,[]{QCoreApplication::exit(0);});
        }
#ifndef Q_OS_WIN
        if (role=="hold-stubborn") std::signal(SIGTERM,SIG_IGN);
#endif
        std::puts("held");std::fflush(stdout);
        return app.exec();
    }
    if (first=="--linger") {std::puts("here");std::fflush(stdout);QThread::sleep(60);return 0;}
    if (first=="--check-runtime") {
        if (role=="broken") {std::fputs("error while loading shared libraries: libQt7Core.so.7\n",stderr);return 127;}
        std::printf("%s %s arm64\n",qPrintable(QCoreApplication::applicationName()),qPrintable(version));
        return 0;
    }
    if (role=="mute") return 1;
    if (role=="late") QThread::msleep(4000);
    if (!Handover::arriving(argc,argv)) return 0;
    QByteArray line=version.toUtf8();
    for (int i=1;i<argc;++i) if (!qstrcmp(argv[i],Startup::background)) line+=" hidden";
    QFile diary(qEnvironmentVariable("FLUX_UPDATE_DIARY"));
    if (diary.open(QIODevice::WriteOnly|QIODevice::Append)) diary.write(line+"\n");
    diary.close();
    if (role=="crash") return 3;
    if (role=="hang") QThread::sleep(60);
    QThread::msleep(300);
    Handover::settled();
    QThread::msleep(200);
    return 0;
}
}
int main(int argc,char **argv) {
    QCoreApplication::setOrganizationName("FluxDesk");
    // Each run has its own profile, so that several can go on at once. Copies get its name from the environment.
    if (!qEnvironmentVariableIsSet("FLUX_UPDATE_RUN")) qputenv("FLUX_UPDATE_RUN",QByteArray::number(QCoreApplication::applicationPid()));
    QCoreApplication::setApplicationName("FluxDesk Update Check "+qEnvironmentVariable("FLUX_UPDATE_RUN"));
    QCoreApplication::setApplicationVersion("1.0.0");
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    if (argc>1 && !qstrcmp(argv[1],"/VERYSILENT")) {
        QCoreApplication app(argc,argv);
        const auto role=qgetenv("FLUX_UPDATE_ROLE");
        const auto to=QDir::fromNativeSeparators(app.arguments().last().mid(5));
        if (role=="refuse" || app.arguments().size()!=5 || !app.arguments().last().startsWith("/DIR=")) return 3;
        install(to,"1.1.0",role);
        return 0;
    }
    if (const auto home=qEnvironmentVariable("FLUX_UPDATE_HOME");!home.isEmpty()) QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home);
    {   // A copy that plays a version?
        QCoreApplication probe(argc,argv);
        const auto role=read(QCoreApplication::applicationDirPath()+"/role.txt").split('\n');
        if (role.size()==2) return play(argc,argv,role[0],role[1]);
    }
    try {
        QTemporaryDir home;
        qputenv("FLUX_UPDATE_HOME",home.path().toUtf8());
        QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home.path());
        // Copies of this program find its libraries here.
        qputenv("PATH",QDir::toNativeSeparators(QFileInfo(argv[0]).absolutePath()).toUtf8()+(QDir::listSeparator().toLatin1())+qgetenv("PATH"));
        QApplication app(argc,argv);
        styleApp();
        if (app.arguments().contains("--live")) {
            // The release says who it is, and this has to match.
            QCoreApplication::setApplicationName(Update::Build::current(Update::Way::Files).lite?"FluxDesk Lite":"FluxDesk");
            QCoreApplication::setApplicationVersion("0.9.0");
            app.arguments().contains("--beside")?liveBeside():live();
            QDir(Update::folder()).removeRecursively();
            return 0;
        }
        QString only,pictures;
        for (int i=1;i+1<argc;++i) {
            if (!qstrcmp(argv[i],"--preview")) QDir().mkpath(pictures=QString::fromLocal8Bit(argv[i+1]));
            if (!qstrcmp(argv[i],"--only")) only=argv[i+1];
        }
        const auto profile=qScopeGuard([]{QDir(QFileInfo(Update::folder()).path()).removeRecursively();});
        const std::pair<const char *,std::function<void()>> parts[]{{"versions",versions},{"files",fileChanges},{"update",[&]{wholeUpdate(pictures);}},
            {"refusals",[&]{refusals(pictures);}},{"looking",[&]{looking(pictures);}},{"handover",handOvers},
#ifndef Q_OS_WIN
            {"image",[&]{image(pictures);}},
#endif
            {"beside",[&]{beside(pictures);}},{"takeover",[&]{takeOver(pictures);}},{"badge",[&]{badge(pictures);}}};
        for (const auto &[name,run]:parts) if (only.isEmpty() || only==name) {
            QElapsedTimer time;time.start();
            run();
            std::printf("%s: passed in %lld ms\n",name,static_cast<long long>(time.elapsed()));std::fflush(stdout);
        }
    } catch (const std::exception &e) {std::fprintf(stderr,"FAILED: %s\n",e.what());return 1;}
    return 0;
}
