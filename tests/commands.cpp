// The commands of the app, such as --set-password and --silent-setup. This
// program plays three parts: the check itself, the command that someone runs,
// and the FluxDesk that is open meanwhile. All of them have one profile and one
// home in a temporary folder, never those of the account. On Windows what opens
// at sign-in stays out, as that is kept in the account's registry.
#include "trusted.h"
#include "commands.h"
#include "entrance.h"
#include "home.h"
#include "pake.h"
#include "design.h"
#include "startup.h"
#include "update.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStringEncoder>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <stdexcept>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif
#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <unistd.h>
#endif
using namespace flux;
using Commands::Source;
namespace {
void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
QByteArray read(const QString &path) {QFile f(path);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();}
void write(const QString &path,const QByteArray &data) {QFile f(path);check(f.open(QIODevice::WriteOnly) && f.write(data)==data.size(),"could not write "+path);}
QString home;
struct Ran {int code=-1;QString out,problem;};
// Runs a command as someone would, while this program goes on.
Ran command(const QStringList &arguments,const QByteArray &input={}) {
    QProcess process;
    QEventLoop loop;
    QObject::connect(&process,&QProcess::finished,&loop,&QEventLoop::quit);
    QTimer::singleShot(60000,&loop,&QEventLoop::quit);
    process.start(QCoreApplication::applicationFilePath(),arguments);
    check(process.waitForStarted(),"the command does not start");
    process.write(input);process.closeWriteChannel();
    if (process.state()!=QProcess::NotRunning) loop.exec();
    check(process.state()==QProcess::NotRunning && process.exitStatus()==QProcess::NormalExit,"the command did not end by itself: "+arguments.join(' '));
    return {process.exitCode(),QString::fromUtf8(process.readAllStandardOutput()),QString::fromUtf8(process.readAllStandardError())};
}
void expect(const Ran &ran,int code,const QString &says) {
    check(ran.code==code && (ran.out+ran.problem).contains(says),QString("expected %1 and \"%2\", got %3: %4%5").arg(code).arg(says).arg(ran.code).arg(ran.out,ran.problem));
}
void forget() {QSettings().clear();QSettings().sync();Entrance::save({});}
bool opens(const Pake::Record &record,const QString &password) {
    return record.valid() && Pake::record(Pake::secret(password,record.salt),record.salt).pack()==record.pack();
}
const QByteArray whole=R"({"format":1,"settings":{"mode":"lossless","resolution":1080,"fps":60,"mbps":45,"internet":false,"resumeSeconds":300,
    "tailscaleComputers":false,"openAtSignIn":false,"keepAwake":false,"checkForUpdates":false,"statistics":false,"language":"de","teamOrigin":"https://desk.example.com",
    "viewersChoosePicture":false,"addresses":{"only":["192.168.1.0/24","10.0.0.7"]}},
    "password":"correct horse battery","unattended":true})";

void files() {
    QString why;
    const auto good=Commands::parse(whole,Source::Setup,&why);
    check(bool(good),why);
    check(good->settings.size()==15 && good->setting("addresses")=="only\n192.168.1.0/24\n10.0.0.7\n" && good->setting("viewersChoosePicture")==false &&
          good->setting("mode")==2 && good->setting("rate")==1 && good->setting("resolution")==1080 && good->setting("mbps")==45 &&
          good->setting("statistics/share")==false && good->setting("teamOrigin")=="https://desk.example.com" && *good->unattended && good->password &&
          opens(Pake::Record::unpack(*good->password),"correct horse battery"),"a setup file was not read right");
    check(!good->setting("reconnect/entrance").isValid(),"something is there that nobody asked for");
    // What goes to a FluxDesk that is open does not hold the password.
    check(!good->pack().contains("horse"),"the password itself goes to the other one");
    const auto again=Commands::parse(good->pack(),Source::Setup,&why);
    check(again && again->settings==good->settings && again->password==good->password && again->unattended==good->unattended,"a change differs once it was packed: "+why);
    const auto gone=Commands::parse(R"({"format":1,"password":null})",Source::Setup,&why);
    check(gone && gone->password && gone->password->isEmpty(),"null does not take the password away");
    const auto passed=Commands::parse(gone->pack(),Source::App,&why);
    check(passed && passed->password && passed->password->isEmpty(),"the one that is open keeps the password");
    // Relays and the proxy, with what they want to hear.
    const auto ways=Commands::parse(R"({"format":1,"relays":{"use":"own","list":[{"url":"relay.example.org","token":"key-1"}],
        "proxy":{"kind":"socks5","host":"10.0.0.1","port":1080,"user":"me","password":"p@ss"}}})",Source::Setup,&why);
    check(ways && ways->relays && ways->relays->source==Relays::Source::Own && ways->relays->own.value(0)==Relays::Relay{"https://relay.example.org","key-1"} &&
          ways->relays->proxy==Relays::Proxy{Relays::Proxy::Socks,"10.0.0.1",1080,"me","p@ss"},"relays were not read right: "+why);
    const auto carried=Commands::parse(ways->pack(),Source::App,&why);
    check(carried && carried->relays==ways->relays,"relays differ once they were packed: "+why);
    const auto shown=QJsonDocument(Relays::toFile(*ways->relays,false)).toJson();
    check(shown.contains("relay.example.org") && !shown.contains("key-1") && !shown.contains("p@ss"),"a file without secrets has some");
    // What a file leaves out stays as it is, also on the way to the one that is open.
    check(Relays::save(*ways->relays),"could not save relays");
    for (const auto *part:{R"({"format":1,"relays":{"use":"public"}})",R"({"format":1,"relays":{"use":"public","proxy":{"kind":"none"}}})",R"({"format":1,"relays":{"use":"public","list":[]}})"}) {
        const auto some=Commands::parse(part,Source::Setup,&why);check(some && some->relays,why);
        const auto there=Commands::parse(some->pack(),Source::App,&why);check(there && there->relays==some->relays,"what a file leaves out is lost on the way: "+why);
        const auto all=Relays::completed(*there->relays);
        const QByteArray text(part);
        check(all.source==Relays::Source::Public && (all.own==ways->relays->own)!=text.contains("list") && (all.proxy==ways->relays->proxy)!=text.contains("proxy"),"a file took away what it does not name: "+text);
    }
    check(Relays::save({}),"could not forget the relays");
    // One part of a setup tells the next that the password goes. No export says so.
    check(Commands::parse(gone->pack(),Source::Setup,&why) && !Commands::parse(gone->pack(),Source::Export,&why),"an empty password");
    // Notepad and PowerShell mark their encodings.
    for (const auto encoding:{QStringConverter::Utf8,QStringConverter::Utf16LE,QStringConverter::Utf16BE}) {
        QStringEncoder encoder(encoding,QStringConverter::Flag::WriteBom);
        check(bool(Commands::parse(encoder(R"({"format":1,"settings":{"mbps":5}})"),Source::Export,&why)),"an encoding is not read: "+why);
    }
    const struct {const char *text;Source source;const char *says;} wrong[]{
        {"",Source::Setup,"not JSON"},{"[]",Source::Setup,"format"},{"{\"format\":2}",Source::Setup,"format"},{"{\"format\":\"1\"}",Source::Setup,"format"},{"{\"settings\":{}}",Source::Setup,"format"},
        {"{\"format\":1,\"settings\":[]}",Source::Setup,"\"settings\" takes"},{"{\"format\":1,\"settings\":{\"mode\":3}}",Source::Setup,"\"mode\" takes motion"},
        {"{\"format\":1,\"settings\":{\"fps\":61}}",Source::Setup,"\"fps\" takes 30"},{"{\"format\":1,\"settings\":{\"mbps\":4}}",Source::Setup,"from 5 to 500"},
        {"{\"format\":1,\"settings\":{\"mbps\":50.5}}",Source::Setup,"from 5 to 500"},{"{\"format\":1,\"settings\":{\"mbps\":1e300}}",Source::Setup,"from 5 to 500"},
        {"{\"format\":1,\"settings\":{\"keepAwake\":1}}",Source::Setup,"true or false"},{"{\"format\":1,\"settings\":{\"language\":\"xx\"}}",Source::Setup,"\"language\" takes"},
        {"{\"format\":1,\"settings\":{\"teamOrigin\":\"http://desk.example.com\"}}",Source::Setup,"\"teamOrigin\" takes"},
        {"{\"format\":1,\"settings\":{\"teamOrigin\":\"https://a@desk.example.com/x?y\"}}",Source::Setup,"\"teamOrigin\" takes"},
        {"{\"format\":1,\"settings\":{\"addresses\":\"nobody\"}}",Source::Setup,"\"addresses\" takes"},{"{\"format\":1,\"settings\":{\"addresses\":{\"only\":[]}}}",Source::Setup,"\"addresses\" takes"},
        {"{\"format\":1,\"settings\":{\"addresses\":{\"only\":[\"10.0.0.1\",\"here\"]}}}",Source::Setup,"\"addresses\" takes"},{"{\"format\":1,\"settings\":{\"addresses\":{\"only\":\"10.0.0.1\"}}}",Source::Setup,"\"addresses\" takes"},
        {"{\"format\":1,\"settings\":{\"addresses\":{\"only\":[\"10.0.0.1\"],\"except\":[\"10.0.0.2\"]}}}",Source::Setup,"\"addresses\" takes"},{"{\"format\":1,\"settings\":{\"addresses\":{\"only\":[\"10.0.0.1\\nonly\"]}}}",Source::Setup,"\"addresses\" takes"},
        // Never from a file: who may come in, keys, other programs and what a workspace decides.
        {"{\"format\":1,\"settings\":{\"reconnect/allowed\":[]}}",Source::Setup,"\"reconnect/allowed\" is not a setting"},{"{\"format\":1,\"settings\":{\"agents/enabled\":true}}",Source::Setup,"is not a setting"},
        {"{\"format\":1,\"settings\":{\"allowWindowsSecurity\":true}}",Source::Setup,"is not a setting"},{"{\"format\":1,\"settings\":{\"managed/locked\":[]}}",Source::Setup,"is not a setting"},
        {"{\"format\":1,\"settings\":{\"rate\":1}}",Source::Setup,"is not a setting"},{"{\"format\":1,\"entrance\":{}}",Source::Setup,"\"entrance\" is not part"},
        {"{\"format\":1,\"password\":\"short\"}",Source::Setup,"at least 8"},{"{\"format\":1,\"password\":\"password123\"}",Source::Setup,"easy to guess"},{"{\"format\":1,\"password\":12345678}",Source::Setup,"\"password\" takes"},
        {"{\"format\":1,\"password\":\"correct horse battery\"}",Source::Export,"--silent-setup"},{"{\"format\":1,\"unattended\":true}",Source::Export,"--silent-setup"},{"{\"format\":1,\"password\":\"correct horse battery\"}",Source::App,"belongs"},
        {"{\"format\":1,\"unattended\":\"yes\"}",Source::Setup,"\"unattended\" takes"},{"{\"format\":1,\"person\":\"\"}",Source::Setup,"\"person\" takes"},
        {"{\"format\":1,\"passwordRecord\":\"AAAA\"}",Source::Export,"\"passwordRecord\" takes"},{"{\"format\":1,\"passwordRecord\":\"!\"}",Source::Export,"\"passwordRecord\" takes"},{"{\"format\":1,\"passwordRecord\":\"\"}",Source::Export,"is empty"},
        {"{\"format\":1,\"relays\":[]}",Source::Setup,"\"relays\""},{"{\"format\":1,\"relays\":{\"use\":\"mine\"}}",Source::Setup,"\"use\" takes"},
        {"{\"format\":1,\"relays\":{\"use\":\"own\"}}",Source::Setup,"at least one"},{"{\"format\":1,\"relays\":{\"use\":\"own\",\"list\":[{\"url\":\"http://a.example\"}]}}",Source::Setup,"\"relays\": "},
        {"{\"format\":1,\"relays\":{\"use\":\"public\",\"list\":3}}",Source::Setup,"\"list\" takes"},{"{\"format\":1,\"relays\":{\"use\":\"public\",\"more\":1}}",Source::Setup,"\"more\""},
        {"{\"format\":1,\"relays\":{\"use\":\"public\",\"proxy\":{\"kind\":\"ftp\"}}}",Source::Setup,"\"proxy\" needs"},{"{\"format\":1,\"relays\":{\"use\":\"public\",\"proxy\":{\"kind\":\"http\"}}}",Source::Setup,"\"relays\": "},
        {"{\"format\":1,\"version\":1}",Source::Setup,"\"version\" takes text"},{"{\"format\":1} x",Source::Setup,"not JSON"},{"{\"format\":1,\"settings\":{\"\\u001b[2Jx\":1}}",Source::Setup,"\"?[2Jx\""}};
    for (const auto &w:wrong) {
        why.clear();
        check(!Commands::parse(w.text,w.source,&why) && why.contains(w.says),QString("%1 gave: %2").arg(w.text,why));
    }
    check(!Commands::parse("\xff\xfe\x00",Source::Setup,&why) && !Commands::parse("{\"format\":1,\"program\":\"\xc3\x28\"}",Source::Setup,&why) && why.contains("UTF-8"),"took broken text");
    check(!Commands::parse(QByteArray(Commands::longest+1,' '),Source::Setup,&why) && why.contains("too large"),"took a file that is too large");
    check(!Commands::parse("{\"format\":1,\"settings\":"+QByteArray(100000,'[')+"}",Source::Setup,&why),"took endless lists");
    // Whatever is changed in a file, it is read as a whole or not at all.
    auto *dice=QRandomGenerator::global();
    auto text=whole;
    text.replace("\"password\":\"correct horse battery\",","");
    for (int i=0;i<4000;++i) {
        auto t=text;
        for (int n=dice->bounded(3)+1;n--;) {
            const auto at=dice->bounded(int(t.size()));
            if (dice->bounded(2)) t[at]=char(dice->bounded(256));else t.remove(at,dice->bounded(20));
            if (t.isEmpty()) t=" ";
        }
        why.clear();
        const auto change=Commands::parse(t,Source::Setup,&why);
        check(change?change->settings.size()<=15 && change->setting("mbps").toInt()<=500:!why.isEmpty(),"neither a change nor a reason");
    }
}
// A file or a program that decides about the whole computer.
void trusted() {
#ifndef Q_OS_WIN
    QTemporaryDir folder;
    const QDir top(QFileInfo(folder.path()).canonicalFilePath());
    // As with sudo: what belongs to that person is as good as what belongs to root.
    qunsetenv("SUDO_UID");
    top.mkpath("in/deep");write(top.filePath("in/setup.json"),"{}");write(top.filePath("in/deep/part"),"x");
    // Where root runs this, as in a container, its files go to someone else first.
    const uid_t person=::geteuid()?::geteuid():1;
    if (!::geteuid()) for (const char *name:{"in","in/deep","in/deep/part","in/setup.json"}) check(!::chown(QFile::encodeName(top.filePath(name)).constData(),person,gid_t(-1)),"chown");
    check(!Trusted::changeable(top.filePath("in/setup.json")).isEmpty(),"a file of someone else decides for root");
    qputenv("SUDO_UID",QByteArray::number(person));
    const auto undo=qScopeGuard([]{qunsetenv("SUDO_UID");});
    const auto mode=[&](const char *name,int bits){check(!::chmod(QFile::encodeName(top.filePath(name)).constData(),mode_t(bits)),"chmod");};
    const auto loose=[&](const char *name){return Trusted::changeable(top.filePath(name));};
    mode("in",0755);mode("in/deep",0755);mode("in/deep/part",0644);mode("in/setup.json",0644);
    check(loose("in/setup.json").isEmpty() && loose("in").isEmpty(),"a safe file is not taken: "+loose("in")+loose("in/setup.json"));
    mode("in/setup.json",0666);check(loose("in/setup.json")==top.filePath("in/setup.json"),"a file that everyone can change");
    mode("in/setup.json",0644);mode("in/deep/part",0666);check(loose("in")==top.filePath("in/deep/part") && loose("in/setup.json").isEmpty(),"a program with a part that everyone can change");
    mode("in/deep/part",0644);mode("in",0777);check(loose("in/setup.json")==top.filePath("in") && loose("in/deep/part")==top.filePath("in"),"a folder that everyone can change");
    // As /tmp: nobody can put another file in the place of this one.
    mode("in",01777);check(loose("in/setup.json").isEmpty() && !loose("in").isEmpty(),"a folder such as /tmp");
    mode("in",0755);check(QFile::link(top.filePath("in/setup.json"),top.filePath("link")) && loose("link").isEmpty(),"a link");
    mode("in/setup.json",0666);check(loose("link")==top.filePath("in/setup.json"),"a link to a file that everyone can change");
    check(!loose("nothing").isEmpty(),"what is not there");
    QString why;
    write(top.filePath("secret"),"old");mode("secret",0644);
    check(Trusted::write(top.filePath("secret"),"new",&why),why);
    struct stat st{};
    check(!::stat(QFile::encodeName(top.filePath("secret")).constData(),&st) && (st.st_mode&0777)==0600,"others can read a file with secrets");
    check(!Trusted::write(top.filePath("no/such/folder"),"x",&why) && !why.isEmpty(),"a file nowhere");
#endif
}
void alone() {
    forget();
    expect(command({"--version"}),0,QCoreApplication::applicationName());
    expect(command({"--help"}),0,"--silent-setup FILE");
    expect(command({"--status","now"}),2,"Usage");expect(command({"--open-at-sign-in","maybe"}),2,"on|off");expect(command({"--export-settings"}),2,"FILE");
    expect(command({"--set-password"},"correct horse battery\r\n"),0,"is set");
    QSettings().sync();
    check(opens(Entrance::settings().password,"correct horse battery"),"another password was set");
    const auto before=Entrance::settings().pack();
    for (const char *bad:{"","\n","short\n","password123\n","\xff\xff\xff\xff\xff\xff\xff\xff\n"}) {
        expect(command({"--set-password"},bad),2,"Nothing was changed");
        check(Entrance::settings().pack()==before,"a password that was refused changed something");
    }
    const auto now=QJsonDocument::fromJson(command({"--status"}).out.toUtf8()).object();
    check(now["format"]==1 && now["password"]==true && now["running"]==false && now["visited"].isNull() && now["version"]==QCoreApplication::applicationVersion() &&
          now["beforeSignIn"].isObject() && !QJsonDocument(now).toJson().contains(QCoreApplication::applicationName().toUtf8()+"\\n"),"the status is not right: "+QJsonDocument(now).toJson());
    // An export has no secrets unless someone asks for them, and then nobody else can read it.
    QSettings().setValue("mbps",45);QSettings().setValue("mode",1);QSettings().setValue("agents/key","secret");QSettings().sync();
    const auto file=home+"/settings.json",secret=home+"/with secrets.json";
    expect(command({"--export-settings",file}),0,"Wrote");
    expect(command({"--export-settings",secret,"--with-secrets"}),0,"Wrote");
    auto plain=QJsonDocument::fromJson(read(file)).object();
    check(plain["settings"].toObject()["mbps"]==45 && plain["settings"].toObject()["mode"]=="studio" && plain["settings"].toObject()["fps"]==120 && !plain["settings"].toObject().contains("statistics") &&
          !plain.contains("passwordRecord") && !read(file).contains("secret"),"the export is not right: "+read(file));
    check(read(secret).contains("passwordRecord") && !read(secret).contains("horse") && !read(secret).contains("\"secret\""),"the export with secrets is not right");
#ifndef Q_OS_WIN
    check(!(QFile::permissions(secret)&(QFile::ReadGroup|QFile::WriteGroup|QFile::ReadOther|QFile::WriteOther)),"others can read the secrets");
#endif
    // The other computer takes them, and with them the same password.
    forget();
#ifdef Q_OS_WIN
    for (const auto &name:{file,secret}) { // Leaves the account's startup entry alone.
        auto o=QJsonDocument::fromJson(read(name)).object();
        auto s=o["settings"].toObject();s.remove("openAtSignIn");o["settings"]=s;write(name,QJsonDocument(o).toJson());
    }
#endif
    expect(command({"--import-settings",secret}),0,"in place");
    QSettings().sync();
    check(QSettings().value("mbps")==45 && QSettings().value("mode")==1 && opens(Entrance::settings().password,"correct horse battery"),"the import is not complete");
    expect(command({"--clear-password"}),0,"no permanent password");
    check(!Entrance::settings().open(),"the password is still there");
    // One wrong value, and nothing changes.
    write(file,R"({"format":1,"settings":{"mbps":200,"fps":50}})");
    expect(command({"--import-settings",file}),2,"\"fps\" takes");
    expect(command({"--import-settings",home+"/not there"}),2,"Could not read");
    QSettings().sync();
    check(QSettings().value("mbps")==45,"half of a wrong file was taken");
    expect(command({"--silent-setup","-"},R"({"format":1,"settings":{"mbps":200,"language":""},"password":"nine lives of a cat"})"),0,"setup is done");
    QSettings().sync();
    check(QSettings().value("mbps")==200 && !QSettings().contains("language") && opens(Entrance::settings().password,"nine lives of a cat"),"the setup is not complete");
#ifndef Q_OS_WIN
    if (::geteuid()) {
        // Before anything else, so that a setup is not half done.
        expect(command({"--silent-setup","-"},R"({"format":1,"settings":{"mbps":100},"unattended":true})"),3,"administrator");
        expect(command({"--silent-setup","-"},R"({"format":1,"settings":{"mbps":100},"person":"somebody"})"),3,"administrator");
        expect(command({"--unattended","off"}),3,"sudo");expect(command({"--remove-setup"}),3,"sudo");
        QSettings().sync();
        check(QSettings().value("mbps")==200,"a setup without an administrator changed something");
    }
    expect(command({"--open-at-sign-in","on"}),0,"opens at sign-in");
    check(Startup::wanted() && Startup::enabled(),"it does not open at sign-in");
    expect(command({"--open-at-sign-in","off"}),0,"does not open");
    QSettings().sync();
    check(!Startup::wanted() && !Startup::enabled(),"it still opens at sign-in");
#endif
    // A workspace decides who comes in.
    QSettings().setValue("managed/locked",QStringList{"savedAccess","allowInternet"});
    QSettings().setValue("managed/settings",R"({"savedAccess":false,"allowInternet":true})");QSettings().sync();
    expect(command({"--set-password"},"correct horse battery\n"),4,"workspace");
    expect(command({"--import-settings","-"},R"({"format":1,"settings":{"mbps":300,"internet":false}})"),4,"\"internet\"");
    QSettings().sync();
    check(QSettings().value("mbps")==200,"what a workspace refused was half done");
}
void running() {
    forget();
    QDir().mkpath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    QLockFile lock(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("instance.lock"));
    check(lock.tryLock(0),"no lock");
    // As an earlier version, which has no ear for commands.
    expect(command({"--set-password"},"correct horse battery\n"),5,"did not answer");
    check(QJsonDocument::fromJson(command({"--status"}).out.toUtf8()).object()["running"]==true,"the status does not see the one that is open");
    QList<QJsonObject> heard;
    QJsonObject reply{{"done",true},{"visited",true},{"sessions",2}};
    Commands::Door door([&](const QJsonObject &question){heard<<question;return reply;});
    check(door.listen(),"the door does not open");
    expect(command({"--set-password"},"correct horse battery\n"),0,"is set");
    const auto change=heard.value(0)["change"].toObject();
    check(heard.size()==1 && opens(Pake::Record::unpack(QByteArray::fromBase64(change["passwordRecord"].toString().toLatin1())),"correct horse battery") &&
          !QJsonDocument(heard[0]).toJson().contains("horse"),"the change did not arrive, or with the password itself");
    QSettings().sync();
    check(!Entrance::settings().open(),"the command changed the settings behind the back of the one that is open");
    expect(command({"--set-password"},"short\n"),2,"at least 8");
    check(heard.size()==1,"a refused password went on");
    const auto now=QJsonDocument::fromJson(command({"--status"}).out.toUtf8()).object();
    check(now["running"]==true && now["visited"]==true && now["sessions"]==2,"the status does not say what the one that is open knows");
    reply=QJsonObject{{"done",false},{"code",4},{"why","A workspace says no."}};
    expect(command({"--clear-password"}),4,"says no");
    reply=QJsonObject{{"done",false},{"code",77}};
    expect(command({"--clear-password"}),1,"");
    reply=QJsonObject{{"done",true},{"note","Later."}};
    expect(command({"--clear-password"}),0,"Later.");
    // Nothing to change still tells it to look again who answers now.
    const auto quiet=heard.size();
    expect(command({"--silent-setup","-"},R"({"format":1})"),0,"done");
    check(heard.size()==quiet+1 && heard.last()["ask"]=="change","the one that is open was not told");
    // Someone who only connects, sends nonsense or sends without an end is not heard.
    const auto before=heard.size();
    for (const QByteArray &text:{QByteArray(),QByteArray("\n"),QByteArray("nonsense\n"),QByteArray(Commands::longest+2,'x')}) {
        QLocalSocket client;
        client.connectToServer(Commands::instance(true));
        check(client.waitForConnected(2000),"the door is closed");
        client.write(text);client.flush();
        QEventLoop loop;QTimer::singleShot(100,&loop,&QEventLoop::quit);loop.exec();
    }
    for (int i=int(before);i<heard.size();++i) check(heard[i].isEmpty(),"nonsense became a question");
}
void window() {
    forget();
    QDir().mkpath(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    QLockFile lock(QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("instance.lock"));
    check(lock.tryLock(0),"no lock");
    Home home;
    Commands::Door door([&](const QJsonObject &question){return home.obey(question);});
    check(door.listen(),"the door does not open");
    QByteArray text=R"({"format":1,"settings":{"mode":"lossless","resolution":720,"fps":30,"mbps":45,"internet":false,"resumeSeconds":300,"tailscaleComputers":false,"keepAwake":false,)"
                    R"("checkForUpdates":false,"language":"de","teamOrigin":"https://desk.example.com"},"password":"nine lives of a cat"})";
    expect(command({"--silent-setup","-"},text),0,"language");
    check(!home.isVisible(),"the window came up");
    const auto on=[&](const char *name){auto *box=home.findChild<QCheckBox *>(name);check(box,QString("no switch ")+name);return box->isChecked();};
    QSettings prefs;
    check(prefs.value("mode")==2 && prefs.value("resolution")==720 && prefs.value("rate")==0 && prefs.value("mbps")==45 && prefs.value("publicRelays")==false && prefs.value("resumeSeconds")==300 &&
          prefs.value("language")=="de" && prefs.value("teamOrigin")=="https://desk.example.com" && !Update::automatic(),"the settings did not change");
    check(home.findChild<QComboBox *>("resolution")->currentData()==720 && home.findChild<QComboBox *>("frameLimit")->currentIndex()==0 && home.findChild<QComboBox *>("resumeVisits")->currentData()==300 &&
          home.findChild<QComboBox *>("language")->currentData()=="de" && !on("publicRelays") && !on("tailscaleComputers") && !on("keepAwake"),"Settings shows something else");
    check(opens(Entrance::settings().password,"nine lives of a cat"),"the password did not change");
    expect(command({"--clear-password"}),0,"no permanent password");
    check(!Entrance::settings().open(),"the password is still there");
    // Later changes in the window keep what the command brought.
    home.findChild<QComboBox *>("frameLimit")->setCurrentIndex(2);
    check(prefs.value("mbps")==45 && prefs.value("rate")==2,"the window went back to what it had");
    const auto now=QJsonDocument::fromJson(command({"--status"}).out.toUtf8()).object();
    check(now["running"]==true && now["visited"]==false && now["sessions"]==0,"the status of the window is not right");
    prefs.setValue("managed/locked",QStringList{"savedAccess"});prefs.setValue("managed/settings",R"({"savedAccess":false})");prefs.sync();
    expect(command({"--set-password"},"correct horse battery\n"),4,"workspace");
    check(home.obey({{"ask","anything"}})["code"]==2 && home.obey({})["code"]==2 && home.obey({{"ask","change"},{"change",QJsonObject{{"format",1},{"password","correct horse battery"}}}})["code"]==2,"took what it does not know");
}
}
int main(int argc,char **argv) {
    // Everything stays in one folder, also what the commands do.
    std::unique_ptr<QTemporaryDir> folder;
    if (!qEnvironmentVariableIsSet("FLUX_COMMANDS_HOME")) {
        folder=std::make_unique<QTemporaryDir>();
        const auto path=folder->path().toUtf8();
        qputenv("FLUX_COMMANDS_HOME",path);qputenv("HOME",path);
        for (const char *name:{"XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_CONFIG_DIRS"}) qputenv(name,path+"/"+name);
    }
    home=qEnvironmentVariable("FLUX_COMMANDS_HOME");
    QCoreApplication::setOrganizationName("FluxDesk");
    // The folder's name keeps two runs at once apart, also where the socket has a common place.
    QCoreApplication::setApplicationName("FluxDesk Commands Check "+QFileInfo(home).fileName());
    QCoreApplication::setApplicationVersion("1.2.3");
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    for (const auto scope:{QSettings::UserScope,QSettings::SystemScope}) QSettings::setPath(QSettings::IniFormat,scope,home+(scope==QSettings::UserScope?"/user":"/everyone"));
    if (const int code=Commands::run(argc,argv);code>=0) return code;
#ifndef Q_OS_WIN
    // As root, a command is for someone else or for everyone, and this has no other accounts.
    bool reads=false;
    for (int i=1;i<argc;++i) reads|=!qstrcmp(argv[i],"files");
    if (!::geteuid() && !reads) {std::puts("Skipped, as this runs as root.");return 77;}
#endif
    const auto profile=qScopeGuard([]{QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();});
    try {
        QApplication app(argc,argv);
        styleApp();
        QString only;
        for (int i=1;i+1<argc;++i) if (!qstrcmp(argv[i],"--only")) only=argv[i+1];
        const std::pair<const char *,void (*)()> parts[]{{"files",[]{files();trusted();}},{"alone",alone},{"running",running},{"window",window}};
        for (const auto &[name,part]:parts) if (only.isEmpty() || only==name) {part();std::printf("%s: passed\n",name);std::fflush(stdout);}
    } catch (const std::exception &e) {std::fprintf(stderr,"FAILED: %s\n",e.what());return 1;}
    return 0;
}
