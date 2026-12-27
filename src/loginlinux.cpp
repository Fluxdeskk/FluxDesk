#include "loginwindow.h"
#include "brandinfo.h"
#include "endlock.h"
#include "evdevhold.h"
#include "holdservice.h"
#include "linuxseat.h"
#include "linuxscreen.h"
#include "log.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLibraryInfo>
#include <QProcess>
#include <QSocketNotifier>
#include <QSslSocket>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <csignal>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/log.h>
}
#endif

// Linux's part of access before sign-in: a service of systemd that runs from
// the start, whatever the display manager is. It reads the screen and moves
// the pointer through the kernel, see linuxscreen.h.
namespace flux::LoginWindow {
namespace {
// Names a folder and the service: "fluxdesk", or "fluxdesk-lite" beside it.
QString shortName() {
    auto name=QString::fromUtf8(brand::name).toLower();
    name.removeIf([](QChar c){return !(c.isLetterOrNumber() && c.unicode()<128);});
#ifdef FLUX_LITE
    name+="-lite";
#endif
    return name.isEmpty()?QStringLiteral("remote-desktop"):name;
}
QString unit() {return shortName()+"-login.service";}
QString home() {return QFileInfo("/opt").canonicalFilePath()+"/"+shortName()+"-login";}
// Whether only administrators can change this file, wherever its links lead.
bool sealed(const QString &file) {
    const auto real=QFileInfo(file).canonicalFilePath();
    struct stat st{};
    return !real.isEmpty() && ::lstat(QFile::encodeName(real).constData(),&st)==0 && S_ISREG(st.st_mode) && st.st_uid==0 && !(st.st_mode&022) &&
           safeFolder(QFileInfo(real).path(),0);
}
// Whether the program loads only code that administrators put there. Root runs
// it, so a library from a folder that someone else can change would hand them root.
bool loadsSealed(const QString &program,QString *why) {
    QProcess trace;
    auto environment=QProcessEnvironment();
    environment.insert("LD_TRACE_LOADED_OBJECTS","1");
    trace.setProcessEnvironment(environment);
    trace.start(program,QStringList());
    if (!trace.waitForFinished(30000) || trace.exitStatus()!=QProcess::NormalExit) {if (why) *why="Could not inspect "+program+".";return false;}
    const auto lines=QString::fromLocal8Bit(trace.readAllStandardOutput()).split('\n');
    int found=0;
    for (const auto &line:lines) {
        const auto name=line.trimmed().section(" => ",0,0),path=line.section(" => ",1).section(" (0x",0,0).trimmed();
        if (line.contains("not found")) {if (why) *why=name+" is missing.";return false;}
        if (!path.startsWith('/')) continue;
        ++found;
        if (!sealed(path)) {
            if (why) *why="The program loads "+path+", which others than administrators can change. Use the installed program, or one made by packaging/linux.sh.";
            return false;
        }
    }
    if (!found && why) *why="Could not inspect "+program+".";
    return found;
}
}

Places Places::system() {return {"/var/lib/"+shortName(),"/etc/systemd/system",{}};}
QString allowedPath(const QString &home) {return home+"/.local/share/"+label()+"/LoginWindow/allowed.json";}
QString requestPath(const QString &home) {return home+"/.local/share/"+label()+"/LoginWindow/request.json";}
QString servicePath(const Places &places) {return places.agents+"/"+unit();}
bool available() {
    // An AppImage and a Flatpak are out of reach for root, and other init systems have no such service.
    static const bool can=QFileInfo("/run/systemd/system").isDir() && !QFile::exists("/.flatpak-info") && qEnvironmentVariableIsEmpty("APPIMAGE");
    return can;
}
QByteArray serviceText(const Places &places,const QString &program) {
    const auto quoted=[](QString text){return "\""+text.replace('\\',"\\\\").replace('"',"\\\"").replace('%',"%%").replace('$',"$$").toUtf8()+"\"";};
    const auto plain=[](QString text){return text.replace('%',"%%").toUtf8();};
    return "# Written by "+plain(QString::fromUtf8(brand::name))+". Settings, Startup and sign-in turns it off.\n"
           "[Unit]\n"
           "Description="+plain(QString::fromUtf8(brand::name))+" before sign-in\n"
           "Wants=network-online.target\n"
           "After=network-online.target systemd-logind.service\n"
           "ConditionPathExists="+plain(places.store())+"\n"
           "ConditionFileIsExecutable="+plain(program)+"\n"
           "StartLimitIntervalSec=0\n\n"
           "[Service]\n"
           "ExecStart="+quoted(program)+" --login-window\n"
           "Restart=always\n"
           "RestartSec=5\n"
           // It cannot work on this system, and says why in the journal.
           "RestartPreventExitStatus=2\n"
           "TimeoutStopSec=6\n"
           "UMask=0077\n"
           // The screen, a keyboard and a pointer of its own, the list in the person's folder, and nothing else.
           "NoNewPrivileges=yes\n"
           "CapabilityBoundingSet=CAP_SYS_ADMIN CAP_DAC_OVERRIDE CAP_DAC_READ_SEARCH CAP_SYS_NICE\n"
           "ProtectSystem=strict\n"
           "ReadWritePaths="+plain(places.base)+"\n"
           "ProtectHome=read-only\n"
           "PrivateTmp=yes\n"
           "ProtectClock=no\n"
           "ProtectControlGroups=yes\n"
           "ProtectKernelModules=yes\n"
           "RestrictSUIDSGID=yes\n"
           "LockPersonality=yes\n\n"
           "[Install]\n"
           "WantedBy=multi-user.target\n";
}
// A package puts the program where only administrators can change it, and there
// it is used as it is and updated with the package. One that someone unpacked
// in their own folder is copied, because root runs it.
bool placeProgram(const Places &,QString *program,QString *why) {
    const auto fail=[why](const QString &text){if (why) *why=text;return false;};
    const auto own=QFile::symLinkTarget("/proc/self/exe");
    if (sealed(own)) {
        *program=own;
        return loadsSealed(own,why);
    }
    const auto name=QFileInfo(own).fileName();
    QDir prefix(QFileInfo(own).path());
    if (prefix.dirName()!="bin" || !prefix.cdUp()) return fail("Use the installed program, or the folder from the download, which has it in \"bin\".");
    const auto to=home(),staging=to+".new";
    QDir(staging).removeRecursively();
    const auto drop=qScopeGuard([&]{QDir(staging).removeRecursively();});
    if (::mkdir(QFile::encodeName(staging).constData(),0700)) return fail("Could not prepare "+staging+".");
    const auto copy=[&](const QString &from,const QString &where){return !runTool("/bin/cp",{"-RP","--no-preserve=mode,ownership",from,where});};
    if (!QDir().mkpath(staging+"/bin") || !copy(own,staging+"/bin/"+name) || (prefix.exists("lib") && !copy(prefix.filePath("lib"),staging+"/lib")))
        return fail("Could not copy the program to "+to+".");
    if (runTool("/bin/chown",{"-R","root:root",staging}) || runTool("/bin/chmod",{"-R","u=rwX,go=rX",staging}) || ::chmod(QFile::encodeName(staging+"/bin/"+name).constData(),0755))
        return fail("Could not give the copy to root.");
    QDir(to).removeRecursively();
    if (::rename(QFile::encodeName(staging).constData(),QFile::encodeName(to).constData())) return fail("Could not place the copy at "+to+".");
    // Where SELinux is on, a file is what its folder says only after this.
    if (const auto label=QStandardPaths::findExecutable("restorecon",{"/usr/sbin","/sbin","/usr/bin"});!label.isEmpty()) runTool(label,{"-R",to});
    *program=to+"/bin/"+name;
    return loadsSealed(*program,why);
}
bool startService(const Places &,QString *why) {
    if (runTool("systemctl",{"daemon-reload"}) || runTool("systemctl",{"enable","--now",unit()})) {
        if (why) *why="systemd could not start "+unit()+".";
        return false;
    }
    // It counts as started even if it ends right away.
    for (int i=0;i<8;++i) {
        QThread::msleep(200);
        if (!runTool("systemctl",{"is-active","--quiet",unit()})) continue;
        if (why) *why=unit()+" does not keep running. This shows why: journalctl -u "+unit();
        return false;
    }
    return true;
}
bool serviceRuns(const Places &) {
    // Anyone can see the group of processes that systemd has for it. Without groups, nobody can say.
    if (!QFileInfo("/sys/fs/cgroup/system.slice").isDir()) return true;
    return QFileInfo::exists("/sys/fs/cgroup/system.slice/"+unit());
}
void endService(const Places &places) {
    if (QFileInfo::exists(servicePath(places))) runTool("systemctl",{"disable","--now",unit()});
}
bool removeProgram(const Places &places) {
    runTool("systemctl",{"daemon-reload"});
    const bool ok=!QFileInfo::exists(home()) || QDir(home()).removeRecursively();
    QDir().rmdir(places.base);
    return ok;
}
// Runs a step of this program as root. polkit asks for an administrator.
Outcome elevated(const QStringList &arguments,const QString &prompt) {
    Q_UNUSED(prompt);
    const auto tool=QStandardPaths::findExecutable("pkexec");
    if (tool.isEmpty()) {
        qCWarning(lcAccess).noquote()<<"This system has no pkexec to ask for an administrator. In a terminal, run: sudo"
                                     <<QCoreApplication::applicationFilePath()<<arguments.join(' ');
        return Outcome::Failed;
    }
    QProcess p;
    p.start(tool,QStringList{QCoreApplication::applicationFilePath()}+arguments);
    bool over=false;
    for (int i=0;i<3000 && !over && !QCoreApplication::closingDown();++i) {
        over=p.waitForFinished(200);
        if (!over && (p.state()==QProcess::NotRunning || p.error()!=QProcess::Timedout)) break;
    }
    if (!over) {
        qCWarning(lcAccess).noquote()<<"The administrator step"<<arguments.value(0)<<"did not finish:"<<p.errorString();
        p.kill();return Outcome::Failed;
    }
    if (p.exitStatus()==QProcess::NormalExit && !p.exitCode()) return Outcome::Done;
    if (p.exitCode()==126) {
        qCInfo(lcAccess).noquote()<<"The administrator prompt for"<<arguments.value(0)<<"was closed.";
        return Outcome::Cancelled;
    }
    qCWarning(lcAccess).noquote()<<QString("The administrator step %1 failed with exit code %2:").arg(arguments.value(0)).arg(p.exitCode())
                                 <<QString::fromLocal8Bit(p.readAllStandardError()).trimmed();
    return Outcome::Failed;
}

namespace {
int signalPipe[2]={-1,-1};
void onSignal(int) {const char c=1;[[maybe_unused]] auto n=::write(signalPipe[1],&c,1);}
}
int agentMain(int argc,char **argv) {
    // The watermark of a workspace takes fonts, which Qt has in a program with
    // windows. This one shows none, and needs no display for them either.
    std::unique_ptr<QCoreApplication> app;
    if (QFile::exists(QLibraryInfo::path(QLibraryInfo::PluginsPath)+"/platforms/libqoffscreen.so")) {
        qputenv("QT_QPA_PLATFORM","offscreen");
        app=std::make_unique<QGuiApplication>(argc,argv);
    } else app=std::make_unique<QCoreApplication>(argc,argv);
    QCoreApplication::setOrganizationName(QString::fromUtf8(brand::organization));
    QCoreApplication::setApplicationName(QString::fromUtf8(brand::name)+" login window");
    QCoreApplication::setApplicationVersion(FLUX_VERSION);
    // systemd keeps what goes to stderr in its journal.
    Log::start(Log::Role::LoginWindow);
    if (geteuid()!=0) {qCCritical(lcAccess)<<"Only the system starts this, as root.";return Log::finish(2);}
    QSslSocket::setActiveBackend("openssl");
    if (QSslSocket::activeBackend()!="openssl") {
        qCCritical(lcAccess).noquote()<<"The Qt OpenSSL plugin is missing. TLS backends found:"<<QSslSocket::availableBackends().join(", ");
        return Log::finish(2);
    }
#ifndef FLUX_LITE
    av_log_set_level(AV_LOG_ERROR);
#endif
    if (::pipe(signalPipe)) {
        const int error=errno;
        qCCritical(lcAccess).noquote()<<"Could not create the pipe for signals:"<<Log::systemError(error);
        return Log::finish(2);
    }
    struct sigaction action{};
    action.sa_handler=onSignal;
    sigaction(SIGTERM,&action,nullptr);sigaction(SIGINT,&action,nullptr);
    Kernel::serve();
    Agent agent(Places::system(),0,&flux::capture,&inject);
    agent.tellVersion();
    // This is no test, although it runs without a window. See endlock.cpp.
    EndLock::lock=&EndLock::lockScreen;
    // Privacy mode in the app of the person who set this up, while they are at the screen.
    HoldService holds(holdSocket(),[owner=std::optional<uid_t>(),read=qint64(0)](uid_t person) mutable {
        const auto now=Seat::now();
        if (!now.signedIn() || now.person!=person) return false;
        if (!read || micros()-read>30000000) {
            read=micros();
            const auto store=load(Places::system(),0);
            owner=store?std::optional(store->uid):std::nullopt;
        }
        return owner==person;
    },&evdevHold);
    QSocketNotifier notice(signalPipe[0],QSocketNotifier::Read);
    QObject::connect(&notice,&QSocketNotifier::activated,&agent,[&agent]{
        char c;[[maybe_unused]] auto n=::read(signalPipe[0],&c,1);
        qCInfo(lcAccess)<<"The system ends this service, as it restarts, shuts down or access was turned off.";
        agent.leave();
    });
    // A package update puts another program in this one's place. systemd starts that when this one ends.
    QTimer replaced;
    QObject::connect(&replaced,&QTimer::timeout,app.get(),[&]{
        if (agent.visiting() || holds.busy() || !QFile::symLinkTarget("/proc/self/exe").endsWith(" (deleted)")) return;
        qCInfo(lcAccess)<<"The program was updated, so the new one takes over.";
        agent.leave();
    });
    replaced.start(60000);
    QTimer::singleShot(0,&agent,&Agent::listen);
    return Log::finish(QCoreApplication::exec());
}
}
