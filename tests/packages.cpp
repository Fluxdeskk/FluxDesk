// Signed packages, workflows and the device key store, with fake package tools,
// temporary settings and a test-only credential service. Nothing is installed.
#include "managed.h"
#include "packages.h"
#include "secretstore.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QTemporaryDir>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
QJsonObject json(const char *text) {
    const auto document=QJsonDocument::fromJson(text);
    check(document.isObject(),"fixture JSON");
    return document.object();
}
QStringList line(const Packages::Command &command) {return QStringList{command.program}+command.arguments;}
QList<QStringList> lines(const char *entry,bool root=false,const QString &file={},QString *problem=nullptr) {
    QString local;
    QList<QStringList> result;
    for (const auto &command:Packages::commands(json(entry),file,root,problem?problem:&local)) result<<line(command);
    return result;
}

void entries() {
    const char *valid[]{
        R"({"id":"firefox-win","title":"Firefox","manager":"winget","package":"Mozilla.Firefox","source":"winget","action":"upgrade","timeout":600})",
        R"({"id":"agent-msi","title":"Agent","manager":"msi","file":"agent.msi","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","timeout":600})",
        R"({"id":"agent-pkg","title":"Agent","manager":"pkg","file":"Agent.PKG","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","timeout":7200,"approval":true})",
        R"({"id":"wget","title":"wget","manager":"brew","package":"homebrew/core/wget","timeout":60})",
        R"({"id":"firefox","title":"Firefox","manager":"brew","package":"firefox","cask":true,"timeout":60})",
        R"({"id":"curl","title":"curl","manager":"apt","package":"libcurl4+dev.1","timeout":60})",
        R"({"id":"curl-dnf","title":"curl","manager":"dnf","package":"curl","action":"upgrade","timeout":60})",
        R"({"id":"firefox-flatpak","title":"Firefox","manager":"flatpak","package":"org.mozilla.firefox","remote":"flathub","timeout":60})",
        R"({"id":"update-flatpak","title":"Firefox","manager":"flatpak","package":"org.mozilla.firefox","action":"upgrade","timeout":60})"};
    for (const auto *text:valid) check(Packages::check(json(text)).isEmpty(),text);
    const char *invalid[]{
        R"({"id":"x","title":"x","manager":"apt","package":"curl","timeout":60,"args":{}})",
        R"({"id":"x","title":"x","manager":"choco","package":"git","timeout":60})",
        R"({"id":"x","title":"x","manager":"winget","package":"-v","timeout":60})",
        R"({"id":"x","title":"x","manager":"winget","package":"Mozilla.Firefox --override x","timeout":60})",
        R"({"id":"x","title":"x","manager":"apt","package":"Curl","timeout":60})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl\n","timeout":60})",
        R"({"id":"x","title":"x","manager":"brew","package":"wget;rm","timeout":60})",
        R"({"id":"x","title":"x","manager":"brew","package":"../../wget","timeout":60})",
        R"({"id":"x","title":"x","manager":"msi","file":"agent.msi","timeout":60})",
        R"({"id":"x","title":"x","manager":"msi","file":"agent.exe","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","timeout":60})",
        R"({"id":"x","title":"x","manager":"msi","file":"../agent.msi","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","timeout":60})",
        R"({"id":"x","title":"x","manager":"msi","file":"agent.msi","package":"x","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","timeout":60})",
        R"({"id":"x","title":"x","manager":"pkg","file":"a.pkg","action":"upgrade","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","timeout":60})",
        R"({"id":"x","title":"x","manager":"flatpak","package":"org.mozilla.firefox","timeout":60})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","cask":true,"timeout":60})",
        R"({"id":"x","title":"x","manager":"brew","package":"wget","source":"winget","timeout":60})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","action":"remove","timeout":60})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","action":5,"timeout":60})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","timeout":0})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","timeout":7201})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","timeout":1.5})",
        R"({"id":"x","title":"x","manager":"apt","package":"curl","timeout":"60"})",
        R"({"id":"Bad ID","title":"x","manager":"apt","package":"curl","timeout":60})"};
    for (const auto *text:invalid) check(!Packages::check(json(text)).isEmpty(),text);
    check(Packages::platform("winget")=="windows" && Packages::platform("pkg")=="macos" && Packages::platform("flatpak")=="linux"
          && Packages::platform("choco").isEmpty() && Packages::filed("msi") && !Packages::filed("brew"),"package platforms");
}

void commands() {
    // Fake tools: every lookup succeeds except dnf, so a missing manager is reported instead of run.
    QString missing="dnf";
    Packages::setLocator([&missing](const QString &tool){return tool==missing?QString():"/fake/"+tool;});
    check(lines(R"({"id":"f","title":"f","manager":"winget","package":"Mozilla.Firefox","source":"winget","action":"upgrade","timeout":60})")
          ==QList<QStringList>{{"/fake/winget","upgrade","--id","Mozilla.Firefox","--exact","--silent","--accept-package-agreements",
                                "--accept-source-agreements","--source","winget"}},"winget command");
    const auto native=QDir::toNativeSeparators("/stage/agent.msi");
    check(lines(R"({"id":"a","title":"a","manager":"msi","file":"agent.msi","sha256":"","timeout":60})",false,"/stage/agent.msi")
          ==QList<QStringList>{{"/fake/msiexec","/i",native,"/qn","/norestart"}},"msi command");
    const char *pkg=R"({"id":"a","title":"a","manager":"pkg","file":"agent.pkg","sha256":"","timeout":60})";
    check(lines(pkg,false,"/stage/agent.pkg")==QList<QStringList>{{"/fake/sudo","-n","/fake/installer","-pkg","/stage/agent.pkg","-target","/"}}
          && lines(pkg,true,"/stage/agent.pkg")==QList<QStringList>{{"/fake/installer","-pkg","/stage/agent.pkg","-target","/"}},"pkg command");
    const char *cask=R"({"id":"f","title":"f","manager":"brew","package":"firefox","cask":true,"timeout":60})";
    QString none;
    const auto brew=Packages::commands(json(cask),{},false,&none);
    check(brew.size()==1 && line(brew[0])==QStringList{"/fake/brew","install","--cask","firefox"}
          && brew[0].environment.value("NONINTERACTIVE")=="1","brew command");
    QString problem;
    check(lines(cask,true,{},&problem).isEmpty() && problem=="Homebrew does not run as root.","brew as root");
    const auto apt=Packages::commands(json(R"({"id":"c","title":"c","manager":"apt","package":"curl","action":"upgrade","timeout":60})"),{},false,&none);
    check(apt.size()==2 && line(apt[0])==QStringList{"/fake/sudo","-n","/fake/apt-get","update","-q"}
          && line(apt[1])==QStringList{"/fake/sudo","-n","/fake/apt-get","install","-y","-q","--only-upgrade","curl"}
          && apt[1].environment.value("DEBIAN_FRONTEND")=="noninteractive","apt commands");
    problem.clear();
    check(lines(R"({"id":"c","title":"c","manager":"dnf","package":"curl","timeout":60})",true,{},&problem).isEmpty()
          && problem=="dnf is not available on this device.","missing manager");
    check(lines(R"({"id":"f","title":"f","manager":"flatpak","package":"org.mozilla.firefox","remote":"flathub","timeout":60})")
          ==QList<QStringList>{{"/fake/flatpak","install","--user","-y","--noninteractive","flathub","org.mozilla.firefox"}}
          && lines(R"({"id":"f","title":"f","manager":"flatpak","package":"org.mozilla.firefox","action":"upgrade","timeout":60})",true)
          ==QList<QStringList>{{"/fake/flatpak","update","--system","-y","--noninteractive","org.mozilla.firefox"}},"flatpak commands");
    missing="sudo";problem.clear();
    check(lines(pkg,false,"/stage/agent.pkg",&problem).isEmpty() && problem=="sudo is not available on this device.","missing sudo");
    Packages::setLocator({});
}

void workflows() {
    const auto manifest=json(R"({"entries":[
        {"id":"cleanup","title":"Clean","kind":"maintenance","platforms":["windows"],"file":"c.ps1","sha256":"","interpreter":"powershell","timeout":60},
        {"id":"inventory","title":"Inventory","kind":"diagnostic","platforms":["windows","macos","linux"],"file":"i.sh","sha256":"","interpreter":"sh","timeout":30}],
      "packages":[{"id":"wget","title":"wget","manager":"brew","package":"wget","timeout":90},
        {"id":"bad","title":"bad","manager":"brew","package":"-x","timeout":90}],
      "workflows":[{"id":"survey","title":"Survey","steps":[{"job":"builtin:system"},{"job":"inventory","args":{}}]},
        {"id":"mac","title":"Mac","onFailure":"continue","steps":[{"job":"inventory"},{"job":"wget"}]},
        {"id":"unknown","title":"x","steps":[{"job":"nothing"}]},
        {"id":"nested","title":"x","steps":[{"job":"survey"}]},
        {"id":"retry","title":"x","onFailure":"retry","steps":[{"job":"inventory"}]},
        {"id":"package-args","title":"x","steps":[{"job":"wget","args":{"x":1}}]},
        {"id":"builtin-args","title":"x","steps":[{"job":"builtin:system","args":{"x":1}}]},
        {"id":"extra","title":"x","steps":[{"job":"wget","when":"now"}]},
        {"id":"invalid-package","title":"x","steps":[{"job":"bad"}]},
        {"id":"empty","title":"x","steps":[]}]})");
    Packages::Workflow flow;
    check(Packages::workflow(manifest,"survey","linux",flow).isEmpty() && flow.kind=="diagnostic" && !flow.proceed && flow.steps.size()==2
          && flow.steps[0].type=="builtin" && flow.steps[1].type=="script" && flow.steps[1].timeout==30,"diagnostic workflow");
    check(Packages::workflow(manifest,"mac","macos",flow).isEmpty() && flow.kind=="maintenance" && flow.proceed
          && flow.steps[1].type=="package" && flow.steps[1].timeout==90,"maintenance workflow");
    check(Packages::workflow(manifest,"mac","windows",flow)=="A workflow step does not support this platform.","workflow platform");
    check(Packages::workflow(manifest,"missing","macos",flow)=="The job does not match the signed library.","unknown workflow");
    for (const auto *id:{"unknown","nested","retry","package-args","builtin-args","extra","invalid-package","empty"})
        check(!Packages::workflow(manifest,id,"macos",flow).isEmpty(),id);
    QJsonArray many;
    for (int i=0;i<21;++i) many.append(QJsonObject{{"job","builtin:system"}});
    check(!Packages::workflow(QJsonObject{{"workflows",QJsonArray{QJsonObject{{"id","long"},{"steps",many}}}}},"long","macos",flow).isEmpty(),"long workflow");
}

void secrets(const QString &root) {
    const QString account="jobs/test/key";
    // A test-only service, so the app's own items are never touched.
    Secrets::setService(QString("FluxDesk test %1").arg(QCoreApplication::applicationPid()));
#ifdef Q_OS_MACOS
    // The login keychain. A session without one, such as a build server, reports the part as skipped.
    if (!Secrets::save(account,"first")) {
        qInfo()<<"Login keychain unavailable, keychain checks skipped";
    } else {
        check(Secrets::location()=="the login keychain" && Secrets::load(account).value=="first","keychain read");
        check(Secrets::save(account,"second") && Secrets::load(account).value=="second","keychain update");
        check(Secrets::remove(account) && Secrets::load(account).state==Secrets::State::Missing && Secrets::remove(account),"keychain removal");
    }
#endif
#ifndef Q_OS_WIN
    Secrets::setFolder(root+"/secrets");
#endif
    check(Secrets::load(account).state==Secrets::State::Missing,"missing secret");
    check(Secrets::save(account,"value") && Secrets::load(account).value=="value","stored secret");
    check(!Secrets::save(account,QByteArray(65537,'x')) && Secrets::load(account).value=="value","oversized secret");
#ifndef Q_OS_WIN
    QStringList files;
    for (QDirIterator it(root+"/secrets",QDir::Files,QDirIterator::Subdirectories);it.hasNext();) files<<it.next();
    check(files.size()==1 && QFile::permissions(files[0])==(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ReadUser|QFileDevice::WriteUser)
          && !files[0].contains("jobs"),"private secret file");
    check(QFile::setPermissions(files[0],QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ReadOther),"widen secret file");
    check(Secrets::load(account).state==Secrets::State::Failed,"readable secret file refused");
    check(QFile::setPermissions(files[0],QFileDevice::ReadOwner|QFileDevice::WriteOwner),"restore secret file");
#endif
    // A device key that an earlier version kept in settings moves to the store once.
    const QByteArray legacy(43,'k');
    QSettings().setValue("jobs/legacy/key",legacy);
    check(Managed::storedKey("jobs/legacy/key")==legacy && !QSettings().contains("jobs/legacy/key")
          && Secrets::load("jobs/legacy/key").value==legacy && Managed::storedKey("jobs/legacy/key")==legacy,"device key migration");
    QSettings().setValue("jobs/broken/key","not a device key");
    check(Managed::storedKey("jobs/broken/key").isEmpty() && Managed::storedKey("jobs/none/key").isEmpty(),"invalid device keys");
    check(Secrets::remove(account) && Secrets::remove("jobs/legacy/key") && Secrets::load("jobs/legacy/key").state==Secrets::State::Missing,
          "secret cleanup");
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir temp;
    if (!temp.isValid()) return 2;
    app.setOrganizationName("FluxDesk");app.setApplicationName("PackageTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    try {
        entries();commands();workflows();secrets(temp.path());
        qInfo()<<"Package entries, install commands, workflows and the device key store passed";
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
}
