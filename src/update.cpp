#include "update.h"
#include "takeover.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include "secretstore.h"
#include "startup.h"
#include "updatefiles.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QSysInfo>
#include <QTemporaryFile>
#include <QThread>
#include <QVersionNumber>
#include <QtConcurrentRun>
#include <optional>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <appmodel.h>
#include <shellapi.h>
#else
#include <csignal>
#include <cerrno>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef Q_OS_MACOS
#include <crt_externs.h>
#include <spawn.h>
#endif
namespace flux {
namespace {
constexpr qint64 answerLimit=1<<20;
constexpr int every=6*3600; // Seconds between two looks.
constexpr char automaticKey[]="checkForUpdates",noticedKey[]="updateNoticed",fromKey[]="updateFrom",failedKey[]="updateFailed";
QString product() {return QString::fromUtf8(brand::name);}
QString megabytes(qint64 bytes) {return QString("%1 MB").arg(qMax<qint64>(1,(bytes+500000)/1000000));}
// "1.2.3" or "v1.2.3". A version for testers, such as 1.2.3-rc1, is never offered.
QString plain(const QString &tag) {
    static const QRegularExpression form("^v?(\\d{1,6}\\.\\d{1,6}\\.\\d{1,6})$");
    return form.match(tag).captured(1);
}
QByteArray hashFile(const QString &path) {
    QFile f(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return f.open(QIODevice::ReadOnly) && hash.addData(&f)?hash.result():QByteArray();
}
template<class Work,class Done> void inBackground(QObject *owner,Work work,Done done) {
    auto *watcher=new QFutureWatcher<decltype(work())>(owner);
    QObject::connect(watcher,&QFutureWatcherBase::finished,owner,[watcher,done]{watcher->deleteLater();done(watcher->result());});
    watcher->setFuture(QtConcurrent::run(std::move(work)));
}
bool canChange(const QString &folder) {
#ifdef Q_OS_WIN
    QTemporaryFile probe(folder+"/.fluxdesk-XXXXXX");
    return probe.open();
#else
    return !::access(QFile::encodeName(folder).constData(),W_OK);
#endif
}
#if defined(Q_OS_WIN)
// Setup wrote its version where Windows lists the installed apps. After an update that is this one.
void listVersion(const QString &root) {
    QSettings list("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",QSettings::NativeFormat);
    for (const auto &key:list.childGroups()) {
        const auto folder=list.value(key+"/InstallLocation").toString();
        if (!key.endsWith("_is1") || folder.isEmpty() || QDir::cleanPath(QDir::fromNativeSeparators(folder)).compare(QDir::cleanPath(root),Qt::CaseInsensitive)) continue;
        if (list.value(key+"/DisplayVersion").toString()!=QCoreApplication::applicationVersion())
            list.setValue(key+"/DisplayVersion",QCoreApplication::applicationVersion());
    }
}
#endif
constexpr char putAside[]="/.fluxdesk-update/old"; // Where the earlier files of a folder go.
struct Step {bool ok=false,declined=false;QString why;};
// Runs a step of a program after the system's administrator prompt.
Step elevated(const QString &program,const QStringList &arguments,const QString &prompt) {
    Step step;
#ifdef Q_OS_WIN
    Q_UNUSED(prompt)
    QStringList quoted;
    for (const auto &a:arguments) quoted<<"\""+a+"\"";
    const auto file=QDir::toNativeSeparators(program).toStdWString(),line=quoted.join(' ').toStdWString();
    SHELLEXECUTEINFOW start{};
    start.cbSize=sizeof(start);
    start.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
    start.lpVerb=L"runas";start.lpFile=file.c_str();start.lpParameters=line.c_str();start.nShow=SW_HIDE;
    if (!ShellExecuteExW(&start) || !start.hProcess) {
        const auto error=GetLastError();
        step.declined=error==ERROR_CANCELLED;step.why=Log::systemError(error);
        return step;
    }
    // A question from security software may hold it up. Quitting does not wait
    // for that, and the step goes on by itself.
    while (WaitForSingleObject(start.hProcess,200)==WAIT_TIMEOUT) if (QCoreApplication::closingDown()) {
        CloseHandle(start.hProcess);
        step.why="closed before it was done";
        return step;
    }
    DWORD code=1;
    GetExitCodeProcess(start.hProcess,&code);
    CloseHandle(start.hProcess);
    step.ok=!code;step.why=QString("exit code %1").arg(code);
#else
    QProcess p;
#ifdef Q_OS_MACOS
    QStringList args;
    for (const char *line:{"on run argv","set command to quoted form of item 1 of argv","repeat with i from 3 to count of argv",
                           "set command to command & \" \" & quoted form of item i of argv","end repeat",
                           "do shell script command with prompt (item 2 of argv) with administrator privileges","end run"}) args<<"-e"<<line;
    p.start("/usr/bin/osascript",args<<program<<prompt<<arguments);
#else
    Q_UNUSED(prompt)
    const auto tool=QStandardPaths::findExecutable("pkexec");
    if (tool.isEmpty()) {step.why="this system has no pkexec to ask for an administrator";return step;}
    p.start(tool,QStringList{program}+arguments);
#endif
    // Quitting does not wait for a question that nobody answers.
    while (!p.waitForFinished(200)) {
        if (p.state()==QProcess::NotRunning || p.error()!=QProcess::Timedout) {step.why=p.errorString();return step;}
        if (QCoreApplication::closingDown()) {step.why="closed before it was done";return step;}
    }
    step.ok=p.exitStatus()==QProcess::NormalExit && !p.exitCode();
    step.why=QString::fromUtf8(p.readAllStandardError()).trimmed().right(500);
#ifdef Q_OS_MACOS
    step.declined=step.why.contains("(-128)");
#else
    step.declined=p.exitCode()==126;
#endif
#endif
    return step;
}
// Checks a package in the stage itself, where nobody without rights to the stage can
// change it any more, and unpacks it to <stage>/new. The tools get plain relative
// names, as the tar of Windows does not take every character of a user's name.
Step unpackPackage(const QString &package,const QByteArray &sum,const Update::Place &place) {
    Step step;
    const auto stage=place.stage(),unpacked=stage+"/unpacked";
    const auto fail=[&](const QString &why){step.why=why;return step;};
    if (UpdateFiles::interrupted(stage) && !UpdateFiles::restore(stage,place.root,&step.why))
        return fail(tr("An earlier update was interrupted, and its files could not go back: %1").arg(step.why));
    if (!UpdateFiles::clear(stage) || !QDir().mkpath(unpacked)) return fail(tr("Could not prepare %1.").arg(QDir::toNativeSeparators(stage)));
    if (!QFile::copy(package,stage+"/package")) return fail("Could not copy the download to "+QDir::toNativeSeparators(stage)+".");
    if (sum.isEmpty() || hashFile(stage+"/package")!=sum) {
        QFile::remove(stage+"/package");
        return fail(tr("The download does not match the checksum of the release."));
    }
    if (place.way==Update::Way::Image) {
        const auto to=stage+"/new/"+QFileInfo(place.root).fileName();
        step.ok=QDir().mkpath(stage+"/new") && QFile::rename(stage+"/package",to) &&
            QFile::setPermissions(to,QFile::permissions(place.root)|QFile::ExeOwner|QFile::ReadOwner|QFile::WriteOwner);
        if (!step.ok) step.why="Could not prepare the new version in "+stage+".";
        UpdateFiles::removeTree(unpacked);
        return step;
    }
#if defined(Q_OS_WIN)
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system,MAX_PATH);
    const auto tool=QString::fromWCharArray(system)+"\\tar.exe";
    const QStringList arguments{"-xf","package","-C","unpacked"};
#elif defined(Q_OS_MACOS)
    const QString tool="/usr/bin/ditto";
    const QStringList arguments{"-x","-k","package","unpacked"};
#else
    const auto tool=QStandardPaths::findExecutable("tar");
    const QStringList arguments{"-xzf","package","-C","unpacked","--no-same-owner"};
#endif
    QProcess p;
    p.setWorkingDirectory(stage);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(tool,arguments);
    if (!p.waitForFinished(600000) || p.exitStatus()!=QProcess::NormalExit || p.exitCode()) {
        const auto why=p.exitCode()?QString::fromLocal8Bit(p.readAll()).trimmed().left(300):p.errorString();
        p.kill();
        return fail("Could not unpack the new version: "+why);
    }
    QFile::remove(stage+"/package");
    auto top=QDir(unpacked).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);
    top.removeAll("__MACOSX");
    if (top.size()!=1) return fail(tr("The package does not look like one of %1.").arg(product()));
    step.ok=UpdateFiles::moveTo(unpacked+"/"+top[0],stage+"/new"+(place.way==Update::Way::App?"/"+QFileInfo(place.root).fileName():QString()),&step.why);
    UpdateFiles::removeTree(unpacked);
    return step;
}
// Runs the Windows installer of the official version for this account, without a window. It asks nothing.
Step runSetup(const QString &package,const QString &folder) {
    Step step;
    QFile::setPermissions(package,QFile::permissions(package)|QFile::ExeOwner);
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(package,{"/VERYSILENT","/SUPPRESSMSGBOXES","/NORESTART","/DIR="+QDir::toNativeSeparators(folder)});
    while (!p.waitForFinished(200)) {
        if (p.state()==QProcess::NotRunning || p.error()!=QProcess::Timedout) {
            step.why=Update::tr("The installer could not start.")+" "+Update::tr(" Security software may be blocking it. Allow %1 there, then try again.").arg(product()).trimmed()+" "+p.errorString();
            return step;
        }
        if (QCoreApplication::closingDown()) {step.why="closed before it was done";return step;}
    }
    step.ok=p.exitStatus()==QProcess::NormalExit && !p.exitCode();
    if (!step.ok) step.why=Update::tr("The installer ended with code %1.").arg(p.exitCode());
    return step;
}
// Gives a deb or rpm to the package manager, from a folder where only administrators can change it after it was checked.
bool runPackages(const QString &package,const QByteArray &sum,const QString &stage,const QString &kind,QString *why) {
#ifdef Q_OS_LINUX
    const auto file=stage+"/update."+kind;
    const auto tidy=qScopeGuard([&]{UpdateFiles::removeTree(stage);});
    if (!UpdateFiles::clear(stage) || !QDir().mkpath(stage) || !QFile::copy(package,file)) {*why="Could not copy the package to "+stage+".";return false;}
    // The package manager reads it with an account of its own.
    QFile::setPermissions(stage,QFile::permissions(stage)|QFile::ReadGroup|QFile::ExeGroup|QFile::ReadOther|QFile::ExeOther);
    QFile::setPermissions(file,QFile::ReadOwner|QFile::WriteOwner|QFile::ReadGroup|QFile::ReadOther);
    if (sum.isEmpty() || hashFile(file)!=sum) {*why="The download does not match the checksum of the release.";return false;}
    const bool deb=kind=="deb";
    const auto tool=QStandardPaths::findExecutable(deb?"apt-get":"dnf",{"/usr/bin","/bin"});
    if (tool.isEmpty()) {*why=QString(deb?"apt-get":"dnf")+" is not on this system. Install the new version from the download page.";return false;}
    QProcess p;
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("DEBIAN_FRONTEND","noninteractive");env.insert("LC_ALL","C.UTF-8");env.insert("PATH","/usr/sbin:/usr/bin:/sbin:/bin");
    p.setProcessEnvironment(env);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.setStandardInputFile(QProcess::nullDevice());
    p.start(tool,deb?QStringList{"-y","-o","DPkg::Lock::Timeout=300","install",file}:QStringList{"-y","install",file});
    if (!p.waitForFinished(30*60*1000)) {*why=p.errorString();p.terminate();p.waitForFinished(30000);return false;}
    if (p.exitStatus()==QProcess::NormalExit && !p.exitCode()) return true;
    *why="The package manager could not install it: "+QString::fromUtf8(p.readAll()).trimmed().right(500);
#else
    Q_UNUSED(package)
    Q_UNUSED(sum)
    Q_UNUSED(stage)
    Q_UNUSED(kind)
    *why="There are no such packages here.";
#endif
    return false;
}
// Hands a package to Windows Installer, from the program's own folder, where only administrators can
// change it after it was checked. The installer goes on when this program and its caller are gone.
bool runInstaller(const QString &package,const QByteArray &sum,const QString &stage,QString *why) {
#ifdef Q_OS_WIN
    const auto file=stage+"/update.msi";
    UpdateFiles::clear(stage);
    if (!QDir().mkpath(stage) || !QFile::copy(package,file)) {*why="Could not copy the installer to "+QDir::toNativeSeparators(stage)+".";return false;}
    if (sum.isEmpty() || hashFile(file)!=sum) {QFile::remove(file);*why="The download does not match the checksum of the release.";return false;}
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system,MAX_PATH);
    if (QProcess::startDetached(QString::fromWCharArray(system)+"\\msiexec.exe",{"/i",QDir::toNativeSeparators(file),"/qn","/norestart"},QString::fromWCharArray(system))) return true;
    *why="Could not start Windows Installer.";
#else
    Q_UNUSED(package)Q_UNUSED(sum)Q_UNUSED(stage)
    *why="Only Windows has installers.";
#endif
    return false;
}
QNetworkRequest request(const QString &url,bool follow=true) {
    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::UserAgentHeader,product()+"/"+QStringLiteral(FLUX_VERSION));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
        follow?QNetworkRequest::NoLessSafeRedirectPolicy:QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,QNetworkRequest::AlwaysNetwork);
    request.setTransferTimeout(30000); // Without any data.
    return request;
}
// For the administrator's step, which has no window to keep alive.
QByteArray fetchNow(const QString &url,QString *why) {
    QNetworkAccessManager network;
    for (bool indirect:{false,true}) {
        if (indirect) {
            QNetworkProxy found(QNetworkProxy::NoProxy);
            for (const auto &proxy:QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(QUrl(url))))
                if (found.type()==QNetworkProxy::NoProxy && proxy.type()!=QNetworkProxy::DefaultProxy) found=proxy;
            if (found.type()==QNetworkProxy::NoProxy) break;
            network.setProxy(found);
        }
        const std::unique_ptr<QNetworkReply> reply(network.get(request(url)));
        QEventLoop loop;
        QObject::connect(reply.get(),&QNetworkReply::finished,&loop,&QEventLoop::quit);
        if (!reply->isFinished()) loop.exec();
        if (reply->error()==QNetworkReply::NoError) return reply->read(answerLimit);
        *why="Could not read the checksums of the release: "+reply->errorString();
    }
    return {};
}
QString lockPath() {return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("instance.lock");}
QString arrivalPath() {return Update::folder()+"/arrival";}
}

// ------------------------------------------------------------------ this copy
QString Update::folder() {return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("updates");}
Update::Source Update::Source::built() {
    const auto repo=QStringLiteral(FLUX_UPDATE_REPO),host=QStringLiteral(FLUX_UPDATE_HOST);
    if (repo.isEmpty()) return {};
    if (!host.isEmpty()) return {host+"/api/"+repo,host+"/web/"+repo}; // A server for trying out the whole update.
    return {"https://api.github.com/repos/"+repo,"https://github.com/"+repo};
}
QString Update::Place::stage() const {
    if (way==Way::Package && writable) return "/var/cache/fluxdesk-update"; // The administrator's step, where the package manager may read.
    if (way==Way::Flatpak || way==Way::Setup || !writable) return folder()+"/stage";
    if (whole()) return QFileInfo(root).path()+"/."+QFileInfo(root).completeBaseName()+"-update";
    return root+"/.fluxdesk-update";
}
QString Update::Place::kind() const {
    if (foreign) return "other";
    switch (way) {
    case Way::Package: return "package";
    case Way::Files: return "folder";
    case Way::App: return "app";
    case Way::Image: return "AppImage";
    case Way::Flatpak: return "Flatpak";
    case Way::Installer: return "installer";
    default: return package.isEmpty()?QStringLiteral("other"):package;
    }
}
Update::Place Update::Place::find() {
    Place p;
    const QFileInfo exe(QCoreApplication::applicationFilePath());
    const QString built=tr("This copy was not installed from a release package, so it can't replace itself.");
#ifdef FLUX_FREERDP
    [[maybe_unused]] constexpr bool official=false; // No release has what this build has.
#else
    [[maybe_unused]] constexpr bool official=true;
#endif
#if defined(Q_OS_WIN)
    UINT32 name=0;
    // Written by packaging/windows.wxs. A copy of that folder somewhere else is not the installed one.
    const auto installed=QSettings("HKEY_LOCAL_MACHINE\\SOFTWARE\\FluxDesk\\Installed",QSettings::Registry64Format).value(QCoreApplication::applicationName()).toString();
    if (GetCurrentPackageFullName(&name,nullptr)!=APPMODEL_ERROR_NO_PACKAGE) {p.why=tr("Windows manages this copy as an app package.");p.package="msix";}
    else if (!installed.isEmpty() && QFileInfo(installed+"/"+exe.fileName())==exe) {
        p.way=Way::Installer;p.root=exe.path();p.program=exe.fileName();p.writable=false;
    }
    else if (!QFileInfo::exists(exe.path()+"/licenses") || !QFileInfo::exists(exe.path()+"/qt.conf")) {
        p.why=built;
        if (!official) return p;
        // The names of packaging/setup.ps1. Setup goes on with the folder that it used before.
        const auto id=QStringLiteral("FluxDesk.Desktop")+(Build::current(Way::Setup).lite?".Lite":"");
        const auto before=QSettings("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"+id+"_is1",QSettings::NativeFormat).value("InstallLocation").toString();
        p.way=Way::Setup;p.foreign=true;p.origin=exe.filePath();p.program=exe.fileName();
        p.root=before.isEmpty()?QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)+"/Programs/"+QCoreApplication::applicationName():
                                QDir::cleanPath(QDir::fromNativeSeparators(before));
    }
    else {
        p.way=Way::Files;p.root=exe.path();p.program=exe.fileName();
        if (p.root.endsWith(putAside)) {p.held=true;p.root.chop(qsizetype(qstrlen(putAside)));}
        p.writable=canChange(p.root);
    }
#elif defined(Q_OS_MACOS)
    const auto bundle=QFileInfo(exe.path()+"/../..").canonicalFilePath();
    p.foreign=!QFileInfo::exists(bundle+"/Contents/Resources/LICENSE");
    if (!bundle.endsWith(".app") || (p.foreign && !official)) {p.why=built;return p;}
    p.way=Way::App;p.root=MacUpdate::original(bundle);p.program="Contents/MacOS/"+exe.fileName();
    if (const QFileInfo old(QFileInfo(bundle).path());old.fileName()=="old" && QFileInfo(old.path()).fileName()=="."+QFileInfo(bundle).completeBaseName()+"-update") {
        p.held=true;p.root=QFileInfo(QFileInfo(old.path()).path()).filePath()+"/"+QFileInfo(bundle).fileName();
    }
    // macOS asks before a program may change something in these folders. Such a copy, and one on a
    // disk image, moves to Applications with the update instead. The old copy stays where it is.
    bool elsewhere=p.foreign;
    for (const char *guarded:{"Downloads","Desktop","Documents"}) elsewhere|=p.root.startsWith(QDir::homePath()+"/"+guarded+"/");
    struct statvfs volume{};
    elsewhere|=!::statvfs(QFile::encodeName(p.root).constData(),&volume) && volume.f_flag&ST_RDONLY;
    if (elsewhere) {
        p.origin=p.root;
        auto folder=QStringLiteral("/Applications");
        if (!canChange(folder)) QDir().mkpath(folder=QDir::homePath()+"/Applications");
        p.root=folder+"/"+(p.foreign?QStringLiteral(FLUX_UPDATE_PROGRAM)+".app":QFileInfo(p.root).fileName());
        if (p.root==p.origin) p.origin.clear();
        // Never replace another edition or another app of that name.
        if (!p.origin.isEmpty() && QFileInfo::exists(p.root) &&
            QSettings(p.root+"/Contents/Info.plist",QSettings::NativeFormat).value("FluxDeskEdition").toString()!=(Build::current(Way::App).lite?"lite":"full")) {
            p.way=Way::ByHand;p.why=tr("Move %1 to the Applications folder first. Another app has its name there.").arg(QCoreApplication::applicationName());
            return p;
        }
    }
    p.writable=canChange(QFileInfo(p.root).path()) && (!QFileInfo::exists(p.root) || canChange(p.root));
#else
    const auto root=QFileInfo(exe.path()).path();
    // The program runs from inside the image, which nobody can change. The file around it is what an update replaces.
    if (const QFileInfo image(qEnvironmentVariable("APPIMAGE"));image.isAbsolute() && image.isFile() && !root.isEmpty() && root.startsWith(qEnvironmentVariable("APPDIR")+"/")) {
        p.way=Way::Image;p.root=image.canonicalFilePath();
        if (!canChange(QFileInfo(p.root).path())) {
            p.way=Way::ByHand;p.package="AppImage";
            p.why=tr("This copy is in a folder that only an administrator can change.");
        }
        return p;
    }
    if (QFileInfo::exists("/.flatpak-info")) p.way=Way::Flatpak;
    else if (root=="/usr" || root=="/usr/local" || root=="/") {
        p.why=tr("This system's packages or an administrator manage this copy.");p.package="package";
        // Written by packaging/linux-packages.py. The same package manager can bring the next version.
        QFile from(root+"/share/fluxdesk/package");
        const auto kind=from.open(QIODevice::ReadOnly)?from.read(16).trimmed():QByteArray();
        if (root=="/usr" && (kind=="deb" || kind=="rpm")) {p.way=Way::Package;p.package=kind;p.root=root;p.program="bin/"+exe.fileName();p.writable=false;}
    }
    else if (QFileInfo(exe.path()).fileName()!="bin" || !QFileInfo::exists(root+"/share/licenses/"+QString::fromUtf8(brand::id))) {
        p.why=built;
#ifndef FLUX_LITE
        // The AppImage runs on most systems. There is none of Lite.
        if (!official) return p;
        const auto folder=QDir::homePath()+"/Applications";
        p.way=Way::Image;p.foreign=true;p.origin=exe.filePath();p.root=folder+"/"+QStringLiteral(FLUX_UPDATE_PROGRAM)+".AppImage";
        p.writable=true;
#endif
    }
    else {
        p.way=Way::Files;p.root=root;p.program="bin/"+exe.fileName();
        if (p.root.endsWith(putAside)) {p.held=true;p.root.chop(qsizetype(qstrlen(putAside)));}
        p.writable=canChange(p.root) && canChange(p.root+"/bin");
    }
#endif
    return p;
}
Update::Build Update::Build::current(Way way,const QString &package) {
    Build b;
    b.program=QStringLiteral(FLUX_UPDATE_PROGRAM);
    b.arch=QSysInfo::buildCpuArchitecture();
#if defined(Q_OS_WIN)
    b.system="windows";
#elif defined(Q_OS_MACOS)
    b.system="mac";
#else
    b.system="linux";
#endif
    if (way==Way::Flatpak) b.system="flatpak";
    if (way==Way::Installer) b.system="installer";
    if (way==Way::Image) b.system="appimage";
    if (way==Way::Setup) b.system="setup";
    if (way==Way::Package) b.system=package;
#ifdef FLUX_LITE
    b.lite=true;
#endif
#ifdef FLUX_FREERDP
    b.rdp=true;
#endif
    return b;
}
// As packaging/windows.ps1, setup.ps1, msi.ps1, mac.sh, linux.sh, linux-packages.sh, flatpak.sh and appimage.sh name them.
QStringList Update::Build::packages(const QString &version) const {
    const bool arm=arch=="arm64";
    if (!arm && arch!="x86_64") return {};
    if (system=="mac") {
        const auto name=program+"-"+version+(lite?"-lite":"")+(rdp?"-rdp":"")+"-mac-"+arch;
        return {name+"-notarized.zip",name+"-local.zip"};
    }
    if (rdp) return {};
    if (system=="windows") return {program+(lite?"-Lite":"")+(arm?"-win-arm64.zip":"-win64.zip")};
    if (system=="setup") return {program+(lite?"-Lite":"")+(arm?"-Setup-win-arm64.exe":"-Setup-win64.exe")};
    if (system=="installer") return {program+(lite?"-Lite":"")+(arm?"-win-arm64.msi":"-win64.msi")};
    const QString processor=arm?"aarch64":"x86_64";
    if (system=="appimage") return {program+"-"+version+(lite?"-lite":"")+"-linux-"+processor+".AppImage"};
    if (system=="flatpak") return {program+"-"+version+"-linux-"+processor+".flatpak"};
    if (system=="deb" || system=="rpm") return {program+"-"+version+(lite?"-lite":"-full")+"-linux-"+processor+"."+system};
    return {program+"-"+version+(lite?"-lite":"-full")+"-linux-"+processor+".tar.gz"};
}

// ------------------------------------------------------------- a new version?
Update::Update(QObject *parent,Source from,Place where):QObject(parent),source(std::move(from)),place(std::move(where)) {
    QSettings prefs;
    last={prefs.value(fromKey).toString(),prefs.value(failedKey).toString()};
    prefs.remove(fromKey);prefs.remove(failedKey);
    // A hand-over that did not end in this version was not an update.
    if (last.updatedFrom==QCoreApplication::applicationVersion()) last.updatedFrom.clear();
    noticed=prefs.value(noticedKey).toString();
    tryOut=[](const QString &program,const QStringList &arguments,QString *output) {
        QProcess p;
        auto env=QProcessEnvironment::systemEnvironment();
        env.insert("QT_FORCE_STDERR_LOGGING","1");
#ifdef Q_OS_MACOS
        // macOS starts the app without these later.
        for (const char *name:{"DYLD_LIBRARY_PATH","DYLD_FALLBACK_LIBRARY_PATH","QT_PLUGIN_PATH","QT_QPA_PLATFORM_PLUGIN_PATH"}) env.remove(name);
#endif
        p.setProcessEnvironment(env);
        p.setProcessChannelMode(QProcess::MergedChannels);
        p.start(program,arguments);
        const bool ended=p.waitForFinished(90000);
        *output=QString::fromLocal8Bit(p.readAll());
        if (!ended) {*output+=p.errorString();p.kill();p.waitForFinished(2000);return false;}
        return p.exitStatus()==QProcess::NormalExit && !p.exitCode();
    };
    retry.setSingleShot(true);
    connect(&retry,&QTimer::timeout,this,[this]{if (now==State::Downloading) expected.isEmpty()?fetchSums():fetchPackage();});
    settle.setInterval(1000);
    connect(&settle,&QTimer::timeout,this,[this]{
        // Two calm seconds, so that a session that comes right back still counts.
        calm=!idle || idle()?calm+1:0;
        if (calm>=2) placed?leave():apply();
    });
    ticks.setInterval(60000);
    connect(&ticks,&QTimer::timeout,this,[this]{
        const auto time=QDateTime::currentSecsSinceEpoch();
        if (time<due && due-time<=every) return;
        if (!automatic() || (permitted && !permitted())) return;
        due=time+every;
        check(false);
    });
}
Update::~Update() {
    if (reply) {reply->disconnect(this);reply->abort();}
}
bool Update::automatic() {return QSettings().value(automaticKey,true).toBool();}
void Update::setAutomatic(bool on) {QSettings().setValue(automaticKey,on);}
void Update::start(std::function<bool()> allowed,std::function<bool()> free) {
    permitted=std::move(allowed);idle=std::move(free);
    if (!last.updatedFrom.isEmpty()) qCInfo(lcApp).noquote()<<"Updated from"<<last.updatedFrom<<"to"<<QCoreApplication::applicationVersion()+".";
    if (!last.failed.isEmpty()) qCWarning(lcApp).noquote()<<"Version"<<last.failed<<"did not start, so this one is back.";
#if defined(Q_OS_WIN)
    if (place.way==Way::Files && !place.held) listVersion(place.root);
#endif
    // What an update left behind goes once its hand-over is over. A program of
    // the old version that still runs keeps its files until a later start.
    QTimer::singleShot(60000,this,[this]{
        if (working() || place.held) return;
        inBackground(this,[stage=place.way==Way::ByHand?QString():place.stage(),old=last.updatedFrom.isEmpty()?QString():folder()]{
            if (!stage.isEmpty()) UpdateFiles::tidy(stage);
            if (!old.isEmpty() && !UpdateFiles::interrupted(stage)) UpdateFiles::removeTree(old);
            return true;
        },[](bool){});
    });
    if (!available() || place.held) return; // First things first.
    ticks.start();
    // Shortly after the start, when connecting has had its turn.
    QTimer::singleShot(8000,this,[this]{if (!due && automatic() && (!permitted || permitted())) {due=QDateTime::currentSecsSinceEpoch()+every;check(false);}});
}
void Update::set(State state,const QString &problem) {
    if (state!=now && state>=State::Downloading && state!=State::Failed) qCInfo(lcApp).noquote()<<"Update to"<<latest.version+":"
        <<QStringList{"downloading "+latest.package,"checking the download","preparing the new version","ready","replacing the files","restarting"}
          .at(int(state)-int(State::Downloading));
    now=state;trouble=problem;
    emit changed();
}
void Update::fail(const QString &problem) {
    ++job;retry.stop();settle.stop();file.reset();
    qCWarning(lcApp).noquote()<<"The update did not finish:"<<problem;
    set(State::Failed,problem);
}
bool Update::newer(const QString &candidate,const QString &current) {
    const auto next=plain(candidate),here=plain(current);
    return !next.isEmpty() && !here.isEmpty() && QVersionNumber::fromString(next)>QVersionNumber::fromString(here);
}
QByteArray Update::listed(const QByteArray &sums,const QString &name) {
    static const QRegularExpression form("^([0-9a-fA-F]{64}) [ *](\\S+)$");
    for (const auto &line:QString::fromUtf8(sums).split('\n')) {
        const auto found=form.match(line.trimmed());
        if (found.captured(2)==name) return QByteArray::fromHex(found.captured(1).toLatin1());
    }
    return {};
}
QString Update::page() const {
    // People choose their package there, and not among all files of a release.
    if (source.web=="https://github.com/Fluxdeskk/FluxDesk") {
#if defined(Q_OS_WIN)
        return "https://fluxdeskk.github.io/download/#windows";
#elif defined(Q_OS_MACOS)
        return "https://fluxdeskk.github.io/download/#macos";
#else
        return "https://fluxdeskk.github.io/download/#linux";
#endif
    }
    return source.web+"/releases/"+(latest.version.isEmpty()?QString("latest"):"tag/v"+latest.version);
}
QString Update::packageFile() const {return folder()+"/"+latest.package;}
QString Update::partial() const {return packageFile()+".part";}
int Update::percent() const {return latest.size>0?int(qBound(qint64(0),got*100/latest.size,qint64(100))):-1;}

QNetworkReply *Update::get(const QString &url,bool follow,qint64 from) {
    auto request=flux::request(url,follow);
    // Ranges count bytes of the file itself.
    request.setRawHeader("Accept-Encoding","identity");
    if (from) request.setRawHeader("Range","bytes="+QByteArray::number(from)+"-");
    return reply=network.get(request);
}
// Some networks reach the internet only through a proxy. Finding it can take
// seconds, so the system is asked away from the window, and only once a direct
// connection failed.
void Update::throughProxy(const QUrl &url,std::function<void(bool)> then) {
    if (std::exchange(proxied,true)) return then(false);
    inBackground(this,[url]{return QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(url));},
        [this,then,id=job](const QList<QNetworkProxy> &list){
        if (id!=job) return;
        for (const auto &proxy:list) if (proxy.type()!=QNetworkProxy::NoProxy && proxy.type()!=QNetworkProxy::DefaultProxy) {
            network.setProxy(proxy);
            return then(true);
        }
        then(false);
    });
}
void Update::ask(const QString &url,bool follow,std::function<void(QNetworkReply *,QByteArray)> done) {
    auto *r=get(url,follow);
    connect(r,&QNetworkReply::downloadProgress,r,[r](qint64 size,qint64){if (size>answerLimit) r->abort();});
    connect(r,&QNetworkReply::finished,this,[this,r,url,follow,done,id=job]{
        r->deleteLater();
        if (id!=job) return;
        if (r->error()==QNetworkReply::NoError || r->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid())
            return done(r,r->read(answerLimit));
        throughProxy(r->url(),[this,url,follow,done,kept=QPointer<QNetworkReply>(r),error=r->errorString()](bool found){
            if (found) return ask(url,follow,done);
            qCInfo(lcApp).noquote()<<"No connection to look for updates:"<<error;
            done(nullptr,{});
        });
    });
}
void Update::check(bool asked) {
    if (!available() || working() || now==State::Checking) return;
    ++job;proxied=false;network.setProxy(QNetworkProxy(QNetworkProxy::DefaultProxy));
    if (asked) set(State::Checking);
    ask(source.api+"/releases/latest",true,[this,asked](QNetworkReply *r,const QByteArray &body){
        const auto o=QJsonDocument::fromJson(body).object();
        Release next;
        next.version=plain(o.value("tag_name").toString());
        // The API has a small hourly allowance for each network. The website does not.
        if (!r || r->error()!=QNetworkReply::NoError || next.version.isEmpty() || o.value("draft").toBool() || o.value("prerelease").toBool())
            return askWeb(asked);
        next.notes=o.value("body").toString().left(60000);
        const auto wanted=Build::current(place.way,place.package).packages(next.version);
        int best=int(wanted.size());
        for (const auto &value:o.value("assets").toArray()) {
            const auto asset=value.toObject();
            const auto index=int(wanted.indexOf(asset.value("name").toString()));
            if (index<0 || index>=best) continue;
            best=index;next.package=wanted[index];next.size=qMax<qint64>(0,asset.value("size").toInteger());
            const auto digest=asset.value("digest").toString();
            next.digest=digest.startsWith("sha256:")?QByteArray::fromHex(digest.mid(7).toLatin1()):QByteArray();
        }
        answer(next,asked);
    });
}
void Update::askWeb(bool asked) {
    ask(source.web+"/releases/latest",false,[this,asked](QNetworkReply *r,const QByteArray &){
        const auto to=r?r->header(QNetworkRequest::LocationHeader).toUrl().path():QString();
        Release next;
        next.version=plain(to.section("/releases/tag/",1));
        if (!next.version.isEmpty()) {
            next.package=Build::current(place.way,place.package).packages(next.version).value(0);
            return answer(next,asked);
        }
        if (!asked) return; // Another look follows in a few hours.
        ++job;
        set(State::Failed,r?tr("GitHub did not say which version is the newest. Try again later."):
                            tr("Could not reach GitHub. Check the internet connection and try again."));
    });
}
void Update::answer(Release next,bool asked) {
    if (!newer(next.version,QCoreApplication::applicationVersion())) {
        latest=next;
        return set(State::Current);
    }
    if (next.package.isEmpty() && place.way!=Way::ByHand) {
        qCInfo(lcApp).noquote()<<"Version"<<next.version<<"has no package for this computer.";
        // An earlier offer stands.
        if (!latest.package.isEmpty() && newer(latest.version,QCoreApplication::applicationVersion())) return set(State::Available);
        if (asked) set(State::Failed,product()+" "+next.version+" has no package for this computer yet.");
        return;
    }
    const bool other=next.version!=latest.version;
    latest=next;expected.clear();got=0;
    if (other) qCInfo(lcApp).noquote()<<"Version"<<next.version<<"is available.";
    set(State::Available);
    if (noticed==next.version) return;
    noticed=next.version;QSettings().setValue(noticedKey,noticed);
    emit found();
    // Only builds that try out the whole update, away from GitHub, may start it without a person.
    if constexpr (sizeof(FLUX_UPDATE_HOST)>1) if (QSettings().value("updateAtOnce").toBool()) install();
}

// ---------------------------------------------------------------- the download
void Update::install() {
    if (latest.package.isEmpty() || place.way==Way::ByHand || place.held || (now!=State::Available && now!=State::Failed)) return;
    ++job;attempts=restarts=0;got=0;rate=0;expected.clear();
    // The proxy that answered is good for the download. After a failure, the network may be another one.
    if (now==State::Failed) network.setProxy(QNetworkProxy(QNetworkProxy::DefaultProxy));
    proxied=network.proxy().type()!=QNetworkProxy::DefaultProxy;
    fetchSums();
}
void Update::cancel() {
    // Checking and preparing take a moment and change nothing, so they run to their end.
    if (now!=State::Downloading && now!=State::Ready) return;
    ++job;retry.stop();settle.stop();file.reset(); // What arrived so far stays for the next time.
    if (reply) reply->abort();
    qCInfo(lcApp)<<"The update was cancelled.";
    set(State::Available);
}
void Update::later(const QString &problem) {
    file.reset();rate=0;
    if (++attempts>12) return fail("The download stopped: "+problem+" Try again when the connection is better. It continues where it stopped.");
    qCInfo(lcApp).noquote()<<"The download waits to continue:"<<problem;
    retry.start(pause?pause:qMin(30000,1000<<qMin(attempts,5)));
    emit changed();
}
void Update::fetchSums() {
    set(State::Downloading);
    ask(source.web+"/releases/download/v"+latest.version+"/SHA256SUMS.txt",true,[this](QNetworkReply *r,const QByteArray &body){
        if (!r || (r->error()!=QNetworkReply::NoError && r->error()!=QNetworkReply::ContentNotFoundError))
            return later(r?r->errorString():tr("No connection."));
        const auto names=Build::current(place.way,place.package).packages(latest.version);
        for (const auto &name:names) if (expected.isEmpty() && !(expected=listed(body,name)).isEmpty() && name!=latest.package) {
            latest.package=name;latest.size=0;latest.digest.clear();
        }
        if (expected.isEmpty()) return fail("The release has no checksum for "+latest.package+", so it was not downloaded.");
        if (!latest.digest.isEmpty() && latest.digest!=expected)
            return fail("The release's checksums for "+latest.package+" contradict each other, so it was not downloaded.");
        // Leftovers of other versions.
        QDir().mkpath(folder());
        for (const auto &name:QDir(folder()).entryList(QDir::Files)) if (name!=latest.package && name!=latest.package+".part") QFile::remove(folder()+"/"+name);
        if (QFileInfo::exists(packageFile())) {QFile::remove(partial());QFile::rename(packageFile(),partial());}
        // The unpacked version and the old one take about four times the package.
        const auto room=[this](const QString &path,qint64 size) {
            const auto free=QStorageInfo(path).bytesAvailable();
            if (free<0 || free>=size) return true;
            fail(tr("The update needs %1 of free space in %2, and there is %3.").arg(megabytes(size),QDir::toNativeSeparators(path),megabytes(free)));
            return false;
        };
        if (!room(folder(),latest.size) || (place.way!=Way::Flatpak && !room(QFileInfo(place.stage()).path(),latest.size*4))) return;
        fetchPackage();
    });
}
void Update::fetchPackage() {
    file=std::make_unique<QFile>(partial());
    if (!file->open(QIODevice::ReadWrite)) return fail("Could not write to "+QDir::toNativeSeparators(folder())+": "+file->errorString());
    if (latest.size && file->size()>latest.size) file->resize(0);
    const qint64 from=got=mark=file->size();
    if (latest.size && from==latest.size) return verify();
    file->seek(from);clock.start();rate=0;
    emit changed();
    auto *r=get(source.web+"/releases/download/v"+latest.version+"/"+latest.package,true,from);
    const auto take=[this,r,from] {
        const auto status=r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!file || (status!=200 && status!=206)) return true;
        if (from && status==200 && file->pos()==from && !r->property("begun").toBool()) {file->resize(0);file->seek(0);got=mark=0;} // It starts over.
        if (!r->property("begun").toBool()) {
            r->setProperty("begun",true);
            const auto length=r->header(QNetworkRequest::ContentLengthHeader).toLongLong();
            if (!latest.size && length>0) latest.size=got+length;
        }
        const auto data=r->readAll();
        if (data.isEmpty()) return true;
        if (file->write(data)!=data.size() || (latest.size && file->pos()>latest.size)) return false;
        got+=data.size();attempts=0;
        if (const auto ms=clock.elapsed();ms>=500) {
            const double speed=(got-mark)*1000./ms;
            rate=rate>0?rate*.7+speed*.3:speed;
            mark=got;clock.restart();
            emit changed();
        }
        return true;
    };
    connect(r,&QNetworkReply::readyRead,this,[this,r,take,id=job]{
        if (id!=job || take()) return;
        const auto text=file->error()==QFileDevice::NoError?tr("The server sent more than the release says."):file->errorString();
        fail("Could not save the download: "+text);
        r->abort();
    });
    connect(r,&QNetworkReply::finished,this,[this,r,from,take,id=job]{
        r->deleteLater();
        if (id!=job) return;
        const auto status=r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (r->error()==QNetworkReply::NoError) {
            if (!take()) return fail("Could not save the download: "+file->errorString());
            if (!file->flush()) return fail("Could not save the download: "+file->errorString());
            if (latest.size && file->size()<latest.size) return later(tr("The connection ended early."));
            return verify();
        }
        if (status==416) return verify(); // Nothing is left to send. If it is not the right file, it starts over.
        if (status>=400 && status<500 && status!=408 && status!=429)
            return fail(tr("GitHub did not hand out %1 (%2).").arg(latest.package).arg(status));
        const auto error=r->errorString();
        if (got>from || status) return later(error);
        throughProxy(r->url(),[this,error](bool found){found?fetchPackage():later(error);});
    });
}
void Update::verify() {
    file.reset();got=latest.size=QFileInfo(partial()).size();rate=0;
    set(State::Verifying);
    inBackground(this,[path=partial()]{return hashFile(path);},[this,id=job](const QByteArray &hash){
        if (id!=job) return;
        if (hash!=expected) {
            QFile::remove(partial());got=0;
            if (restarts++) return fail(tr("The download does not match the checksum of the release, twice. Nothing was changed."));
            qCWarning(lcApp)<<"The download does not match the checksum of the release. Downloading it again.";
            set(State::Downloading);
            return fetchPackage();
        }
        QFile::remove(packageFile());
        if (!QFile::rename(partial(),packageFile())) return fail("Could not save the download in "+QDir::toNativeSeparators(folder())+".");
        unpack();
    });
}

// ---------------------------------------------------------- the new version
void Update::unpack() {
    set(State::Preparing);
    // The administrator's step for an installer looks at the package itself. Setup leaves this copy alone.
    if (place.way==Way::Flatpak || place.way==Way::Installer || place.way==Way::Setup || place.way==Way::Package) return ready();
    inBackground(this,[package=packageFile(),sum=expected,p=place]{return unpackPackage(package,sum,p);},[this,id=job](const Step &step){
        if (id!=job) return;
        if (!step.ok) return fail(step.why);
        tryNew();
    });
}
// A version that can't run on this computer must not replace one that does.
static Step tried(const QString &program,const QString &wanted,const std::function<bool(const QString &,const QStringList &,QString *)> &trial) {
    Step step;
    QString output;
    step.ok=trial(program,{"--check-runtime"},&output) && output.contains(wanted);
    if (step.ok) return step;
    step.why=Update::tr("The new version does not start on this computer.");
#ifdef Q_OS_WIN
    step.why+=Update::tr(" Security software may be blocking it. Allow %1 there, then try again.").arg(product());
#endif
    step.why+=" "+output.trimmed().left(300);
    return step;
}
void Update::tryNew() {
    const auto fresh=place.stage()+"/new"+(place.whole()?"/"+QFileInfo(place.root).fileName():QString());
    const auto wanted=QCoreApplication::applicationName()+" "+latest.version+" ";
    inBackground(this,[fresh,program=place.program.isEmpty()?fresh:fresh+"/"+place.program,wanted,trial=tryOut]{
        Step step;
#ifdef Q_OS_MACOS
        if (fresh.endsWith(".app") && !MacUpdate::sameIdentity(fresh,&step.why)) return step;
#endif
        return tried(program,wanted,trial);
    },[this,id=job](const Step &step){
        if (id!=job) return;
        if (!step.ok) {UpdateFiles::removeTree(place.stage());return fail(step.why);}
        ready();
    });
}
void Update::ready() {
    calm=0;forced=placed=false;
    set(State::Ready);
    if (place.way==Way::Flatpak) return;
    // An administrator is asked while the person who chose Update is likely still here. During
    // a session that waits for Restart now, or the question would come when nobody is left to see it.
    if (place.writable) settle.start();
    else if (!idle || idle()) apply();
}
void Update::restartNow() {
    if (now!=State::Ready || place.way==Way::Flatpak) return;
    forced=true;
    apply();
}
void Update::apply() {
    settle.stop();
    set(State::Installing);
    inBackground(this,[p=place,package=packageFile(),version=latest.version,trial=tryOut]{
        Step step;
        const auto wanted=QCoreApplication::applicationName()+" "+version+" ";
        if (p.way==Way::Setup) {
            step=runSetup(package,p.root);
            return step.ok?tried(p.path(),wanted,trial):step;
        }
        // The step checks and unpacks the package itself. What this account prepared proves nothing there.
        if (!p.writable) {
            step=elevated(p.path(),{"--update-apply",package,version},product()+" needs an administrator to update the copy in "+p.root+".");
            return step.ok && p.way==Way::Package?tried(p.path(),wanted,trial):step;
        }
        step.ok=p.whole()?UpdateFiles::replaceWhole(p.stage(),p.root,&step.why):UpdateFiles::replace(p.stage(),p.root,p.program,&step.why);
        return step;
    },[this](const Step &step){
        if (step.declined) {
            qCInfo(lcApp)<<"The administrator prompt for the update was declined.";
            return set(State::Available,tr("An administrator has to allow the change. Nothing was changed."));
        }
        if (!step.ok) return fail(step.why+(step.why.endsWith('.')?"":".")+(place.way==Way::Files && UpdateFiles::interrupted(place.owned().stage())?
            " Some files are still the new ones. They go back when "+product()+" starts again.":" The version you have keeps working."));
        // It closes this app, puts the new version in its place and opens it again. See packaging/windows.wxs.
        if (place.way==Way::Installer) {
            QSettings().setValue(fromKey,QCoreApplication::applicationVersion());
            QTimer::singleShot(10*60*1000,this,[this,id=job]{if (id==job) fail("Windows Installer did not finish. Its log says more, or install the new version from the release page.");});
            return set(State::Restarting);
        }
        placed=true;calm=0;
        // The question may have taken a while, and someone may have connected meanwhile.
        if (forced || place.writable || !idle || idle()) leave();
        else settle.start();
    });
}
void Update::leave() {
    settle.stop();
    QSettings prefs;
    if (!place.held) prefs.setValue(fromKey,QCoreApplication::applicationVersion());
    prefs.sync();
    set(State::Restarting);
    emit restarting();
}
void Update::putBack() {
    if (!place.held || working()) return;
    set(State::Installing);
    inBackground(this,[p=place]{
        return elevated(QCoreApplication::applicationFilePath(),{"--update-restore"},product()+" needs an administrator to put the earlier version back in "+p.root+".");
    },[this](const Step &step){
        if (step.ok) return leave();
        fail(step.declined?tr("An administrator has to allow the change."):step.why);
    });
}

// --------------------------------------------------------------- the hand-over
namespace {
struct Plan {
    Update::Place place;
    QString version;
    QStringList arguments;
    bool settle=true; // Wait for the new version, or only start again.
};
std::optional<Plan> plan;
QByteArray token; // Of the hand-over that started this process.
int patience=60000;

// Follows a process that is not a child.
class Other {
public:
    explicit Other(qint64 pid):pid(pid) {
#ifdef Q_OS_WIN
        handle=OpenProcess(SYNCHRONIZE|PROCESS_TERMINATE,FALSE,DWORD(pid));
#endif
    }
#ifdef Q_OS_WIN
    ~Other() {if (handle) CloseHandle(handle);}
    bool runs() const {return handle && WaitForSingleObject(handle,0)==WAIT_TIMEOUT;}
    void end() {if (handle) {TerminateProcess(handle,1);WaitForSingleObject(handle,5000);}}
    HANDLE handle=nullptr;
#else
    bool runs() const {return !::kill(pid_t(pid),0) || errno==EPERM;}
    void end() {
        ::kill(pid_t(pid),SIGTERM);
        for (int i=0;i<50 && runs();++i) QThread::msleep(100);
        if (runs()) ::kill(pid_t(pid),SIGKILL);
    }
#endif
    Other(const Other &)=delete;
    Other &operator=(const Other &)=delete;
    const qint64 pid;
};
// Starts a copy that outlives this process. `watch` tells later whether it has ended already.
class Start {
public:
    Start(const Update::Place &place,const QString &bundle,const QStringList &arguments,bool watch=false) {
#ifdef Q_OS_MACOS
        // As if opened in the Finder, so that macOS counts it as itself and not as a part of
        // this process. With -W the tool stays as long as the app does.
        if (place.way==Update::Way::App) {
            QList<QByteArray> words{"open","-n"};
            if (watch) words<<"-W";
            if (arguments.contains(QString::fromLatin1(Startup::background))) words<<"-g";
            words<<QFile::encodeName(bundle)<<"--args";
            for (const auto &argument:arguments) words<<argument.toUtf8();
            QList<char *> argv;
            for (auto &word:words) argv<<word.data();
            argv<<nullptr;
            int code=::posix_spawn(&opener,"/usr/bin/open",nullptr,nullptr,argv.data(),*_NSGetEnviron());
            if (code) opener=0;
            else if (!watch && ::waitpid(opener,&code,0)>0) opener=0;
            if (code) qCWarning(lcApp)<<"macOS could not open the app, code"<<code;
            return;
        }
#else
        Q_UNUSED(bundle)
        Q_UNUSED(watch)
#endif
        qint64 pid=0;
        if (QProcess::startDetached(place.path(),arguments,QFileInfo(place.path()).path(),&pid)) process=std::make_unique<Other>(pid);
        else qCWarning(lcApp).noquote()<<"Could not start"<<place.path();
    }
#ifdef Q_OS_MACOS
    ~Start() {if (opener>0) ::kill(opener,SIGKILL);} // Only the tool. The app stays.
#endif
    bool ended() {
#ifdef Q_OS_MACOS
        if (opener>0 && ::waitpid(opener,nullptr,WNOHANG)) opener=0;
        if (opener>0) return false;
#endif
        return !process || !process->runs();
    }
    std::unique_ptr<Other> process; // Unknown for a Mac app until it arrives.
#ifdef Q_OS_MACOS
private:
    pid_t opener=0;
#endif
};
// Someone may have opened the new version by hand meanwhile. Then it holds the profile.
bool anyoneRuns() {
    QLockFile lock(lockPath());
    if (lock.tryLock(0)) return false;
    return lock.error()==QLockFile::LockFailedError;
}
bool settledWith(const QByteArray &expectedToken,Start &start) {
    QElapsedTimer time;time.start();
    bool here=false;
    while (time.elapsed()<(here?3:1)*qint64(patience)) {
        const bool ended=start.ended(); // Before reading, so that its last word counts.
        QFile f(arrivalPath());
        const auto lines=f.open(QIODevice::ReadOnly)?f.read(256).split('\n'):QList<QByteArray>();
        f.close();
        if (lines.value(0)==expectedToken && !lines.value(1).isEmpty()) {
            if (lines.value(2)=="ready") return true;
            here=true;
            if (!start.process) start.process=std::make_unique<Other>(lines.value(1).toLongLong());
        }
        if (ended) return anyoneRuns();
        QThread::msleep(50);
    }
    if (start.process) start.process->end();
    return !here && anyoneRuns();
}
// Token, process and state, one on each line. Without a process it is only expected.
void writeArrival(const QByteArray &whose,const QByteArray &state) {
    QDir().mkpath(Update::folder());
    // Windows refuses while the other process reads it, which takes no time but must not count as silence.
    for (int i=0;i<100;++i) {
        QSaveFile f(arrivalPath());
        if (f.open(QIODevice::WriteOnly) &&
            f.write(whose+"\n"+(state.isEmpty()?QByteArray():QByteArray::number(QCoreApplication::applicationPid()))+"\n"+state)>0 && f.commit()) return;
        QThread::msleep(20);
    }
    qCWarning(lcApp).noquote()<<"Could not write"<<arrivalPath();
}
}
void Handover::setPatience(int ms) {patience=ms;}
bool Handover::armed() {return plan.has_value();}
void Handover::arm(const Update::Place &place,const QString &version,bool hidden,bool watch) {
    plan=Plan{place,version,hidden?QStringList{QString::fromLatin1(Startup::background)}:QStringList{},watch};
}
Handover::~Handover() {
    if (!plan) return;
    const auto p=*std::exchange(plan,{});
#ifdef Q_OS_MACOS
    MacUpdate::leaveDock();
#endif
    if (!p.settle) {Start(p.place,p.place.root,p.arguments);return;}
    QByteArray fresh(16,0);
    QRandomGenerator::system()->generate(fresh.begin(),fresh.end());
    fresh=fresh.toHex();
    writeArrival(fresh,{});
    Start next(p.place,p.place.root,p.arguments+QStringList{"--updated="+QString::fromLatin1(fresh)},true);
    if (settledWith(fresh,next)) {
        qCInfo(lcApp).noquote()<<"Version"<<p.version<<"runs. This one ends.";
        // It moved from Downloads, for example, so that one is not needed twice. The system may ask
        // whether this app may change something there, and nobody has to answer.
        if (p.place.way==Update::Way::App && !p.place.foreign && !p.place.origin.isEmpty()) {
            const auto program=p.place.origin+"/"+p.place.program;
            auto *tidy=QThread::create([program]{TakeOver::tidy(program);});
            tidy->start();
            if (!tidy->wait(45000)) {Log::finish(0);std::_Exit(0);}
            delete tidy;
        }
        return;
    }
    // It started here on trial but not for real. The earlier version comes back.
    QFile::remove(arrivalPath());
    qCWarning(lcApp).noquote()<<"Version"<<p.version<<"did not start. Going back to"<<QCoreApplication::applicationVersion()+".";
    QSettings prefs;
    prefs.remove(fromKey);
    prefs.setValue(failedKey,p.version);
    prefs.sync();
    if (p.place.way==Update::Way::Package) { // The package manager has replaced the earlier version.
        Start(p.place,p.place.root,p.arguments);
        return;
    }
    if (!p.place.writable) {
        // Nobody may be there to allow it, so the earlier version first runs from where the
        // administrator's step put it. It asks from there. See Place::held.
        const auto old=p.place.owned().stage()+"/old";
        auto held=p.place;
        held.root=held.whole()?old+"/"+QFileInfo(p.place.root).fileName():old;
        Start(held,held.root,p.arguments);
        return;
    }
    QString why;
    {   // Nobody else may start and look at the files while they move.
        QLockFile lock(lockPath());
        if (!lock.tryLock(5000) && lock.error()==QLockFile::LockFailedError) {
            qCWarning(lcApp)<<"Another launch holds the profile, so the files stay.";
            return;
        }
        const auto stage=p.place.stage();
        // Setup did not touch the copy that ran until now.
        if (p.place.way!=Update::Way::Setup && !(p.place.whole()?UpdateFiles::restoreWhole(stage,p.place.root,&why):UpdateFiles::restore(stage,p.place.root,&why)))
            qCCritical(lcApp).noquote()<<why;
    }
    // A copy that was to move elsewhere still is where it was.
    auto back=p.place;
    if (!back.origin.isEmpty()) {
        const QFileInfo from(back.origin);
        back.root=back.whole() && back.way==Update::Way::App?back.origin:from.path();
        if (back.way!=Update::Way::App) back.program=from.fileName();
    }
    Start(back,back.root,p.arguments);
}
bool Handover::arriving(int argc,char **argv) {
    for (int i=1;i<argc;++i) if (QByteArrayView(argv[i]).startsWith("--updated=")) token=QByteArray(argv[i]+10).left(64);
    if (token.isEmpty()) return true;
    QFile expectedHere(arrivalPath());
    if (!expectedHere.open(QIODevice::ReadOnly) || expectedHere.read(256).split('\n').value(0)!=token) return false;
    expectedHere.close();
    writeArrival(token,"starting");
    return true;
}
bool Handover::arrived() {return !token.isEmpty();}
void Handover::settled() {
    if (token.isEmpty()) return;
    QFile::remove(Update::folder()+"/carried"); // Until now, the earlier version might have needed it.
    writeArrival(token,"ready");
}
void Handover::giveSecrets() {Secrets::carry(Update::folder()+"/carried");}
void Handover::takeSecrets() {
    const auto file=Update::folder()+"/carried";
    Secrets::takeCarried(file);
    if (token.isEmpty()) QFile::remove(file);
}
bool Handover::recover() {
    const auto place=Update::Place::find();
    if (place.way!=Update::Way::Files || place.held || !UpdateFiles::interrupted(place.owned().stage())) return false;
    Step step;
    if (place.writable) step.ok=UpdateFiles::restore(place.stage(),place.root,&step.why);
    else if (QCoreApplication::arguments().contains(QString::fromLatin1(Startup::background))) step.why="an administrator has to allow it, and nobody opened the app";
    else step=elevated(QCoreApplication::applicationFilePath(),{"--update-restore"},"An update of "+product()+" was interrupted. An administrator can put the earlier version back.");
    if (!step.ok) {
        qCCritical(lcApp).noquote()<<"An update was interrupted, and its files could not go back:"<<step.why;
        return false;
    }
    qCWarning(lcApp)<<"An update was interrupted. The earlier files are back, and the app starts again with them.";
    plan=Plan{place,{},QCoreApplication::arguments().mid(1),false};
    return true;
}
int Handover::run(int argc,char **argv) {
    const QByteArray step=argc>1?argv[1]:"";
    if (step!="--update-apply" && step!="--update-restore") return -1;
    QCoreApplication app(argc,argv);
    const auto given=app.arguments();
    QString why="Usage: --update-apply <package> <version> | --update-restore";
    bool ok=false;
    // Only this copy itself, wherever it is. Never a folder that someone names.
    const auto place=Update::Place::find().owned();
    const auto stage=place.stage();
    const bool whole=place.whole(),installer=place.way==Update::Way::Installer,managed=place.way==Update::Way::Package;
    if (place.way!=Update::Way::Files && !whole && !((installer || managed) && step=="--update-apply")) why=place.why.isEmpty()?why:place.why;
    else if (step=="--update-restore" && given.size()==2)
        ok=whole?UpdateFiles::restoreWhole(stage,place.root,&why):UpdateFiles::restore(stage,place.root,&why);
    else if (step=="--update-apply" && given.size()==4) {
        // This step has more rights than whoever asks for it, so it takes nobody's word: the
        // checksum comes from the release itself, and only a newer version may take the place.
        const auto version=given[3],name=QFileInfo(given[2]).fileName();
        if (!Update::newer(version,FLUX_VERSION)) why=version+" is not newer than "+FLUX_VERSION+".";
        else if (!Update::Build::current(place.way,place.package).packages(version).contains(name)) why=name+" is not a package for this computer.";
        else {
            QSslSocket::setActiveBackend("openssl");
            const auto sums=fetchNow(Update::Source::built().web+"/releases/download/v"+version+"/SHA256SUMS.txt",&why);
            if (!sums.isEmpty() && installer) ok=runInstaller(given[2],Update::listed(sums,name),stage,&why);
            else if (!sums.isEmpty() && managed) ok=runPackages(given[2],Update::listed(sums,name),stage,place.package,&why);
            else if (!sums.isEmpty()) {
                const auto unpacked=unpackPackage(given[2],Update::listed(sums,name),place);
                ok=unpacked.ok;
                if (!ok) why=unpacked.why;
#ifdef Q_OS_MACOS
                if (ok && whole) ok=MacUpdate::sameIdentity(stage+"/new/"+QFileInfo(place.root).fileName(),&why);
#endif
                if (ok) ok=whole?UpdateFiles::replaceWhole(stage,place.root,&why):UpdateFiles::replace(stage,place.root,place.program,&why);
            }
        }
    }
    if (!ok) fprintf(stderr,"%s\n",qPrintable(why));
    return ok?0:1;
}
}
