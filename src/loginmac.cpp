#include "loginwindow.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSocketNotifier>
#include <QSslSocket>
#include <QTimer>
#include <CoreGraphics/CoreGraphics.h>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>

// The Mac's part of access before sign-in: a LaunchAgent for the login window.
namespace flux {
// macstream.mm: CGDisplayStream, for a login window where ScreenCaptureKit is not available.
std::unique_ptr<Capture> displayStream(const Display &d,int fps);
}
namespace flux::LoginWindow {
namespace {
QByteArray xml(const QString &text) {return text.toHtmlEscaped().toUtf8();}
// The program's own app bundle, or nothing when it runs outside one.
QString ownBundle() {
    const QDir macos(QCoreApplication::applicationDirPath());
    const auto bundle=QDir::cleanPath(macos.absoluteFilePath("../.."));
    return macos.dirName()=="MacOS" && bundle.endsWith(".app") && QFileInfo(bundle+"/Contents/Info.plist").isFile()?bundle:QString();
}
// Whether the program loads only code from its bundle and the system. Root
// runs the copy, so a library from a folder its owner can change, as in a
// build tree, would hand them root.
bool selfContained(const QString &bundle,const QString &program,QString *why) {
    QProcess otool;
    otool.start("/usr/bin/otool",{"-l",program});
    if (!otool.waitForFinished(30000) || otool.exitCode()) {if (why) *why="Could not inspect "+program+".";return false;}
    const auto lines=QString::fromUtf8(otool.readAllStandardOutput()).split('\n');
    for (int i=0;i+2<lines.size();++i) {
        const auto command=lines[i].trimmed();
        if (command!="cmd LC_LOAD_DYLIB" && command!="cmd LC_LOAD_WEAK_DYLIB" && command!="cmd LC_RPATH" &&
            command!="cmd LC_REEXPORT_DYLIB") continue;
        for (int j=i+1;j<qMin(i+4,int(lines.size()));++j) {
            auto line=lines[j].trimmed();
            if (!line.startsWith("name ") && !line.startsWith("path ")) continue;
            line=line.mid(5);
            line=line.left(line.lastIndexOf(" (offset"));
            const bool inside=line.startsWith("@executable_path/") || line.startsWith("@loader_path/") ||
                              line.startsWith("@rpath/") || line.startsWith("/System/") || line.startsWith("/usr/lib/") ||
                              QDir::cleanPath(line).startsWith(bundle+"/");
            if (!inside) {
                if (why) *why="The app loads "+line+" from outside its bundle. Use an app made by packaging/mac.sh.";
                return false;
            }
        }
    }
    return true;
}
// Copies the app to where only administrators can change it, because root
// runs it. The copy is made in a folder only root can enter, then moved.
bool copyApp(const QString &from,const QString &to,QString *why) {
    const auto staging=QFileInfo(to).path()+"/.staging";
    QDir(staging).removeRecursively();
    if (::mkdir(QFile::encodeName(staging).constData(),0700)) {if (why) *why="Could not prepare "+staging+".";return false;}
    const auto temp=staging+"/"+QFileInfo(to).fileName();
    const auto fail=[&](const QString &text){
        QDir(staging).removeRecursively();
        if (why) *why=text;
        return false;
    };
    if (runTool("/usr/bin/ditto",{"--norsrc",from,temp}) ||
        runTool("/usr/sbin/chown",{"-R","root:wheel",temp}) || runTool("/bin/chmod",{"-R","go-w",temp}))
        return fail("Could not copy "+from+".");
    // Nobody can approve a download at the login window.
    runTool("/usr/bin/xattr",{"-dr","com.apple.quarantine",temp});
    QDir(to).removeRecursively();
    if (::rename(QFile::encodeName(temp).constData(),QFile::encodeName(to).constData()))
        return fail("Could not place the copy at "+to+".");
    QDir(staging).removeRecursively();
    return true;
}
}
QByteArray serviceText(const Places &places,const QString &program) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n<dict>\n"
           "  <key>Label</key><string>"+xml(label()+".loginwindow")+"</string>\n"
           "  <key>LimitLoadToSessionType</key><string>LoginWindow</string>\n"
           "  <key>ProgramArguments</key><array><string>"+xml(program)+"</string><string>--login-window</string></array>\n"
           "  <key>RunAtLoad</key><true/>\n"
           "  <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
           "  <key>ThrottleInterval</key><integer>10</integer>\n"
           "  <key>ProcessType</key><string>Interactive</string>\n"
           "  <key>StandardErrorPath</key><string>"+xml(places.logs+"/"+label()+".loginwindow.log")+"</string>\n"
           "</dict>\n</plist>\n";
}
QString servicePath(const Places &places) {return places.agents+"/"+label()+".loginwindow.plist";}
bool available() {return true;}
Places Places::system() {
    return {"/Library/Application Support/"+label()+"/LoginWindow","/Library/LaunchAgents","/Library/Logs"};
}
QString allowedPath(const QString &home) {return home+"/Library/Application Support/"+label()+"/LoginWindow/allowed.json";}
QString requestPath(const QString &home) {return home+"/Library/Application Support/"+label()+"/LoginWindow/request.json";}
bool placeProgram(const Places &places,QString *program,QString *why) {
    const auto bundle=ownBundle();
    if (bundle.isEmpty()) {if (why) *why="Run the program inside its app bundle.";return false;}
    const auto own=QCoreApplication::applicationFilePath();
    if (!selfContained(bundle,own,why)) return false;
    const auto copy=places.base+"/"+QFileInfo(bundle).fileName();
    if (!copyApp(bundle,copy,why)) return false;
    *program=copy+"/Contents/MacOS/"+QFileInfo(own).fileName();
    return true;
}
// macOS starts it the next time the login window shows, and a visit in progress sees the store go.
bool startService(const Places &,QString *) {return true;}
bool serviceRuns(const Places &) {return true;} // The login window starts it, so most of the time it does not.
void endService(const Places &) {}
bool removeProgram(const Places &places) {
    bool ok=true;
    QDir base(places.base);
    for (const auto &app:base.entryList({"*.app","*.app.new"},QDir::Dirs|QDir::NoDotAndDotDot))
        if (!QDir(base.filePath(app)).removeRecursively()) ok=false;
    base.rmdir(places.base);
    QDir().rmdir(QFileInfo(places.base).path());
    return ok;
}
// Runs a step of this program as root after the macOS administrator prompt.
Outcome elevated(const QStringList &arguments,const QString &prompt) {
    QStringList script{"on run argv",
        "set command to quoted form of item 1 of argv",
        "repeat with i from 3 to count of argv",
        "set command to command & \" \" & quoted form of item i of argv",
        "end repeat",
        "do shell script command with prompt (item 2 of argv) with administrator privileges",
        "end run"};
    QStringList args;
    for (const auto &line:script) args<<"-e"<<line;
    args<<QCoreApplication::applicationFilePath()<<prompt<<arguments;
    QProcess p;
    p.start("/usr/bin/osascript",args);
    bool over=false;
    for (int i=0;i<3000 && !over && !QCoreApplication::closingDown();++i) {
        over=p.waitForFinished(200);
        if (!over && (p.state()==QProcess::NotRunning || p.error()!=QProcess::Timedout)) break;
    }
    if (!over) {
        qCWarning(lcAccess).noquote()<<"The administrator step"<<arguments.value(0)<<"did not finish:"<<p.errorString();
        p.kill();return Outcome::Failed;
    }
    const auto error=QString::fromUtf8(p.readAllStandardError());
    if (p.exitStatus()==QProcess::NormalExit && p.exitCode()==0) return Outcome::Done;
    if (error.contains("(-128)")) {
        qCInfo(lcAccess).noquote()<<"The administrator prompt for"<<arguments.value(0)<<"was cancelled.";
        return Outcome::Cancelled;
    }
    qCWarning(lcAccess).noquote()<<QString("The administrator step %1 failed with exit code %2:").arg(arguments.value(0)).arg(p.exitCode())
                                 <<error.trimmed();
    return Outcome::Failed;
}

namespace {
int signalPipe[2]={-1,-1};
void onSignal(int) {const char c=1;[[maybe_unused]] auto n=::write(signalPipe[1],&c,1);}

}
int agentMain(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QCoreApplication::setOrganizationName(QString::fromUtf8(brand::organization));
    QCoreApplication::setApplicationName(QString::fromUtf8(brand::name)+" login window");
    QCoreApplication::setApplicationVersion(FLUX_VERSION);
    // launchd keeps what goes to stderr in /Library/Logs. See serviceText().
    Log::start(Log::Role::LoginWindow);
    if (geteuid()!=0) {qCCritical(lcAccess)<<"Only macOS starts this, as root, at the login window.";return Log::finish(2);}
    QSslSocket::setActiveBackend("openssl");
    if (QSslSocket::activeBackend()!="openssl") {
        qCCritical(lcAccess).noquote()<<"The Qt OpenSSL plugin is missing. TLS backends found:"<<QSslSocket::availableBackends().join(", ");
        return Log::finish(2);
    }
    if (CGPreflightScreenCaptureAccess()) qCInfo(lcAccess)<<"Screen Recording is allowed at the login window.";
    else qCWarning(lcAccess)<<"Screen Recording is not allowed at the login window, so visits may get no picture.";
    // launchd ends the login window session with SIGTERM when someone signs in.
    if (::pipe(signalPipe)) {
        const int error=errno;
        qCCritical(lcAccess).noquote()<<"Could not create the pipe for signals:"<<Log::systemError(error);
        return Log::finish(2);
    }
    struct sigaction action{};
    action.sa_handler=onSignal;
    sigaction(SIGTERM,&action,nullptr);sigaction(SIGINT,&action,nullptr);
    // ScreenCaptureKit first, the older display stream where it is unavailable.
    auto source=[](const Display &d,int fps,Sound)->std::unique_ptr<Capture> {
        try {return flux::capture(d,fps,{});}
        catch (const std::exception &e) {
            qCWarning(lcCapture).noquote()<<"ScreenCaptureKit could not capture"<<d.name+":"<<QString::fromUtf8(e.what())<<"Trying CGDisplayStream.";
            if (auto stream=displayStream(d,fps)) return stream;
            throw;
        }
    };
    Agent agent(Places::system(),0,source,&inject);
    QSocketNotifier notice(signalPipe[0],QSocketNotifier::Read);
    QObject::connect(&notice,&QSocketNotifier::activated,&agent,[&agent]{
        char c;[[maybe_unused]] auto n=::read(signalPipe[0],&c,1);
        qCInfo(lcAccess)<<"Leaving the login window, as someone signs in.";
        agent.leave();
    });
    QTimer::singleShot(0,&agent,&Agent::listen);
    return Log::finish(app.exec());
}
}
