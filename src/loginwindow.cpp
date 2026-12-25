#include "loginwindow.h"
#include "brandinfo.h"
#include "log.h"
#include "sharedinput.h"
#include "hostcontrol.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QProcess>
#include <QSocketNotifier>
#include <QSslSocket>
#include <QThread>
#include <QTimer>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <CoreGraphics/CoreGraphics.h>
#include <csignal>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace flux {
// macstream.mm: CGDisplayStream, for a login window where ScreenCaptureKit is not available.
std::unique_ptr<Capture> displayStream(const Display &d,int fps);
}

namespace flux::LoginWindow {
namespace {
constexpr int format=1;
constexpr qint64 maxStore=256*1024,maxList=64*1024;

QString hex(const QByteArray &key) {return QString::fromLatin1(key.toHex());}
// Tells the saved access of one person and edition from another without
// giving anything away, as on Windows.
QString ownerTag() {
    const auto key=Saved::seed(Saved::Identity::GrantIntegrity);
    return key.isEmpty()?QString():
        hex(QMessageAuthenticationCode::hash("FluxDesk unattended access",key,QCryptographicHash::Sha256));
}
QJsonObject deviceJson(const Saved::Device &d) {
    return {{"key",hex(d.key)},{"name",d.name.left(64)},{"flags",int(flags(d))},
            {"duration",d.duration},{"idle",d.idle},{"watermark",d.watermark.left(256)}};
}
bool hexKey(const QJsonValue &v,QByteArray &out) {
    const auto text=v.toString();
    if (text.size()!=64) return false;
    for (const QChar c:text) if (!isxdigit(c.toLatin1()) || c.unicode()>127) return false;
    out=QByteArray::fromHex(text.toLatin1());
    return out.size()==32;
}
int bounded(const QJsonValue &v,int low,int otherwise,int high) {
    if (!v.isDouble()) return otherwise;
    const double n=v.toDouble();
    return n>=low && n<=high && n==double(qint64(n))?int(n):otherwise;
}
// Reads a file that only `owner` may change, without following a link at
// its end, waiting on a pipe or reading more than `limit`.
std::optional<QByteArray> readOwned(const QString &path,uid_t owner,bool secret,qint64 limit,QString *why=nullptr) {
    const auto fail=[why,&path](const QString &text)->std::optional<QByteArray> {
        if (why) *why=path+": "+text;
        return std::nullopt;
    };
    const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if (fd<0) return fail(QString::fromLocal8Bit(strerror(errno)));
    struct stat st{};
    QByteArray data;
    bool ok=::fstat(fd,&st)==0 && S_ISREG(st.st_mode) && st.st_uid==owner && st.st_size<=limit &&
            !(st.st_mode&(secret?077:022));
    if (ok) {
        data.resize(qsizetype(st.st_size));
        qsizetype done=0;
        while (ok && done<data.size()) {
            const auto n=::read(fd,data.data()+done,size_t(data.size()-done));
            if (n<=0) ok=false; else done+=n;
        }
    }
    ::close(fd);
    if (!ok) return fail(QString("not a regular file of user %1 that only it can change").arg(owner));
    return data;
}
// A folder that only `owner` can change, and so are those it is in, up to
// one that the system owns.
bool safeFolder(const QString &path,uid_t owner) {
    auto dir=QDir::cleanPath(path);
    for (int depth=0;depth<16 && !dir.isEmpty() && dir!="/";++depth) {
        struct stat st{};
        if (::lstat(QFile::encodeName(dir).constData(),&st) || !S_ISDIR(st.st_mode) || (st.st_mode&022) ||
            (st.st_uid!=owner && st.st_uid!=0)) return false;
        dir=QFileInfo(dir).path();
    }
    return true;
}
// Replaces a file in one step. Root gives it to `owner`.
bool writeFile(const QString &path,const QByteArray &data,mode_t mode,uid_t owner,gid_t group) {
    const auto temp=QFile::encodeName(path+".new");
    ::unlink(temp.constData());
    const int fd=::open(temp.constData(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if (fd<0) return false;
    bool ok=::fchmod(fd,mode)==0 && (geteuid()!=0 || ::fchown(fd,owner,group)==0);
    qsizetype done=0;
    while (ok && done<data.size()) {
        const auto n=::write(fd,data.constData()+done,size_t(data.size()-done));
        if (n<=0) ok=false; else done+=n;
    }
    ok=ok && ::fsync(fd)==0;
    ::close(fd);
    ok=ok && ::rename(temp.constData(),QFile::encodeName(path).constData())==0;
    if (!ok) ::unlink(temp.constData());
    return ok;
}
bool makeFolder(const QString &path,uid_t owner) {
    if (!QDir().mkpath(path)) return false;
    // Root makes the folders below /Library/Application Support its own.
    if (geteuid()==0) {
        for (auto dir=QDir::cleanPath(path);dir.startsWith("/Library/Application Support/");dir=QFileInfo(dir).path())
            if (::lchown(QFile::encodeName(dir).constData(),owner,0) || ::chmod(QFile::encodeName(dir).constData(),0755)) return false;
    }
    return safeFolder(path,owner);
}
QByteArray xml(const QString &text) {return text.toHtmlEscaped().toUtf8();}
QByteArray agentPlist(const Places &places,const QString &program) {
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
QString plistPath(const Places &places) {return places.agents+"/"+label()+".loginwindow.plist";}

// The program's own app bundle, or nothing when it runs outside one.
QString ownBundle() {
    const QDir macos(QCoreApplication::applicationDirPath());
    const auto bundle=QDir::cleanPath(macos.absoluteFilePath("../.."));
    return macos.dirName()=="MacOS" && bundle.endsWith(".app") && QFileInfo(bundle+"/Contents/Info.plist").isFile()?bundle:QString();
}
int runTool(const QString &program,const QStringList &arguments) {
    QProcess p;
    p.setProcessChannelMode(QProcess::ForwardedChannels);
    p.start(program,arguments);
    if (!p.waitForFinished(600000)) {p.kill();return -1;}
    return p.exitStatus()==QProcess::NormalExit?p.exitCode():-1;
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
// Usable displays in one session, the main one first. As in agent.cpp.
QVector<Display> usable() {
    Config cfg;
    for (const auto &screen:displays()) {
        if (!supported(screen.pixels) || cfg.screens.size()==maxDisplays) continue;
        cfg.screens.append(screen);
        if (!cfg.supportedDisplays()) cfg.screens.removeLast();
    }
    return cfg.screens;
}
}

QString label() {
#ifdef FLUX_LITE
    return QString::fromUtf8(brand::id)+"Lite";
#else
    return QString::fromUtf8(brand::id);
#endif
}
Places Places::system() {
    return {"/Library/Application Support/"+label()+"/LoginWindow","/Library/LaunchAgents","/Library/Logs"};
}
QString allowedPath(const QString &home) {return home+"/Library/Application Support/"+label()+"/LoginWindow/allowed.json";}
QString requestPath(const QString &home) {return home+"/Library/Application Support/"+label()+"/LoginWindow/request.json";}
quint8 flags(const Saved::Device &d) {
    return quint8((d.control?Control:0)|(d.files?Files:0)|(d.gamepads?Gamepads:0)|(d.privacy && d.control?Privacy:0)|
                  (d.local?Local:0)|(d.displayChanges?DisplayChanges:0)|(d.powerControls?PowerControls:0));
}

QByteArray request(const Unattended::Settings &s,const QList<Saved::Device> &allowed) {
    if (Saved::seed(Saved::Identity::GrantIntegrity,true).isEmpty()) return {};
    QJsonArray devices;
    for (const auto &d:allowed) if (d.key.size()==32) devices.append(deviceJson(d));
    const auto relay=qEnvironmentVariable("FLUXDESK_RELAY_URL").left(500);
    QJsonObject o{{"format",format},{"version",QString(FLUX_VERSION)},{"owner",ownerTag()},
        {"local",QString::fromLatin1(Saved::seed(Saved::Identity::LocalHost).toBase64())},
        {"internet",QString::fromLatin1(Saved::seed(Saved::Identity::InternetHost).toBase64())},
        {"settings",QJsonObject{{"mode",int(s.mode)},{"fps",s.fps},{"mbps",s.mbps},{"resolution",s.resolution},{"relays",int(s.relays)}}},
        {"relayUrl",relay},{"devices",devices}};
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
std::optional<Store> parse(const QByteArray &json,bool store) {
    QJsonParseError error{};
    const auto doc=QJsonDocument::fromJson(json,&error);
    if (error.error!=QJsonParseError::NoError || !doc.isObject()) return {};
    const auto o=doc.object();
    if (o.value("format").toInt()!=format) return {};
    Store s;
    s.version=o.value("version").toString().left(32);
    s.owner=o.value("owner").toString();
    if (s.owner.size()!=64) return {};
    s.local=QByteArray::fromBase64(o.value("local").toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    s.internet=QByteArray::fromBase64(o.value("internet").toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if ((!s.local.isEmpty() && s.local.size()!=32) || (!s.internet.isEmpty() && s.internet.size()!=32) ||
        (s.local.isEmpty() && s.internet.isEmpty())) return {};
    const auto settings=o.value("settings").toObject();
    s.settings={Mode(bounded(settings.value("mode"),0,3,3)),bounded(settings.value("fps"),1,60,120),
                bounded(settings.value("mbps"),5,80,500),bounded(settings.value("resolution"),0,0,2160),
                RelayAccess(bounded(settings.value("relays"),0,2,2))};
    s.relayUrl=o.value("relayUrl").toString();
    if (s.relayUrl.size()>500) return {};
    const auto list=o.value("devices").toArray();
    if (list.size()>64) return {};
    for (const auto &item:list) {
        const auto d=item.toObject();
        Saved::Device device;
        if (!hexKey(d.value("key"),device.key)) return {};
        const int f=bounded(d.value("flags"),0,-1,127);
        if (f<0) return {};
        device.name=d.value("name").toString().left(64);
        device.watermark=d.value("watermark").toString().left(256);
        device.duration=bounded(d.value("duration"),0,0,0x7fffffff);
        device.idle=bounded(d.value("idle"),0,0,0x7fffffff);
        device.local=f&Local;device.control=f&Control;device.files=f&Files;device.gamepads=f&Gamepads;
        device.privacy=device.control && (f&Privacy);device.displayChanges=f&DisplayChanges;device.powerControls=f&PowerControls;
        s.devices.append(device);
    }
    if (store) {
        const int uid=bounded(o.value("uid"),1,0,0x7fffffff);
        s.home=o.value("home").toString();
        if (!uid || !QDir::isAbsolutePath(s.home) || s.home.size()>1024 || QDir::cleanPath(s.home)!=s.home) return {};
        s.uid=uid_t(uid);
    }
    return s;
}
bool install(const Store &s,const Places &places,const QString &program,uid_t owner,QString *why) {
    const auto fail=[why](const QString &text){if (why) *why=text;return false;};
    if (!makeFolder(places.base,owner)) return fail("Could not prepare "+places.base+".");
    if (!QDir().mkpath(places.agents) || !safeFolder(places.agents,owner)) return fail(places.agents+" is not safe to use.");
    QJsonArray devices,keys;
    for (const auto &d:s.devices) {devices.append(deviceJson(d));keys.append(hex(d.key));}
    QJsonObject store{{"format",format},{"version",s.version},{"owner",s.owner},
        {"local",QString::fromLatin1(s.local.toBase64())},{"internet",QString::fromLatin1(s.internet.toBase64())},
        {"settings",QJsonObject{{"mode",int(s.settings.mode)},{"fps",s.settings.fps},{"mbps",s.settings.mbps},
                                {"resolution",s.settings.resolution},{"relays",int(s.settings.relays)}}},
        {"relayUrl",s.relayUrl},{"devices",devices},{"uid",int(s.uid)},{"home",s.home}};
    const QJsonObject status{{"format",format},{"version",s.version},{"owner",s.owner},{"devices",keys}};
    if (!writeFile(places.store(),QJsonDocument(store).toJson(QJsonDocument::Compact),0600,owner,0) ||
        !writeFile(places.status(),QJsonDocument(status).toJson(QJsonDocument::Compact),0644,owner,0) ||
        !writeFile(plistPath(places),agentPlist(places,program),0644,owner,0))
        return fail("Could not write the files for access at the login window.");
    return true;
}
std::optional<Store> load(const Places &places,uid_t owner,QString *why) {
    if (!safeFolder(places.base,owner)) {
        if (why) *why=places.base+" is missing or others can change it.";
        return {};
    }
    const auto data=readOwned(places.store(),owner,true,maxStore,why);
    if (!data) return {};
    auto store=parse(*data,true);
    if (!store && why) *why=places.store()+" is damaged.";
    return store;
}
QList<Saved::Device> effective(const Store &store) {
    const auto data=readOwned(allowedPath(store.home),store.uid,false,maxList);
    if (!data) return {};
    const auto doc=QJsonDocument::fromJson(*data);
    QHash<QByteArray,int> granted;
    for (const auto &item:doc.object().value("devices").toArray()) {
        QByteArray key;
        const int f=bounded(item.toObject().value("flags"),0,-1,127);
        if (hexKey(item.toObject().value("key"),key) && f>=0) granted.insert(key,f);
    }
    QList<Saved::Device> result;
    for (auto d:store.devices) {
        const int f=granted.value(d.key,-1);
        // A device for the other listener is another grant.
        if (f<0 || bool(f&Local)!=d.local) continue;
        d.control=d.control && (f&Control);d.files=d.files && (f&Files);d.gamepads=d.gamepads && (f&Gamepads);
        d.privacy=d.privacy && d.control && (f&Privacy);
        d.displayChanges=d.displayChanges && (f&DisplayChanges);d.powerControls=d.powerControls && (f&PowerControls);
        result.append(d);
    }
    return result;
}

Status status() {
    Status now;
    const auto places=Places::system();
    now.installed=QFileInfo::exists(plistPath(places));
    const auto data=readOwned(places.status(),0,false,maxStore);
    if (!now.installed || !data) return now;
    const auto o=QJsonDocument::fromJson(*data).object();
    now.ours=!o.value("owner").toString().isEmpty() && o.value("owner").toString()==ownerTag();
    now.current=o.value("version").toString()==QLatin1String(FLUX_VERSION);
    for (const auto &key:o.value("devices").toArray()) {
        QByteArray k;
        if (hexKey(key,k)) now.devices.append(k);
    }
    return now;
}
bool publish(const QList<Saved::Device> &allowed) {
    if (!QFileInfo::exists(plistPath(Places::system()))) return true;
    QJsonArray devices;
    for (const auto &d:allowed) if (d.key.size()==32) devices.append(QJsonObject{{"key",hex(d.key)},{"flags",int(flags(d))}});
    const auto path=allowedPath(QDir::homePath());
    if (!QDir().mkpath(QFileInfo(path).path())) return false;
    return writeFile(path,QJsonDocument(QJsonObject{{"devices",devices}}).toJson(QJsonDocument::Compact),0600,getuid(),getgid());
}
Outcome setUp(const Unattended::Settings &settings,const QList<Saved::Device> &allowed) {
    const auto data=request(settings,allowed);
    const auto path=requestPath(QDir::homePath());
    if (data.isEmpty() || !QDir().mkpath(QFileInfo(path).path()) || !QFile::setPermissions(QFileInfo(path).path(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner) ||
        !writeFile(path,data,0600,getuid(),getgid())) {
        // Without the key that protects allowed devices there is no request. Saved::seed() says why.
        const int error=errno;
        if (!data.isEmpty()) qCWarning(lcAccess).noquote()<<"Could not write the request for access at the login window to"<<path+":"<<Log::systemError(error);
        return Outcome::Failed;
    }
    // The list goes first, so the agent never serves more than the person allows.
    QJsonArray devices;
    for (const auto &d:allowed) devices.append(QJsonObject{{"key",hex(d.key)},{"flags",int(flags(d))}});
    if (!writeFile(allowedPath(QDir::homePath()),QJsonDocument(QJsonObject{{"devices",devices}}).toJson(QJsonDocument::Compact),
                   0600,getuid(),getgid())) {
        const int error=errno;
        qCWarning(lcAccess).noquote()<<"Could not write the devices allowed at the login window to"<<allowedPath(QDir::homePath())+":"
                                     <<Log::systemError(error);
        QFile::remove(path);return Outcome::Failed;
    }
    const auto result=elevated({"--login-window-setup",path},
        QString::fromUtf8(brand::name)+" wants to answer your allowed devices at the login window.");
    QFile::remove(path);
    if (result==Outcome::Done) qCInfo(lcAccess)<<"Access at the login window is set up for"<<allowed.size()<<"device(s).";
    return result;
}
Outcome turnOff() {
    const auto result=elevated({"--login-window-remove"},QString::fromUtf8(brand::name)+" wants to turn off access at the login window.");
    if (result==Outcome::Done) qCInfo(lcAccess)<<"Access at the login window is turned off.";
    return result;
}

Agent::Agent(Places where,uid_t user,CaptureFactory source,Link::InputSink input)
    : places(std::move(where)),owner(user),capture(std::move(source)),sink(std::move(input)),screens(&usable) {
    // Access can be narrowed or removed at any time. Looking twice a second
    // costs nothing and needs no notification from the person's folder.
    auto *look=new QTimer(this);
    look->setInterval(500);
    connect(look,&QTimer::timeout,this,&Agent::reload);
    look->start();
}
Agent::~Agent() {
    closeListeners();
    if (link) {
        link->disconnect(this);
        QMetaObject::invokeMethod(link,[l=link]{l->leave();l->deleteLater();},Qt::QueuedConnection);
    }
    for (auto *thread:findChildren<QThread *>(QString(),Qt::FindDirectChildrenOnly)) thread->wait();
}
void Agent::closeListeners() {
    for (auto &item:listeners) if (auto *l=std::exchange(item,nullptr)) {
        l->disconnect(this);
        QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();},Qt::QueuedConnection);
    }
}
// What the store and the person's list hold now, or that the store is
// broken or gone, so that a change shows and nothing else repeats.
static QByteArray state(const Places &places,uid_t owner,const std::optional<Store> &store) {
    if (!store) return QFileInfo::exists(places.store())?"broken":"gone";
    return readOwned(places.store(),owner,true,maxStore).value_or(QByteArray())+
           readOwned(allowedPath(store->home),store->uid,false,maxList).value_or(QByteArray("-"));
}
void Agent::listen() {
    if (link || leaving) return;
    QString why;
    const auto store=load(places,owner,&why);
    seen=state(places,owner,store);
    if (!store) {
        if (!QFileInfo::exists(places.store())) {
            qCInfo(lcAccess)<<"Access at the login window was turned off.";
            QCoreApplication::exit(0);
        } else qCWarning(lcAccess).noquote()<<"Access at the login window is unavailable:"<<why;
        return;
    }
    const auto allowed=effective(*store);
    if (allowed.isEmpty()) {
        // Nobody is served. Either the person allows no device here anymore, or their list can't be read.
        QString unreadable;
        if (!readOwned(allowedPath(store->home),store->uid,false,maxList,&unreadable))
            qCWarning(lcAccess).noquote()<<"No device is served at the login window, because the list of allowed devices can't be read:"<<unreadable;
        else qCInfo(lcAccess)<<"No device set up for the login window is still allowed by its owner.";
    }
    if (!store->relayUrl.isEmpty()) qputenv("FLUXDESK_RELAY_URL",store->relayUrl.toUtf8());
    for (int index=0;index<2;++index) {
        if (listeners[index]) continue;
        const bool local=index==0;
        auto secret=local?store->local:store->internet;
        const auto port=Saved::port(Saved::publicKey(secret));
        QByteArray keys;
        for (const auto &d:allowed) if (d.local==local) keys+=d.key;
        if (!keys.isEmpty() && !port)
            qCWarning(lcAccess)<<"Saved access over the"<<(local?"local network":"internet")<<"is unavailable: the store has no usable host key for it.";
        if (keys.isEmpty() || !port) continue;
        auto participant=std::make_shared<SharedInput>(sink);
        auto *l=new Link(capture,{},participant->participant());
        listeners[index]=l;
        auto *io=new QThread(this);io->setObjectName("Login window transport");
        l->moveToThread(io);
        connect(l,&QObject::destroyed,io,&QThread::quit,Qt::DirectConnection);
        connect(io,&QThread::finished,io,&QObject::deleteLater);
        io->start(QThread::HighestPriority);
        connect(l,&Link::finished,this,[this,l,index](QString error){
            if (link==l) return finished(error);
            if (listeners[index]!=l) return;
            listeners[index]=nullptr;
            l->deleteLater();
            if (!error.isEmpty()) qCWarning(lcAccess).noquote()<<"Saved access over the"<<(index==0?"local network":"internet")
                                                              <<"is unavailable. Listening again in 5 s:"<<error;
            // Someone signed in with fast user switching may still hold the port.
            QTimer::singleShot(error.isEmpty()?0:5000,this,&Agent::listen);
        });
        connect(l,&Link::returning,this,[this,l,index,local](QByteArray peer){
            if (listeners[index]!=l) return;
            // Look again. Access may have ended since this connection began.
            const auto now=load(places,owner);
            std::optional<Saved::Device> device;
            if (now && !link && !leaving) for (const auto &d:effective(*now)) if (d.key==peer && d.local==local) device=d;
            Config cfg;
            if (device) cfg.screens=screens();
            if (!device || cfg.screens.isEmpty()) {
                if (device) qCWarning(lcAccess).noquote()<<"No display at the login window for the visit from"<<device->name+".";
                else if (now && !link && !leaving) qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because it is no longer allowed here.";
                QMetaObject::invokeMethod(l,[l]{l->stop();});
                return;
            }
            listeners[index]=nullptr;
            begin(l,*device);
            const auto &s=now->settings;
            cfg.mode=s.mode;cfg.fps=s.fps;cfg.mbps=s.mbps;cfg.resolution=s.resolution;
#ifdef FLUX_LITE
            if (cfg.mode<Mode::Exact) cfg.mode=Mode::Weave;
#endif
            cfg.relays=device->local?RelayAccess::Disabled:s.relays;
            // Nobody is signed in: no files, no gamepads, and no cover, which
            // would need a window here.
            cfg.control=device->control;cfg.gamepads=false;cfg.privacy=false;
            cfg.options.tools=0;
            cfg.options.durationSeconds=device->duration;cfg.options.idleSeconds=device->idle;
            cfg.options.watermark=device->watermark;
            cfg.unattended=true;
            QMetaObject::invokeMethod(l,[l,cfg]{l->acceptSaved(cfg);});
        });
        QMetaObject::invokeMethod(l,[l,port,secret,keys,relays=local?RelayAccess::Disabled:store->settings.relays]() mutable {
            l->openSaved(port,std::move(secret),keys,relays);
        });
    }
}
void Agent::reload() {
    if (leaving) return;
    const auto store=load(places,owner);
    const auto now=state(places,owner,store);
    if (now==seen) return;
    if (link) {
        // The visit ends at once when its device or one of its permissions is taken away.
        bool still=false;
        if (store) for (const auto &d:effective(*store))
            if (d.key==visitor.key && d.local==visitor.local && flags(d)==flags(visitor)) still=true;
        if (!still) {
            qCInfo(lcAccess).noquote()<<"Access for"<<visitor.name<<"("+Log::fingerprint(visitor.key)+")"<<"changed. The visit ends.";
            QMetaObject::invokeMethod(link,[l=link]{l->stop("Access at the login window changed.");});
        }
        seen=now;
        return;
    }
    closeListeners();
    if (!store && !QFileInfo::exists(places.store())) {
        qCInfo(lcAccess)<<"Access at the login window was turned off.";
        QCoreApplication::exit(0);
        return;
    }
    listen();
}
void Agent::begin(Link *l,const Saved::Device &device) {
    closeListeners();
    link=l;visitor=device;
    qCInfo(lcAccess).noquote()<<"Visit from"<<device.name<<"("+Log::fingerprint(device.key)+")"<<(device.control?"with control":"view only")
                              <<(device.local?"over the local network.":"over the internet.");
    connect(l,&Link::started,this,[this,l](const Config &cfg,bool){
        if (link!=l) return;
        // Keep the displays on, and wake them for the first picture.
        IOPMAssertionID keep=0,woken=0;
        const bool kept=IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleDisplaySleep,kIOPMAssertionLevelOn,
                                                    CFSTR("A visit at the login window"),&keep)==kIOReturnSuccess;
        IOPMAssertionDeclareUserActivity(CFSTR("A visit at the login window"),kIOPMUserActiveLocal,&woken);
        awake=std::shared_ptr<void>(nullptr,[kept,keep,woken](void *){
            if (kept) IOPMAssertionRelease(keep);
            if (woken) IOPMAssertionRelease(woken);
        });
        if (!cfg.screens.isEmpty()) for (int step:{1,-1}) sink(cfg.screens.first(),Input::moveBy({step,0}));
        // Nobody is here to answer, so only what the owner allowed in advance.
        QMetaObject::invokeMethod(l,[l,modes=visitor.displayChanges,power=visitor.powerControls]{
            if (modes) l->enableDisplayModes(resolutions(),true);
            if (power) l->enablePower(powerControl(),true);
            l->enableArranging(arranger());
        });
    });
}
void Agent::finished(const QString &error) {
    awake.reset();
    std::exchange(link,nullptr)->deleteLater();
    qCInfo(lcAccess).noquote()<<"Visit from"<<visitor.name<<"ended"+(error.isEmpty()?QString("."):": "+error);
    if (leaving) return QCoreApplication::quit();
    QTimer::singleShot(0,this,&Agent::listen);
}
void Agent::leave() {
    if (std::exchange(leaving,true)) return;
    closeListeners();
    if (!link) return QCoreApplication::quit();
    QMetaObject::invokeMethod(link,&Link::leave);
    QTimer::singleShot(3000,qApp,&QCoreApplication::quit);
}

namespace {
int signalPipe[2]={-1,-1};
void onSignal(int) {const char c=1;[[maybe_unused]] auto n=::write(signalPipe[1],&c,1);}

int agentMain(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QCoreApplication::setOrganizationName(QString::fromUtf8(brand::organization));
    QCoreApplication::setApplicationName(QString::fromUtf8(brand::name)+" login window");
    QCoreApplication::setApplicationVersion(FLUX_VERSION);
    // launchd keeps what goes to stderr in /Library/Logs. See agentPlist().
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
// Run by an administrator: sudo <program> --login-window-setup <request>.
int setupMain(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QCoreApplication::setOrganizationName(QString::fromUtf8(brand::organization));
    QCoreApplication::setApplicationName(QString::fromUtf8(brand::name)+" login window");
    const auto fail=[](const QString &text){std::fprintf(stderr,"%s\n",qPrintable(text));return 1;};
    if (geteuid()!=0) return fail("Run this with sudo.");
    const auto path=QString::fromLocal8Bit(argv[2]);
    struct stat st{};
    if (::lstat(argv[2],&st) || !S_ISREG(st.st_mode) || st.st_uid==0) return fail("The request must be a file of the person who set it up.");
    if (const char *sudo=getenv("SUDO_UID");sudo && uid_t(atol(sudo))!=st.st_uid) return fail("The request belongs to another person.");
    QString why;
    const auto data=readOwned(path,st.st_uid,true,maxStore,&why);
    if (!data) return fail(why);
    auto store=parse(*data,false);
    if (!store) return fail("The request is damaged.");
    const auto *person=getpwuid(st.st_uid);
    if (!person || !person->pw_dir) return fail("Unknown person.");
    store->uid=st.st_uid;store->home=QDir::cleanPath(QString::fromLocal8Bit(person->pw_dir));
    if (store->devices.isEmpty()) return fail("No allowed devices. Allow a device in FluxDesk first.");
    const auto bundle=ownBundle();
    if (bundle.isEmpty()) return fail("Run the program inside its app bundle.");
    if (!selfContained(bundle,QCoreApplication::applicationFilePath(),&why)) return fail(why);
    const auto places=Places::system();
    if (!makeFolder(places.base,0)) return fail("Could not prepare "+places.base+".");
    const auto copy=places.base+"/"+QFileInfo(bundle).fileName();
    if (!copyApp(bundle,copy,&why)) return fail(why);
    if (!install(*store,places,copy+"/Contents/MacOS/"+QFileInfo(QCoreApplication::applicationFilePath()).fileName(),0,&why))
        return fail(why);
    // The request holds the host keys. It goes, removed as its owner.
    if (setegid(st.st_gid)==0 && seteuid(st.st_uid)==0) {
        QFile::remove(path);
        if (seteuid(0) || setegid(0)) return fail("Could not return to root.");
    }
    std::printf("Access at the login window is set up for %lld device(s).\n"
                "It starts the next time the login window shows, for example after you log out.\n"
                "App copy: %s\nLog: %s/%s.loginwindow.log\n",
                static_cast<long long>(store->devices.size()),qPrintable(copy),qPrintable(places.logs),qPrintable(label()));
    return 0;
}
int removeMain(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    if (geteuid()!=0) {std::fprintf(stderr,"Run this with sudo.\n");return 1;}
    const auto places=Places::system();
    // A visit in progress at a login window sees the store go and ends.
    bool ok=true;
    for (const auto &file:{plistPath(places),places.store(),places.status()})
        if (QFileInfo::exists(file) && !QFile::remove(file)) ok=false;
    QDir base(places.base);
    for (const auto &app:base.entryList({"*.app","*.app.new"},QDir::Dirs|QDir::NoDotAndDotDot))
        if (!QDir(base.filePath(app)).removeRecursively()) ok=false;
    base.rmdir(places.base);
    QDir().rmdir(QFileInfo(places.base).path());
    std::printf(ok?"Access at the login window is off.\n":"Some files could not be removed.\n");
    return ok?0:1;
}
// As the person: writes the request that the administrator's step reads.
int requestMain(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QCoreApplication::setOrganizationName(QString::fromUtf8(brand::organization));
#ifdef FLUX_LITE
    QCoreApplication::setApplicationName(QString::fromUtf8(brand::name)+" Lite");
#else
    QCoreApplication::setApplicationName(QString::fromUtf8(brand::name));
#endif
    if (geteuid()==0) {std::fprintf(stderr,"Run this as yourself, without sudo.\n");return 1;}
    const auto allowed=Saved::devices(true);
    if (allowed.isEmpty()) {std::fprintf(stderr,"No allowed devices. Connect from a device once and check Always allow.\n");return 1;}
    const auto data=request({},allowed);
    const auto path=requestPath(QDir::homePath());
    QJsonArray devices;
    for (const auto &d:allowed) devices.append(QJsonObject{{"key",hex(d.key)},{"flags",int(flags(d))}});
    if (data.isEmpty() || !QDir().mkpath(QFileInfo(path).path()) ||
        !writeFile(path,data,0600,getuid(),getgid()) ||
        !writeFile(allowedPath(QDir::homePath()),QJsonDocument(QJsonObject{{"devices",devices}}).toJson(QJsonDocument::Compact),
                   0600,getuid(),getgid())) {
        std::fprintf(stderr,"Could not write %s\n",qPrintable(path));return 1;
    }
    std::printf("%s\n",qPrintable(path));
    return 0;
}
}
int run(int argc,char **argv) {
    if (argc==2 && !qstrcmp(argv[1],"--login-window")) return agentMain(argc,argv);
    if (argc==3 && !qstrcmp(argv[1],"--login-window-setup")) return setupMain(argc,argv);
    if (argc==2 && !qstrcmp(argv[1],"--login-window-remove")) return removeMain(argc,argv);
    if (argc==2 && !qstrcmp(argv[1],"--login-window-request")) return requestMain(argc,argv);
    return -1;
}
}
