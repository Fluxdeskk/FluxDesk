#include "loginwindow.h"
#include "guard.h"
#include "awake.h"
#include "managed.h"
#include "brandinfo.h"
#include "halls.h"
#include "log.h"
#include "loopguard.h"
#include "reception.h"
#include "relays.h"
#include "sharedinput.h"
#include "shelldoor.h"
#include "teamhost.h"
#include "hostcontrol.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageAuthenticationCode>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QSocketNotifier>
#include <QSslSocket>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <QScopeGuard>
#include "virtualscreen.h"
#ifdef Q_OS_MACOS
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <CoreGraphics/CoreGraphics.h>
#else
#include "linuxseat.h"
#endif
#include <csignal>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef Q_OS_MACOS
namespace flux {
// macstream.mm: CGDisplayStream, for a login window where ScreenCaptureKit is not available.
std::unique_ptr<Capture> displayStream(const Display &d,int fps);
}
#endif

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
            {"duration",d.duration},{"idle",d.idle},{"watermark",d.watermark.left(256)},{"byItself",d.byItself},{"more",int(more(d))}};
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
}
std::optional<QByteArray> readOwned(const QString &path,uid_t owner,bool secret,qint64 limit,QString *why) {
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
namespace {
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
}
bool makeFolder(const QString &path,uid_t owner) {
    if (!QDir().mkpath(path)) return false;
#ifdef Q_OS_MACOS
    const QString shared="/Library/Application Support/";
#else
    const QString shared="/var/lib/";
#endif
    // Root makes the folders below the one that all programs share its own.
    if (geteuid()==0) {
        for (auto dir=QDir::cleanPath(path);dir.startsWith(shared);dir=QFileInfo(dir).path())
            if (::lchown(QFile::encodeName(dir).constData(),owner,0) || ::chmod(QFile::encodeName(dir).constData(),0755)) return false;
    }
    return safeFolder(path,owner);
}
int runTool(const QString &program,const QStringList &arguments) {
    QProcess p;
    p.setProcessChannelMode(QProcess::ForwardedChannels);
    p.start(program,arguments);
    if (!p.waitForFinished(600000)) {p.kill();return -1;}
    return p.exitStatus()==QProcess::NormalExit?p.exitCode():-1;
}
namespace {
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
// Later permissions. An earlier installed copy takes no larger flags, and does
// not look for these. A terminal needs someone's own process, so never here.
quint8 more(const Saved::Device &d) {return quint8((d.recording?1:0)|(d.lockAfter?2:0));}
quint8 flags(const Saved::Device &d) {
    return quint8((d.control?Control:0)|(d.files?Files:0)|(d.gamepads?Gamepads:0)|(d.privacy && d.control?Privacy:0)|
                  (d.local?Local:0)|(d.displayChanges?DisplayChanges:0)|(d.powerControls?PowerControls:0));
}

QByteArray request(const Unattended::Settings &s,const QList<Saved::Device> &allowed,bool others) {
    if (Saved::seed(Saved::Identity::GrantIntegrity,true).isEmpty()) return {};
    const auto entrance=others?Entrance::settings():Entrance::Settings();
    QJsonArray devices;
    // Access for one visit never becomes more than that by asking an administrator.
    for (const auto &d:allowed) if (d.key.size()==32 && !d.until) devices.append(deviceJson(d));
    QJsonObject o{{"format",format},{"version",QString(FLUX_VERSION)},{"owner",ownerTag()},
        {"local",QString::fromLatin1(Saved::seed(Saved::Identity::LocalHost,entrance.open()).toBase64())},
        {"internet",QString::fromLatin1(Saved::seed(Saved::Identity::InternetHost).toBase64())},
        {"settings",QJsonObject{{"mode",int(s.mode)},{"fps",s.fps},{"mbps",s.mbps},{"resolution",s.resolution},{"relays",int(s.relays)},{"awake",s.awake && others},{"picture",s.picture}}},
        {"ways",QString::fromUtf8(Relays::carried().pack())},{"doors",others?QString::fromLatin1(ShellDoor::keys().toHex()):QString()},
        {"guard",QString::fromUtf8(Guard::kept().text())},{"devices",devices}};
    if (!others) o.insert("hold",true);
    if (entrance.open()) o.insert("entrance",QString::fromLatin1(entrance.pack().toBase64()));
    if (const auto computer=others?TeamUnattended::enrollment():std::nullopt)
        o.insert("team",QJsonObject{{"key",QString::fromLatin1(computer->key)},{"info",QString::fromUtf8(computer->pack())}});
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
    if ((!s.local.isEmpty() && s.local.size()!=32) || (!s.internet.isEmpty() && s.internet.size()!=32)) return {};
    const auto settings=o.value("settings").toObject();
    s.settings={Mode(bounded(settings.value("mode"),0,3,3)),bounded(settings.value("fps"),1,60,120),
                bounded(settings.value("mbps"),5,80,500),bounded(settings.value("resolution"),0,0,2160),
                RelayAccess(bounded(settings.value("relays"),0,2,2)),settings.value("awake").toBool(true)};
    s.settings.picture=settings.value("picture").toBool(true);
    s.hold=o.value("hold").toBool();
    s.ways=o.value("ways").toString().toUtf8();
    if (s.ways.size()>8192) return {};
    s.doors=QByteArray::fromHex(o.value("doors").toString().left(129).toLatin1());
    if (!s.doors.isEmpty() && s.doors.size()!=64) return {};
    s.guard=o.value("guard").toString().toUtf8();
    if (s.guard.size()>8192 || !Guard::Rules::read(s.guard)) return {};
    if (const auto entrance=o.value("entrance").toString();!entrance.isEmpty())
        s.entrance=Entrance::Settings::unpack(QByteArray::fromBase64(entrance.toLatin1(),QByteArray::AbortOnBase64DecodingErrors));
    const auto team=o.value("team").toObject();
    s.teamKey=team.value("key").toString().toLatin1();s.teamInfo=team.value("info").toString().toUtf8();
    if (!TeamUnattended::Enrolled::unpack(s.teamInfo,s.teamKey)) {s.teamKey.clear();s.teamInfo.clear();}
    if (s.local.isEmpty() && s.internet.isEmpty() && s.teamKey.isEmpty() && !s.hold) return {};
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
        device.byItself=d.value("byItself").toBool();
        const int m=bounded(d.value("more"),0,0,255);
        device.recording=m&1;device.lockAfter=m&2;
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
    QJsonObject grants;
    for (const auto &d:s.devices) {devices.append(deviceJson(d));keys.append(hex(d.key));grants.insert(hex(d.key),int(flags(d)));}
    QJsonObject store{{"format",format},{"version",s.version},{"owner",s.owner},
        {"local",QString::fromLatin1(s.local.toBase64())},{"internet",QString::fromLatin1(s.internet.toBase64())},
        {"settings",QJsonObject{{"mode",int(s.settings.mode)},{"fps",s.settings.fps},{"mbps",s.settings.mbps},
                                {"resolution",s.settings.resolution},{"relays",int(s.settings.relays)},{"awake",s.settings.awake},{"picture",s.settings.picture}}},
        {"ways",QString::fromUtf8(s.ways)},{"doors",QString::fromLatin1(s.doors.toHex())},
        {"guard",QString::fromUtf8(s.guard)},{"devices",devices},{"uid",int(s.uid)},{"home",s.home}};
    if (s.hold) store.insert("hold",true);
    QJsonObject status{{"format",format},{"version",s.version},{"owner",s.owner},{"devices",keys},{"grants",grants}};
    if (s.entrance.open()) {
        store.insert("entrance",QString::fromLatin1(s.entrance.pack().toBase64()));
        status.insert("entrance",QString::fromLatin1(Unattended::mark(s.entrance)));
    }
    if (!s.teamKey.isEmpty()) {
        store.insert("team",QJsonObject{{"key",QString::fromLatin1(s.teamKey)},{"info",QString::fromUtf8(s.teamInfo)}});
        if (const auto computer=TeamUnattended::Enrolled::unpack(s.teamInfo,s.teamKey)) status.insert("team",QString::fromLatin1(computer->mark()));
    }
    QFile::remove(places.arrivals());
    if (!writeFile(places.store(),QJsonDocument(store).toJson(QJsonDocument::Compact),0600,owner,0) ||
        !writeFile(places.status(),QJsonDocument(status).toJson(QJsonDocument::Compact),0644,owner,0) ||
        !writeFile(servicePath(places),serviceText(places,program),0644,owner,0))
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
namespace {
// What the person's own list allows now, for each key.
std::optional<QHash<QByteArray,int>> listed(const Store &store) {
    const auto data=readOwned(allowedPath(store.home),store.uid,false,maxList);
    if (!data) return {};
    QHash<QByteArray,int> granted;
    const auto now=QDateTime::currentSecsSinceEpoch();
    for (const auto &item:QJsonDocument::fromJson(*data).object().value("devices").toArray()) {
        const auto o=item.toObject();
        QByteArray key;
        const int f=bounded(o.value("flags"),0,-1,127);
        const auto until=o.value("until").toInteger();
        if (hexKey(o.value("key"),key) && f>=0 && (!until || until>now)) granted.insert(key,f|bounded(o.value("more"),0,0,255)<<8);
    }
    return granted;
}
// Only takes away.
void narrow(Saved::Device &d,int f) {
    d.control=d.control && (f&Control);d.files=d.files && (f&Files);d.gamepads=d.gamepads && (f&Gamepads);
    d.privacy=d.privacy && d.control && (f&Privacy);
    d.displayChanges=d.displayChanges && (f&DisplayChanges);d.powerControls=d.powerControls && (f&PowerControls);
    d.recording=d.recording && (f&1<<8);
    d.lockAfter=d.lockAfter || (f&2<<8); // This one protects.
}
}
QList<Saved::Device> effective(const Store &store) {
    const auto granted=listed(store);
    if (!granted) return {};
    QList<Saved::Device> result;
    for (auto d:store.devices) {
        const int f=granted->value(d.key,-1);
        // A device for the other listener is another grant.
        if (f<0 || bool(f&Local)!=d.local) continue;
        narrow(d,f);
        result.append(d);
    }
    return result;
}

bool teamHolds(const Store &store) {
    const auto data=readOwned(allowedPath(store.home),store.uid,false,maxList);
    const auto computer=TeamUnattended::Enrolled::unpack(store.teamInfo,store.teamKey);
    return data && computer && QJsonDocument::fromJson(*data).object().value("team").toString().toLatin1()==computer->mark();
}
QByteArray guardOf(const Store &store) {
    const auto data=readOwned(allowedPath(store.home),store.uid,false,maxList);
    return data?QJsonDocument::fromJson(*data).object().value("guard").toString().toUtf8():QByteArray();
}
bool entranceHolds(const Store &store) {
    const auto data=readOwned(allowedPath(store.home),store.uid,false,maxList);
    const auto mark=Unattended::mark(store.entrance);
    return data && !mark.isEmpty() && QJsonDocument::fromJson(*data).object().value("entrance").toString().toLatin1()==mark;
}
namespace {
struct Arrival {Saved::Device device;qint64 time=0;QByteArray mark;};
QList<Arrival> readArrivals(const Places &places,uid_t owner) {
    QList<Arrival> result;
    const auto data=readOwned(places.arrivals(),owner,false,maxList);
    if (!data) return result;
    for (const auto &item:QJsonDocument::fromJson(*data).object().value("devices").toArray()) {
        const auto o=item.toObject();
        Arrival a;
        if (!hexKey(o.value("key"),a.device.key) || result.size()==32) continue;
        a.device.name=o.value("name").toString().left(64);a.device.until=o.value("until").toInteger();
        a.time=o.value("time").toInteger();a.mark=o.value("mark").toString().toLatin1();
        result.append(a);
    }
    return result;
}
}
QList<Saved::Device> welcomed(const Store &store,const Places &places,uid_t owner) {
    QList<Saved::Device> result;
    if (!entranceHolds(store)) return result;
    const auto path=allowedPath(store.home);
    const auto mark=Unattended::mark(store.entrance);
    const auto changed=QFileInfo(path).lastModified().toSecsSinceEpoch(),now=QDateTime::currentSecsSinceEpoch();
    const auto kept=listed(store).value_or(QHash<QByteArray,int>());
    for (const auto &a:readArrivals(places,owner)) {
        // Newer than the person's list, it is not in there yet. Otherwise its absence means that they removed it.
        if (a.mark!=mark || (a.device.until && a.device.until<=now) || (!kept.contains(a.device.key) && a.time<changed)) continue;
        auto d=store.entrance.device();
        d.key=a.device.key;d.name=a.device.name;d.until=a.device.until;
        // The person may have taken something away from this one since.
        if (const auto it=kept.constFind(d.key);it!=kept.constEnd()) narrow(d,*it);
        result.append(d);
    }
    return result;
}
bool welcome(const Saved::Device &device,const Store &store,const Places &places,uid_t owner) {
    QJsonArray list{QJsonObject{{"key",hex(device.key)},{"name",device.name.left(64)},{"until",device.until},
                                {"time",QDateTime::currentSecsSinceEpoch()},{"mark",QString::fromLatin1(Unattended::mark(store.entrance))}}};
    for (const auto &a:readArrivals(places,owner)) if (a.device.key!=device.key && list.size()<32)
        list.append(QJsonObject{{"key",hex(a.device.key)},{"name",a.device.name},{"until",a.device.until},{"time",a.time},{"mark",QString::fromLatin1(a.mark)}});
    return writeFile(places.arrivals(),QJsonDocument(QJsonObject{{"devices",list}}).toJson(QJsonDocument::Compact),0644,owner,0);
}
QList<Saved::Device> arrivals() {
    QList<Saved::Device> result;
    const auto entrance=Entrance::settings();
    const auto mark=Unattended::mark(entrance);
    QSettings prefs;
    const auto last=prefs.value("loginWindowArrivals").toLongLong();
    auto newest=last;
    for (const auto &a:readArrivals(Places::system(),0)) {
        newest=qMax(newest,a.time);
        if (a.time<=last || a.mark!=mark || mark.isEmpty()) continue;
        auto d=entrance.device();
        d.key=a.device.key;d.name=Saved::cleaned(a.device.name);d.until=a.device.until;
        result.append(d);
    }
    if (newest!=last) prefs.setValue("loginWindowArrivals",newest);
    return result;
}

Status status() {
    Status now;
    const auto places=Places::system();
    now.installed=QFileInfo::exists(servicePath(places));
    const auto data=readOwned(places.status(),0,false,maxStore);
    if (!now.installed || !data) return now;
    const auto o=QJsonDocument::fromJson(*data).object();
    now.ours=!o.value("owner").toString().isEmpty() && o.value("owner").toString()==ownerTag();
    now.current=o.value("version").toString()==QLatin1String(FLUX_VERSION);
    now.runs=serviceRuns(places);
    now.entrance=o.value("entrance").toString().toLatin1();now.team=o.value("team").toString().toLatin1();
    now.visitors=QByteArray::fromHex(o.value("visitors").toString().toLatin1());
    for (const auto &key:o.value("devices").toArray()) {
        QByteArray k;
        if (!hexKey(key,k)) continue;
        now.devices.append(k);
        if (const auto f=o.value("grants").toObject().value(key.toString());f.isDouble()) now.grants.insert(k,f.toInt());
    }
    return now;
}
namespace {
QByteArray allowedList(const QList<Saved::Device> &allowed) {
    QJsonArray devices;
    // Under management, nobody comes in but people of the workspace.
    if (Managed::personalAccess()) for (const auto &d:allowed) if (d.key.size()==32) {
        QJsonObject one{{"key",hex(d.key)},{"flags",int(flags(d))},{"more",int(more(d))}};
        if (d.until) one.insert("until",d.until);
        devices.append(one);
    }
    return QJsonDocument(QJsonObject{{"devices",devices},{"entrance",QString::fromLatin1(Unattended::mark(Entrance::settings()))},
                                     {"team",QString::fromLatin1(TeamUnattended::mark())},
                                     {"guard",QString::fromUtf8(Guard::kept().text())}}).toJson(QJsonDocument::Compact);
}
}
bool publish(const QList<Saved::Device> &allowed) {
    if (!QFileInfo::exists(servicePath(Places::system()))) return true;
    const auto path=allowedPath(QDir::homePath());
    return QDir().mkpath(QFileInfo(path).path()) && writeFile(path,allowedList(allowed),0600,getuid(),getgid());
}
namespace {
// What the person allows, in their own folder. It goes first, so that the
// agent never serves more than that. Then what the administrator's step reads.
bool writeRequest(const Unattended::Settings &settings,const QList<Saved::Device> &allowed,bool others) {
    const auto data=request(settings,allowed,others);
    const auto path=requestPath(QDir::homePath()),folder=QFileInfo(path).path();
    // Without the key that protects allowed devices there is no request. Saved::seed() says why.
    if (data.isEmpty()) return false;
    if (!QDir().mkpath(folder) || !QFile::setPermissions(folder,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner) ||
        !writeFile(allowedPath(QDir::homePath()),allowedList(allowed),0600,getuid(),getgid()) || !writeFile(path,data,0600,getuid(),getgid())) {
        const int error=errno;
        qCWarning(lcAccess).noquote()<<"Could not write the request for access before sign-in to"<<folder+":"<<Log::systemError(error);
        QFile::remove(path);
        return false;
    }
    return true;
}
}
Outcome setUp(const Unattended::Settings &settings,const QList<Saved::Device> &allowed,bool others) {
    if (!writeRequest(settings,allowed,others)) return Outcome::Failed;
    const auto path=requestPath(QDir::homePath());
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
    : reception(new Reception(this)),places(std::move(where)),owner(user),capture(std::move(source)),sink(std::move(input)),screens(&usable),halls(new Halls(this)) {
    // Access can be narrowed or removed at any time. Looking twice a second
    // costs nothing and needs no notification from the person's folder.
    reception->admit=[this](const Saved::Device &device){return admit(device);};
    connect(halls,&Halls::arrived,this,&Agent::arrived);
    connect(halls,&Halls::ended,this,[this](int way,const QString &error){
        if (!error.isEmpty()) qCWarning(lcAccess).noquote()<<"Saved access over the"<<(way==0?"local network":"internet")
                                                          <<"is unavailable. Listening again in 5 s:"<<error;
        // Someone signed in with fast user switching may still hold the port.
        QTimer::singleShot(error.isEmpty()?0:5000,this,&Agent::listen);
    });
    auto *look=new QTimer(this);
    look->setInterval(500);
    connect(look,&QTimer::timeout,this,&Agent::reload);
    look->start();
}
Agent::~Agent() {
    for (const auto &v:std::exchange(visits,{})) {
        v.link->disconnect(this);
        QMetaObject::invokeMethod(v.link,[l=v.link]{l->leave();l->deleteLater();},Qt::QueuedConnection);
    }
    halls->close();
    finishTransports(this);
}
Agent::Visit *Agent::visitOf(const Link *l) {
    const auto it=std::find_if(visits.begin(),visits.end(),[l](const Visit &v){return v.link==l;});
    return it==visits.end()?nullptr:&*it;
}
bool Agent::full() const {
    if (visits.size()<=3) return false;
    qint64 pixels=0;
    for (const auto &screen:displays()) pixels+=qint64(screen.pixels.width())*screen.pixels.height();
    return visits.size()>Halls::most(pixels);
}
// The first one gets every picture, and the others share what this computer makes beside that.
void Agent::shareOut() {
    const int most=Halls::share(int(visits.size())-1);
    bool first=true;
    for (const auto &v:std::as_const(visits)) QMetaObject::invokeMethod(v.link,[l=v.link,rate=std::exchange(first,false)?0:most]{l->limitRate(rate);});
}
// The person's own FluxDesk answers while they are signed in to a desktop with
// X11: it has the clipboard, files and sound, which take someone signed in.
// With Wayland its desktop asks someone to pick a screen, at least once, so this
// process goes on, as it does at the sign-in screen and for everyone else.
void Agent::follow() {
#ifdef Q_OS_LINUX
    // A visit must not go on to another person's desktop, so then it looks each time.
    if (!Kernel::serving() || leaving || (visits.isEmpty() && micros()-followed<1500000)) return;
    followed=micros();
    const auto now=Seat::now();
    const auto store=load(places,owner);
    if (now!=session) {
        session=now;
        Kernel::useLayout(Seat::layout(now));Kernel::newDesktop();
        qCInfo(lcAccess).noquote()<<"At the screen now:"<<(now.id.isEmpty()?QByteArray("nobody"):now.kind+" ("+now.type+")");
        if (!away) QTimer::singleShot(0,this,&Agent::receive);
        QTimer::singleShot(0,this,&Agent::offerShells);
    }
    // At a sign-in screen nobody else keeps it awake, and most of them send it to sleep after a while.
    Awake::keep(settings.awake && store && !now.desktop());
    // Who set this up allowed others onto a sign-in screen and their own desktop, not onto someone else's.
    const bool others=store && now.signedIn() && now.person!=store->uid;
    // Started from a text console, X11 is no desktop to the login manager. On a
    // console without that, the app on another one cannot answer for this one.
    const bool theirs=store && now.signedIn() && now.type!="wayland" && now.person==store->uid &&
                      Seat::appRuns(store->uid,{QFileInfo(QCoreApplication::applicationFilePath()).fileName()},now.type=="x11"?QByteArray():now.id);
    if ((theirs || others)==away) return;
    away=theirs || others;
    qCInfo(lcAccess)<<(others?"Someone else is signed in at the screen, so nobody is let in until they leave.":
                       away?"The person's own app is open and answers from now on.":"This service answers again.");
    if (!away) return QTimer::singleShot(0,this,&Agent::listen);
    halls->close();
    delete std::exchange(workspace,nullptr);
    receive();
    // Whoever is here now comes back to that app, which takes a moment.
    for (const auto &v:std::as_const(visits)) {
        if (theirs) QMetaObject::invokeMethod(v.link,&Link::leave);
        else QMetaObject::invokeMethod(v.link,[l=v.link]{l->stop("Someone else signed in at that computer.");});
    }
#endif
}
// Tells the app which version answers. After an update of a package it is another one.
void Agent::tellVersion() {
    const auto data=readOwned(places.status(),owner,false,maxStore);
    auto o=data?QJsonDocument::fromJson(*data).object():QJsonObject();
    if (o.isEmpty() || o.value("version").toString()==QLatin1String(FLUX_VERSION)) return;
    o.insert("version",QString(FLUX_VERSION));
    writeFile(places.status(),QJsonDocument(o).toJson(QJsonDocument::Compact),0644,owner,0);
}
// The person's own app compares them with where it connects, see loopguard.h.
void Agent::tellVisitors() {
    const auto now=LoopGuard::visitors();
    if (now==told) return;
    told=now;
    const auto data=readOwned(places.status(),owner,false,maxStore);
    auto o=data?QJsonDocument::fromJson(*data).object():QJsonObject();
    if (o.isEmpty() || (now.isEmpty() && !o.contains("visitors"))) return;
    if (now.isEmpty()) o.remove("visitors");else o.insert("visitors",QString::fromLatin1(now.toHex()));
    writeFile(places.status(),QJsonDocument(o).toJson(QJsonDocument::Compact),0644,owner,0);
}
// Also while someone is connected, to say so.
void Agent::receive() {
    Reception::House house;
    if (const auto store=leaving || away?std::nullopt:load(places,owner)) {
        if (entranceHolds(*store)) house.rules=store->entrance;
        house.local=Saved::publicKey(store->local);house.internet=Saved::publicKey(store->internet);
        house.known=!effective(*store).isEmpty();house.busy=full();house.trusted=true;
#ifdef Q_OS_LINUX
        // Someone who is signed in may show a code in the app, which leads there and not here.
        house.code=session.signedIn();
#endif
    }
    reception->update(house);
}
bool Agent::admit(const Saved::Device &device) {
    const auto store=load(places,owner);
    if (full() || leaving || !halls->open(0) || !store) return false;
    // Whoever someone allowed here keeps that, whatever they come with now.
    const auto before=effective(*store);
    const bool byHand=std::any_of(before.begin(),before.end(),[&](const Saved::Device &d){return d.key==device.key && d.local && !d.byItself;});
    if (!byHand && !welcome(device,*store,places,owner)) return false;
    QByteArray keys;
    for (const auto &d:effective(*store)+welcomed(*store,places,owner)) if (d.local) keys+=d.key;
    return halls->allow(0,keys);
}
void Agent::answerWorkspace(const Store &store) {
    const auto computer=!leaving && teamHolds(store)?TeamUnattended::Enrolled::unpack(store.teamInfo,store.teamKey):std::nullopt;
    if (workspace && computer && workspace->same(*computer)) return workspace->use(store.settings);
    delete std::exchange(workspace,nullptr);
    if (!computer) return;
    workspace=new TeamHost(*computer,store.settings,this);
    workspace->tools=Recording; // Nobody is signed in who could chat or take a file.
    workspace->screens=[this](Link *,std::function<void(QVector<Display>)> ready){findScreens(std::move(ready));};
    workspace->take=[this](const Saved::Device &device)->Link * {
        if (full() || leaving) return nullptr;
        auto *l=enter(device);
        begin(l,device);
        return l;
    };
}
std::optional<Saved::Device> Agent::find(const Store &store,const QByteArray &key,bool local) const {
    for (const auto &d:effective(store)+welcomed(store,places,owner)) if (d.key==key && d.local==local) return d;
    return {};
}
// The monitors may be off, which some desktops do for good after a while.
void Agent::findScreens(std::function<void(QVector<Display>)> then) {
    if (const auto now=screens();!now.isEmpty()) return then(now);
    auto *work=new QFutureWatcher<void>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,then=std::move(then)]{
        work->deleteLater();
        then(screens());
    });
    work->setFuture(QtConcurrent::run([]{wakeDisplays();}));
}
// What the store and the person's list hold now, or that the store is
// broken or gone, so that a change shows and nothing else repeats.
static QByteArray state(const Places &places,uid_t owner,const std::optional<Store> &store) {
    if (!store) return QFileInfo::exists(places.store())?"broken":"gone";
    return readOwned(places.store(),owner,true,maxStore).value_or(QByteArray())+
           readOwned(allowedPath(store->home),store->uid,false,maxList).value_or(QByteArray("-"));
}
void Agent::listen() {
    follow();
    if (leaving || away) return;
    QString why;
    const auto store=load(places,owner,&why);
    seen=state(places,owner,store);
    if (!store) {
        halls->close();
        if (!QFileInfo::exists(places.store())) {
            if (!visits.isEmpty()) return; // They are asked to leave.
            qCInfo(lcAccess)<<"Access at the login window was turned off.";
            QCoreApplication::exit(0);
        } else qCWarning(lcAccess).noquote()<<"Access at the login window is unavailable:"<<why;
        return;
    }
    settings=store->settings;
    tellVisitors();receive();answerWorkspace(*store);
    const bool open=entranceHolds(*store);
    const auto allowed=effective(*store)+welcomed(*store,places,owner);
    if (allowed.isEmpty() && !open && !workspace) {
        // Nobody is served. Either the person allows no device here anymore, or their list can't be read.
        QString unreadable;
        if (!readOwned(allowedPath(store->home),store->uid,false,maxList,&unreadable))
            qCWarning(lcAccess).noquote()<<"No device is served at the login window, because the list of allowed devices can't be read:"<<unreadable;
        else qCInfo(lcAccess)<<"No device set up for the login window is still allowed by its owner.";
    }
    Relays::Carried::unpack(store->ways).use();
    Guard::enforce({store->guard,guardOf(*store)});
    for (int way=0;way<2;++way) {
        const bool local=way==0;
        QByteArray keys;
        for (const auto &d:allowed) if (d.local==local) keys+=d.key;
        if (!halls->use(way,!keys.isEmpty() || (local && open),keys,local?RelayAccess::Disabled:settings.relays,
                        [&]{return local?store->local:store->internet;}) && !keys.isEmpty())
            qCWarning(lcAccess)<<"Saved access over the"<<(local?"local network":"internet")<<"is unavailable: the store has no usable host key for it.";
    }
}
// Everyone who comes gets a session of their own, on a thread of its own.
Link *Agent::enter(const Saved::Device &device) {
    if (!input) input=std::make_shared<SharedInput>(sink);
    std::function<QString(const Display &)> others;
    auto *l=new Link(capture,{},input->participant(Saved::nameOf(device),&others));
    l->displayUsers=std::move(others);
    startTransport(l,this);
    connect(l,&Link::finished,this,[this,l](const QString &error){finished(l,error);});
    connect(l,&Link::visitorIntroduced,this,&Agent::tellVisitors);
    visits.append({l,device});shareOut();
    return l;
}
void Agent::arrived(int way,quint64 visitor,const QByteArray &peer) {
    const bool local=way==0;
    const auto allowed=[this,local](const QByteArray &key,Unattended::Settings *stream)->std::optional<Saved::Device> {
        const auto store=load(places,owner);
        if (!store || leaving || away) return {};
        if (stream) *stream=store->settings;
        auto device=find(*store,key,local);
        if (!device) qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(key)<<"because it is no longer allowed here.";
        return device;
    };
    const auto device=allowed(peer,nullptr);
    if (!device) return Link::turnAway(visitor);
    if (full()) {
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because"<<visits.size()<<"others are connected.";
        return Link::turnAway(visitor,true);
    }
    auto *l=enter(*device);
    halls->enter(way,l);
    connect(l,&Link::returning,this,[this,l,allowed](const QByteArray &peer){
        if (!visitOf(l)) return;
        // Look again. Access may have ended since this connection began.
        Unattended::Settings stream;
        const auto device=allowed(peer,&stream);
        if (!device) return void(QMetaObject::invokeMethod(l,[l]{l->stop();}));
        begin(l,*device);
        show(l,*device,stream);
    });
    QMetaObject::invokeMethod(l,[l,visitor,peer]{l->adoptSaved(visitor,peer);});
}
void Agent::show(Link *l,const Saved::Device &device,const Unattended::Settings &s) {
    findScreens([this,device,s,l=QPointer<Link>(l)](QVector<Display> found){
        if (!l || !visitOf(l)) return;
        if (found.isEmpty()) {
            qCWarning(lcAccess).noquote()<<"No display at the login window for the visit from"<<device.name+".";
            QMetaObject::invokeMethod(l,[l=l.data()]{l->stop();});
            return;
        }
        Config cfg;
        cfg.screens=std::move(found);
        cfg.mode=s.mode;cfg.fps=s.fps;cfg.mbps=s.mbps;cfg.resolution=s.resolution;cfg.pictureChoice=s.picture;
#ifdef FLUX_LITE
        if (cfg.mode<Mode::Exact) cfg.mode=Mode::Weave;
#endif
        cfg.relays=device.local?RelayAccess::Disabled:s.relays;
        // Nobody is signed in: no files, no gamepads, and no cover, which
        // would need a window here.
        cfg.control=device.control;cfg.gamepads=false;cfg.privacy=false;
        cfg.options.tools=device.recording?Recording:0;
        cfg.options.durationSeconds=device.duration;cfg.options.idleSeconds=device.idle;
        cfg.options.watermark=device.watermark;
        cfg.unattended=true;cfg.lockAfter=device.lockAfter;
        QMetaObject::invokeMethod(l,[l=l.data(),cfg]{l->acceptSaved(cfg);});
    });
}
void Agent::reload() {
    if (leaving) return;
    follow();
    if (away) return;
    const auto store=load(places,owner);
    const auto now=state(places,owner,store);
    if (now==seen) return;
    for (const auto &v:std::as_const(visits)) if (v.begun) {
        // A visit ends at once when its device or one of its permissions is taken away.
        const auto device=store?find(*store,v.visitor.key,v.visitor.local):std::nullopt;
        // Someone from the workspace has no key here. The workspace and its list decide.
        const bool still=TeamHost::visits(v.visitor)?store && teamHolds(*store):device && flags(*device)==flags(v.visitor) && more(*device)==more(v.visitor);
        if (still) continue;
        qCInfo(lcAccess).noquote()<<"Access for"<<v.visitor.name<<"("+Log::fingerprint(v.visitor.key)+")"<<"changed. The visit ends.";
        QMetaObject::invokeMethod(v.link,[l=v.link]{l->stop("Access at the login window changed.");});
    }
    halls->close(); // With other keys they start anew, once nobody is inside.
    listen();
}
void Agent::begin(Link *l,const Saved::Device &device) {
    auto *visit=visitOf(l);
    if (!visit) return;
    visit->visitor=device;visit->begun=true;
    receive();
    if (const auto store=load(places,owner);device.until && store) {
        // For one visit, however long. A week, in case this process ends before it can say more.
        visit->visitor.until=QDateTime::currentSecsSinceEpoch()+7*86400;
        welcome(visit->visitor,*store,places,owner);
    }
    qCInfo(lcAccess).noquote()<<"Visit from"<<device.name<<"("+Log::fingerprint(device.key)+")"<<(device.control?"with control":"view only")
                              <<(device.local?"over the local network.":"over the internet.");
    // Only news of its recordings comes that way here.
    connect(l,&Link::toolReceived,l,[l](const QByteArray &message){
        if (message==char(Recording)+QByteArray("R")) qCInfo(lcAccess)<<"The visitor started recording.";
        if (message==char(Recording)+QByteArray("E")) qCInfo(lcAccess)<<"The visitor stopped recording.";
        l->toolConsumed();
    });
    connect(l,&Link::started,this,[this,l](const Config &cfg,bool){
        auto *visit=visitOf(l);
        if (!visit) return;
        visit->live=true;
#ifdef Q_OS_MACOS
        // Keep the displays on, and wake them for the first picture.
        IOPMAssertionID keep=0,woken=0;
        const bool kept=IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleDisplaySleep,kIOPMAssertionLevelOn,
                                                    CFSTR("A visit at the login window"),&keep)==kIOReturnSuccess;
        IOPMAssertionDeclareUserActivity(CFSTR("A visit at the login window"),kIOPMUserActiveLocal,&woken);
        awake=std::shared_ptr<void>(nullptr,[kept,keep,woken](void *){
            if (kept) IOPMAssertionRelease(keep);
            if (woken) IOPMAssertionRelease(woken);
        });
#endif
        if (!cfg.screens.isEmpty()) for (int step:{1,-1}) sink(cfg.screens.first(),Input::moveBy({step,0}));
        // Nobody is here to answer, so only what the owner allowed in advance.
        QMetaObject::invokeMethod(l,[l,power=visit->visitor.powerControls]{
            if (power) l->enablePower(powerControl(),true);
            l->enableArranging(arranger());
        });
        lead();offerShells();
    });
}
// Whoever set this up is at a desktop of their own, where their app has a
// terminal, files and ports for those who may use them. This process only
// tells the way, and answers none of it itself.
void Agent::offerShells() {
#ifdef Q_OS_LINUX
    const auto store=load(places,owner);
    const bool theirs=store && store->doors.size()==64 && session.desktop() && session.person==store->uid;
    const auto *person=theirs?::getpwuid(store->uid):nullptr;
    const auto account=person?QString::fromLocal8Bit(person->pw_name):QString();
    for (const auto &v:std::as_const(visits)) if (v.live && v.visitor.control) {
        const auto key=theirs && v.visitor.terminal?store->doors.mid(v.visitor.local?0:32,32):QByteArray();
        QMetaObject::invokeMethod(v.link,[l=v.link,key,account]{l->offerOwnShell(key,account);});
    }
#endif
}
// One visitor at a time changes the size of displays, so that they end up as they were.
void Agent::lead() {
    if (std::any_of(visits.begin(),visits.end(),[](const Visit &v){return v.leads;})) return;
    const auto next=std::find_if(visits.begin(),visits.end(),[](const Visit &v){return v.live && v.visitor.displayChanges;});
    if (next==visits.end()) return;
    next->leads=true;
    QMetaObject::invokeMethod(next->link,[l=next->link]{l->enableDisplayModes(resolutions(),true);});
}
void Agent::finished(Link *l,const QString &error) {
    const auto *visit=visitOf(l);
    if (!visit) return;
    auto done=*visit;
    visits.removeIf([l](const Visit &v){return v.link==l;});shareOut();
    l->deleteLater();
    if (visits.isEmpty()) {awake.reset();input.reset();}
    tellVisitors();
    if (done.begun) {
        // A visit that is not remembered may come back for a while.
        if (const auto store=load(places,owner);done.visitor.until && store && find(*store,done.visitor.key,done.visitor.local)) {
            done.visitor.until=QDateTime::currentSecsSinceEpoch()+Saved::comeBackSeconds;
            welcome(done.visitor,*store,places,owner);
        }
        qCInfo(lcAccess).noquote()<<"Visit from"<<done.visitor.name<<"ended"+(error.isEmpty()?QString("."):": "+error);
    }
    if (leaving) {if (visits.isEmpty()) QCoreApplication::quit();return;}
    lead();
    QTimer::singleShot(0,this,&Agent::listen);
}
void Agent::leave() {
    if (std::exchange(leaving,true)) return;
    halls->close();receive();
    if (visits.isEmpty()) return QCoreApplication::quit();
    for (const auto &v:std::as_const(visits)) QMetaObject::invokeMethod(v.link,&Link::leave);
    QTimer::singleShot(3000,qApp,&QCoreApplication::quit);
}

namespace {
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
    if (store->devices.isEmpty() && !store->entrance.open() && store->teamKey.isEmpty() && !store->hold) return fail("No allowed devices. Allow a device in FluxDesk first.");
    const auto places=Places::system();
    if (!makeFolder(places.base,0)) return fail("Could not prepare "+places.base+".");
    // What runs now ends first, as it may be the very copy that this one replaces.
    // If this one fails, it goes on.
    const bool before=QFileInfo::exists(servicePath(places));
    endService(places);
    auto again=qScopeGuard([&]{if (before) startService(places,nullptr);});
    QString program;
    if (!placeProgram(places,&program,&why) || !install(*store,places,program,0,&why)) return fail(why);
    // The request holds the host keys. It goes, removed as its owner.
    if (setegid(st.st_gid)==0 && seteuid(st.st_uid)==0) {
        QFile::remove(path);
        if (seteuid(0) || setegid(0)) return fail("Could not return to root.");
    }
    again.dismiss();
    if (!startService(places,&why)) return fail(why);
    std::printf("Access before sign-in is set up for %lld device(s)%s%s.\nProgram: %s\n",static_cast<long long>(store->devices.size()),
                store->entrance.open()?", whoever may connect by address":"",store->teamKey.isEmpty()?"":", the workspace",qPrintable(program));
    return 0;
}
int removeMain(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    if (geteuid()!=0) {std::fprintf(stderr,"Run this with sudo.\n");return 1;}
    const auto places=Places::system();
    // A visit in progress at a login window sees the store go and ends.
    bool ok=true;
    endService(places);
    for (const auto &file:{servicePath(places),places.store(),places.status(),places.arrivals()})
        if (QFileInfo::exists(file) && !QFile::remove(file)) ok=false;
    if (!removeProgram(places)) ok=false;
    std::printf(ok?"Access before sign-in is off.\n":"Some files could not be removed.\n");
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
    const auto allowed=Managed::personalAccess()?Saved::devices(true):QList<Saved::Device>();
    if (allowed.isEmpty() && !Entrance::settings().open() && !TeamUnattended::enrollment()) {
        std::fprintf(stderr,"Nobody may connect without asking. Allow a device or set a permanent password in the app first.\n");
        return 1;
    }
    const auto path=requestPath(QDir::homePath());
    if (!writeRequest({},allowed,true)) {std::fprintf(stderr,"Could not write %s\n",qPrintable(path));return 1;}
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
