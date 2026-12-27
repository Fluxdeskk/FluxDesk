#include "sshhosts.h"
#include "language.h"
#include "brandinfo.h"
#include "home.h"
#include "link.h"
#include "managed.h"
#include "relays.h"
#include "ssh.h"
#include "team.h"
#include "workspace.h"
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QUrl>
#include <QUuid>
#include <cstdio>

extern "C" int fx_door_pipe(const uint8_t *settings,size_t size);

namespace flux {
namespace {
QString expand(QString path) {
    path=path.trimmed();
    if (path=="~" || path.startsWith("~/") || path.startsWith("~\\")) path=QDir::homePath()+path.mid(1);
    return QDir::cleanPath(path);
}
QString shown(QString path) {
    const auto home=QDir::homePath()+"/";
    return path.startsWith(home)?"~/"+path.mid(home.size()):path;
}
// user@host:port, [v6]:port or a bare name.
bool split(QString text,QString &user,QString &host,int &port) {
    text=text.trimmed();
    if (const int at=int(text.lastIndexOf('@'));at>=0) {user=text.left(at);text=text.mid(at+1);}
    if (text.startsWith('[')) {
        const int end=int(text.indexOf(']'));
        if (end<0) return false;
        host=text.mid(1,end-1);text=text.mid(end+1);
        if (!text.isEmpty() && !text.startsWith(':')) return false;
        text=text.mid(1);
    } else if (text.count(':')==1) {host=text.section(':',0,0);text=text.section(':',1);if (text.isEmpty()) return false;}
    else {host=text;text.clear();}
    if (!text.isEmpty()) {
        bool ok=false;port=text.toInt(&ok);
        if (!ok || port<1 || port>65535) return false;
    }
    return !host.isEmpty();
}
bool validHost(const QString &host) {
    static const QRegularExpression name(R"(\A[A-Za-z0-9_](?:[A-Za-z0-9._%:-]{0,253})\z)");
    if (host.contains(':')) return QHostAddress(host).protocol()==QAbstractSocket::IPv6Protocol;
    return name.match(host).hasMatch();
}
bool validUser(const QString &user) {
    return !user.isEmpty() && user.size()<=128 && std::none_of(user.begin(),user.end(),[](QChar c){return c.unicode()<0x20 || c.unicode()==0x7f;});
}
bool matches(const QString &pattern,const QString &name) {
    return QRegularExpression(QRegularExpression::wildcardToRegularExpression(pattern,QRegularExpression::NonPathWildcardConversion),
                              QRegularExpression::CaseInsensitiveOption).match(name).hasMatch();
}
struct Line {QString key,value;};
// The words of a line up to a comment.
QStringList arguments(const QString &value) {
    auto list=SshHosts::words(value);
    for (int i=0;i<list.size();++i) if (list[i].startsWith('#')) return list.mid(0,i);
    return list;
}
// "a,!b": one of them, and none of those with a mark.
bool listed(const QStringList &patterns,const QString &name) {
    bool hit=false;
    for (const auto &p:patterns) {
        if (p.startsWith('!')) {if (matches(p.mid(1),name)) return false;}
        else hit|=matches(p,name);
    }
    return hit;
}
void readConfig(const QString &path,QList<Line> &lines,int depth) {
    QFile file(path);
    // A file that includes itself must not go on forever.
    if (depth>8 || lines.size()>20000 || !file.open(QIODevice::ReadOnly) || file.size()>4*1024*1024) return;
    for (const auto &raw:file.readAll().split('\n')) {
        const auto line=QString::fromUtf8(raw).trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        static const QRegularExpression form(R"(\A([A-Za-z0-9]+)(?:\s*=\s*|\s+)(.+)\z)");
        const auto m=form.match(line);
        if (!m.hasMatch()) continue;
        const auto key=m.captured(1).toLower(),value=m.captured(2).trimmed();
        if (key!="include") {lines.append({key,value});continue;}
        // What the file says counts only where the line that includes it does,
        // and its own blocks end with it.
        lines.append({"(",QString()});
        for (auto each:arguments(value)) {
            each=expand(each);
            if (!QDir::isAbsolutePath(each)) each=QFileInfo(SshHosts::configPath()).absolutePath()+"/"+each;
            const QFileInfo info(each);
            const auto found=QDir(info.absolutePath()).entryInfoList({info.fileName()},QDir::Files|QDir::Hidden,QDir::Name);
            for (const auto &one:found) readConfig(one.absoluteFilePath(),lines,depth+1);
        }
        lines.append({")",QString()});
    }
}
QList<Line> config(const QString &path) {
    QList<Line> lines;
    readConfig(path.isEmpty()?SshHosts::configPath():path,lines,0);
    return lines;
}
bool yes(const QString &value) {return value.compare("yes",Qt::CaseInsensitive)==0 || value.compare("true",Qt::CaseInsensitive)==0;}
SshHost look(const QList<Line> &lines,const QString &name) {
    SshHost h;
    h.source=SshHost::Source::Config;h.host=name;h.port=0;
    bool applies=true;
    QStringList done; // The first value counts, except where several are allowed.
    struct Outer {bool applied,never;};
    QList<Outer> outer;
    bool never=false; // Inside a file whose include does not apply.
    const auto skip=[&](const QString &what){if (!h.ignored.contains(what)) h.ignored.append(what);};
    for (const auto &[key,value]:lines) {
        if (key=="(") {outer.append({applies,never});never|=!applies;continue;}
        if (key==")") {const auto o=outer.takeLast();applies=o.applied;never=o.never;continue;}
        if (key=="host") {applies=!never && listed(arguments(value),name);continue;}
        if (key=="match") {
            // A command in it is never run, so such a block does not count.
            const auto w=arguments(value);
            bool fits=!never && !w.isEmpty(),odd=false;
            for (int i=0;i<w.size();++i) {
                auto what=w[i].toLower();
                const bool no=what.startsWith('!');
                if (no) what=what.mid(1);
                bool hit=what=="all";
                if (what=="host" || what=="originalhost" || what=="user" || what=="localuser") {
                    const auto &own=what=="host"?h.host:what=="originalhost"?name:what=="user" && !h.user.isEmpty()?h.user:SshHosts::userName();
                    hit=listed(w.value(++i).split(','),own);
                } else if (what!="all") {odd=true;if (what=="exec") ++i;}
                fits&=hit!=no;
            }
            applies=fits && !odd;
            if (odd && !never) skip(tr("Match %1").arg(value.left(40)));
            continue;
        }
        if (!applies) continue;
        const auto word=arguments(value).value(0);
        if (key=="identityfile") {
            if (word.compare("none",Qt::CaseInsensitive)) {
                auto file=word;
                file.replace("%d",QDir::homePath()).replace("%h",h.host).replace("%u",SshHosts::userName()).replace("%r",h.user).replace("%%","%");
                h.keys.append(expand(file));
            }
            continue;
        }
        if (key=="localforward" || key=="remoteforward" || key=="dynamicforward") {
            const auto w=arguments(value);
            if (const auto t=SshHosts::tunnel(key.chopped(7),w.join(':'))) h.tunnels.append(*t);
            else skip(key+" "+value);
            continue;
        }
        if (key=="setenv") {for (const auto &one:arguments(value)) if (one.contains('=')) h.environment.append(one);continue;}
        if (done.contains(key)) continue;
        done.append(key);
        if (key=="hostname") h.host=QString(word).replace("%h",name).replace("%%","%");
        else if (key=="user") h.user=word;
        else if (key=="port") h.port=word.toInt();
        else if (key=="identitiesonly") h.onlyKeys=yes(word);
        else if (key=="proxyjump") {if (word.compare("none",Qt::CaseInsensitive)) h.jumps=word;}
        else if (key=="forwardagent") h.forwardAgent=yes(word);
        else if (key=="forwardx11") h.x11=yes(word);
        else if (key=="compression") h.compress=yes(word);
        else if (key=="serveraliveinterval") h.keepalive=qBound(0,word.toInt(),3600);
        else if (key=="remotecommand") {if (value.compare("none",Qt::CaseInsensitive)) h.command=value;}
        else if (key=="identityagent") {
            if (!word.compare("none",Qt::CaseInsensitive)) h.agent=false;
            else if (word!="SSH_AUTH_SOCK") h.agentSocket=expand(word);
        } else if (key=="proxycommand") {if (word.compare("none",Qt::CaseInsensitive) && h.jumps.isEmpty()) skip("ProxyCommand");}
        else {
            // Whatever else changes who is trusted or how the way there looks.
            static const QHash<QString,QString> known{{"stricthostkeychecking","StrictHostKeyChecking"},{"hostkeyalias","HostKeyAlias"},
                {"userknownhostsfile","UserKnownHostsFile"},{"globalknownhostsfile","GlobalKnownHostsFile"},{"certificatefile","CertificateFile"},
                {"ciphers","Ciphers"},{"macs","MACs"},{"kexalgorithms","KexAlgorithms"},{"hostkeyalgorithms","HostKeyAlgorithms"},
                {"pubkeyacceptedalgorithms","PubkeyAcceptedAlgorithms"},{"preferredauthentications","PreferredAuthentications"},
                {"pubkeyauthentication","PubkeyAuthentication"},{"passwordauthentication","PasswordAuthentication"},
                {"bindaddress","BindAddress"},{"bindinterface","BindInterface"},{"addressfamily","AddressFamily"},{"pkcs11provider","PKCS11Provider"},
                {"securitykeyprovider","SecurityKeyProvider"},{"canonicalizehostname","CanonicalizeHostname"},{"localcommand","LocalCommand"}};
            if (const auto shown=known.value(key);!shown.isEmpty()) skip(shown);
        }    }
    if (!h.port) h.port=22;
    if (h.user.isEmpty()) h.user=SshHosts::userName();
    h.name=name;h.id="config:"+name;
    return h;
}
}
QString SshHost::address() const {
    auto text=host.contains(':') && port!=22?"["+host+"]":host;
    if (port!=22) text+=":"+QString::number(port);
    return user.isEmpty()?text:user+"@"+text;
}
QString SshHost::account() const {
    // The same address behind another gateway is another computer.
    return "ssh "+user+"@"+(device.isEmpty()?host.toLower()+":"+QString::number(port):QString::fromLatin1(device.toHex()))+(jumps.isEmpty()?QString():" via "+jumps.toLower());
}
bool SshHost::valid(QString *why) const {
    const auto no=[&](const QString &text){if (why) *why=text;return false;};
    if (device.isEmpty() && !validHost(host)) return no(tr("Enter the name or address of the computer."));
    if (port<1 || port>65535) return no(tr("Enter a port from 1 to 65535."));
    if (!validUser(user)) return no(tr("Enter the name of your account there."));
    for (const auto &one:jumps.split(',',Qt::SkipEmptyParts)) {
        QString u,h;int p=22;
        if (!split(one,u,h,p) || !validHost(h)) return no(tr("Enter each computer on the way as user@host or user@host:port."));
    }
    // Going there directly instead would be another way than the one asked for.
    if (device.isEmpty() && ignored.contains("ProxyCommand"))
        return no(tr("Your OpenSSH configuration reaches this computer with a ProxyCommand, which FluxDesk does not run. Choose Edit to save it here, and enter the computers on the way under Through."));
    for (const auto &one:environment) if (!one.contains('=')) return no(tr("Enter each variable as NAME=value."));
    return true;
}
QJsonObject SshHost::json() const {
    QJsonObject o{{"id",id},{"name",name},{"group",group},{"host",host},{"user",user},{"port",port},{"keys",QJsonArray::fromStringList(keys)},
        {"onlyKeys",onlyKeys},{"agent",agent},{"forwardAgent",forwardAgent},{"x11",x11},{"compress",compress},{"keepalive",keepalive},
        {"jumps",jumps},{"command",command},{"environment",QJsonArray::fromStringList(environment)},{"tunnels",tunnels},{"agentSocket",agentSocket}};
    if (!device.isEmpty()) o["device"]=QString::fromLatin1(device.toHex());
    if (own) o["own"]=true;
    return o;
}
SshHost SshHost::from(const QJsonObject &o) {
    const auto list=[&](const char *key){QStringList l;for (const auto &v:o[key].toArray()) l.append(v.toString());return l;};
    SshHost h;
    h.id=o["id"].toString();h.name=o["name"].toString();h.group=o["group"].toString();h.host=o["host"].toString();
    h.user=o["user"].toString();h.port=o["port"].toInt(22);h.keys=list("keys");h.onlyKeys=o["onlyKeys"].toBool();h.agent=o["agent"].toBool(true);
    h.forwardAgent=o["forwardAgent"].toBool();h.x11=o["x11"].toBool();h.compress=o["compress"].toBool();h.keepalive=o["keepalive"].toInt(15);
    h.jumps=o["jumps"].toString();h.command=o["command"].toString();h.environment=list("environment");h.tunnels=o["tunnels"].toArray();
    h.agentSocket=o["agentSocket"].toString();h.device=QByteArray::fromHex(o["device"].toString().toLatin1());
    h.own=o["own"].toBool();
    return h;
}
// As Home::relayAccess decides for its desktop.
static RelayAccess relays() {
    const bool own=Relays::fixed(),custom=own && !Managed::profileRelays();
    const auto wish=qgetenv("FLUXDESK_PUBLIC_RELAYS");
    if (Link::directOnly() || (!custom && wish=="0")) return RelayAccess::Disabled;
    if (!custom && wish!="1" && !QSettings().value("publicRelays",true).toBool()) return RelayAccess::Disabled;
    return Relays::access(true);
}
// The way to a saved computer's door, or why there is none.
static QJsonObject doorTo(const QByteArray &key,bool own,QString *why) {
    const auto no=[&](const QString &text){if (why) *why=text;return QJsonObject();};
    for (const auto &d:Saved::devices(false)) {
        if (d.key!=key) continue;
        if (own && !d.terminal) return no(tr("%1 does not offer a terminal, files and ports to this computer. Someone there can allow it under Settings, Access. Then connect to its desktop once.").arg(d.name));
        if (d.shell.size()!=32 || (!own && !d.sshServer)) return no(tr("Connect to the desktop of %1 once, with keyboard and mouse. After that SSH works on its own.").arg(d.name));
        const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),d.key);
        if (secret.size()!=32) return no(tr("Ask for a new invitation to pair these computers again."));
        const auto way=Link::doorRoute(d.shell,d.routes,d.local?RelayAccess::Disabled:relays(),d.place);
        if (way.peer.isEmpty()) return no(tr("%1 can only be reached on its own network. Join that network.").arg(d.name));
        return {{"seed",QString::fromLatin1(secret.toHex())},{"peer",QString::fromLatin1(way.peer.toHex())},{"options",way.options},{"name",d.name},{"own",own}};
    }
    return no(tr("This computer is no longer saved. Ask for a new invitation."));
}
QJsonObject SshHost::settings(QString *why) const {
    if (!valid(why)) return {};
    const auto files=[](const QStringList &list) {
        QJsonArray a;
        for (const auto &path:list) a.append(expand(path));
        return a;
    };
    QJsonArray way;
    QString closed;
    // A name on the way can have an entry of its own. The first one may need
    // others before it, as with OpenSSH.
    const std::function<void(const QString &,int)> along=[&](const QString &list,int depth) {
        bool first=true;
        for (const auto &one:list.split(',',Qt::SkipEmptyParts)) {
            QString u,h;int p=0;
            split(one,u,h,p);
            const auto hop=SshHosts::resolve(h);
            if (hop.ignored.contains("ProxyCommand") || depth>8) {closed=h;return;}
            if (first && !hop.jumps.isEmpty()) along(hop.jumps,depth+1);
            first=false;
            way.append(QJsonObject{{"host",hop.host},{"port",p?p:hop.port},{"user",u.isEmpty()?hop.user:u},{"keys",files(hop.keys)},{"only",hop.onlyKeys}});
        }
    };
    along(jumps,0);
    if (!closed.isEmpty()) {
        if (why) *why=tr("Your OpenSSH configuration reaches %1 on the way with a ProxyCommand or in a circle, which FluxDesk cannot follow.").arg(closed);
        return {};
    }
    QJsonObject variables;
    for (const auto &one:environment) variables[one.section('=',0,0).trimmed()]=one.section('=',1);
    if (!variables.contains("LANG")) {
        // FluxDesk there takes it only if that computer knows the language.
        auto lang=qEnvironmentVariable("LANG");
        if (lang.isEmpty() && own) lang=QLocale::system().name()+".UTF-8";
        if (!lang.isEmpty()) variables["LANG"]=lang;
    }
    if (own) variables["COLORTERM"]="truecolor";
    QJsonObject o{{"host",device.isEmpty()?host:name.isEmpty()?QString("FluxDesk"):name},{"port",port},{"user",user},{"keys",files(keys)},{"only",onlyKeys},
        {"jumps",way},{"forwardAgent",forwardAgent},{"x11",x11},{"compress",compress},{"keepalive",keepalive},{"environment",variables},
        {"trusted",SshHosts::trustedPath()},
        {"knownHosts",QJsonArray{QDir::homePath()+"/.ssh/known_hosts",QDir::homePath()+"/.ssh/known_hosts2",
#ifdef Q_OS_WIN
            qEnvironmentVariable("ProgramData","C:\\ProgramData")+"/ssh/ssh_known_hosts"}}};
#else
            "/etc/ssh/ssh_known_hosts"}}};
#endif
    if (agent) o["agent"]=agentSocket;
    if (!device.isEmpty()) {
        const auto door=doorTo(device,own,why);
        if (door.isEmpty()) return {};
        o["door"]=door;
    }
    return o;
}
namespace SshHosts {
QString configPath() {return QDir::homePath()+"/.ssh/config";}
QString trustedPath() {return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/ssh/trusted_hosts";}
QString userName() {return qEnvironmentVariable("USER",qEnvironmentVariable("USERNAME"));}
bool denied(QString *why) {
    if (!Managed::denied("personal") && !Team::policyManaged()) return false;
    if (why) *why=tr("Your workspace only allows its own connections on this computer.");
    return true;
}
QList<SshHost> saved() {
    QList<SshHost> list;
    for (const auto &row:QJsonDocument::fromJson(QSettings().value("sshHosts").toByteArray()).array()) {
        auto h=SshHost::from(row.toObject());
        if (!h.id.isEmpty() && h.valid()) list.append(h);
    }
    return list;
}
static bool write(const QList<SshHost> &list) {
    QJsonArray rows;
    for (const auto &h:list) rows.append(h.json());
    QSettings prefs;
    prefs.setValue("sshHosts",QJsonDocument(rows).toJson(QJsonDocument::Compact));prefs.sync();
    return prefs.status()==QSettings::NoError;
}
bool save(const SshHost &host) {
    auto h=host;
    h.source=SshHost::Source::Saved;
    if (h.id.isEmpty() || h.id.contains(':')) h.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto list=saved();
    const auto old=std::find_if(list.begin(),list.end(),[&](const SshHost &o){return o.id==h.id;});
    if (old!=list.end()) *old=h;
    else if (list.size()>=500) return false;
    else list.append(h);
    return write(list);
}
bool remove(const QString &id) {
    auto list=saved();
    list.removeIf([&](const SshHost &h){return h.id==id;});
    return write(list);
}
QStringList words(const QString &line) {
    QStringList list;
    QString word;
    QChar quote;
    bool inside=false;
    for (int i=0;i<line.size();++i) {
        const auto c=line[i];
        if (!quote.isNull()) {
            if (c==quote) quote=QChar();
            else if (c=='\\' && quote=='"' && i+1<line.size() && (line[i+1]=='"' || line[i+1]=='\\')) word+=line[++i];
            else word+=c;
        } else if (c=='"' || c=='\'') {quote=c;inside=true;}
#ifndef Q_OS_WIN
        else if (c=='\\' && i+1<line.size()) {word+=line[++i];inside=true;}
#endif
        else if (c.isSpace()) {if (inside || !word.isEmpty()) list.append(word);word.clear();inside=false;}
        else word+=c;
    }
    if (inside || !word.isEmpty()) list.append(word);
    return list;
}
QList<SshHost> configured(const QString &path) {
    const auto lines=config(path);
    QList<SshHost> list;
    QStringList names;
    for (const auto &[key,value]:lines) {
        if (key!="host") continue;
        for (const auto &name:arguments(value)) {
            if (name.contains('*') || name.contains('?') || name.startsWith('!') || names.contains(name)) continue;
            names.append(name);
            if (auto h=look(lines,name);validHost(h.host) && validUser(h.user)) list.append(h);
        }
    }
    return list;
}
SshHost resolve(const QString &name,const QString &path) {return look(config(path),name);}
QList<SshHost> devices() {
    QList<SshHost> list;
    for (const auto &d:Saved::devices(false)) {
        if (d.shell.size()!=32) continue;
        if (d.terminal) {
            SshHost h;
            h.source=SshHost::Source::Device;h.device=d.key;h.name=Saved::nameOf(d);h.host="FluxDesk";h.own=true;h.system=d.system;
            h.id="own:"+QString::fromLatin1(d.key.toHex());h.user=d.account.isEmpty()?userName():d.account;
            h.agent=false;h.onlyKeys=true;
            if (!validUser(h.user)) h.user="fluxdesk"; // It is only for show.
            list.append(h);
        }
        if (!d.sshServer) continue;
        SshHost h;
        h.system=d.system;
        h.source=SshHost::Source::Device;h.device=d.key;h.name=Saved::nameOf(d);h.host="FluxDesk";
        h.id="device:"+QString::fromLatin1(d.key.toHex());
        h.user=d.account.isEmpty()?userName():d.account;
        // What was changed for it here, such as another account.
        const auto kept=QSettings().value("sshDevices").toMap().value(h.id).toString();
        if (!kept.isEmpty()) {
            auto own=SshHost::from(QJsonDocument::fromJson(kept.toUtf8()).object());
            own.source=h.source;own.device=h.device;own.name=h.name;own.host=h.host;own.id=h.id;own.port=22;own.system=h.system;
            if (own.valid()) h=own;
        }
        list.append(h);
    }
    return list;
}
std::optional<SshHost> device(const QByteArray &key,bool own) {
    for (const auto &h:devices()) if (h.device==key && h.own==own) return h;
    return {};
}
bool keepDevice(const SshHost &h) {
    QSettings prefs;
    auto all=prefs.value("sshDevices").toMap();
    all[h.id]=QString::fromUtf8(QJsonDocument(h.json()).toJson(QJsonDocument::Compact));
    prefs.setValue("sshDevices",all);prefs.sync();
    return prefs.status()==QSettings::NoError;
}
std::optional<QJsonObject> tunnel(const QString &kind,const QString &text) {
    // Colons inside brackets belong to an IPv6 address.
    QStringList parts{{}};
    int depth=0;
    for (const auto c:text.trimmed()) {
        if (c=='[') ++depth;
        else if (c==']') --depth;
        else if (c==':' && !depth) parts.append(QString());
        else parts.last()+=c;
    }
    const bool dynamic=kind=="dynamic";
    if (kind!="local" && kind!="remote" && !dynamic) return {};
    if (parts.size()!=(dynamic?1:3) && parts.size()!=(dynamic?2:4)) return {};
    const auto port=[](const QString &s,bool zero){bool ok=false;const int n=s.toInt(&ok);return ok && n>=(zero?0:1) && n<=65535?n:-1;};
    QJsonObject o{{"kind",kind},{"bind","127.0.0.1"}};
    if (parts.size()==(dynamic?2:4)) {
        const auto bind=parts.takeFirst();
        o["bind"]=bind=="*"?QString("0.0.0.0"):bind.isEmpty() || bind=="localhost"?QString("127.0.0.1"):bind;
    }
    const int from=port(parts[0],true);
    if (from<0) return {};
    o["port"]=from;
    if (!dynamic) {
        const int to=port(parts[2],false);
        if (to<0 || !validHost(parts[1])) return {};
        o["host"]=parts[1];o["to"]=to;
    }
    return o;
}
QString tunnelText(const QJsonObject &t) {
    const auto near=[](const QString &host,int port){return (host.contains(':')?"["+host+"]":host)+":"+QString::number(port);};
    const auto bind=t["bind"].toString("127.0.0.1"),to=near(t["host"].toString(),t["to"].toInt());
    const auto from=bind=="127.0.0.1"?tr("Port %1").arg(QString::number(t["port"].toInt())):near(bind,t["port"].toInt());
    if (t["kind"]=="dynamic") return tr("SOCKS proxy: %1 here").arg(from);
    return t["kind"]=="remote"?tr("%1 there  →  %2 here").arg(from,to):tr("%1 here  →  %2 there").arg(from,to);
}
std::optional<SshHost> typed(QString text,QString *why,const QString &path) {
    const auto no=[&](const QString &reason)->std::optional<SshHost>{if (why) *why=reason;return {};};
    text=text.trimmed();
    if (why) why->clear();
    SshHost h;
    if (text.startsWith("ssh://",Qt::CaseInsensitive)) {
        const QUrl url(text);
        if (!url.isValid() || url.host().isEmpty()) return no(tr("Check this address."));
        h=resolve(url.host(),path);
        if (!url.userName().isEmpty()) h.user=url.userName();
        if (url.port()>0) h.port=url.port();
        h.source=SshHost::Source::Typed;h.id.clear();h.name.clear();
        return h.valid(why)?std::optional(h):std::nullopt;
    }
    if (text.compare("ssh",Qt::CaseInsensitive) && !text.startsWith("ssh ",Qt::CaseInsensitive)) {
        // A bare address counts only when it says who.
        static const QRegularExpression form(R"(\A[^\s@/:]+@[^\s@/]+\z)");
        if (!form.match(text).hasMatch()) return {};
        text="ssh "+text;
    }
    auto list=words(text).mid(1);
    QString place,user;
    int port=0;
    QStringList keys,command,jumps;
    QJsonArray tunnels;
    bool agent=false,noAgent=false,x11=false,noX11=false,compress=false,plain=false;
    while (!list.isEmpty()) {
        auto word=list.takeFirst();
        // Options may also follow the computer, up to the command.
        if (!command.isEmpty() || (!place.isEmpty() && (plain || !word.startsWith('-')))) {command.append(word);continue;}
        if (word=="--") {plain=true;continue;}
        if (!word.startsWith('-') || word.size()<2) {place=word;continue;}
        // Several letters can share one dash. The last may take a value.
        for (int i=1;i<word.size();++i) {
            const auto c=word[i];
            if (QString("ACXYxNTfqtvn46ag").contains(c)) {
                if (c=='A' || c=='a') {agent=c=='A';noAgent=!agent;}
                if (c=='X' || c=='Y' || c=='x') {x11=c!='x';noX11=!x11;}
                compress|=c=='C';continue;
            }
            if (!QString("pliJLRDoFeEbcmSWwIOBQ").contains(c)) return no(tr("The option -%1 is not known.").arg(c));
            const auto value=i+1<word.size()?word.mid(i+1):list.isEmpty()?QString():list.takeFirst();
            if (value.isEmpty()) return no(tr("The option -%1 needs a value.").arg(c));
            if (c=='p') {port=value.toInt();if (port<1 || port>65535) return no(tr("Enter a port from 1 to 65535."));}
            else if (c=='l') user=value;
            else if (c=='i') keys.append(expand(value));
            else if (c=='J') jumps.append(value);
            else if (c=='L' || c=='R' || c=='D') {
                const auto t=tunnel(c=='L'?"local":c=='R'?"remote":"dynamic",value);
                if (!t) return no(tr("Check the tunnel %1.").arg(value));
                tunnels.append(*t);
            } else return no(tr("The option -%1 is not supported here. Save a connection to change its settings.").arg(c));
            break;
        }
    }
    if (place.isEmpty()) return no(tr("Enter who and where, such as ssh me@example.org."));
    QString name;int at=0;
    if (place.startsWith("ssh://",Qt::CaseInsensitive)) {
        const QUrl url(place);
        if (!url.isValid() || url.host().isEmpty()) return no(tr("Check this address."));
        name=url.host();at=qMax(0,url.port());
        if (!url.userName().isEmpty()) user=url.userName();
    } else if (!split(place,user,name,at)) return no(tr("Check this address."));
    h=resolve(name,path);
    h.source=SshHost::Source::Typed;h.id.clear();h.name.clear();
    if (!user.isEmpty()) h.user=user;
    if (port || at) h.port=port?port:at;
    if (!keys.isEmpty()) h.keys=keys;
    if (!jumps.isEmpty()) h.jumps=jumps.join(',');
    if (!command.isEmpty()) h.command=command.join(' ');
    for (const auto &t:tunnels) h.tunnels.append(t);
    h.forwardAgent=(h.forwardAgent || agent) && !noAgent;h.x11=(h.x11 || x11) && !noX11;h.compress|=compress;
    return h.valid(why)?std::optional(h):std::nullopt;
}
QString configBlock(const SshHost &h) {
    auto name=h.title().toLower();
    name.replace(QRegularExpression("[^a-z0-9._-]+"),"-");
    // Each way has a key of its own, so each has a name of its own.
    auto text="Host "+name+"\n    HostName "+(h.device.isEmpty()?h.host:"fluxdesk-"+Launch::savedId(h.device)+(h.own?"-shell":""))+"\n    User "+h.user+"\n";
    if (h.port!=22) text+="    Port "+QString::number(h.port)+"\n";
    for (const auto &key:h.keys) text+="    IdentityFile \""+shown(key)+"\"\n";
    if (!h.jumps.isEmpty()) text+="    ProxyJump "+h.jumps+"\n";
    if (!h.device.isEmpty()) {
        const auto app=QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        text+="    ProxyCommand \""+app+"\" --ssh-proxy "+Launch::savedId(h.device)+(h.own?" shell":"")+"\n";
    }
    return text;
}
int proxy(int argc,char **argv) {
    Relays::apply();
    QCoreApplication app(argc,argv);
    const auto fail=[](const QString &why){std::fprintf(stderr,"%s\n",qPrintable(why));return 1;};
    QString why;
    if (denied(&why)) return fail(why);
    for (const auto &d:Saved::devices(false)) {
        if (d.key.isEmpty() || Launch::savedId(d.key)!=app.arguments().value(2)) continue;
        // Without a word for it, to the SSH server as ever, if there is one.
        const bool own=app.arguments().value(3)=="shell" || (d.terminal && !d.sshServer);
        const auto door=doorTo(d.key,own,&why);
        if (door.isEmpty()) return fail(why);
        const auto data=QJsonDocument(door).toJson(QJsonDocument::Compact);
        return fx_door_pipe(reinterpret_cast<const uint8_t *>(data.constData()),size_t(data.size()));
    }
    return fail(tr("No saved computer has this ID."));
}
// Its look depends on its name, which changes after it was made.
void mainButton(QPushButton *b) {
    b->setObjectName("primary");
    b->style()->unpolish(b);b->style()->polish(b);
}
QString createKey(QWidget *parent,QString *publicLine) {
    QDialog d(parent);d.setWindowTitle(tr("Create a key"));d.setMinimumWidth(460);
    auto *v=new QVBoxLayout(&d);v->setContentsMargins(22,22,22,22);v->setSpacing(12);
    auto *title=new QLabel(tr("Create a key"));title->setObjectName("heading");v->addWidget(title);
    auto *text=new QLabel(tr("A key signs you in without a password. The private half stays on this computer. Only the public half goes to servers."));
    text->setObjectName("note");text->setWordWrap(true);v->addWidget(text);
    auto *form=new QFormLayout;v->addLayout(form);
    auto next=QDir::homePath()+"/.ssh/id_ed25519";
    for (int n=2;QFile::exists(next) || QFile::exists(next+".pub");++n) next=QDir::homePath()+"/.ssh/id_ed25519_"+QString::number(n);
    auto *file=new QLineEdit(shown(next)),*phrase=new QLineEdit,*again=new QLineEdit,*comment=new QLineEdit(userName()+"@"+QHostInfo::localHostName());
    phrase->setEchoMode(QLineEdit::Password);again->setEchoMode(QLineEdit::Password);
    phrase->setPlaceholderText(tr("Recommended"));
    form->addRow(tr("File"),file);form->addRow(tr("Passphrase"),phrase);form->addRow(tr("Repeat it"),again);form->addRow(tr("Comment"),comment);
    auto *error=new QLabel;error->setObjectName("error");error->setWordWrap(true);error->setTextFormat(Qt::PlainText);v->addWidget(error);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);buttons->button(QDialogButtonBox::Ok)->setText(tr("Create"));mainButton(buttons->button(QDialogButtonBox::Ok));
    v->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    QString made;
    QObject::connect(buttons,&QDialogButtonBox::accepted,&d,[&]{
        if (file->text().trimmed().isEmpty()) return error->setText(tr("Enter where to keep the key."));
        if (phrase->text()!=again->text()) return error->setText(tr("The two passphrases differ."));
        const auto path=expand(file->text());
        const auto reply=SshSession::createKey(path,phrase->text(),comment->text());
        if (reply.contains("error")) return error->setText(reply["error"].toString());
        made=path;
        if (publicLine) *publicLine=reply["public"].toString();
        d.accept();
    });
    return d.exec()==QDialog::Accepted?made:QString();
}
// So that words() reads the same list again.
static QString quoted(const QStringList &list) {
    QStringList all;
    for (auto one:list) {
        static const QRegularExpression simple(R"(\A[A-Za-z0-9_=.,:/@%+-]+\z)");
        if (!simple.match(one).hasMatch()) one="\""+one.replace('\\',"\\\\").replace('"',"\\\"")+"\"";
        all.append(one);
    }
    return all.join(' ');
}
QString plainTip(const QString &text) {return text.isEmpty()?QString():"<span>"+text.toHtmlEscaped()+"</span>";}
void warn(QWidget *parent,const QString &title,const QString &text) {
    auto *box=new QMessageBox(QMessageBox::Warning,title,text,QMessageBox::Ok,parent);
    box->setAttribute(Qt::WA_DeleteOnClose);box->setTextFormat(Qt::PlainText);
    box->open();
}
bool edit(QWidget *parent,SshHost &h) {
    const bool through=!h.device.isEmpty(),fresh=h.id.isEmpty() || h.source!=SshHost::Source::Saved;
    QDialog d(parent);d.setObjectName("sshEdit");d.setWindowTitle(through?h.name:fresh?tr("New SSH connection"):tr("Edit SSH connection"));d.setMinimumWidth(520);
    auto *v=new QVBoxLayout(&d);v->setContentsMargins(22,22,22,22);v->setSpacing(12);
    auto *title=new QLabel(d.windowTitle());title->setObjectName("heading");title->setTextFormat(Qt::PlainText);v->addWidget(title);
    if (!h.ignored.isEmpty()) {
        auto *left=new QLabel(tr("FluxDesk does not use these settings from your OpenSSH configuration: %1.").arg(h.ignored.join(", "))+
            (h.ignored.contains("ProxyCommand")?" "+tr("Enter the computers on the way under Through instead."):QString()));
        left->setObjectName("warning");left->setTextFormat(Qt::PlainText);left->setWordWrap(true);v->addWidget(left);
    }
    auto *form=new QFormLayout;v->addLayout(form);
    const auto line=[&](const QString &label,const QString &text,const QString &hint={},QFormLayout *to=nullptr) {
        auto *e=new QLineEdit(text);e->setPlaceholderText(hint);e->setMaxLength(1024);e->setAccessibleName(label);(to?to:form)->addRow(label,e);return e;
    };
    auto *name=line(tr("Name"),h.name,tr("Optional"));
    auto *host=line(tr("Computer"),through?QString():h.host,tr("server.example.org or 192.168.1.20"));
    auto *port=new QSpinBox;port->setRange(1,65535);port->setValue(h.port);port->setButtonSymbols(QAbstractSpinBox::NoButtons);port->setAccessibleName(tr("Port"));form->addRow(tr("Port"),port);
    if (through) {
        form->setRowVisible(name,false);form->setRowVisible(host,false);form->setRowVisible(port,false);
    }
    auto *user=line(tr("Account"),h.user,tr("Your user name there"));
    auto *row=new QHBoxLayout;row->setSpacing(8);
    auto *keys=new QLineEdit(QStringList(h.keys.size()?h.keys:QStringList()).replaceInStrings(QRegularExpression("\\A"+QRegularExpression::escape(QDir::homePath()+"/")),"~/").join(", "));
    keys->setPlaceholderText(tr("Usual keys and the key agent"));keys->setAccessibleName(tr("Key files"));
    auto *browse=new QPushButton(tr("Choose…")),*create=new QPushButton(tr("New key…"));
    browse->setAutoDefault(false);create->setAutoDefault(false);
    row->addWidget(keys,1);row->addWidget(browse);row->addWidget(create);form->addRow(tr("Key files"),row);
    QObject::connect(browse,&QPushButton::clicked,&d,[&]{
        const auto files=QFileDialog::getOpenFileNames(&d,tr("Choose private keys"),QDir::homePath()+"/.ssh",{},nullptr,QFileDialog::DontUseNativeDialog);
        QStringList list;
        for (const auto &f:files) list.append(shown(f));
        if (!list.isEmpty()) keys->setText(list.join(", "));
    });
    QObject::connect(create,&QPushButton::clicked,&d,[&]{if (const auto path=createKey(&d);!path.isEmpty()) keys->setText(shown(path));});
    auto *more=new QPushButton(tr("More settings"));more->setObjectName("link");more->setCheckable(true);more->setAutoDefault(false);v->addWidget(more,0,Qt::AlignLeft);
    auto *extra=new QWidget;auto *rest=new QFormLayout(extra);rest->setContentsMargins(0,0,0,0);v->addWidget(extra);
    auto *group=line(tr("Group"),h.group,tr("Optional"),rest);
    auto *jumps=line(tr("Through"),h.jumps,tr("me@gateway.example.org, next:2222"),rest);
    auto *command=line(tr("Command"),h.command,tr("Runs instead of a shell"),rest);
    auto *environment=line(tr("Variables"),quoted(h.environment),tr("NAME=value OTHER=value"),rest);
    auto *tunnels=new QPlainTextEdit;tunnels->setAccessibleName(tr("Tunnels"));tunnels->setMaximumHeight(74);tunnels->setTabChangesFocus(true);
    tunnels->setPlaceholderText(tr("L 8080:intranet:80\nR 9000:127.0.0.1:3000\nD 1080"));
    QStringList text;
    for (const auto &value:h.tunnels) {
        const auto t=value.toObject();
        const auto bind=t["bind"].toString()=="127.0.0.1"?QString():(t["bind"].toString().contains(':')?"["+t["bind"].toString()+"]":t["bind"].toString())+":";
        const auto kind=t["kind"].toString();
        text.append((kind=="local"?"L ":kind=="remote"?"R ":"D ")+bind+QString::number(t["port"].toInt())+
                    (kind=="dynamic"?QString():":"+(t["host"].toString().contains(':')?"["+t["host"].toString()+"]":t["host"].toString())+":"+QString::number(t["to"].toInt())));
    }
    tunnels->setPlainText(text.join('\n'));rest->addRow(tr("Tunnels"),tunnels);
    auto *grid=new QGridLayout;grid->setHorizontalSpacing(18);rest->addRow(QString(),grid);
    const auto check=[&](const QString &label,bool on,const QString &tip) {
        auto *c=new QCheckBox(label);c->setChecked(on);c->setToolTip(tip);grid->addWidget(c,grid->count()/2,grid->count()%2);return c;
    };
    auto *only=check(tr("Only these key files"),h.onlyKeys,tr("For servers that end the connection after too many keys."));
    auto *agent=check(tr("Use the key agent"),h.agent,tr("ssh-agent, 1Password, Pageant and others."));
    auto *lend=check(tr("Lend my key agent"),h.forwardAgent,tr("Its administrator can then sign in elsewhere as you while you are connected. Only for servers you trust."));
    auto *x11=check(tr("Show X11 windows here"),h.x11,tr("Needs an X server on this computer, such as XQuartz or VcXsrv. The server can then see and control everything on it. Only for servers you trust."));
    auto *compress=check(tr("Compress"),h.compress,tr("Helps on slow connections only."));
    if (through) {rest->setRowVisible(group,false);rest->setRowVisible(jumps,false);}
    const bool special=!h.jumps.isEmpty() || !h.command.isEmpty() || !h.tunnels.isEmpty() || !h.environment.isEmpty() || h.onlyKeys || !h.agent || h.forwardAgent || h.x11 || h.compress;
    extra->setVisible(special);more->setChecked(special);
    QObject::connect(more,&QPushButton::toggled,&d,[&,extra](bool on){extra->setVisible(on);QMetaObject::invokeMethod(&d,&QDialog::adjustSize,Qt::QueuedConnection);});
    auto *error=new QLabel;error->setObjectName("error");error->setWordWrap(true);error->setTextFormat(Qt::PlainText);v->addWidget(error);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Save|QDialogButtonBox::Cancel);v->addWidget(buttons);
    mainButton(buttons->button(QDialogButtonBox::Save));
    // Both parts of the form line up, and each name sits beside its field.
    int wide=0;
    const auto names=[&](auto &&act) {
        for (auto *f:{form,rest}) for (int i=0;i<f->rowCount();++i)
            if (auto *l=f->itemAt(i,QFormLayout::LabelRole);l && l->widget()) act(l->widget());
    };
    names([&](QWidget *l){l->ensurePolished();wide=qMax(wide,l->sizeHint().width());});
    names([&](QWidget *l){l->setMinimumSize(wide,36);});
    for (auto *f:{form,rest}) {f->setHorizontalSpacing(12);f->setVerticalSpacing(8);}
    QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&d,[&]{
        auto n=h;n.ignored.clear();
        if (!through) {
            n.name=name->text().trimmed();n.host=host->text().trimmed();n.port=port->value();n.group=group->text().trimmed();
            // "me@server:2222" fills in the rest.
            if (QString u,where;n.host.contains('@') || (n.host.count(':')==1)) {
                int p=n.port;
                if (split(n.host,u,where,p)) {n.host=where;n.port=p;if (!u.isEmpty()) user->setText(u);}
            }
            n.jumps=jumps->text().remove(' ');
        }
        n.user=user->text().trimmed();n.command=command->text().trimmed();n.environment=words(environment->text());
        n.keys.clear();
        for (const auto &one:keys->text().split(',',Qt::SkipEmptyParts)) if (!one.trimmed().isEmpty()) n.keys.append(expand(one));
        n.onlyKeys=only->isChecked();n.agent=agent->isChecked();n.forwardAgent=lend->isChecked();n.x11=x11->isChecked();n.compress=compress->isChecked();
        n.tunnels={};
        for (const auto &one:tunnels->toPlainText().split('\n',Qt::SkipEmptyParts)) {
            const auto kind=one.trimmed().left(1).toUpper();
            const auto t=tunnel(kind=="L"?"local":kind=="R"?"remote":kind=="D"?"dynamic":QString(),one.trimmed().mid(1));
            if (!t) return error->setText(tr("Check the tunnel \"%1\". Start with L, R or D, as in L 8080:intranet:80.").arg(one.trimmed()));
            n.tunnels.append(*t);
        }
        QString why;
        if (!n.valid(&why)) return error->setText(why);
        for (const auto &file:std::as_const(n.keys)) if (!QFile::exists(file)) return error->setText(tr("There is no key file at %1.").arg(shown(file)));
        if (through) keepDevice(n);
        else {
            if (n.id.isEmpty() || n.source!=SshHost::Source::Saved) n.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
            n.source=SshHost::Source::Saved;
            if (!save(n)) return error->setText(tr("Could not save this connection."));
        }
        h=n;
        d.accept();
    });
    (through?user:host)->setFocus();
    return d.exec()==QDialog::Accepted;
}
}
}
