#include "relays.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include "saveddevices.h"
#include <QFutureWatcher>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxyFactory>
#include <QPointer>
#include <QSettings>
#include <QUrl>
#include <QtConcurrentRun>

extern "C" {
int fx_ways(const uint8_t *relays,size_t relaysSize,const uint8_t *proxy,size_t proxySize);
int fx_bundled();
int fx_relay_try(const uint8_t *relay,size_t relaySize,const uint8_t *proxy,size_t proxySize,const std::atomic<quint8> *cancel,quint32 *trip);
}
namespace flux::Relays {
namespace {
constexpr char where[]="reconnect/ways"; // Beside the other secrets of this person.
constexpr char shared[]="relays/shared"; // Only where an administrator set them for everyone, readable by them.
const uint8_t *bytes(const QByteArray &data) {return reinterpret_cast<const uint8_t *>(data.constData());}
bool plain(const QString &token) {
    return token.size()<=256 && std::all_of(token.begin(),token.end(),[](QChar c){
        return c.unicode()<128 && (c.isLetterOrNumber() || QStringLiteral("-._~+/=").contains(c));
    });
}
QByteArray joined(const QList<Relay> &relays) {
    QByteArrayList lines;
    for (const auto &r:relays) lines.append(r.line());
    return lines.join(',');
}
// Computers on this network answer without it.
bool near(const QString &host) {
    const QHostAddress ip(host);
    if (!ip.isNull()) return ip.isLoopback() || ip.isPrivateUse() || ip.isLinkLocal();
    return !host.contains('.') || host.endsWith(".local",Qt::CaseInsensitive) || host.endsWith(".lan",Qt::CaseInsensitive);
}
QNetworkProxy forQt(const Proxy &p) {
    return {p.kind==Proxy::Socks?QNetworkProxy::Socks5Proxy:QNetworkProxy::HttpProxy,p.host,p.port,p.user,p.password};
}
// Updates, workspaces and everything else that asks a web server. Sessions on
// the same network use sockets, which never go through it.
class Factory final : public QNetworkProxyFactory {
public:
    explicit Factory(const Proxy &p):proxy(forQt(p)) {}
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery &query) override {
        const bool web=query.queryType()==QNetworkProxyQuery::UrlRequest && !near(query.peerHostName());
        return {web?proxy:QNetworkProxy(QNetworkProxy::NoProxy)};
    }
private:
    const QNetworkProxy proxy;
};
Proxy ofSystem() {
    for (const auto &p:QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(QUrl(QStringLiteral("https://relay.iroh.network"))))) {
        const bool socks=p.type()==QNetworkProxy::Socks5Proxy;
        if (!socks && p.type()!=QNetworkProxy::HttpProxy && p.type()!=QNetworkProxy::HttpCachingProxy) continue;
        Proxy found{socks?Proxy::Socks:Proxy::Http,p.hostName(),p.port(),p.user(),p.password()};
        if (found.problem().isEmpty()) return found;
    }
    return {};
}
QJsonObject packed(const Proxy &p) {
    QJsonObject o{{"kind",p.kind==Proxy::System?"system":p.kind==Proxy::Http?"http":p.kind==Proxy::Socks?"socks5":"direct"}};
    if (p.named()) {o.insert("host",p.host);o.insert("port",p.port);o.insert("user",p.user);o.insert("password",p.password);}
    return o;
}
Proxy unpacked(const QJsonObject &o) {
    Proxy p;
    const auto kind=o.value("kind").toString();
    if (kind=="system") p.kind=Proxy::System;
    else if (kind=="http" || kind=="socks5") {
        p={kind=="http"?Proxy::Http:Proxy::Socks,o.value("host").toString(),quint16(qBound(0,o.value("port").toInt(),65535)),
           o.value("user").toString(),o.value("password").toString()};
        // One that is damaged must not become none. The transport refuses it then.
    }
    return p;
}
}
Proxy systemProxy() {return ofSystem();}
QByteArray Relay::line() const {return (token.isEmpty()?url:url+'#'+token).toLatin1();}
QString Relay::name() const {return url.mid(url.indexOf("://")+3);}
std::optional<Relay> Relay::typed(const QString &address,const QString &token,QString *why) {
    const auto fail=[why](const QString &text) {if (why) *why=text;return std::nullopt;};
    auto text=address.trimmed();
    if (text.isEmpty()) return fail(tr("Type the address of the relay, such as relay.example.org."));
    if (!text.contains("://")) text.prepend("https://");
    const QUrl url(text,QUrl::StrictMode);
    if (url.scheme().compare("https",Qt::CaseInsensitive)) return fail(tr("A relay has an address that starts with https://."));
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() ||
        (url.path()!="" && url.path()!="/") || url.port()==0 || text.size()>300)
        return fail(tr("This is not the address of a relay. It has a name and perhaps a port, and nothing after that."));
    Relay relay{"https://"+QString::fromLatin1(url.host(QUrl::FullyEncoded).toLatin1().toLower()),token.trimmed()};
    if (relay.url.contains(':',Qt::CaseInsensitive) && url.host().contains(':')) relay.url="https://["+url.host()+"]";
    if (url.port()>0 && url.port()!=443) relay.url+=':'+QString::number(url.port());
    if (!plain(relay.token)) return fail(tr("The access token has characters that no relay takes. Copy it again."));
    return relay;
}
QByteArray Proxy::line() const {
    if (!named()) return {};
    QUrl url;
    url.setScheme(kind==Socks?"socks5":"http");url.setHost(host);url.setPort(port);
    if (!user.isEmpty()) {url.setUserName(user,QUrl::DecodedMode);url.setPassword(password,QUrl::DecodedMode);}
    return url.toEncoded();
}
QString Proxy::problem() const {
    if (!named()) return {};
    if (host.trimmed().isEmpty()) return tr("Type the address of the proxy.");
    if (!port) return tr("Type the port of the proxy.");
    if (user.toUtf8().size()>255 || password.toUtf8().size()>255) return tr("The user name or password of the proxy is too long.");
    if (kind==Http && user.contains(':')) return tr("The user name of an HTTP proxy cannot contain a colon.");
    if (user.isEmpty() && !password.isEmpty()) return tr("Type the user name for the proxy too.");
    QUrl url;url.setHost(host,QUrl::StrictMode);
    if (url.host().isEmpty() || host.contains('/') || host.contains('@')) return tr("This is not the address of a proxy. Type only its name or IP address.");
    return {};
}
QString Proxy::summary() const {
    return kind==System?tr("As this system"):named() && host.isEmpty()?tr("Can't be read"):kind==Http?"HTTP · "+host:kind==Socks?"SOCKS5 · "+host:tr("No proxy");
}
Settings settings() {
    Settings s;
    auto o=QJsonDocument::fromJson(Saved::kept(where)).object();
    // Whoever has not chosen has what an administrator set for everyone here.
    if (o.isEmpty()) o=QJsonDocument::fromJson(QSettings().value(shared).toByteArray()).object();
    if (const auto list=fromJson(o,nullptr)) s.own=*list;
    s.proxy=unpacked(o.value("proxy").toObject());
    // One that is set but can't be read any more is not the same as none. It stays one without an address.
    if (s.proxy.kind==Proxy::Direct) {
        const auto kept=QSettings().value("relays/proxy").toString();
        s.proxy.kind=kept=="own"?Proxy::Http:kept=="system"?Proxy::System:Proxy::Direct;
    }
    auto source=QSettings().value("relays/source").toString();
    // That someone started without a choice says nothing against the one of an administrator.
    if (source=="unset") source=QSettings(QSettings::defaultFormat(),QSettings::SystemScope,QCoreApplication::organizationName(),QCoreApplication::applicationName())
        .value("relays/source").toString();
    s.source=source=="public"?Source::Public:source=="own" && !s.own.isEmpty()?Source::Own:Source::Unset;
    return s;
}
bool save(const Settings &s) {
    if (s.own.size()>most || (s.source==Source::Own && s.own.isEmpty()) || !s.proxy.problem().isEmpty()) return false;
    auto o=toJson(s.own,true);
    o.insert("proxy",packed(s.proxy));
    const bool nothing=s.own.isEmpty() && s.proxy.kind==Proxy::Direct;
    if (!Saved::keep(where,nothing?QByteArray():QJsonDocument(o).toJson(QJsonDocument::Compact))) return false;
    QSettings prefs;
    prefs.setValue("relays/source",s.source==Source::Own?"own":s.source==Source::Public?"public":"unset");
    prefs.setValue("relays/proxy",s.proxy.kind==Proxy::Direct?"none":s.proxy.kind==Proxy::System?"system":"own");
    if (s.proxy.kind!=Proxy::System) prefs.remove("relays/systemProxy");
    prefs.sync();
    qCInfo(lcNet).noquote()<<"Relays now:"<<(s.source==Source::Own?QString("%1 of this person's own").arg(s.own.size()):QString(s.source==Source::Public?"the public test relays":"not chosen"))
        +", proxy: "+(s.proxy.kind==Proxy::Direct?"none":s.proxy.kind==Proxy::System?"that of the system":s.proxy.kind==Proxy::Http?"HTTP":"SOCKS5")+".";
    apply();
    return prefs.status()==QSettings::NoError;
}
QString summary(const Settings &s) {
    if (s.source==Source::Public) return tr("Public test relays");
    if (s.source==Source::Unset) return bundled()?tr("Of this app"):tr("Not chosen yet");
    return s.own.size()==1?s.own[0].name():tr("%1 of my own").arg(s.own.size());
}
void settle(bool before) {
    QSettings prefs;
    if (prefs.contains("relays/source")) return;
    const bool used=before && prefs.value("publicRelays",true).toBool() && !bundled();
    prefs.setValue("relays/source",used?"public":"unset");
    if (used) qCInfo(lcNet)<<"This computer goes on with the public test relays that earlier versions used by themselves.";
}
// Nothing may go around a proxy that is set, also when it can't be read or used. Nobody answers here.
static const Proxy nowhere{Proxy::Http,"127.0.0.1",9,{},{}};
static std::atomic<int> applied{0};
int changes() {return applied;}
void apply() {
    static const bool usual=QNetworkProxyFactory::usesSystemConfiguration();
    const auto s=settings();
    auto proxy=s.proxy;
    // As it was found last time. lookAtSystem() finds out whether that is still true.
    if (proxy.kind==Proxy::System) proxy=unpacked(QJsonDocument::fromJson(Saved::kept("reconnect/system-proxy")).object());
    const bool lost=proxy.named() && !proxy.problem().isEmpty();
    if (lost) qCWarning(lcNet)<<"The saved proxy can't be read, so no relay is used until it is set again.";
    if (lost) proxy=nowhere;
    const auto relays=s.source==Source::Own?joined(s.own):QByteArray(),line=proxy.line();
    static QByteArray before;
    if (const auto now=relays+char(0)+line;now!=before || !applied) {before=now;++applied;}
    if (const int bad=fx_ways(bytes(relays),size_t(relays.size()),bytes(line),size_t(line.size()))) {
        qCWarning(lcNet).noquote()<<"The saved"<<(bad==1?"relays":"proxy")<<"can't be used, so"<<(bad==1?"the earlier ones stay.":"no relay is used.");
        if (const auto none=nowhere.line();bad==2) fx_ways(bytes(relays),size_t(relays.size()),bytes(none),size_t(none.size()));
    }
    if (s.proxy.named()) QNetworkProxyFactory::setApplicationProxyFactory(new Factory(lost?nowhere:s.proxy));
    else if (QNetworkProxyFactory::usesSystemConfiguration()!=usual) QNetworkProxyFactory::setUseSystemConfiguration(usual);
}
void lookAtSystem(QObject *context,std::function<void()> changed) {
    if (settings().proxy.kind!=Proxy::System || proxyFixed()) return;
    auto *work=new QFutureWatcher<Proxy>(context);
    QObject::connect(work,&QFutureWatcherBase::finished,context,[work,changed=std::move(changed)]{
        work->deleteLater();
        if (settings().proxy.kind!=Proxy::System) return;
        const auto now=QJsonDocument(packed(work->result())).toJson(QJsonDocument::Compact);
        if (now==Saved::kept("reconnect/system-proxy")) return;
        Saved::keep("reconnect/system-proxy",now);
        qCInfo(lcNet)<<"The system"<<(work->result().named()?"has a proxy, and connections to relays use it.":"has no proxy.");
        apply();
        if (changed) changed();
    });
    work->setFuture(QtConcurrent::run(&ofSystem));
}
bool fixed() {return qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL");}
bool proxyFixed() {return !qEnvironmentVariableIsEmpty("FLUXDESK_PROXY");}
bool bundled() {return fx_bundled();}
bool undecided() {
    return !fixed() && !bundled() && qgetenv("FLUXDESK_PUBLIC_RELAYS").isEmpty() && !Link::directOnly() && settings().source==Source::Unset;
}
RelayAccess access(bool internet) {
    if (!internet || Link::directOnly()) return RelayAccess::Disabled;
    if (fixed()) return RelayAccess::Configured;
    if (qgetenv("FLUXDESK_PUBLIC_RELAYS")=="1") return RelayAccess::Automatic;
    const auto source=settings().source;
    if (source==Source::Own) return RelayAccess::Configured;
    return source==Source::Public || bundled()?RelayAccess::Automatic:RelayAccess::Disabled;
}
QByteArray proxyLine() {
    if (proxyFixed()) return qgetenv("FLUXDESK_PROXY");
    const auto proxy=settings().proxy;
    if (proxy.named() && !proxy.problem().isEmpty()) return nowhere.line();
    return proxy.kind==Proxy::System?unpacked(QJsonDocument::fromJson(Saved::kept("reconnect/system-proxy")).object()).line():proxy.line();
}
Carried carried() {
    const auto s=settings();
    return {fixed()?qgetenv("FLUXDESK_RELAY_URL"):s.source==Source::Own?joined(s.own):QByteArray(),proxyLine()};
}
QByteArray Carried::pack() const {
    if (relays.isEmpty() && proxy.isEmpty()) return {};
    return QJsonDocument(QJsonObject{{"relays",QString::fromUtf8(relays)},{"proxy",QString::fromUtf8(proxy)}}).toJson(QJsonDocument::Compact);
}
Carried Carried::unpack(const QByteArray &data) {
    if (data.size()>8192) return {};
    const auto o=QJsonDocument::fromJson(data).object();
    return {o.value("relays").toString().toUtf8(),o.value("proxy").toString().toUtf8()};
}
void Carried::use() const {
    // The transport checks both, and refuses what it can't read.
    if (!relays.isEmpty()) qputenv("FLUXDESK_RELAY_URL",relays);
    if (!proxy.isEmpty()) qputenv("FLUXDESK_PROXY",proxy);
}
QJsonObject toJson(const QList<Relay> &relays,bool tokens) {
    QJsonArray all;
    for (const auto &r:relays) {
        QJsonObject one{{"url",r.url}};
        if (tokens && !r.token.isEmpty()) one.insert("token",r.token);
        all.append(one);
    }
    return {{"format","fluxdesk-relays"},{"version",1},{"relays",all}};
}
std::optional<QList<Relay>> fromJson(const QJsonObject &o,QString *why) {
    const auto fail=[why](const QString &text) {if (why) *why=text;return std::nullopt;};
    if (o.value("format").toString()!="fluxdesk-relays" || !o.value("relays").isArray())
        return fail(tr("This is not a list of relays from %1.").arg(QCoreApplication::applicationName()));
    if (o.value("version").toInt()!=1) return fail(tr("This list comes from a newer version. Update %1 first.").arg(QCoreApplication::applicationName()));
    const auto all=o.value("relays").toArray();
    if (all.size()>most) return fail(tr("The list has more than %1 relays.").arg(most));
    QList<Relay> relays;
    for (const auto &item:all) {
        QString problem;
        const auto one=item.toObject();
        const auto relay=Relay::typed(one.value("url").toString(),one.value("token").toString(),&problem);
        if (!relay) return fail(problem);
        if (std::none_of(relays.begin(),relays.end(),[&](const Relay &r){return r.url==relay->url;})) relays.append(*relay);
    }
    return relays;
}
QJsonObject toFile(const Settings &s,bool secrets) {
    auto proxy=s.proxy;
    if (!secrets) {proxy.user.clear();proxy.password.clear();}
    QJsonObject o{{"use",s.source==Source::Own?"own":s.source==Source::Public?"public":"ask"}};
    if (s.listed) o.insert("list",toJson(s.own,secrets).value("relays"));
    if (s.proxied) o.insert("proxy",proxy.kind==Proxy::Direct?QJsonObject{{"kind","none"}}:packed(proxy));
    return o;
}
std::optional<Settings> fromFile(const QJsonObject &o,QString *why) {
    const auto fail=[why](const QString &text) {if (why) *why=text;return std::nullopt;};
    for (const auto &key:o.keys()) if (key!="use" && key!="list" && key!="proxy") return fail(QString("it has no \"%1\".").arg(key.left(40)));
    Settings s;
    s.listed=o.contains("list");s.proxied=o.contains("proxy");
    const auto use=o.value("use").toString();
    if (use!="own" && use!="public" && use!="ask") return fail("\"use\" takes own, public or ask.");
    s.source=use=="own"?Source::Own:use=="public"?Source::Public:Source::Unset;
    if (const auto list=o.value("list");!list.isUndefined()) {
        QString problem;
        const auto relays=list.isArray()?fromJson({{"format","fluxdesk-relays"},{"version",1},{"relays",list}},&problem):std::nullopt;
        if (!relays) return fail(problem.isEmpty()?QString("\"list\" takes relays with \"url\" and perhaps \"token\"."):problem);
        s.own=*relays;
    }
    if (s.source==Source::Own && s.own.isEmpty()) return fail("\"own\" needs at least one relay in \"list\".");
    if (const auto given=o.value("proxy");!given.isUndefined()) {
        const auto p=given.toObject();
        const auto kind=p.value("kind").toString();
        s.proxy=unpacked(p);
        if (!given.isObject() || (kind!="none" && s.proxy.kind==Proxy::Direct)) return fail("\"proxy\" needs \"kind\": none, system, http or socks5.");
        if (const auto problem=s.proxy.problem();!problem.isEmpty()) return fail(problem);
    }
    return s;
}
Settings completed(Settings s) {
    const auto here=settings();
    if (!s.listed) s.own=here.own;
    if (!s.proxied) s.proxy=here.proxy;
    s.listed=s.proxied=true;
    for (auto &r:s.own) if (r.token.isEmpty()) for (const auto &known:here.own) if (known.url==r.url) r.token=known.token;
    if (s.proxy.named() && s.proxy.user.isEmpty() && s.proxy.kind==here.proxy.kind && s.proxy.host==here.proxy.host && s.proxy.port==here.proxy.port) s.proxy=here.proxy;
    return s;
}
void share(QSettings &everyone,Settings s) {
    const auto before=QJsonDocument::fromJson(everyone.value(shared).toByteArray()).object();
    if (!s.listed) if (const auto list=fromJson(before,nullptr)) s.own=*list;
    if (!s.proxied) s.proxy=unpacked(before.value("proxy").toObject());
    auto o=toJson(s.own,true);
    o.insert("proxy",packed(s.proxy));
    if (s.own.isEmpty() && s.proxy.kind==Proxy::Direct) everyone.remove(shared);
    else everyone.setValue(shared,QJsonDocument(o).toJson(QJsonDocument::Compact));
    if (s.source==Source::Unset) everyone.remove("relays/source");
    else everyone.setValue("relays/source",s.source==Source::Own?"own":"public");
}
QByteArray exported(const QList<Relay> &relays,bool tokens) {return QJsonDocument(toJson(relays,tokens)).toJson();}
std::optional<QList<Relay>> imported(const QByteArray &data,QString *why) {
    // People also paste addresses, one on each line.
    const auto text=QString::fromUtf8(data.left(16385)).trimmed();
    if (data.size()<=16384 && !text.startsWith('{')) {
        QList<Relay> relays;
        for (const auto &line:text.split('\n',Qt::SkipEmptyParts)) {
            const auto part=line.trimmed().split('#');
            const auto relay=part.size()<=2?Relay::typed(part[0],part.value(1),why):std::nullopt;
            if (!relay || relays.size()==most) return fromJson({},why);
            if (std::none_of(relays.begin(),relays.end(),[&](const Relay &r){return r.url==relay->url;})) relays.append(*relay);
        }
        if (!relays.isEmpty()) return relays;
    }
    return fromJson(data.size()>16384?QJsonObject():QJsonDocument::fromJson(data).object(),why);
}
QString Trial::text() const {
    switch (result) {
    case Works: return tr("Works · %1 ms").arg(ms);
    case Silent: return tr("No answer");
    case Token: return tr("Wants another access token");
    case ProxyAbsent: return tr("The proxy does not answer");
    case ProxyLogin: return tr("The proxy wants another user name or password");
    case ProxyDenies: return tr("The proxy does not allow this address");
    case Strange: return tr("Something else answers there, or its certificate is not valid");
    case Canceled: break;
    }
    return {};
}
Trial attempt(const Relay &relay,const QByteArray &proxy,const std::atomic<quint8> &cancel) {
    const auto line=relay.url.isEmpty()?QByteArray():relay.line();
    quint32 ms=0;
    const int answer=fx_relay_try(bytes(line),size_t(line.size()),bytes(proxy),size_t(proxy.size()),&cancel,&ms);
    return {Trial::Result(qBound(-1,answer,int(Trial::Strange))),int(ms)};
}
}
