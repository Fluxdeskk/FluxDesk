#include "commands.h"
#include "trusted.h"
#include "guard.h"
#include "awake.h"
#include "brandinfo.h"
#include "entrance.h"
#include "home.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include "managed.h"
#include "pake.h"
#include "startup.h"
#include "stats.h"
#include "team.h"
#include "teamunattended.h"
#include "unattended.h"
#include "update.h"
#include "webcam.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QSysInfo>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <csignal>
#include <grp.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace flux::Commands {
namespace {
QString product() {return QCoreApplication::applicationName();}
// Text of a file that anyone may have written, for a terminal that takes orders from what it shows.
QString shown(QString text) {
    for (auto &c:text) if (!c.isPrint()) c='?';
    return text.size()>60?text.left(60)+"...":text;
}

// ------------------------------------------------------------- the settings
struct Setting {
    QString name,key;     // In a file, and in QSettings.
    QVariant otherwise;   // What counts while nobody chose. Invalid if a file then leaves it out.
    QString takes;        // For people whose value is another one.
    std::function<QVariant(const QJsonValue &)> read; // Invalid for anything else.
    std::function<QJsonValue(const QVariant &)> write;
};
Setting yesNo(const char *name,const char *key,QVariant otherwise) {
    return {name,key,otherwise,"true or false",[](const QJsonValue &v){return v.isBool()?QVariant(v.toBool()):QVariant();},
            [](const QVariant &v){return QJsonValue(v.toBool());}};
}
std::optional<int> whole(const QJsonValue &v) {
    const double n=v.toDouble(-1);
    return v.isDouble() && n>=0 && n<=1000000 && n==std::floor(n)?std::optional<int>(int(n)):std::nullopt;
}
const QStringList modeNames{"motion","studio","lossless","weave"};
const QList<int> rateSteps{30,60,90,120},sizes{0,540,720,1080,1440,2160},pauses{0,60,120,300};
const QList<Setting> &table() {
    static const auto oneOf=[](const char *name,const char *key,int otherwise,const char *takes,const QList<int> &values){
        return Setting{name,key,otherwise,takes,[values](const QJsonValue &v){const auto n=whole(v);return n && values.contains(*n)?QVariant(*n):QVariant();},
                       [values,otherwise](const QVariant &v){return QJsonValue(values.contains(v.toInt())?v.toInt():otherwise);}};
    };
    static const QList<Setting> all{
        {"mode","mode",3,"motion, studio, lossless or weave",[](const QJsonValue &v){const int i=int(modeNames.indexOf(v.toString()));return i<0?QVariant():QVariant(i);},
            [](const QVariant &v){return QJsonValue(modeNames.at(qBound(0,v.toInt(),3)));}},
        oneOf("resolution","resolution",0,"0 for the size of the screen, 540, 720, 1080, 1440 or 2160",sizes),
        // Kept as its place in the list of the app.
        {"fps","rate",3,"30, 60, 90 or 120",[](const QJsonValue &v){const auto n=whole(v);const int i=n?int(rateSteps.indexOf(*n)):-1;return i<0?QVariant():QVariant(i);},
            [](const QVariant &v){return QJsonValue(rateSteps.at(qBound(0,v.toInt(),3)));}},
        {"mbps","mbps",80,"a whole number from 5 to 500",[](const QJsonValue &v){const auto n=whole(v);return n && *n>=5 && *n<=500?QVariant(*n):QVariant();},
            [](const QVariant &v){return QJsonValue(qBound(5,v.toInt(),500));}},
        yesNo("internet","publicRelays",true),
        oneOf("resumeSeconds","resumeSeconds",120,"0, 60, 120 or 300",pauses),
        yesNo("tailscaleComputers","tailscaleComputers",true),
        yesNo("networkComputers","networkComputers",true),
        yesNo("viewersChoosePicture","viewersChoosePicture",true),
        yesNo("openAtSignIn","openAtSignIn",true),
        yesNo("keepAwake","keepAwake",true),
        yesNo("checkForUpdates","checkForUpdates",true),
        // Whoever was not asked yet still will be.
        yesNo("statistics","statistics/share",{}),
        {"addresses","addresses","","\"everyone\", or an object with a list of addresses and networks as \"only\" or as \"except\"",[](const QJsonValue &v){
                if (v.toString()=="everyone") return QVariant(QString(""));
                const auto o=v.toObject();
                if (o.size()!=1 || (o.keys().first()!="only" && o.keys().first()!="except")) return QVariant();
                Guard::Rules rules{o.contains("only")?Guard::Rules::Only:Guard::Rules::Except,{}};
                for (const auto &one:o.begin().value().toArray()) rules.places.append(one.toString());
                return rules.places.isEmpty() || rules.places.size()>Guard::mostPlaces || Guard::wrong(rules.places)>=0?QVariant():QVariant(QString::fromUtf8(rules.text()));
            },[](const QVariant &v){
                const auto rules=Guard::Rules::read(v.toString().toUtf8()).value_or(Guard::Rules{Guard::Rules::Only,{}});
                return rules.who==Guard::Rules::Everyone?QJsonValue("everyone"):
                    QJsonValue(QJsonObject{{rules.who==Guard::Rules::Only?"only":"except",QJsonArray::fromStringList(rules.places)}});
            }},
        {"language","language","","\"\" for the one of the system, or a code such as \"de\" or \"pt-BR\"",[](const QJsonValue &v){
                if (!v.isString()) return QVariant();
                for (const auto &choice:Language::all()) if (choice.code==v.toString()) return QVariant(choice.code);
                return v.toString().isEmpty()?QVariant(QString("")):QVariant();
            },[](const QVariant &v){return QJsonValue(v.toString());}},
        {"teamOrigin","teamOrigin",{},"the address of a Teams server, such as \"https://desk.example.com\"",[](const QJsonValue &v){
                const auto text=v.toString();
                return v.isString() && text.size()<=300 && (text.isEmpty() || Team::trustedOrigin(QUrl(text,QUrl::StrictMode)))?QVariant(text):QVariant();
            },[](const QVariant &v){return QJsonValue(v.toString());}}};
    return all;
}
}
QVariant Change::setting(const char *key) const {
    for (const auto &[name,value]:settings) if (name==QLatin1String(key)) return value;
    return {};
}
QByteArray Change::pack() const {
    QJsonObject o{{"format",1}},list;
    for (const auto &[key,value]:settings) for (const auto &s:table()) if (s.key==key) list.insert(s.name,s.write(value));
    if (!list.isEmpty()) o.insert("settings",list);
    if (password) o.insert("passwordRecord",QString::fromLatin1(password->toBase64()));
    if (relays) o.insert("relays",Relays::toFile(*relays,true));
    if (unattended) o.insert("unattended",*unattended);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
std::optional<Change> parse(const QByteArray &text,Source source,QString *why) {
    const auto fail=[why](const QString &problem)->std::optional<Change> {if (why) *why=problem;return {};};
    if (text.size()>longest) return fail("The file is too large for a setup file.");
    // Editors and PowerShell on Windows also write other encodings, and mark them.
    QStringDecoder decoder(QStringConverter::encodingForData(text).value_or(QStringConverter::Utf8));
    const QString plain=decoder(text);
    if (decoder.hasError()) return fail("The file is not UTF-8 text.");
    QJsonParseError error{};
    const auto document=QJsonDocument::fromJson(plain.toUtf8(),&error);
    if (error.error!=QJsonParseError::NoError) return fail(QString("The file is not JSON: %1, at character %2.").arg(error.errorString()).arg(error.offset+1));
    const auto o=document.object();
    if (!document.isObject() || o.value("format")!=QJsonValue(1)) return fail("The file needs \"format\": 1, the only one that this version knows.");
    Change change;
    QString password;
    for (auto it=o.begin();it!=o.end();++it) {
        const auto key=it.key();
        const auto value=it.value();
        if (key=="format") continue;
        if (key=="program" || key=="version") { // An export says where it comes from.
            if (!value.isString()) return fail("\""+key+"\" takes text.");
        } else if (key=="settings") {
            if (!value.isObject()) return fail("\"settings\" takes an object with one entry for each setting.");
            const auto list=value.toObject();
            for (auto s=list.begin();s!=list.end();++s) {
                const auto known=std::find_if(table().begin(),table().end(),[&](const Setting &t){return t.name==s.key();});
                if (known==table().end()) return fail("\""+shown(s.key())+"\" is not a setting that a file can change.");
                const auto read=known->read(s.value());
                if (!read.isValid()) return fail("\""+known->name+"\" takes "+known->takes+".");
                change.settings.append({known->key,read});
            }
        } else if (key=="relays") {
            QString problem;
            change.relays=value.isObject()?Relays::fromFile(value.toObject(),&problem):std::nullopt;
            if (!change.relays) return fail("\"relays\": "+(problem.isEmpty()?QString("it takes \"use\", \"list\" and \"proxy\"."):problem));
        } else if (key=="passwordRecord") {
            const auto record=QByteArray::fromBase64Encoding(value.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (change.password || !value.isString() || !record || (!record.decoded.isEmpty() && !Pake::Record::unpack(record.decoded).valid()))
                return fail("\"passwordRecord\" takes what an export wrote, and not together with \"password\".");
            // Empty takes the password away, which one part of a setup tells the next. No export says so.
            if (record.decoded.isEmpty() && source==Source::Export) return fail("\"passwordRecord\" is empty.");
            change.password=record.decoded;
        } else if (key=="password" && source==Source::Setup) {
            if (change.password || !(value.isNull() || value.isString())) return fail("\"password\" takes text, or null to remove it, and not together with \"passwordRecord\".");
            password=value.toString();
            if (value.isString()) if (const auto weak=Entrance::weakness(password);!weak.isEmpty()) return fail("The password is not good enough. "+weak);
            change.password=QByteArray(); // Made below, as it takes a while.
        } else if (key=="unattended" && source==Source::Setup) {
            if (!value.isBool()) return fail("\"unattended\" takes true or false.");
            change.unattended=value.toBool();
        } else if (key=="person" && source==Source::Setup) {
            change.person=value.toString();
            if (change.person.isEmpty() || change.person.size()>256) return fail("\"person\" takes the name of an account.");
#ifdef Q_OS_WIN
            return fail("\"person\" is for macOS and Linux. On Windows, run the setup in that account, or as the system for the whole computer.");
#endif
        } else if (source!=Source::Setup && (key=="password" || key=="unattended" || key=="person"))
            return fail("\""+key+"\" belongs to a setup. Use --silent-setup for this file.");
        else return fail("\""+shown(key)+"\" is not part of a setup file.");
    }
    if (!password.isEmpty()) change.password=Pake::record(password).pack();
    if (!password.isEmpty() && change.password->isEmpty()) return fail("Could not prepare the password. It takes 64 MB of memory.");
    return change;
}
QJsonObject exported(bool secrets) {
    QSettings prefs;
    QJsonObject list;
    for (const auto &s:table()) if (const auto value=prefs.value(s.key,s.otherwise);value.isValid() && value.toString()!="") list.insert(s.name,s.write(value));
    // As it is now, also where the system's own settings decide.
    list.insert("language",Language::chosen());
    QJsonObject o{{"format",1},{"program",product()},{"version",QCoreApplication::applicationVersion()},{"settings",list}};
    if (const auto ways=Relays::settings();ways!=Relays::Settings()) o.insert("relays",Relays::toFile(ways,secrets));
    if (const auto entrance=Entrance::settings();secrets && entrance.password.valid()) o.insert("passwordRecord",QString::fromLatin1(entrance.password.pack().toBase64()));
    return o;
}
QString denied(const Change &change) {
    const bool managed=Team::policyManaged() || !Managed::requiredOrigin().isEmpty();
    if (change.password && !change.password->isEmpty() && !Managed::personalAccess())
        return "A workspace manages who may connect to this computer, so it takes no permanent password.";
    if (change.relays && ((change.relays->source!=Relays::Source::Unset && Relays::fixed()) || (change.relays->proxy.kind!=Relays::Proxy::Direct && Relays::proxyFixed())))
        return "A policy of this computer sets the relays or the proxy, so nothing was changed.";
    for (const auto &[key,value]:change.settings) {
        if (Managed::locked(key) || (key=="publicRelays" && value.toBool() && Link::directOnly()) || (key=="teamOrigin" && (managed || brand::lockWorkspace)) ||
            (key=="statistics/share" && value.toBool() && managed))
            for (const auto &s:table()) if (s.key==key) return "A workspace or a policy of this computer sets \""+s.name+"\", so nothing was changed.";
    }
    return {};
}
namespace {
// With the password of someone who has none, whoever came in with the one before has to come again.
bool keepPassword(const QByteArray &record,QString *why) {
    auto entrance=Entrance::settings();
    entrance.password=Pake::Record::unpack(record);
    if (Entrance::save(entrance)) return true;
    *why="Could not save the password.";
    return false;
}
bool keepStartup(bool on,QString *why,QString *note) {
    if (on && Startup::turnedOffInSystem()) {
        Startup::setWanted(true);
        *why="The system's own startup settings turned "+product()+" off. Turn it on there.";
        return false;
    }
    if (Startup::choose(on)) return true;
    // It adds itself when it opens the next time, unless this copy can't.
    if (on && note) *note=product()+" opens at sign-in once someone has opened it.";
    if (!on) *why="Could not remove "+product()+" from what opens at sign-in.";
    return on;
}
}
bool keep(const Change &change,bool everyone,QString *why,QString *note) {
    const auto prefs=everyone?std::make_unique<QSettings>(QSettings::defaultFormat(),QSettings::SystemScope,QCoreApplication::organizationName(),QCoreApplication::applicationName()):
                              std::make_unique<QSettings>();
    // The app takes someone with settings but no choice of relays for one who used the public ones with an earlier version.
    if (!everyone && !prefs->contains("mode") && !prefs->contains("relays/source")) prefs->setValue("relays/source","unset");
    for (const auto &[key,value]:change.settings) {
        if (key=="openAtSignIn" && !everyone) continue;
        if (value.toString().isEmpty()) prefs->remove(key);
        else prefs->setValue(key,value);
    }
    if (change.relays && everyone) Relays::share(*prefs,*change.relays);
    prefs->sync();
    if (prefs->status()!=QSettings::NoError) {
        *why="Could not save the settings to "+prefs->fileName()+".";
        return false;
    }
    if (change.password && !keepPassword(*change.password,why)) return false;
    if (change.relays && !everyone && !Relays::save(Relays::completed(*change.relays))) {*why="Could not save the relays and the proxy.";return false;}
    const auto start=change.setting("openAtSignIn");
    if (!start.isValid()) return true;
    if (!everyone) return keepStartup(start.toBool(),why,note);
#ifdef Q_OS_WIN
    if (!Startup::setForEveryone(start.toBool())) {*why="Could not change what opens at sign-in for everyone.";return false;}
#endif
    return true;
}

// ------------------------------------------------------ the one that runs
namespace {
QString profile() {return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);}
#ifdef Q_OS_WIN
QByteArray owner(HANDLE token) {
    QByteArray data(1024,0);
    DWORD size=0;
    if (!GetTokenInformation(token,TokenUser,data.data(),DWORD(data.size()),&size)) return {};
    const auto sid=reinterpret_cast<TOKEN_USER *>(data.data())->User.Sid;
    return QByteArray(static_cast<const char *>(sid),qsizetype(GetLengthSid(sid)));
}
QByteArray person(HANDLE process) {
    HANDLE token=nullptr;
    if (!process || !OpenProcessToken(process,TOKEN_QUERY,&token)) return {};
    const auto who=owner(token);
    CloseHandle(token);
    return who;
}
#endif
}
// Someone else on this computer could have made a place of this name before the
// app did, and may ask there too.
bool mine(const QLocalSocket &socket,bool asks) {
#ifdef Q_OS_WIN
    const auto pipe=reinterpret_cast<HANDLE>(socket.socketDescriptor());
    QByteArray there;
    if (asks) {
        // A terminal of an administrator has rights that keep this one from looking into it, but the pipe knows whose it is.
        HANDLE token=nullptr;
        if (!ImpersonateNamedPipeClient(pipe)) return false;
        const bool known=OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&token);
        if (!RevertToSelf()) std::abort(); // Nothing may go on as somebody else.
        if (!known) return false;
        there=owner(token);
        CloseHandle(token);
    } else {
        ULONG id=0;
        if (!GetNamedPipeServerProcessId(pipe,&id)) return false;
        const HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,id);
        there=person(process);
        if (process) CloseHandle(process);
    }
    return !there.isEmpty() && there==person(GetCurrentProcess());
#elif defined(Q_OS_LINUX)
    Q_UNUSED(asks)
    ucred who{};
    socklen_t size=sizeof(who);
    return !::getsockopt(int(socket.socketDescriptor()),SOL_SOCKET,SO_PEERCRED,&who,&size) && who.uid==::geteuid();
#else
    Q_UNUSED(asks)
    uid_t user=0;
    gid_t group=0;
    return !::getpeereid(int(socket.socketDescriptor()),&user,&group) && user==::geteuid();
#endif
}
bool reach(QLocalSocket &socket,const QString &name) {
#ifdef Q_OS_WIN
    // Whoever is at the other end may learn who asks, but not act as them. That matters most when the system asks.
    const auto place=(R"(\\.\pipe\)"+name).toStdWString();
    HANDLE pipe=INVALID_HANDLE_VALUE;
    for (int tries=0;pipe==INVALID_HANDLE_VALUE && tries<3;++tries) {
        pipe=CreateFileW(place.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);
        if (pipe==INVALID_HANDLE_VALUE && (GetLastError()!=ERROR_PIPE_BUSY || !WaitNamedPipeW(place.c_str(),1000))) break;
    }
    if (pipe==INVALID_HANDLE_VALUE) return false;
    if (!socket.setSocketDescriptor(reinterpret_cast<qintptr>(pipe))) {CloseHandle(pipe);return false;}
#else
    socket.connectToServer(name);
    if (!socket.waitForConnected(2000)) return false;
#endif
    return mine(socket,false);
}
QString instance(bool quiet) {return (quiet?"FluxCall-":"FluxDesk-")+QCryptographicHash::hash(profile().toUtf8(),QCryptographicHash::Sha256).toHex().left(32);}
Door::Door(Answer what,QObject *parent) : QObject(parent),answer(std::move(what)) {}
Door::~Door()=default;
bool Door::listen() {
    server=std::make_unique<QLocalServer>();
    server->setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(instance(true));
    connect(server.get(),&QLocalServer::newConnection,this,[this]{while (auto *client=server->nextPendingConnection()) greet(client);});
    if (server->listen(instance(true))) return true;
    qCWarning(lcApp).noquote()<<"Commands can't reach this one:"<<server->errorString();
    return false;
}
void Door::greet(QLocalSocket *client) {
    connect(client,&QLocalSocket::disconnected,client,&QObject::deleteLater);
    connect(client,&QLocalSocket::readyRead,this,[this,client,text=QByteArray()]() mutable {
        text+=client->readAll();
        // Whoever made the place first decides who gets to it, so its name and rights prove nothing.
        if (!mine(*client,true)) {
            qCWarning(lcApp)<<"Someone else on this computer tried to give a command to this one.";
            return client->abort();
        }
        if (text.size()>longest) return client->abort();
        const auto end=text.indexOf('\n');
        if (end<0) return;
        const auto question=QJsonDocument::fromJson(text.left(end)).object();
        client->disconnect(this);
        client->write(QJsonDocument(answer(question)).toJson(QJsonDocument::Compact)+'\n');
        client->disconnectFromServer(); // Once it is on its way.
    });
    QTimer::singleShot(10000,client,[client]{client->abort();});
}
std::optional<QJsonObject> ask(const QJsonObject &question,int patience) {
    QLocalSocket socket;
    if (!reach(socket,instance(true))) return {};
    socket.write(QJsonDocument(question).toJson(QJsonDocument::Compact)+'\n');
    QElapsedTimer time;time.start();
    QByteArray text;
    while (!text.contains('\n') && text.size()<=longest && time.elapsed()<patience) {
        if (socket.bytesToWrite()) socket.waitForBytesWritten(1000);
        if (socket.waitForReadyRead(200) || socket.bytesAvailable()) text+=socket.readAll();
        else if (socket.state()!=QLocalSocket::ConnectedState) break;
    }
    const auto answer=QJsonDocument::fromJson(text);
    return answer.isObject()?std::optional(answer.object()):std::nullopt;
}

// ------------------------------------------------------------ the terminal
namespace {
// A program with windows has no terminal of its own on Windows. It writes to
// the one it was started from, or to where its output was sent instead.
class Terminal {
public:
#ifdef Q_OS_WIN
    Terminal() {
        const DWORD which[]{STD_INPUT_HANDLE,STD_OUTPUT_HANDLE,STD_ERROR_HANDLE};
        for (int i=0;i<3;++i) if (const auto h=GetStdHandle(which[i]);h && h!=INVALID_HANDLE_VALUE && GetFileType(h)!=FILE_TYPE_UNKNOWN) handle[i]=h;
        if (handle[0] && handle[1] && handle[2]) return;
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) return; // Nobody sees it, as in an installer. The code says enough.
        for (int i=0;i<3;++i) if (!handle[i])
            if (const auto h=CreateFileW(i?L"CONOUT$":L"CONIN$",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);h!=INVALID_HANDLE_VALUE) handle[i]=h;
    }
#endif
    void say(const QString &text) const {write(1,text+"\n");}
    void complain(const QString &text) const {write(2,text+"\n");}
    bool typed() const {
#ifdef Q_OS_WIN
        DWORD mode=0;
        return handle[0] && GetConsoleMode(handle[0],&mode);
#else
        return ::isatty(0);
#endif
    }
    // All that comes in, up to one byte more than `most`.
    QByteArray all(qint64 most) const {
        QByteArray data;
        for (char part[65536];data.size()<=most;) {
            const auto got=read(part,qMin<qint64>(sizeof part,most+1-data.size()));
            if (got<=0) break;
            data.append(part,qsizetype(got));
        }
        return data;
    }
    // One line that someone types, without showing it.
    QString hidden(const QString &question) const {
        write(2,question);
#ifdef Q_OS_WIN
        DWORD mode=0,size=0;
        GetConsoleMode(handle[0],&mode);
        SetConsoleMode(handle[0],(mode|ENABLE_LINE_INPUT|ENABLE_PROCESSED_INPUT)&~DWORD(ENABLE_ECHO_INPUT));
        wchar_t line[512];
        const bool ok=ReadConsoleW(handle[0],line,512,&size,nullptr);
        SetConsoleMode(handle[0],mode);
        write(2,QString("\n"));
        return ok?ended(QString::fromWCharArray(line,int(size))):QString();
#else
        termios before{};
        const bool known=!::tcgetattr(0,&before);
        auto silent=before;
        silent.c_lflag&=~tcflag_t(ECHO);
        if (known) ::tcsetattr(0,TCSAFLUSH,&silent);
        QByteArray line;
        for (char c=0;line.size()<4096 && ::read(0,&c,1)==1 && c!='\n';) line+=c;
        if (known) ::tcsetattr(0,TCSAFLUSH,&before);
        write(2,QString("\n"));
        return QString::fromUtf8(line);
#endif
    }
    static QString ended(QString line) {
        while (line.endsWith('\n') || line.endsWith('\r')) line.chop(1);
        return line;
    }
    void raw(const QByteArray &data) const {write(1,data);}
private:
    void write(int to,const QString &text) const {
#ifdef Q_OS_WIN
        DWORD mode=0,size=0;
        if (handle[to] && GetConsoleMode(handle[to],&mode)) {
            const auto wide=text.toStdWString();
            WriteConsoleW(handle[to],wide.data(),DWORD(wide.size()),&size,nullptr);
            return;
        }
#endif
        write(to,text.toUtf8());
    }
    void write(int to,const QByteArray &data) const {
#ifdef Q_OS_WIN
        DWORD size=0;
        if (handle[to]) for (qsizetype at=0;at<data.size() && WriteFile(handle[to],data.constData()+at,DWORD(data.size()-at),&size,nullptr) && size;) at+=size;
#else
        for (qsizetype at=0;at<data.size();) {
            const auto size=::write(to,data.constData()+at,size_t(data.size()-at));
            if (size<=0) break;
            at+=size;
        }
#endif
    }
    qint64 read(char *into,qint64 most) const {
#ifdef Q_OS_WIN
        DWORD got=0;
        return handle[0] && ReadFile(handle[0],into,DWORD(most),&got,nullptr)?qint64(got):0;
#else
        return ::read(0,into,size_t(most));
#endif
    }
#ifdef Q_OS_WIN
    HANDLE handle[3]{};
#endif
};

// ------------------------------------------------------------ whom it is for
#ifdef Q_OS_WIN
bool administrator() {
    HANDLE token=nullptr;
    TOKEN_ELEVATION state{};
    DWORD size=0;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    const bool yes=GetTokenInformation(token,TokenElevation,&state,sizeof(state),&size) && state.TokenIsElevated;
    CloseHandle(token);
    return yes;
}
const QString askAdministrator="This takes an administrator. Run it in a terminal that you open with \"Run as administrator\". Nothing was changed.";
#else
bool administrator() {return !::geteuid();}
const QString askAdministrator="This takes an administrator. Run the same command with sudo. Nothing was changed.";
struct Person {uid_t uid=0;gid_t gid=0;QByteArray name,home;};
std::optional<Person> person(const QString &named) {
    const passwd *found=nullptr;
    if (!named.isEmpty()) found=::getpwnam(named.toLocal8Bit().constData());
    else for (const char *asked:{"PKEXEC_UID","SUDO_UID"}) {
        bool number=false;
        if (const auto id=qEnvironmentVariable(asked).toUInt(&number);number && id) found=::getpwuid(uid_t(id));
    }
    if (!found || !found->pw_uid || !found->pw_dir) return {};
    return Person{found->pw_uid,found->pw_gid,found->pw_name,found->pw_dir};
}
struct Result {int code=Failed;QByteArray out,problem;};
Result finish(QProcess &process,const QByteArray &input) {
    process.setWorkingDirectory("/");
    if (!process.waitForStarted(10000)) return {Failed,{},process.errorString().toUtf8()+"\n"};
    process.write(input);process.closeWriteChannel();
    if (!process.waitForFinished(300000)) {process.kill();process.waitForFinished(2000);return {Failed,{},"It did not end within five minutes.\n"};}
    return {process.exitStatus()==QProcess::NormalExit?process.exitCode():Failed,process.readAllStandardOutput(),process.readAllStandardError()};
}
// Runs this program as that person, with nothing in its surroundings that is root's.
Result as(const Person &who,const QStringList &arguments,const QByteArray &input={}) {
    QProcess process;
    QProcessEnvironment environment;
    environment.insert("PATH","/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    environment.insert("HOME",QFile::decodeName(who.home));
    for (const char *name:{"USER","LOGNAME"}) environment.insert(name,QString::fromLocal8Bit(who.name));
    environment.insert("LANG",qEnvironmentVariable("LANG","C.UTF-8"));
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory("/");
    const auto program=Startup::program(); // Nobody else can look into what root has mounted, as with an AppImage.
#ifdef Q_OS_MACOS
    // Their settings and what opens at sign-in are kept by services of their own session.
    process.start("/bin/launchctl",QStringList{"asuser",QString::number(who.uid),"/usr/bin/sudo","-n","-u","#"+QString::number(who.uid),"--",program}+arguments);
#else
    if (const auto runtime="/run/user/"+QString::number(who.uid);QFileInfo(runtime).isDir()) environment.insert("XDG_RUNTIME_DIR",runtime);
    process.setProcessEnvironment(environment);
    int count=0;
    ::getgrouplist(who.name.constData(),who.gid,nullptr,&count);
    std::vector<gid_t> groups(size_t(qBound(1,count,4096)),who.gid);
    count=int(groups.size());
    if (::getgrouplist(who.name.constData(),who.gid,groups.data(),&count)<0) {groups={who.gid};count=1;}
    // A session of its own, so that nothing of theirs can type into the terminal of root.
    process.setChildProcessModifier([uid=who.uid,gid=who.gid,groups,count]{
        ::setsid();
        if (::setgroups(size_t(count),groups.data()) || ::setgid(gid) || ::setuid(uid) || !::setuid(0)) ::_exit(126);
    });
    process.start(program,arguments);
#endif
    return finish(process,input);
}
#ifdef FLUX_LOGIN_AGENT
// The steps for access before sign-in end with an exit of their own.
Result step(const QStringList &arguments) {
    QProcess process;
    auto environment=QProcessEnvironment::systemEnvironment();
    // The setup file may name someone else than whoever typed sudo.
    for (const char *name:{"SUDO_UID","SUDO_GID","SUDO_USER","PKEXEC_UID"}) environment.remove(name);
    process.setProcessEnvironment(environment);
    process.start(QCoreApplication::applicationFilePath(),arguments);
    return finish(process,{});
}
#endif
#endif
// The system itself on Windows. Root on other systems when nobody says for whom.
bool forEveryone() {
#ifdef Q_OS_WIN
    HANDLE token=nullptr;
    BYTE data[256],system[SECURITY_MAX_SID_SIZE];
    DWORD size=0,length=sizeof(system);
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    const bool yes=GetTokenInformation(token,TokenUser,data,sizeof(data),&size) && CreateWellKnownSid(WinLocalSystemSid,nullptr,system,&length) &&
        EqualSid(reinterpret_cast<TOKEN_USER *>(data)->User.Sid,system);
    CloseHandle(token);
    return yes;
#else
    return !::geteuid();
#endif
}

// ------------------------------------------------------------- what it does
Unattended::Settings stream() {
    QSettings prefs;
    return {Mode(qBound(0,prefs.value("mode",3).toInt(),3)),rateSteps.at(qBound(0,prefs.value("rate",3).toInt(),3)),qBound(5,prefs.value("mbps",80).toInt(),500),
            qBound(0,prefs.value("resolution",0).toInt(),2160),Relays::access(prefs.value("publicRelays",true).toBool()),Awake::wanted(),lending::wanted(),
            prefs.value("viewersChoosePicture",true).toBool()};
}
QList<Saved::Device> known() {
    auto result=Managed::personalAccess()?Saved::devices(true):QList<Saved::Device>();
    result.removeIf([](const Saved::Device &d){return d.until>0;}); // Access for one visit.
    return result;
}
bool someoneMayConnect() {return Entrance::settings().open() || !known().isEmpty() || TeamUnattended::enrollment();}
const QString nobody="Nobody may connect without asking yet, so there is nobody to let in before sign-in. Set a password first.";
// A FluxDesk that runs looks again who answers now.
void tell() {(void)ask({{"ask","change"},{"change",QJsonObject{{"format",1}}}},5000);}
int unattended(const Terminal &terminal,bool on) {
    if (!administrator()) {terminal.complain(askAdministrator);return Administrator;}
    if (on && !someoneMayConnect()) {terminal.complain(nobody);return Wrong;}
#ifdef Q_OS_WIN
    if (!QFile::exists(QCoreApplication::applicationDirPath()+"/FluxService.exe")) {terminal.complain("FluxService.exe is missing beside this program.");return Failed;}
    const auto done=on?Unattended::setUp(stream(),known()):Unattended::turnOff();
    tell();
    if (done==Unattended::Outcome::Done) {
        terminal.say(!on?"Access before sign-in is off.":forEveryone()?"Access before sign-in is on. It belongs to this computer.":"Access before sign-in is on. It belongs to your account.");
        return Done;
    }
    terminal.complain(on?"Could not set up access before sign-in.":"Could not turn off access before sign-in.");
#else
    Q_UNUSED(on)
    terminal.complain("This copy has no access before sign-in.");
#endif
    return Failed;
}
#ifndef Q_OS_WIN
// Root, for one person.
int unattended(const Terminal &terminal,const Person &who,bool on) {
#ifdef FLUX_LOGIN_AGENT
    if (!LoginWindow::available()) {terminal.complain("This copy of "+product()+" can't set up access before sign-in here. It takes systemd, and a copy that is installed or unpacked.");return Failed;}
    QStringList arguments{"--login-window-remove"};
    if (on) {
        const auto request=as(who,{"--login-window-request"});
        if (request.code) {terminal.complain(QString::fromLocal8Bit(request.problem).trimmed());return Failed;}
        arguments={"--login-window-setup",QString::fromLocal8Bit(request.out).trimmed()};
    }
    const auto result=step(arguments);
    terminal.raw(result.out);
    if (!result.problem.isEmpty()) terminal.complain(QString::fromLocal8Bit(result.problem).trimmed());
    as(who,{"--silent-setup","-"},"{\"format\":1}"); // As tell(), from where theirs hears it.
    return result.code?Failed:Done;
#else
    Q_UNUSED(who)
    return unattended(terminal,on);
#endif
}
#endif
QString installation() {
#ifdef Q_OS_LINUX
    if (Startup::program()!=QCoreApplication::applicationFilePath()) return "AppImage";
#endif
    return Update::Place::find().kind();
}
QJsonObject status() {
    const auto entrance=Entrance::settings();
    const auto running=ask({{"ask","status"}},3000);
    QLockFile lock(QDir(profile()).filePath("instance.lock"));
    // Reading must not make anything, not even the folder.
    const bool open=running || (QFileInfo::exists(lock.fileName()) && !lock.tryLock(0) && lock.error()==QLockFile::LockFailedError);
    QJsonObject before{{"possible",false},{"on",false}};
#ifdef Q_OS_WIN
    const auto now=Unattended::status();
    const bool possible=QFile::exists(QCoreApplication::applicationDirPath()+"/FluxService.exe"),there=now.running || now.silent || now.asleep,works=now.running;
    const bool computer=now.computer;
#elif defined(FLUX_LOGIN_AGENT)
    const auto now=LoginWindow::status();
    const bool possible=LoginWindow::available(),there=now.installed,works=now.runs,computer=false;
#endif
#if defined(Q_OS_WIN) || defined(FLUX_LOGIN_AGENT)
#ifdef Q_OS_WIN
    const bool unknown=there && !works; // Only the service itself can say whom it lets in.
#else
    const bool unknown=false;
#endif
    const bool serves=there && (unknown || !now.devices.isEmpty() || !now.entrance.isEmpty() || !now.team.isEmpty());
    before={{"possible",possible},{"on",serves}};
    if (serves) {
        before.insert("works",works);before.insert("sameVersion",now.current);
        before.insert("belongsTo",now.ours?forEveryone()?"this computer":"this account":computer?"this computer":"another account");
        before.insert("password",!now.entrance.isEmpty());before.insert("devices",now.devices.size());
    }
#endif
#ifdef FLUX_LITE
    const char *edition="lite";
#else
    const char *edition="full";
#endif
    QJsonObject o{{"format",1},{"program",product()},{"version",QCoreApplication::applicationVersion()},{"edition",edition},
        {"system",QSysInfo::productType()},{"processor",QSysInfo::buildCpuArchitecture()},{"installation",installation()},{"path",QDir::toNativeSeparators(Startup::program())},
        {"running",open},{"password",entrance.password.valid()},{"tailscaleAccounts",entrance.accounts.size()},{"allowedDevices",known().size()},
        {"openAtSignIn",Startup::enabled()},{"managed",Team::policyManaged() || !Managed::requiredOrigin().isEmpty()},{"beforeSignIn",before}};
    // Only the one that runs knows, and only a version that has this.
    for (const char *key:{"visited","sessions"}) o.insert(key,running?running->value(QLatin1String(key)):QJsonValue());
    return o;
}
// Changes settings, the password and what opens at sign-in, through the FluxDesk that runs if there is one.
int apply(const Terminal &terminal,const Change &change,bool everyone) {
    if (const auto why=denied(change);!why.isEmpty()) {terminal.complain(why);return Denied;}
    QString why,note;
    if (everyone) {
        if (!keep(change,true,&why,&note)) {terminal.complain(why);return Failed;}
        return Done;
    }
    const auto folder=profile();
    if (folder.isEmpty() || !QDir().mkpath(folder)) {terminal.complain("Could not use the folder "+QDir::toNativeSeparators(folder)+".");return Failed;}
    QLockFile lock(QDir(folder).filePath("instance.lock"));
    if (lock.tryLock(0)) {
        if (!keep(change,false,&why,&note)) {terminal.complain(why);return Failed;}
        if (!note.isEmpty()) terminal.complain(note);
        return Done;
    }
    if (lock.error()!=QLockFile::LockFailedError) {terminal.complain("Could not use the folder "+QDir::toNativeSeparators(folder)+".");return Failed;}
    auto part=change;
    part.unattended.reset();part.person.clear(); // Done by this one, and not for the app to know.
    const auto answer=ask({{"ask","change"},{"change",QJsonDocument::fromJson(part.pack()).object()}});
    if (!answer) {
        terminal.complain(product()+" is open but did not answer. It may be an earlier version. Quit it and try again. Nothing was changed.");
        return NoAnswer;
    }
    if (const auto text=answer->value("note").toString();!text.isEmpty()) terminal.complain(shown(text));
    if (answer->value("done").toBool()) return Done;
    terminal.complain(answer->value("why").toString().left(400));
    const int code=answer->value("code").toInt(Failed);
    return code>Done && code<=NoAnswer?code:Failed;
}
#ifndef Q_OS_WIN
int hand(const Terminal &terminal,const Result &result,bool silent=false) {
    if (!silent) terminal.raw(result.out);
    if (!result.problem.isEmpty()) terminal.complain(QString::fromLocal8Bit(result.problem).trimmed());
    return result.code;
}
#endif
int change(const Terminal &terminal,const Change &wanted) {
    bool everyone=forEveryone();
#ifdef Q_OS_WIN
    // Everyone here would run it, and the system too.
    if (everyone) if (const auto loose=Trusted::changeable(QCoreApplication::applicationDirPath());!loose.isEmpty()) {
        terminal.complain("Others can change \""+QDir::toNativeSeparators(loose)+"\", so this copy can't be set up for the whole computer. Install "+product()+", or put it into a folder under Program Files. Nothing was changed.");
        return Failed;
    }
    if (wanted.unattended && !administrator()) {terminal.complain(askAdministrator);return Administrator;}
    if (wanted.unattended.value_or(false) && !(wanted.password?!wanted.password->isEmpty():someoneMayConnect())) {terminal.complain(nobody);return Wrong;}
#else
    const auto who=everyone?person(wanted.person):std::nullopt;
    if (!wanted.person.isEmpty() && !everyone) {terminal.complain(askAdministrator);return Administrator;}
    if (!wanted.person.isEmpty() && !who) {terminal.complain("There is no account \""+shown(wanted.person)+"\" that this could be for.");return Wrong;}
    if (everyone && !who && (wanted.password || wanted.unattended)) {
        terminal.complain("Say for whom this is: add \"person\" with the name of an account to the setup file, or use sudo in that account. Nothing was changed.");
        return Wrong;
    }
    if (wanted.unattended && !everyone) {terminal.complain(askAdministrator);return Administrator;}
    if (who) {
        auto theirs=wanted;
        theirs.unattended.reset();theirs.person.clear();
        if (!theirs.empty()) if (const int code=hand(terminal,as(*who,{"--silent-setup","-"},theirs.pack()),true);code) return code;
        return wanted.unattended?unattended(terminal,*who,*wanted.unattended):Done;
    }
#endif
    if (wanted.empty()) tell(); // From root, once it changed what is not in a setting.
    if (!wanted.settings.isEmpty() || wanted.password || wanted.relays) if (const int code=apply(terminal,wanted,everyone);code) return code;
    return wanted.unattended?unattended(terminal,*wanted.unattended):Done;
}
#ifdef Q_OS_WIN
// Full and Lite can be there side by side, and share the service, the drivers and the camera.
bool otherEdition() {
    const auto own=QDir::cleanPath(QCoreApplication::applicationDirPath());
    const auto uses=[&](const QString &folder) {
        const auto path=QDir::cleanPath(QDir::fromNativeSeparators(folder));
        return !folder.isEmpty() && path.compare(own,Qt::CaseInsensitive)!=0 && QFileInfo::exists(path+"/FluxScreen.exe");
    };
    // Those from an MSI, for everyone, and those from Setup, which each person has for themselves.
    const QSettings all("HKEY_LOCAL_MACHINE\\SOFTWARE\\FluxDesk\\Installed",QSettings::Registry64Format);
    for (const auto &name:all.childKeys()) if (uses(all.value(name).toString())) return true;
    for (const auto &person:QSettings("HKEY_USERS",QSettings::NativeFormat).childGroups()) {
        const QSettings list("HKEY_USERS\\"+person+"\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",QSettings::NativeFormat);
        for (const auto &id:list.childGroups()) if (id.endsWith("_is1") && uses(list.value(id+"/InstallLocation").toString())) return true;
    }
    return false;
}
// After an upgrade for the whole computer, its service is still the one from before.
int renew(const Terminal &terminal) {
    if (!forEveryone()) return Administrator;
    const auto now=Unattended::status();
    // One that gives no answer is from before as well, as nothing was renewed since. An administrator can read whose it is.
    const bool old=now.running?now.ours && now.computer && !now.current:(now.silent || now.asleep) && Unattended::ofComputer();
    return old?unattended(terminal,true):Done;
}
#endif
// Before an installer takes FluxDesk away: what it set up outside of its own folder, and what a setup left for everyone.
int removeSetup(const Terminal &terminal) {
    if (!administrator()) {terminal.complain(askAdministrator);return Administrator;}
    bool ok=true;
#ifdef Q_OS_WIN
    const QDir here(QCoreApplication::applicationDirPath());
    // The service goes with the edition that set it up. If it does not say which that was, it goes too, as it lets others in.
    const bool shared=otherEdition();
    const auto edition=Unattended::status().edition;
    for (const auto &[program,word]:std::initializer_list<std::pair<const char *,const char *>>{{"FluxService.exe","remove"},{"FluxScreen.exe","remove"},{"FluxScreen.exe","nocamera"}}) {
        if (shared && (qstrcmp(program,"FluxService.exe") || (!edition.isEmpty() && edition!=product()))) continue;
        QProcess process;
        process.start(here.filePath(program),{word});
        // The second ends with another code when there was nothing to remove.
        if (!process.waitForFinished(120000) || (process.exitCode() && qstrcmp(program,"FluxScreen.exe"))) ok=false;
    }
    ok=Startup::setForEveryone(false) && ok;
    // The password and the keys of the computer, which the system kept for itself.
    if (forEveryone()) QSettings().clear();
#elif defined(FLUX_LOGIN_AGENT)
    if (const auto result=step({"--login-window-remove"});result.code) {terminal.complain(QString::fromLocal8Bit(result.out+result.problem).trimmed());ok=false;}
#endif
    QSettings everyone(QSettings::defaultFormat(),QSettings::SystemScope,QCoreApplication::organizationName(),QCoreApplication::applicationName());
    everyone.setFallbacksEnabled(false);
    everyone.clear();everyone.sync();
#ifndef Q_OS_WIN
    if (everyone.allKeys().isEmpty() && QFile::exists(everyone.fileName())) {
        QFile::remove(everyone.fileName());
        QDir().rmdir(QFileInfo(everyone.fileName()).path());
    }
#endif
    terminal.say(ok?"What was set up for everyone on this computer is gone.":"Some of what was set up on this computer could not be removed.");
    return ok?Done:Failed;
}
const char help[]=
R"(%1 %2

Usage: %3 [option]

  Without an option it opens. If it is open already, its window comes to the front.

  --connect CODE            Fill in a code or an invitation link
  --background              Open without the window, as at sign-in

  --status                  Say how this copy is set up, as JSON
  --set-password            Read a new permanent password from standard input
  --clear-password          Remove the permanent password
  --unattended on|off       Let those who may connect in before anyone signs in
                            (takes an administrator)
  --open-at-sign-in on|off  Open in the background when you sign in
  --export-settings FILE    Write the picture, connection and general settings
                            to a file. With --with-secrets also what is needed
                            to use the same permanent password elsewhere
  --import-settings FILE    Read them from a file. If anything in it is wrong,
                            nothing changes
  --silent-setup FILE       All of this from one file, for deployment
  --remove-setup            Remove what was set up for the whole computer, before
                            it is uninstalled (takes an administrator)
  --check-runtime           Check that this copy has all that it needs
  --version, --help

  FILE can be - for standard input or output. If %1 is open, it takes over the
  change and its window stays as it is.

  Ends with 0 when it is done, 1 when it did not work, 2 when the command or the
  file is wrong, 3 when it takes an administrator, 4 when a workspace or a policy
  does not allow it, and 5 when %1 is open but does not answer.
)";
const Terminal *shows=nullptr;
void silence(QtMsgType type,const QMessageLogContext &,const QString &text) {
    if (shows && (type==QtWarningMsg || type==QtCriticalMsg || type==QtFatalMsg)) shows->complain(text);
}
}
int run(int argc,char **argv) {
    const QByteArray word=argc>1?argv[1]:"";
    const bool asksHelp=word=="--help" || word=="-h" || word=="/?";
    static const QList<QByteArray> words{"--version","--status","--set-password","--clear-password","--unattended","--open-at-sign-in",
                                         "--export-settings","--import-settings","--silent-setup","--remove-setup","--installer-renew"};
    if (!asksHelp && !words.contains(word)) return -1;
    QCoreApplication app(argc,argv);
    // What goes wrong further down belongs there too. The rest is for the log of the app.
    const Terminal terminal;
    shows=&terminal;
    const auto previous=qInstallMessageHandler(&silence);
    const auto restore=qScopeGuard([previous]{qInstallMessageHandler(previous);shows=nullptr;});
    const auto given=app.arguments();
    if (asksHelp) {
        terminal.raw(QString::fromUtf8(help).arg(product(),app.applicationVersion(),QFileInfo(app.applicationFilePath()).fileName()).toUtf8());
        return Done;
    }
    const auto usage=[&](const QString &text){terminal.complain("Usage: "+QFileInfo(app.applicationFilePath()).fileName()+" "+QString::fromLatin1(word)+text);return int(Wrong);};
    const bool file=word=="--export-settings" || word=="--import-settings" || word=="--silent-setup",onOff=word=="--unattended" || word=="--open-at-sign-in";
    const bool secrets=word=="--export-settings" && given.size()==4 && given[3]=="--with-secrets";
    if (given.size()!=(file || onOff?3:2)+int(secrets)) return usage(file?" FILE":onOff?" on|off":"");
    if (onOff && given[2]!="on" && given[2]!="off") return usage(" on|off");
    if (word=="--version") {terminal.say(product()+" "+app.applicationVersion());return Done;}
    if (word=="--remove-setup") return removeSetup(terminal);
    if (word=="--installer-renew") { // Only for packaging/windows.wxs.
#ifdef Q_OS_WIN
        return renew(terminal);
#else
        return Wrong;
#endif
    }
#ifndef Q_OS_WIN
    // With sudo it is about whoever typed that, and only what is said for root is for root.
    const auto who=!::geteuid()?person({}):std::nullopt;
    if (who && (word=="--status" || word=="--export-settings")) {
        const auto result=as(*who,word=="--status"?QStringList{"--status"}:QStringList{"--export-settings","-"}+(secrets?QStringList{"--with-secrets"}:QStringList()));
        if (word=="--status" || given[2]=="-" || result.code) return hand(terminal,result);
        QSaveFile to(given[2]);
        if (to.open(QIODevice::WriteOnly) && to.setPermissions(QFile::ReadOwner|QFile::WriteOwner) && to.write(result.out)==result.out.size() && to.commit()) return Done;
        terminal.complain("Could not write "+given[2]+": "+to.errorString());
        return Failed;
    }
#endif
    if (word=="--status") {terminal.raw(QJsonDocument(status()).toJson());return Done;}
    if (word=="--export-settings") {
        const auto text=QJsonDocument(exported(secrets)).toJson();
        if (given[2]=="-") {terminal.raw(text);return Done;}
        QString why;
        QSaveFile to(given[2]);
        // Nobody else may read it when it lets someone in, not even while it is being written.
        const bool ok=secrets?Trusted::write(given[2],text,&why):to.open(QIODevice::WriteOnly) && to.write(text)==text.size() && to.commit();
        if (ok) {
            terminal.say("Wrote the settings to "+QDir::toNativeSeparators(given[2])+"."+(secrets?" The file lets others connect to this computer and use its relays, so keep it safe and delete it when you no longer need it.":""));
            return Done;
        }
        terminal.complain("Could not write "+QDir::toNativeSeparators(given[2])+": "+(secrets?why:to.errorString()));
        return Failed;
    }
    Change wanted;
    QString done="Done.";
    if (file) {
        QByteArray text;
        if (given[2]=="-") text=terminal.all(longest);
        else {
            // With more rights than others have, only from a file that they can't change.
            if (forEveryone() && QFileInfo::exists(given[2])) if (const auto loose=Trusted::changeable(given[2]);!loose.isEmpty()) {
                terminal.complain("Others can change \""+QDir::toNativeSeparators(loose)+"\", so this file can't decide about the whole computer. Put it where only administrators can change it. Nothing was changed.");
                return Wrong;
            }
            QFile from(given[2]);
            if (!from.open(QIODevice::ReadOnly)) {terminal.complain("Could not read "+QDir::toNativeSeparators(given[2])+": "+from.errorString());return Wrong;}
            text=from.read(longest+1);
        }
        QString why;
        const auto read=parse(text,word=="--silent-setup"?Source::Setup:Source::Export,&why);
        if (!read) {terminal.complain(why+" Nothing was changed.");return Wrong;}
        wanted=*read;
        done=word=="--silent-setup"?"The setup is done.":"The settings are in place.";
        if (wanted.password) done+=wanted.password->isEmpty()?" The permanent password is off.":" The permanent password is the one from the file now.";
    } else if (word=="--set-password") {
        QString password;
        if (terminal.typed()) {
            password=terminal.hidden("New password: ");
            if (password!=terminal.hidden("The same again: ")) {terminal.complain("These are two different ones. Nothing was changed.");return Wrong;}
        } else {
            const auto text=terminal.all(4096);
            QStringDecoder decoder(QStringConverter::encodingForData(text).value_or(QStringConverter::Utf8));
            password=Terminal::ended(decoder(text));
            if (decoder.hasError()) {terminal.complain("The password on standard input is not UTF-8 text. Nothing was changed.");return Wrong;}
        }
        if (password.isEmpty()) {terminal.complain("There was no password on standard input. Nothing was changed.");return Wrong;}
        if (const auto weak=Entrance::weakness(password);!weak.isEmpty()) {terminal.complain(weak+" Nothing was changed.");return Wrong;}
        // Before the work, as this can say no.
        wanted.password=QByteArray(1,'x');
        if (const auto why=denied(wanted);!why.isEmpty()) {terminal.complain(why);return Denied;}
        wanted.password=Pake::record(password).pack();
        if (wanted.password->isEmpty()) {terminal.complain("Could not prepare the password. It takes 64 MB of memory.");return Failed;}
        done="The permanent password is set.";
    } else if (word=="--clear-password") {
        wanted.password=QByteArray();done="There is no permanent password any more.";
    } else if (word=="--unattended") {
        wanted.unattended=given[2]=="on";done.clear(); // It says more than that by itself.
    } else {
        wanted.settings.append({"openAtSignIn",given[2]=="on"});
        done=product()+(given[2]=="on"?" opens at sign-in.":" does not open at sign-in.");
    }
    const int code=change(terminal,wanted);
    if (!code && !done.isEmpty()) terminal.say(done);
    return code;
}
}

// ----------------------------------------------------------------- in the app
namespace flux {
// As if someone had chosen it in Settings, so that it counts at once and shows there.
QJsonObject Home::obey(const QJsonObject &question) {
    const auto no=[](int code,const QString &why){return QJsonObject{{"done",false},{"code",code},{"why",why}};};
    const auto asked=question.value("ask").toString();
    if (asked=="status") return {{"done",true},{"visited",link && hosting && moment==Stage::Sharing},{"sessions",sessions.size()}};
    if (asked!="change") return no(Commands::Wrong,"The version that is open does not know this command. Nothing was changed.");
    QString why,note;
    const auto change=Commands::parse(QJsonDocument(question.value("change").toObject()).toJson(QJsonDocument::Compact),Commands::Source::App,&why);
    if (!change) return no(Commands::Wrong,why+" Nothing was changed.");
    if (const auto problem=Commands::denied(*change);!problem.isEmpty()) return no(Commands::Denied,problem);
    const auto shows=[this](const char *name,bool on) {
        if (auto *box=findChild<QCheckBox *>(name)) {const QSignalBlocker quiet(box);box->setChecked(on);box->update();}
    };
    bool ok=true;
    for (const auto &[key,value]:change->settings) {
        if (key=="mode") {if (auto *b=modes->button(value.toInt());b && b->isEnabled()) b->setChecked(true);}
        else if (key=="resolution") resolutions->setCurrentIndex(resolutions->findData(value));
        else if (key=="rate") rates->setCurrentIndex(value.toInt());
        else if (key=="mbps") mbps->setValue(value.toInt());
        else if (key=="publicRelays" && internetAccess->isEnabled()) internetAccess->setChecked(value.toBool());
        else if (key=="statistics/share" && stats->available()) stats->choose(value.toBool());
        else if (key=="openAtSignIn") {ok=Commands::keepStartup(value.toBool(),&why,&note) && ok;shows("openAtSignIn",Startup::enabled());}
        else {
            if (value.toString().isEmpty()) QSettings().remove(key);
            else QSettings().setValue(key,value);
            if (key=="keepAwake" || key=="tailscaleComputers" || key=="networkComputers") shows(key.toLatin1().constData(),value.toBool());
            for (const auto &[setting,name]:{std::pair{"resumeSeconds","resumeVisits"},std::pair{"language","language"}})
                if (auto *box=key==QLatin1String(setting)?findChild<QComboBox *>(name):nullptr) {const QSignalBlocker quiet(box);box->setCurrentIndex(qMax(0,box->findData(value)));}
            if (key=="language" && value.toString()!=Language::current()) note=QCoreApplication::applicationName()+" changes its language when it opens the next time.";
        }
    }
    if (change->setting("addresses").isValid()) addressesChanged();
    describe(); // Keeps the picture settings.
    if (change->password) {
        if (Commands::keepPassword(*change->password,&why)) entranceChanged();
        else ok=false;
    }
    if (change->relays) {
        if (Relays::save(Relays::completed(*change->relays))) connectionChanged();
        else {why="Could not save the relays and the proxy.";ok=false;}
    }
    keepAwake();
    if (served || servedTeam) settingsTimer->start();
    // Also when access before sign-in changed, which takes no part of a change.
    refreshDevices();takeStation();listenForSaved();
    qCInfo(lcApp)<<"A command changed"<<change->settings.size()<<"setting(s)"<<(change->password?"and the permanent password.":".");
    if (!ok) return no(Commands::Failed,why);
    return {{"done",true},{"note",note}};
}
}
