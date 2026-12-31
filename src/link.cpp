#include "endlock.h"
#include "guard.h"
#include "link.h"
#include "pointershape.h"
#include "language.h"
#include "log.h"
#include "places.h"
#include "printqueue.h"
#include "soundcodec.h"
#include <QCryptographicHash>
#include <QNetworkProxy>
#include <QNetworkInterface>
#include <QScopeGuard>
#include <QSettings>
#include <QSslCipher>
#include <QUrl>
#include <QtEndian>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#include <algorithm>
#include <mutex>
namespace flux {
extern "C" {
Net *fx_open_v3(int host,const uint8_t *ticket,size_t size,int options,uintptr_t owner,
             int (*callback)(uintptr_t,quint32,const uint8_t *,size_t));
Net *fx_open_saved(quint16 port,const uint8_t *seed,const uint8_t *peers,size_t size,int options,
                   uintptr_t owner,int (*callback)(uintptr_t,quint32,const uint8_t *,size_t));
Net *fx_adopt(quint64 guest,uintptr_t owner,int (*callback)(uintptr_t,quint32,const uint8_t *,size_t));
void fx_turn_away(quint64 guest,int full);
void fx_allow(const Net *,const uint8_t *keys,size_t size);
void fx_gate(const flux::Net *net,int open);
int fx_probe(const uint8_t *seed,const uint8_t *peer,size_t size,int options,const std::atomic<quint8> *cancel);
int fx_send_parts(const Net *,quint8 kind,quint8 id,int more,const uint8_t *prefix,size_t prefixLen,
                  const uint8_t *data,size_t len);
void fx_close(Net *,int returning);
void fx_protect(const Net *);
struct Gauge;
struct NetState {
    quint64 rate,waiting,repaired;
    quint32 floorUs,tripUs,queueUs,loss,phase,reserved;
};
const Gauge *fx_gauge(const Net *);
void fx_gauge_read(const Gauge *,NetState *);
void fx_gauge_free(const Gauge *);
void fx_focus(const Gauge *,int display);
void fx_log_sink(void (*sink)(uintptr_t,int,const uint8_t *,size_t));
}
// What the transport says about a session: why a connection could not be made
// or closed, with the cause that QUIC gave. `owner` is the Link the transport's
// thread belongs to, which lives until that thread has ended. Zero for a check
// whether a saved computer is there.
void netNote(uintptr_t owner,int level,const uint8_t *text,size_t size) {
    const auto message=QString::fromUtf8(reinterpret_cast<const char *>(text),qsizetype(size));
    const auto *link=reinterpret_cast<const Link *>(owner);
    const auto who=link ? QString("Session %1 transport:").arg(link->serial,8,16,QChar('0')) : QString("Saved computer check:");
    if (level<=0) qCDebug(lcNet).noquote()<<who<<message;
    else if (level==1) qCInfo(lcNet).noquote()<<who<<message;
    else qCWarning(lcNet).noquote()<<who<<message;
}
namespace {
void hearTransport() {
    static std::once_flag once;
    std::call_once(once,[]{fx_log_sink(&netNote);});
}
// Whether a piece of sound is more than silence or a faint noise.
bool audible(const QByteArray &pcm) {
    const auto *at=reinterpret_cast<const qint16 *>(pcm.constData());
    return std::any_of(at,at+pcm.size()/2,[](qint16 one){return one>300 || one<-300;});
}
// Names of Link::Kind for the log, in the order of that enum.
QString messageName(int kind,int id,qsizetype size) {
    static const char *names[]={"?","Hello","Offer","Video","Ack","Control","Ping","Pong","Cursor","Pcm","Waiting","Ready",
        "Timing","Preferences","Revoke","MicPcm","MicState","Collaboration","Bulk","CameraFrame","ViewerInfo","HostInfo",
        "Screen","Shape","Opus","Able","PenPoint","Hold","Pad","Privacy","Profile","Machine","Users",
        "WebcamFrame","WebcamState","DocumentPart"};
    const auto name=kind>0 && kind<int(std::size(names)) ? QString::fromLatin1(names[kind]) : QString("kind %1").arg(kind);
    return QString("%1 for display %2 with %3 bytes").arg(name).arg(id+1).arg(size);
}
constexpr int maxTool = 32768+16;
constexpr int keptShapes = 64; // Pictures of the pointer that both sides remember.
constexpr quint8 packedWeave=0x80|quint8(Codec::Weave);
// Sent as an ordinary ping once a session is live. Earlier versions echo it
// like any other. A viewer that gets it back as a ping of its own knows that
// both sides speak Weave 2 and can use parity against packet loss.
constexpr QByteArrayView secondGeneration("FXLIVE02",8);
// The start of another such ping. Four bytes with the viewer's abilities
// follow. A host that knows them answers with its own.
constexpr QByteArrayView abilityPing("FXA3",4);
// The same for the upper half of them, right before. Earlier hosts echo it.
constexpr QByteArrayView laterPing("FXA4",4);
// Marks a pointer action that has no position of its own.
constexpr quint8 freeAction=0x40;
// TLS keeps all that is written until the peer reads it. Pictures wait for
// acknowledgements and stay far below this, so only a peer that sends but no
// longer reads gets here.
constexpr qint64 maxUnread=4LL*maxVideoBytes;
// Answers to the peer's pings are dropped above this, like a lost packet.
constexpr qint64 crowdedEchoes=262144;
class NetPipe final : public Pipe {
    const Gauge *gauge;
public:
    explicit NetPipe(const Net *net) : gauge(fx_gauge(net)) {}
    ~NetPipe() override {fx_gauge_free(gauge);}
    Flow flow() const override {
        NetState s{};
        fx_gauge_read(gauge,&s);
        return {qint64(s.rate),qint64(s.waiting)};
    }
    void prefer(int display) override {fx_focus(gauge,display);}
    QString summary() const override {
        NetState s{};
        fx_gauge_read(gauge,&s);
        return QString("Its connection carried up to %1 Mbit/s lately, with a round trip of %2 ms and %3% loss. %4 kB came back without waiting for them to be sent again.")
            .arg(double(s.rate)/125000,0,'f',1).arg(double(s.tripUs)/1000,0,'f',0).arg(double(s.loss)/1000,0,'f',1).arg(double(s.repaired)/1000,0,'f',1);
    }
};
// A local TLS connection has no such numbers. Acknowledgements stand in.
class LocalPipe final : public Pipe {
    Flow flow() const override {return {};}
};
bool permitted(int mask,const QByteArray &data) {
    if (data.size()<2 || data.size()>maxTool) return false;
    const int bit=quint8(data.front());
    return (bit&mask) && !(bit&(bit-1));
}
// Camera marks that stay on objects, and video that carries where they are.
// Earlier versions would show nothing, so only a peer that knows them gets them.
bool guidance(const QByteArray &data) {
    return data.size()>=2 && quint8(data[0])==Camera && QByteArrayView("ADKN").contains(data[1]);
}
qint64 invitationLimit(const Config &cfg) {
    return micros()+qint64(qBound(1,cfg.options.invitationSeconds,600))*1000000;
}
constexpr auto encoding=QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals;
constexpr auto decoding=QByteArray::Base64UrlEncoding|QByteArray::AbortOnBase64DecodingErrors;
template<class T> void put(QByteArray &b,T v) {
    char bytes[sizeof(T)]; qToBigEndian(v,bytes); b.append(bytes,sizeof(T));
}
template<class T> T get(const QByteArray &b,int at=0) { return qFromBigEndian<T>(b.constData()+at); }
QByteArray fingerprint(const QSslCertificate &cert) {
    return cert.digest(QCryptographicHash::Sha256).left(16);
}
QByteArray pem(BIO *bio) {
    char *data = nullptr;
    auto n = BIO_get_mem_data(bio,&data);
    return {data,n};
}
bool onLocalNetwork(QHostAddress ip,QHostAddress adapter={}) {
    for (const auto &net:QNetworkInterface::allInterfaces()) {
        if (!net.flags().testFlag(QNetworkInterface::IsUp) || net.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
        for (const auto &entry:net.addressEntries()) {
            if (entry.ip().protocol()!=QAbstractSocket::IPv4Protocol || entry.prefixLength()<8) continue;
            if (!adapter.isNull() && adapter!=entry.ip()) continue;
            if (ip!=entry.broadcast() && ip.isInSubnet(entry.ip(),entry.prefixLength())) return true;
        }
    }
    return false;
}
// A saved computer's key, with the routes that can lead there without a relay:
// what it told us, and the addresses behind the name that someone typed for
// it. Empty if there is no permitted way to reach it from here.
QByteArray savedRoutes(const QByteArray &peer,RelayAccess relays,const QList<QHostAddress> &places={},quint16 port=0) {
    auto routes=Places::routes(peer.mid(32));
    // A name leads there now, while the list is as old as the saved access.
    QByteArray first;
    for (const auto &ip:places) if (Places::reach(ip)!=Places::Reach::No) Places::add(first,Places::route(ip,port?port:resumePort(peer.left(32))));
    Places::add(first,routes);
    return relays==RelayAccess::Disabled && first.isEmpty()?QByteArray():peer.left(32)+first;
}
bool validPeer(const QByteArray &peer) {
    return peer.size()>=32 && peer.size()<=56 && (peer.size()-32)%Places::toldSize==0;
}
}
bool Invite::valid() const {
    if (!internet.isEmpty()) {
        if (internet.size()<49 || internet.size()>73 || (internet.size()-49)%6 ||
            key.size()!=16 || !internet.startsWith(key)) return false;
        for (int i=49;i<internet.size();i+=6) {
            if (!QHostAddress(get<quint32>(internet,i)).isPrivateUse() || get<quint16>(internet,i+4)<1024) return false;
        }
        const auto relay=quint8(internet[48]);
        return relay<=3 || (relay>=128 && relay<136) || (relay==255 && internet.size()>49);
    }
    // Earlier versions only open links to IPv4. Tailscale can be without it.
    const bool known=address.protocol()==QAbstractSocket::IPv4Protocol || (address.protocol()==QAbstractSocket::IPv6Protocol && Places::direct(address));
    return known && !address.isNull() && !address.isMulticast() && address!=QHostAddress::AnyIPv4 && port && pin.size()==16 && key.size()==16;
}
QString Invite::text() const {
    if (!internet.isEmpty()) return (internet.size()==49?"flux://internet/":"flux://auto/")+QString::fromLatin1(internet.toBase64(encoding));
    const auto place=address.protocol()==QAbstractSocket::IPv6Protocol?'['+address.toString()+']':address.toString();
    return QStringLiteral("flux://%1:%2/%3").arg(place).arg(port)
        .arg(QString::fromLatin1((pin+key).toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals)));
}
Invite Invite::parse(const QString &text) {
    const auto valueText=text.trimmed();
    const bool automatic=valueText.startsWith("flux://auto/");
    if (automatic || valueText.startsWith("flux://internet/")) {
        if (valueText.size()>110) return {};
        Invite result;
        result.internet=QByteArray::fromBase64(valueText.mid(automatic?12:16).toLatin1(),decoding);
        result.key=result.internet.left(16);
        if (!result.valid() || result.text()!=valueText) return {};
        return result;
    }
    QUrl url(text.trimmed(),QUrl::StrictMode);
    if (!url.isValid() || url.scheme()!="flux" || url.port()<=0 || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment() || url.path().size()!=44) return {};
    auto value = QByteArray::fromBase64(url.path().mid(1).toLatin1(),
                    QByteArray::Base64UrlEncoding|QByteArray::AbortOnBase64DecodingErrors);
    return {QHostAddress(url.host()),quint16(url.port()),value.left(16),value.mid(16)};
}
Link::Link(CaptureFactory f,Microphones::Factory factory,InputSink sink)
    : source(f),inputSink(std::move(sink)),timer(new QTimer(this)),pointer(new QTimer(this)),audioFactory(std::move(factory)) {
    setProxy(QNetworkProxy::NoProxy);
    connect(timer,&QTimer::timeout,this,&Link::tick);
    controls=std::make_unique<HostControls>();
    controls->anchor->owner=this;
    hearTransport();
    // What the people at either end are told about the session, also from its
    // microphones. The causes are logged where they are found.
    connect(this,&Link::warning,this,[this](const QString &text){
        if (text==tr("Connection restored.")) qCInfo(lcSession).noquote()<<tag()+":"<<text;
        else qCWarning(lcSession).noquote()<<tag()+":"<<text;
    });
}
Link::~Link() { stop(); }
QString Link::tag() const {
    return QString("%1 session %2").arg(hosting?"Host":"Viewer").arg(serial,8,16,QChar('0'));
}
const char *Link::stage() const {
    switch (phase) {
    case Phase::Idle: return "not started";
    case Phase::Rendezvous: return "looking for the other computer";
    case Phase::Listening: return "waiting for a viewer";
    case Phase::Handshake: return "securing the connection";
    case Phase::Auth: return "checking the invitation";
    case Phase::Approval: return "waiting for approval";
    case Phase::Starting: return "starting";
    case Phase::Live: return "live";
    case Phase::Ended: return "ended";
    }
    return "unknown";
}
bool Link::identity() {
    using Key = std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
    using Cert = std::unique_ptr<X509,decltype(&X509_free)>;
    using Buffer = std::unique_ptr<BIO,decltype(&BIO_free)>;
    Key key(EVP_PKEY_Q_keygen(nullptr,nullptr,"EC","prime256v1"),EVP_PKEY_free);
    Cert x(X509_new(),X509_free);
    Buffer c(BIO_new(BIO_s_mem()),BIO_free), k(BIO_new(BIO_s_mem()),BIO_free);
    if (!key || !x || !c || !k) return false;
    X509_set_version(x.get(),2);
    ASN1_INTEGER_set(X509_get_serialNumber(x.get()),1);
    X509_gmtime_adj(X509_getm_notBefore(x.get()),-300);
    X509_gmtime_adj(X509_getm_notAfter(x.get()),86400);
    X509_set_pubkey(x.get(),key.get());
    // A separate name: OpenSSL 4 returns the certificate's own one as const.
    std::unique_ptr<X509_NAME,decltype(&X509_NAME_free)> name(X509_NAME_new(),X509_NAME_free);
    if (!name || !X509_NAME_add_entry_by_txt(name.get(),"CN",MBSTRING_ASC,reinterpret_cast<const unsigned char *>("FluxDesk"),-1,-1,0)
        || !X509_set_subject_name(x.get(),name.get()) || !X509_set_issuer_name(x.get(),name.get())) return false;
    if (!X509_sign(x.get(),key.get(),EVP_sha256()) || !PEM_write_bio_X509(c.get(),x.get())
        || !PEM_write_bio_PrivateKey(k.get(),key.get(),nullptr,nullptr,0,nullptr,nullptr)) return false;
    cert = QSslCertificate(pem(c.get()));
    privateKey = QSslKey(pem(k.get()),QSsl::Ec);
    invite.pin = fingerprint(cert);
    invite.key.resize(16);
    return !cert.isNull() && !privateKey.isNull() && RAND_bytes(reinterpret_cast<uchar *>(invite.key.data()),16)==1;
}
void Link::host(Config config,QHostAddress ip,quint16 port) {
    if (phase!=Phase::Idle) return;
    hosting = true; cfg = std::move(config);
    if (!cfg.supportedDisplays()) return stop(tr("Unsupported display selection. Select fewer or smaller displays."));
    if (!identity()) return stop(tr("Could not create a TLS identity. Check OpenSSL support."));
    if (ip.isNull() || ip==QHostAddress::AnyIPv4 || ip==QHostAddress::Any ||
        (!listen(ip,port) && (!port || !listen(ip,0)))) {
        qCWarning(lcNet).noquote()<<tag()<<"could not listen on"<<ip.toString()+":"<<errorString();
        return stop(tr("This network is unavailable. Refresh the list or choose Automatic."));
    }
    invite.address = ip; invite.port = serverPort();
    phase = Phase::Listening; limit = invitationLimit(cfg);
    timer->start(1000);
    qCInfo(lcSession).noquote()<<tag()<<"waits for a viewer on the local network at"<<QString("%1:%2.").arg(ip.toString()).arg(invite.port);
    emit invitation(invite.text());
}
void Link::join(const QString &text) {
    joinWithOptions(text,RelayAccess::Configured);
}
void Link::joinWithOptions(const QString &text,RelayAccess relays) {
    if (phase!=Phase::Idle) return;
    cfg.relays=relays;
    invite = Invite::parse(text);
    if (!invite.valid()) return stop(tr("Paste a complete FluxDesk invitation."));
    if (!invite.internet.isEmpty()) return openInternet();
    if (Places::reach(invite.address)==Places::Reach::No)
        return stop(Places::tailscale(invite.address)?tr("This link leads to Tailscale, which is not connected on this computer."):
            tr("This local invitation requires the same network. Ask for an Automatic link to connect over the internet."));
    qCInfo(lcSession).noquote()<<tag()<<"connects to"<<QString("%1:%2").arg(invite.address.toString()).arg(invite.port)
                               <<"on the local network.";
    setup();
    socket->connectToHostEncrypted(invite.address.toString(),invite.port);
}
void Link::hostInternet(Config config) {
    if (phase!=Phase::Idle) return;
    hosting=true;cfg=std::move(config);
    if (!cfg.supportedDisplays()) return stop(tr("Unsupported display selection. Select fewer or smaller displays."));
    invite.internet=QByteArray(49,char(0));
    if (RAND_bytes(reinterpret_cast<uchar *>(invite.internet.data()),16)!=1)
        return stop(tr("Cannot create a secure invitation."));
    invite.key=invite.internet.left(16);
    openInternet();
}
int Link::savedOptions(RelayAccess relays) {
    return relays==RelayAccess::Disabled?5:relays==RelayAccess::Automatic?3:1;
}
void Link::hear() {hearTransport();}
Link::DoorRoute Link::doorRoute(const QByteArray &door,const QByteArray &routes,RelayAccess relays,const QString &place) {
    const auto port=resumePort(door);
    if (door.size()!=32 || routes.size()>24 || routes.size()%6 || !port) return {};
    auto peer=door;
    for (int i=0;i<routes.size();i+=6) {
        // The same addresses as its desktop, at the door's own port.
        char at[2];
        qToBigEndian(port,at);
        peer+=routes.mid(i,4)+QByteArray(at,2);
    }
    if (directOnly()) relays=RelayAccess::Disabled;
    hear();
    const auto typed=Places::typed(place);
    return {savedRoutes(peer,relays,typed?Places::found(typed->host):QList<QHostAddress>(),port),savedOptions(relays)};
}
bool Link::directOnly() {
#ifdef Q_OS_WIN
    static const bool required=[]{
        QSettings policy("HKEY_LOCAL_MACHINE\\SOFTWARE\\Policies\\FluxDesk",QSettings::Registry64Format);
        if (!policy.contains("DirectOnly")) return false;
        bool valid=false;
        int value=policy.value("DirectOnly").toInt(&valid);
        return !valid || value!=0;
    }();
    return required;
#else
    return false;
#endif
}
void Link::allowPairing(HostIdentity identity) {
    if (phase==Phase::Idle) hostIdentity=std::move(identity);
}
void Link::offerPairing(ViewerProof proof) {
    if (phase==Phase::Idle) viewerProof=std::move(proof);
}
void Link::openSaved(quint16 listenPort,QByteArray seed,QByteArray peers,RelayAccess relays,QList<QHostAddress> places,bool open) {
    if (phase!=Phase::Idle) return;
    hosting=listenPort!=0;
    saved=true;hall=hosting && open;
    if (seed.size()!=32 || (!hosting && peers.isEmpty())) return stop(tr("Pair these computers again with a new invitation."));
    cfg.relays=directOnly()?RelayAccess::Disabled:relays;
    if (!hosting) {
        if (!validPeer(peers)) return stop(tr("Invalid saved computer."));
        peers=savedRoutes(peers,cfg.relays,places);
        if (peers.isEmpty()) return stop(tr("Join the same network or ask for a new invitation."));
    }
    // This fixed framing field has no authority on the paired protocol.
    // Both keys must be authenticated in QUIC before Hello is accepted.
    invite.key=QByteArray(16,0);
    if (!hosting) ownKey=publicKeyOf(seed);
    phase=hosting?Phase::Listening:Phase::Rendezvous;
    limit=hosting?0:micros()+42000000;
    if (!hosting) timer->start(1000);
    if (hosting) qCDebug(lcSession).noquote()<<tag()<<"waits for"<<peers.size()/32<<"saved device(s) on port"<<listenPort;
    else qCInfo(lcSession).noquote()<<tag()<<"connects to saved computer"<<Log::fingerprint(peers.left(32))
                                    <<QString("with %1 local route(s), relays %2.").arg((peers.size()-32)/Places::routeSize)
                                       .arg(cfg.relays==RelayAccess::Disabled?"off":"allowed");
    net=fx_open_saved(listenPort,reinterpret_cast<const uint8_t *>(seed.constData()),
                      reinterpret_cast<const uint8_t *>(peers.constData()),size_t(peers.size()),savedOptions(cfg.relays)|(hall?8:0),
                      reinterpret_cast<uintptr_t>(this),&Link::postInternet);
    OPENSSL_cleanse(seed.data(),size_t(seed.size()));
    lanes=net!=nullptr;
    if (!net) stop(tr("Could not open the saved device connection."));
}
void Link::admitVisitors(bool on) {
    if (hall && net) fx_gate(net,on);
}
void Link::adoptSaved(quint64 visitor,QByteArray peer) {
    if (phase!=Phase::Idle || peer.size()!=32) return turnAway(visitor);
    hosting=saved=true;
    // The transport checked who it is. The rest is like any visit of a saved
    // device: this side looks at its access once more and accepts it.
    invite.key=QByteArray(16,0);authenticatedPeer=std::move(peer);
    phase=Phase::Listening;limit=micros()+30000000;
    timer->start(1000);
    net=fx_adopt(visitor,reinterpret_cast<uintptr_t>(this),&Link::postInternet);
    lanes=net!=nullptr;
    if (!net) stop(tr("The other device disconnected."));
}
void Link::allowSaved(const QByteArray &peers) {
    if (saved && hosting && net && phase==Phase::Listening && peers.size()%32==0)
        fx_allow(net,reinterpret_cast<const uint8_t *>(peers.constData()),size_t(peers.size()));
}
Link::Answer Link::askSaved(QByteArray seed,const QByteArray &peer,RelayAccess relays,const std::atomic<quint8> &cancel,const QString &place) {
    if (directOnly()) relays=RelayAccess::Disabled;
    hearTransport();
    const auto typed=Places::typed(place); // It can have a port and brackets.
    // Its key leads there over a relay as well, so a name that takes long holds nothing up.
    const bool ways=relays!=RelayAccess::Disabled || peer.size()>32;
    const auto places=typed?Places::find(typed->host,ways?700:-1):QList<QHostAddress>();
    const auto routes=seed.size()==32 && validPeer(peer)?savedRoutes(peer,relays,places):QByteArray();
    // Same routes and relays as a connection. A computer that can only be
    // reached on another network is never looked for through a server.
    const int answer=routes.isEmpty()?0:fx_probe(reinterpret_cast<const uint8_t *>(seed.constData()),
        reinterpret_cast<const uint8_t *>(routes.constData()),size_t(routes.size()),savedOptions(relays),&cancel);
    OPENSSL_cleanse(seed.data(),size_t(seed.size()));
    return answer==1?Answer::Ready:answer==2?Answer::Revoked:Answer::None;
}
void Link::openInternet() {
    phase=Phase::Rendezvous;limit=micros()+42000000;
    timer->start(1000);
    const auto routes=invite.internet.left(49)+(hosting?QByteArray():Places::routes(invite.internet.mid(49)));
    // Apply local restrictions before binding. A local invitation should
    // never contact a server, even on a device with a private relay list.
    const bool local=directOnly() || cfg.relays==RelayAccess::Disabled || (!hosting && invite.localOnly());
    if (local && ((hosting && !cfg.automaticNetwork) || (!hosting && routes.size()==49) ||
                  qgetenv("FLUXDESK_RELAY_ONLY")=="1")) {
        if (!hosting && invite.localOnly())
            return stop(tr("This link only works on the same network. Join that network or ask for a new Automatic link."));
        if (directOnly()) return stop(tr("Your administrator only allows connections on the same network."));
        return stop(tr("Internet connections are off. Turn them on in Settings or join the same network."));
    }
    const bool allowPublic=cfg.relays==RelayAccess::Automatic || qgetenv("FLUXDESK_PUBLIC_RELAYS")=="1";
    const int options=int(cfg.automaticNetwork) | (local?4:allowPublic?2:0) | (hosting && cfg.guests>0?8:0);
    const QString relayText=local?"off":allowPublic?"public or bundled":qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL")?"configured":"none";
    qCInfo(lcSession).noquote()<<tag()<<(hosting?"prepares an internet invitation":"connects over the internet")
        <<QString("with %1 local route(s), relays %2.").arg((routes.size()-49)/Places::routeSize).arg(relayText);
    net=fx_open_v3(int(hosting),reinterpret_cast<const uint8_t *>(routes.constData()),size_t(routes.size()),options,
                reinterpret_cast<uintptr_t>(this),&Link::postInternet);
    lanes=net!=nullptr;
    if (!net) stop(tr("Could not start the connection. Check your network and try again."));
}
void Link::adopt(Config config,QString invitation,quint64 guest) {
    if (phase!=Phase::Idle) return turnAway(guest);
    hosting=true;cfg=std::move(config);cfg.guests=0;
    invite=Invite::parse(invitation);
    if (invite.internet.isEmpty() || !cfg.supportedDisplays()) {
        turnAway(guest);
        return stop(tr("Could not admit another viewer."));
    }
    // The viewer is already connected and has shown the invitation's key.
    phase=Phase::Listening;limit=invitationLimit(cfg);
    timer->start(1000);
    qCInfo(lcSession).noquote()<<tag()<<"admits another viewer who came with the same invitation.";
    net=fx_adopt(guest,reinterpret_cast<uintptr_t>(this),&Link::postInternet);
    lanes=net!=nullptr;
    if (!net) stop(tr("The other viewer left before the session started."));
}
void Link::turnAway(quint64 guest,bool full) {fx_turn_away(guest,int(full));}
int Link::postInternet(uintptr_t user,quint32 type,const uint8_t *ptr,size_t size) {
    auto *link=reinterpret_cast<Link *>(user);
    // Include a fixed charge so a flood of tiny messages is also bounded.
    const qsizetype cost=qsizetype(size)+65536;
    if (type!=5 && link->queued.fetch_add(cost)+cost>96*1024*1024) {
        link->queued.fetch_sub(cost);
        return 0;
    }
    QByteArray bytes(reinterpret_cast<const char *>(ptr),qsizetype(size));
    return QMetaObject::invokeMethod(link,[link,type,bytes=std::move(bytes),cost]() mutable {
        if (type!=5) link->queued.fetch_sub(cost);
        if (link->net) link->internetEvent(type,std::move(bytes));
    },Qt::QueuedConnection);
}
void Link::internetEvent(quint32 type,QByteArray data) {
    if (type==7 && data.size()==1) {
        how=data[0]==0?Parting::Ended:data[0]==1?Parting::Returning:Parting::Lost;
        routine=how!=Parting::Lost; // The other side closed the session itself.
        return;
    }
    if (type==5) {
        // It is there, but takes nobody else at the moment.
        const bool full=data.startsWith("This session already has as many viewers"),busy=saved && data.startsWith("Someone else joined with this link");
        if (busy) return stop(tr("The other computer cannot take anyone in at the moment. Try again shortly."));
        const bool elsewhere=data.startsWith("That computer only takes connections from certain addresses");
        const bool unreachable=saved && !hosting && phase!=Phase::Live && !full && !elsewhere;
        // The person only learns that the computer can't be reached. The log keeps why.
        if (unreachable) qCWarning(lcNet).noquote()<<tag()<<"transport ended:"<<QString::fromUtf8(data);
        return stop(unreachable ? tr("Can’t reach this computer. Make sure FluxDesk is open and you still have access.") : translated(QString::fromUtf8(data)));
    }
    if (type==8 && hall && data.size()==40) {
        if (phase!=Phase::Listening) return turnAway(qFromBigEndian<quint64>(data.constData()));
        return emit visitorArrived(qFromBigEndian<quint64>(data.constData()),data.mid(8));
    }
    if (type==8 && data.size()==8) {
        const auto guest=qFromBigEndian<quint64>(data.constData());
        if (!hosting || cfg.guests<=0) return turnAway(guest);
        return emit guestArrived(guest,invite.text());
    }
    if (type==6 && saved && hosting && phase==Phase::Listening && data.size()==32) {
        authenticatedPeer=std::move(data);
        return;
    }
    if (type==1 && hosting && phase==Phase::Rendezvous) {
        invite.internet=data;
        if (!invite.valid()) return stop(tr("Invalid internet invitation."));
        if (invite.localOnly()) cfg.relays=RelayAccess::Disabled;
        phase=Phase::Listening;limit=invitationLimit(cfg);
        const int relay=quint8(invite.internet[48]);
        qCInfo(lcSession).noquote()<<tag()<<"has an internet invitation"<<QString("with %1 local route(s) and %2.")
            .arg((invite.internet.size()-49)/6).arg(invite.localOnly()?QString("no relay, so it works on the same network only"):
                                                   QString("relay %1").arg(relay));
        emit invitation(invite.text());return;
    }
    if (type==2 && data.size()==4 &&
        ((hosting && phase==Phase::Listening) || (!hosting && phase==Phase::Rendezvous))) {
        code=QString("%1").arg(get<quint32>(data)%1000000,6,10,QChar('0'));
        qCInfo(lcSession).noquote()<<tag()<<(hosting?"was reached over QUIC and checks the invitation.":"reached the host over QUIC.");
        emit verification(code);
        phase=Phase::Auth;lastRead=micros();
        if (saved) {
            limit=lastRead+15000000;
            if (hosting) timer->start(1000);
        }
        if (!hosting) hello();
        return;
    }
    if (type==4 && data.size()==3) {
        QString routeName=data[0] ? "Direct" : "Via server";
        bool changed=currentRoute!=routeName;
        if (changed) {
            qCInfo(lcNet).noquote()<<tag()<<"route:"<<routeName+QString(", %1 ms round trip.").arg(get<quint16>(data,1));
            currentRoute=routeName;emit route(routeName);
        }
        if (hosting) {
            pathRttUs=get<quint16>(data,1)*1000;
            for(auto &s:senders) if(s) s->path(pathRttUs,changed);
        }
        return;
    }
    if (type==3 && data.size()>=6 && quint8(data[1])<maxDisplays &&
        get<quint32>(data,2)==data.size()-6) {
        auto kind=Kind(quint8(data[0]));int id=quint8(data[1]);
        const auto size=data.size()-6;
        data.remove(0,6);lastRead=micros();
        if (take(kind,id,std::move(data))) return;
        if (phase!=Phase::Ended) qCWarning(lcSession).noquote()<<tag()<<"refused"<<messageName(kind,id,size)<<"while"<<QString::fromLatin1(stage())+".";
    } else qCWarning(lcNet).noquote()<<tag()<<"got transport event"<<type<<"with"<<data.size()<<"bytes while"<<QString::fromLatin1(stage())+".";
    stop(tr("Invalid internet stream."));
}
void Link::incomingConnection(qintptr fd) {
    if (phase!=Phase::Listening) { QTcpSocket unused; unused.setSocketDescriptor(fd); unused.abort(); return; }
    setup();
    if (!socket->setSocketDescriptor(fd)) {
        qCWarning(lcNet).noquote()<<tag()<<"could not take an incoming connection:"<<socket->errorString();
        return fail(tr("Connection failed."));
    }
    const auto peer=socket->peerAddress();
    if (!peer.isLoopback() && !onLocalNetwork(peer,invite.address) && !Places::direct(peer))
        return fail(tr("This viewer is outside the selected local network."));
    if (!Guard::admits(peer)) return fail(tr("Its address may not connect here."));
    qCInfo(lcSession).noquote()<<tag()<<"has a connection from"<<peer.toString()+".";
    socket->setLocalCertificate(cert);
    socket->setPrivateKey(privateKey);
    socket->startServerEncryption();
}
void Link::setup() {
    phase = Phase::Handshake;
    socket = new QSslSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setProtocol(QSsl::TlsV1_3OrLater);
    // A one-use, out-of-band certificate pin replaces public CA validation.
    // Never send the secret before checking the encrypted peer's certificate.
    socket->setPeerVerifyMode(QSslSocket::VerifyNone);
    socket->setReadBufferSize(2*1024*1024);
    connect(socket,&QSslSocket::encrypted,this,&Link::secure);
    connect(socket,&QSslSocket::readyRead,this,&Link::read);
    connect(socket,&QSslSocket::errorOccurred,this,[this](QAbstractSocket::SocketError error){
        how=Parting::Ended;
        // The other side closing the connection is how a session ends.
        routine=error==QAbstractSocket::RemoteHostClosedError;
        if (socket) qCDebug(lcNet).noquote()<<tag()<<"socket error"<<int(error)<<"while"<<QString::fromLatin1(stage())+":"<<socket->errorString();
        if (!socket) return;
        // The host decides about the address before it says anything.
        fail(!hosting && phase==Phase::Handshake && routine ? tr("The other computer turned this connection away. It may only take connections from certain addresses.") : socket->errorString());
    });
    connect(socket,&QSslSocket::disconnected,this,[this]{ how=Parting::Ended;routine=true;fail(tr("The other device disconnected.")); });
    lastRead = micros(); timer->start(1000);
}
void Link::secure() {
    if (phase!=Phase::Handshake) return;
    socket->setSocketOption(QAbstractSocket::LowDelayOption,1);
    phase = Phase::Auth; lastRead = micros();
    qCDebug(lcNet).noquote()<<tag()<<"secured the connection with"<<socket->sessionCipher().name();
    if (!hosting) {
        // Someone else answered at that address, or the invitation is old.
        if (socket->peerCertificate().isNull() || fingerprint(socket->peerCertificate())!=invite.pin) {
            qCWarning(lcSession).noquote()<<tag()<<"refused the host at"<<socket->peerAddress().toString()
                                          <<"because its certificate does not match the invitation.";
            return stop(tr("Host identity mismatch. Request a fresh invitation."));
        }
        hello();
    }
}
void Link::hello() {
    // Older peers ignore the display slot on Hello and answer Waiting(0).
    send(Hello,viewerProof?3:2,"FX02"+invite.key+char(!Decoder::supportsAvc() || !avcDecoder?0:Decoder::supportsAvc444()?1:2));
}
void Link::fail(QString message) {
    // Only the TCP listener can discard a handshake and accept again.
    // QUIC hands us one session. End it so Home can rebind the listener.
    if (!net && hosting && (phase==Phase::Handshake || phase==Phase::Auth)) {
        qCWarning(lcSession).noquote()<<tag()<<"dropped a connection"<<(socket?"from "+socket->peerAddress().toString():QString())
                                      <<"while"<<QString::fromLatin1(stage())+":"<<message<<"It keeps waiting for the viewer.";
        phase = Phase::Listening;
        routine = false;
        if (auto *s = std::exchange(socket,nullptr)) {
            s->disconnect(this); s->abort(); s->deleteLater();
        }
        buffer.clear();
        return;
    }
    stop(message);
}
void Link::stop(QString message) {
    if (phase==Phase::Ended) return;
    // The viewer hangs up once it hears of this. The people here want to know why, too.
    if (hosting && !controls->desktopReason.isEmpty()) {message=std::exchange(controls->desktopReason,{});routine=true;}
    forgetComputer();
    if (hosting && phase==Phase::Live) EndLock::ended(this,cfg.lockAfter && !comingBack && !controls->sidesTurned,!message.isEmpty() && !routine);
    // One line for every session: how far it got or how long it lasted, and
    // why it ended. Ending it here, the other side ending it and the limits
    // it was given are no failure.
    const bool failed=!message.isEmpty() && !routine;
    if (phase==Phase::Live) {
        const auto line=QString("%1 ended after %2 (%3%4): %5").arg(tag(),Log::duration((micros()-startedAt)/1000),
            net?QString("internet"):QString("local network"),currentRoute.isEmpty()?QString():", "+currentRoute.toLower(),
            message.isEmpty()?QString("ended here."):message);
        if (failed) qCWarning(lcSession).noquote()<<line;
        else qCInfo(lcSession).noquote()<<line;
        if (const auto more=pipe?pipe->summary():QString();!more.isEmpty()) qCInfo(lcSession).noquote()<<tag()+":"<<more;
    } else if (phase!=Phase::Idle) {
        const auto line=QString("%1 stopped while %2: %3").arg(tag(),QString::fromLatin1(stage()),
                                                               message.isEmpty()?QString("cancelled here."):message);
        // Saved access listens again after every change, so its listeners come and go.
        if (!message.isEmpty() && !routine) qCWarning(lcSession).noquote()<<line;
        else if (saved && hosting && phase==Phase::Listening) qCDebug(lcSession).noquote()<<line;
        else qCInfo(lcSession).noquote()<<line;
    } else if (!message.isEmpty()) qCWarning(lcSession).noquote()<<tag()<<"could not start:"<<message;
    phase = Phase::Ended; timer->stop(); pointer->stop(); controls->placeTimer.reset(); controls->reachTimer.reset(); close();
    if (cancelScreen) cancelScreen->store(true);
    if (microphones) microphones->stop();
    webcams.reset();
    documentsTold=false;documentBytes=0;
    virtualPads.reset();
    // Nobody there may see what this session leaves open.
    if (cover && covered) cover->lock();
    cover.reset();
    endHostControls(message);
    if (net) fx_close(std::exchange(net,nullptr),int(comingBack));
    freight.clear();
    if (socket) {
        socket->disconnect(this); socket->abort(); socket->deleteLater(); socket = nullptr;
    }
    for (auto &s : senders) if (s) s->stop();
    for (auto &r : receivers) if (r) r->stop();
    if (hosting && cfg.control && !cfg.screens.isEmpty()) inputSink(cfg.screens.first(),{Action::Release});
    dropElevation(ElevationWire::Ended); // After the release, which still goes through its helper.
    audio.reset();
    for (auto &s : senders) s.reset();
    for (auto &r : receivers) r.reset();
    pendingScreen={};
    for (auto &place : places) place.lease.reset();
    leaveDesktop();
    invite = {}; buffer.clear();
    emit finished(message);
}
void Link::leave() {
    comingBack=true;
    stop();
}
void Link::giveUp() {
    if (phase==Phase::Live && stalledAt) lost();
}
void Link::lost() {
    how=Parting::Lost;
    routine=false;
    // If the other side hears this after all, it waits for us too.
    comingBack|=resumeArmed();
    stop(tr("The other device stopped responding."));
}
bool Link::send(Kind kind,int id,QByteArrayView data,const QByteArray &prefix,bool more) {
    if (stalledAt && (kind==Control || kind==PenPoint || kind==Cursor || kind==Pcm || kind==Opus || kind==MicPcm || kind==CameraFrame ||
                      kind==WebcamFrame))
        return false;
    if (net) {
        int result=fx_send_parts(net,kind,quint8(id),int(more),
            reinterpret_cast<const uint8_t *>(prefix.constData()),size_t(prefix.size()),
            reinterpret_cast<const uint8_t *>(data.constData()),size_t(data.size()));
        // Once the transport is gone, it reports why in a moment.
        if (!result && kind!=Pcm && kind!=Opus && kind!=MicPcm && kind!=Cursor && kind!=CameraFrame && kind!=WebcamFrame && kind!=Pad &&
                 !(kind==Control && (!hosting || !(quint8(data[0])&~freeAction)))) { // The viewer's input tries again. See input().
            qCWarning(lcNet).noquote()<<tag()<<"found the transport queue full for"<<messageName(kind,id,prefix.size()+data.size())+".";
            stop(tr("Network queues are full. Lower the stream rate and reconnect."));
        }
        return result>0;
    }
    if (!socket || !socket->isEncrypted()) return false;
    if (socket->bytesToWrite()+socket->encryptedBytesToWrite()>maxUnread) {
        qCWarning(lcNet).noquote()<<tag()<<"has"<<Log::size(socket->bytesToWrite()+socket->encryptedBytesToWrite())
                                  <<"waiting that the other device does not read.";
        fail(tr("The other device stopped reading."));
        return false;
    }
    QByteArray header; header.reserve(6+prefix.size());
    header.append(char(kind)); header.append(char(id)); put(header,quint32(prefix.size()+data.size()));
    header.append(prefix);
    if (socket->write(header)<0 || (socket && !data.isEmpty() && socket->write(data.data(),data.size())<0)) {
        if (socket) qCWarning(lcNet).noquote()<<tag()<<"could not write"<<messageName(kind,id,prefix.size()+data.size())+":"
                                              <<socket->errorString();
        fail(tr("Could not write to the connection."));
        return false;
    }
    return true;
}
void Link::read() {
    if (!socket || !socket->isEncrypted()) return;
    // Large TLS frames can take several seconds to arrive on slow Wi-Fi.
    if (phase==Phase::Live && socket->bytesAvailable()) lastRead=micros();
    if (buffer.isEmpty()) buffer=socket->readAll();
    else buffer.append(socket->readAll());
    while (socket && buffer.size()>=6) {
        auto kind = Kind(quint8(buffer[0]));
        int id = quint8(buffer[1]);
        auto len = get<quint32>(buffer,2);
        const quint32 max = (phase==Phase::Live && !hosting && kind==Video) ? maxVideoBytes :
            (phase==Phase::Live && hasTools && (kind==Collaboration || kind==Bulk || kind==CameraFrame)) ? maxTool :
            (phase==Phase::Live && !hosting && kind==Collaboration && can(ColorProfiles) && profilesAt) ? maxTool :
            (phase==Phase::Live && hosting && kind==Collaboration && can(AdminSignIn)) ? ElevationWire::longest :
            (phase==Phase::Live && microphones && kind==MicPcm) ? 4100 :
            (phase==Phase::Live && webcams && kind==WebcamFrame) ? webcam::most :
            (phase==Phase::Live && documents && (kind==DocumentPart || kind==Bulk)) ? maxTool :
            (phase==Phase::Live && modern && !hosting && kind==Shape) ? maxTool :
            (phase==Phase::Live && !hosting && kind==Pcm ? 65536 : 128);
        if (id>=maxDisplays || len>max) {
            qCWarning(lcSession).noquote()<<tag()<<"refused"<<messageName(kind,id,len)<<QString("over the limit of %1 while %2.").arg(max).arg(QString::fromLatin1(stage()));
            return fail(tr("Invalid message size."));
        }
        if (buffer.size()<6+len) break;
        QByteArray body;
        if (buffer.size()==6+len) {
            // Forward ownership of a complete frame to the decoder.
            body=std::exchange(buffer,QByteArray{});
            body.remove(0,6);
        } else {
            body=buffer.mid(6,len);
            // The rest moves over it, and the end of a password could stay behind.
            if (kind==Collaboration && body.startsWith(ElevationWire::mark)) OPENSSL_cleanse(buffer.data()+6,len);
            buffer.remove(0,6+len);
        }
        lastRead = micros();
        const bool understood=take(kind,id,std::move(body));
        if (!understood) {
            if (phase!=Phase::Ended) qCWarning(lcSession).noquote()<<tag()<<"refused"<<messageName(kind,id,len)<<"while"<<QString::fromLatin1(stage())+".";
            return fail(tr("Invalid or incompatible stream."));
        }
    }
}
// Everything else in the session waits while a message is handled.
bool Link::take(Kind kind,int id,QByteArray b) {
    const auto size=b.size();
    const auto begun=micros();
    const bool understood=handle(kind,id,std::move(b));
    if (const auto took=micros()-begun;took>500000)
        qCWarning(lcSession).noquote()<<tag()<<"needed"<<Log::duration(took/1000)<<"for"<<messageName(kind,id,size)+".";
    return understood;
}
bool Link::handle(Kind kind,int id,QByteArray b) {
    if (phase==Phase::Auth && hosting && kind==Hello && b.size()==21 && b.startsWith("FX02")
        && CRYPTO_memcmp(b.constData()+4,invite.key.constData(),16)==0) {
        if (micros()>=limit) {
            qCWarning(lcSession).noquote()<<tag()<<"refused a viewer whose invitation has expired.";
            return false;
        }
        supportsVideo=b[20]!=0;ordinaryVideo=b[20]==2;
        extendedKeys=id==2 || id==3;
        settleMode();
        phase = Phase::Approval; close(); limit = micros()+60000000;
        if (saved) {
            if (authenticatedPeer.size()!=32) return false;
            qCInfo(lcSession).noquote()<<tag()<<"was reached by saved device"<<Log::fingerprint(authenticatedPeer)
                                       <<(controls->resuming?"to continue a lost visit.":"and checks its access.");
            send(Waiting,0);
            if (controls->resuming) return resumeHello();
            emit returning(authenticatedPeer);
            return true;
        }
        qCInfo(lcSession).noquote()<<tag()<<"has a viewer with the invitation"
                                   <<(socket?"at "+socket->peerAddress().toString():QString("over the internet"))
                                   <<"and waits for approval.";
        if (hostIdentity && !cfg.options.managed && id==3) pairingHost=hostIdentity(invite.localOnly());
        pairedHello=pairingHost.size()==32;
        if (pairedHello) send(Waiting,1,pairingHost);
        else send(Waiting,0);
        if (pairedHello) return true;
        if (net) emit pending(code);
        else if (socket) emit pending(socket->peerAddress().toString());
        return true;
    }
    if (phase==Phase::Auth && !hosting && kind==Waiting) {
        qCInfo(lcSession).noquote()<<tag()<<"waits for the host to approve.";
        phase = Phase::Approval; limit = micros()+65000000;
        pairedHello=viewerProof && id==1 && b.size()==32;
        if (pairedHello) {
            pairingHost=std::move(b);
            viewerIdentity=viewerProof(pairingHost,invite.text().toUtf8());
            if (viewerIdentity.size()>128) return false;
            send(ViewerInfo,0,viewerIdentity);
            if (viewerIdentity.isEmpty()) pairedHello=false;
        }
        if (controls->resuming) proveResume();
        emit waiting(); return true;
    }
    if (phase==Phase::Approval && hosting && pairedHello && kind==ViewerInfo && !id &&
        viewerIdentity.isEmpty() && (b.isEmpty() || (b.size()>=97 && b.size()<=128))) {
        viewerIdentity=std::move(b);
        if (viewerIdentity.isEmpty()) pairedHello=false;
        else emit viewerIdentified(viewerIdentity,invite.text().toUtf8(),invite.localOnly());
        if (net) emit pending(code);
        else if (socket) emit pending(socket->peerAddress().toString());
        return true;
    }
    if (phase==Phase::Approval && !hosting && kind==Offer && b.size()>=8) {
        int n = quint8(b[0]);
        if (n<1 || n>maxDisplays || b.size()!=4+4*n || quint8(b[2])>3) return false;
        cfg.control = b[1]&1; cfg.audio = b[1]&2; cfg.liveControls = b[1]&4;
        cfg.hostMic=b[1]&8;cfg.viewerMic=b[1]&16;
        cfg.unicodeInput=cfg.control && (quint8(b[1])&128);
        // Version 2 viewers advertise support in Hello. The otherwise
        // unused Offer display slot carries the host keyboard capability.
        if (id>=1 && id<=3) cfg.keyboardHost=KeyboardHost(id);
        if (id==5 && cfg.control) {cfg.keyboardHost=KeyboardHost::Windows;cfg.securityKeys=true;}
        cfg.toolsOffered=hasTools=bool(b[1]&32);
        extended=hasTools && (b[1]&64);
        cfg.mode = Mode(quint8(b[2])); cfg.fps = quint8(b[3]);
        if (cfg.fps<1 || cfg.fps>120) return false;
        for (int i=0;i<n;++i) {
            QSize s(get<quint16>(b,4+i*4),get<quint16>(b,6+i*4));
            if (!supported(s)) return false;
            cfg.screens.append({{},QString("Display %1").arg(i+1),{},s});
        }
        if (!cfg.supportedDisplays()) return false;
        // Older hosts ignore the Ready display slot. Without explicit opt-in
        // a new host always sends the original frame format.
        cfg.compactStart=net && cfg.relays!=RelayAccess::Disabled && (saved || !invite.localOnly());
        cfg.compactUpdates=net && cfg.mode==Mode::Weave;
        // Ready 1 supports only the opening frame. Older senders ignore
        // Ready 2 and fall back to ordinary Weave frames.
        if (net) send(Ready,cfg.compactUpdates?2:cfg.compactStart?1:0);
        if (net || socket) begin();
        return true;
    }
    if (phase==Phase::Starting && hosting && net && kind==Ready && b.isEmpty()) {
        if (cfg.options.managed && micros()>=leaseUntil) return false;
        cfg.compactUpdates=id==2 && cfg.mode==Mode::Weave;
        cfg.compactStart=cfg.compactUpdates || (id==1 && cfg.relays!=RelayAccess::Disabled);
        // This round trip starts after human approval. Use it immediately
        // when a relay estimate is stale or no path sample has arrived yet.
        const auto rtt=micros()-offerSentAt;
        if (rtt>0 && rtt<2000000 && (!pathRttUs || rtt<pathRttUs)) pathRttUs=int(rtt);
        begin();return true;
    }
    if (phase==Phase::Approval && hosting && kind==Machine && !id && controls->resuming) return resumeProof(b);
    if (phase!=Phase::Live) return false;
    // A display that is gone may still have been named just before.
    if (kind==Users) {
        if (hosting || !can(DisplayUsers) || b.size()>128) return false;
        if (present(id)) emit displayUser(id,QString::fromUtf8(b));
        return true;
    }
    if (!present(id)) {
        // The last timing, pointer or acknowledgement may cross the
        // end marker on the independent video stream.
        return places[id].leaving &&
            (hosting ? (kind==Ack || kind==Control || kind==PenPoint || kind==Preferences) : (kind==Timing || kind==Cursor));
    }
    if (stalledAt && !resumeAfter) {
        // A queued message alone doesn't establish that the return path is
        // working. An ordered control round trip drains pre-outage input.
        resumeAfter=micros();
        probe(resumeAfter);
        if (phase!=Phase::Live) return true;
    }
    if (kind==HostInfo && !hosting && pairedHello && !id && b.size()>=2 && b.size()<=128) {
        // A saved contact must retain the network scope the viewer joined.
        if (b[0] && (b.mid(2,32)!=pairingHost || b[0]!=(invite.localOnly()?2:1))) return false;
        pairedHello=false;
        emit hostSaved(b);
        return true;
    }
    if (kind==DocumentPart) return !id && documentMessage(std::move(b));
    if (kind==Bulk && !id && b.size()>1 && b[0]==documentMark) return documentMessage(b.mid(1));
    if (kind==Bulk || kind==CameraFrame) {
        if (!extended || !negotiated || id || b.size()<2) return false;
        if (kind==CameraFrame ? b[0]!=Camera : !(b[0]==Files || (b[0]==Clipboard && b[1]==0) ||
                                                  (quint8(b[0])==Usb && b[1]=='U'))) return false;
        return handleTool(b);
    }
    if (kind==Collaboration && b.startsWith(profileMark)) return !id && receiveProfile(b);
    if (kind==Collaboration && b.startsWith(ElevationWire::mark)) {
        const bool good=!id && elevationMessage(b);
        wipe(b); // It may have brought a password.
        return good;
    }
    if (kind==Collaboration) return id==0 && handleTool(b);
    if (kind==MicPcm) return microphones && id==0 && microphones->receive(std::move(b));
    if (kind==MicState) return microphones && id==0 && microphones->control(b);
    if (kind==WebcamFrame) return id==0 && webcamPicture(std::move(b));
    if (kind==WebcamState) return id==0 && webcamMessage(b);
    if (kind==Ping && b==secondGeneration) {
        if (modern) return true;
        qCDebug(lcSession).noquote()<<tag()<<"and the other side both speak Weave 2.";
        modern=true;
        if (net) fx_protect(net);
        if (hosting) {
            for (auto &s:senders) if (s) s->upgrade();
            send(Ping,0,secondGeneration);
        }
        return true;
    }
    if (kind==Ping && hosting && b.size()==8 && b.startsWith(laterPing)) {
        peerLater=get<quint32>(b,4);
        return true;
    }
    if (kind==Ping && hosting && b.size()==8 && b.startsWith(abilityPing)) {
        // Only news gets an answer, which can be long, and news comes rarely.
        // A viewer that keeps changing them is not a viewer.
        const auto stated=Abilities(peerLater)<<32|get<quint32>(b,4);
        const auto now=micros();
        if (statesAbilities && stated==peerAbilities) return true;
        if (now-abilitiesAt>=10000000) {abilitiesAt=now;abilityChanges=0;}
        if (++abilityChanges>20) return false;
        peerAbilities=stated;
        statesAbilities=true;statedAbilities=~abilities();
        stateAbilities();
        for (auto &s:senders) if (s) s->deepen(can(DeepColor),can(StudioHevc),can(FinerWeave),{supportsVideo,can(Vp9Video),can(Av1Video)});
        tellDocuments();
        offerHostControls();
        return true;
    }
    if (kind==Able && !hosting && !id && b.size()>=4) {
        // Later versions may append more.
        peerAbilities=get<quint32>(b);
        if (b.size()>=8) peerAbilities|=Abilities(get<quint32>(b,4))<<32;
        peerStated|=peerAbilities;
        if (b.size()>=9 && b[8]==Recording && hasTools && !negotiated && !toolsRevoked && !std::exchange(mayRecord,true)) emit toolsChanged(Recording);
        qCDebug(lcSession).noquote()<<tag()<<QString("shares abilities 0x%1 with the host.").arg(abilities()&peerAbilities,0,16);
        emit abilitiesChanged(abilities()&peerAbilities);
        tellDocuments();
        askProfiles();
        sendPads();
        viewerControls();
        return true;
    }
    if (kind==Pad && !id) {
        if (!hosting) {
            if (b.size()!=3 || quint8(b[0])>=maxPads) return false;
            emit padRumble(b[0],quint8(b[1]),quint8(b[2]));
            return true;
        }
        int index=0;
        PadSlot now;
        if (!unpackPad(b,index,now.connected,now.state)) return false;
        // Permission can end while a message is on its way.
        if (!can(Gamepads) || stalledAt) return true;
        if (!virtualPads) virtualPads=padFactory([this](int i,quint8 strong,quint8 weak){
            QMetaObject::invokeMethod(this,[this,i,strong,weak]{
                if (phase!=Phase::Live || !virtualPads) return;
                QByteArray motors(3,char(i));motors[1]=char(strong);motors[2]=char(weak);
                send(Pad,0,motors);
            },Qt::QueuedConnection);
        });
        if (!virtualPads) {enableGamepads({});return true;}
        const bool arrived=now.connected!=pads[index].connected;
        pads[index]=now;
        virtualPads->set(index,now.connected,now.state);
        activeAt=micros();
        if (arrived) emit padsChanged(int(std::count_if(pads.begin(),pads.end(),[](const PadSlot &p){return p.connected;})));
        return true;
    }
    if (kind==Privacy && !id) {
        if (!hosting) {
            if (b.size()<2) return false;
            emit privacyChanged(b[0],Uncovered(qMin(quint8(b[1]),quint8(Uncovered::EndedThere))));
            return true;
        }
        if (b.size()!=1 || quint8(b[0])>1) return false;
        if (!can(PrivacyMode)) return true;
        if (!b[0]) uncover(Uncovered::Asked);
        else if (!cover || coverStyle==Cover::Clear) coverDisplays(Cover::Dark);
        activeAt=micros();
        return true;
    }
    if (kind==Ping && b.size()==8) {
        // The viewer confirms support for host-initiated requests only
        // after the original capability exchange. Older hosts echo this ping.
        if (hosting && !id && b=="FXVDS002" && extra==Extra::Available && !hostScreenRequests) {
            hostScreenRequests=true;
            announceScreens();
        } else if (hosting && !id && b=="FXVDS001" && extra==Extra::Off && screenFactory &&
            !cfg.options.managed && cfg.screens.size()<maxDisplays) {
            extra=Extra::Available;
            send(Screen,0,"available");
        } else if (!socket || socket->bytesToWrite()+socket->encryptedBytesToWrite()<crowdedEchoes) send(Pong,0,b);
        return true;
    }
    if (kind==Profile) return !id && hosting && b.size()==1 && quint8(b[0])<=1 && wantProfiles(b[0]);
    if (kind==Screen) return !id && screenMessage(b);
    if (kind==Machine) return !id && machineMessage(b);
    if (kind==Pong && b.size()==8) {
        auto stamp = get<qint64>(b);
        auto entry=std::find(probes.begin(),probes.end(),stamp);
        if (stamp>0 && entry!=probes.end() && stamp<=micros()) {
            *entry=0;
            auto elapsed=micros()-stamp;
            if (stalledAt && resumeAfter && stamp>=resumeAfter) {
                stalledAt=resumeAfter=0;
                for (int i=0;i<cfg.screens.size();++i) if (senders[i]) {
                    if (net) senders[i]->path(int(qMin<qint64>(elapsed,2000000)),true);
                    senders[i]->setFrameRate(rateOf(i));
                }
                if (!hosting) {for (auto &p:pads) p.unsent=p.connected;sendPads();}
                emit warning(tr("Connection restored."));
                emit stalled(false,false);
            }
            emit ping(elapsed/1000.0);
            if (hosting && net && elapsed>0 && elapsed<2000000)
                for(auto &s:senders) if(s) s->path(int(elapsed),false);
        }
        return true;
    }
    if (hosting) {
        if (kind==Preferences && b.size()==2 && quint8(b[0])<=cfg.fps && quint8(b[1])<=1) {
            // A preference confirms the viewer understands optional 0.3 messages.
            bool first=!cfg.liveControls;
            cfg.liveControls=true;
            muted=bool(b[1]);
            rates[id]=quint8(b[0]);
            if (!stalledAt) senders[id]->setFrameRate(rateOf(id));
#if defined(_WIN32) || defined(__linux__)
            if (source==&capture) {
                bool active=std::any_of(rates.begin(),rates.begin()+cfg.screens.size(),[](int hz){return hz>0;});
                if (!active) pointer->stop();
                else if (!pointer->isActive()) pointer->start(12);
            }
#endif
            if (first && revoked) send(Revoke,0);
            return true;
        }
        if (kind==Ack && b.size()==(net?8:4)) {
            auto r=senders[id]->ack(get<quint32>(b),net ? int(get<quint32>(b,4)) : 0);
            if (r.count) {typical=std::max(typical,r.median);slowest=std::max(slowest,r.p95);}
            if (r.count && (net || cfg.liveControls)) {
                QByteArray stats;put(stats,quint32(r.median));put(stats,quint32(r.p95));put(stats,quint16(net?r.mbps:0));
                send(Timing,id,stats);
            }
            return true;
        }
        if ((kind==Control && cfg.control && b.size()==9) || (kind==PenPoint && cfg.control && b.size()==11)) {
            const bool waiting=revoked || stalledAt || extra==Extra::Requested || extra==Extra::Creating || asking() ||
                               elevation.state==ElevationWire::Asking;
            Input event;
            if (kind==PenPoint) {
                event={Action::Pen,get<quint16>(b,1),get<quint16>(b,3)};
                event.pen={quint8(b[0]),get<quint16>(b,5),get<quint16>(b,7),qint8(b[9]),qint8(b[10])};
                if (!can(PenInput) || event.pen.flags>15 || event.pen.rotation>=360 ||
                    qAbs(int(event.pen.tiltX))>90 || qAbs(int(event.pen.tiltY))>90) return false;
                if (cover) cover->pen(event.pen.flags&PenState::Near);
            } else {
                const auto code=quint8(b[0]);
                event={Action(code&~freeAction),get<quint16>(b,1),get<quint16>(b,3),get<qint32>(b,5),bool(code&freeAction)};
                if (event.action>Action::WindowsSecurity && ((event.action!=Action::Pan && event.action!=Action::Locks) || !can(SmartKeys))) return false;
                if (event.free && (!can(FreePointer) || (event.action>Action::Scroll && event.action!=Action::Pan))) return false;
            }
            if (waiting) return true;
            if (event.action==Action::WindowsSecurity) {
                if (!cfg.securityKeys || get<quint64>(b,1)!=0) return false;
                const auto now=micros();
                if (lastSecurityRequest && now-lastSecurityRequest<5000000) return true;
                lastSecurityRequest=now;
            }
            if (event.action==Action::Text && (!cfg.unicodeInput || !textScalar(event.code))) return false;
            if (event.action!=Action::Release && event.action!=Action::Locks) activeAt=micros();
            if (event.action==Action::Move && !event.free) ++motions;
            if (event.action==Action::KeyDown || event.action==Action::Text) typedAt=micros();
            bool press=event.action==Action::Down;
            if (event.action==Action::Pen) {
                const bool touching=event.pen.flags&PenState::Touching;
                press=touching && !std::exchange(controls->penDown,touching);
                if (!touching) controls->penDown=false;
            }
            const bool acts=press || event.action==Action::KeyDown || event.action==Action::Text;
            const auto before=acts?aboutToAct():0;
            inputSink(cfg.screens[id],event);
            if (acts) acted(press,before);
            if (pipe) {
                if (event.action!=Action::Release && event.action!=Action::Locks) {if (pipe->worked.exchange(id)!=id) pipe->prefer(id);pipe->workedAt=micros();}
                if (event.action==Action::KeyDown || event.action==Action::Text) {pipe->typedAt=micros();++pipe->inputs;}
                else if (!event.free && (event.action<=Action::Scroll || event.action==Action::Pen))
                    pipe->pointer=id<<26|(event.x>>3)<<13|event.y>>3;
            }
            return true;
        }
        return false;
    }
    if (cfg.liveControls && cfg.control && kind==Revoke && id==0 && b.isEmpty()) {
        qCInfo(lcSession).noquote()<<tag()<<"lost keyboard and mouse control: the host took it back.";
        revoked=true;forgetComputer();
        emit controlRevoked();
        return true;
    }
    if ((net || cfg.liveControls) && kind==Timing && b.size()==10) {
        const auto median=get<quint32>(b),p95=get<quint32>(b,4);
        if (!median || p95<median || p95>60000000 || get<quint16>(b,8)>500) return false;
        typical=std::max(typical,int(median));slowest=std::max(slowest,int(p95));
        emit timing(id,int(median),int(p95),get<quint16>(b,8));
        return true;
    }
    if (kind==Video && cfg.screens[id].virtualScreen) {
        if (b=="end" || b=="error") {
            const bool many=can(ManyScreens);
            // With one screen the host says when the next can be added.
            if (!many) extra=Extra::Off;
            places[id].leaving=true;
            dropScreen(id);
            send(Screen,0,many ? "closed"+QByteArray(1,char(id)) : QByteArray("closed"));
            if (phase!=Phase::Live) return true;
            announceScreens();
            if (b=="error") emit warning(tr("Virtual screen unavailable. Your original displays are still connected."));
            return true;
        }
        if (places[id].leaving) return true;
    }
    if (kind==Video && b.size()==10 && b.startsWith("FXSIZE")) return resizeView(id,b);
    if (kind==Video && pictureMarker(b)) return repicture(id,b);
    if (kind==Video && b.size()>14 && quint8(b[0])==quint8(Codec::Weave2)) {
        if (!modern) return false;
        Packet p;
        p.codec=Codec::Weave2;p.sequence=get<quint32>(b,1);p.encodeUs=get<quint32>(b,5);
        p.inputs=get<quint32>(b,9);p.whole=b[13]&1;
        if (p.sequence!=received[id]+1 || p.sequence-acknowledged[id]>4096) return false;
        received[id]=p.sequence;
        if (net) receivedAt[id][p.sequence%receivedAt[id].size()]=micros();
        b.remove(0,14);p.data=std::move(b);
        return receivers[id]->push(std::move(p));
    }
    if (kind==Video && b.size()>9) {
        const auto tag=quint8(b[0]);
        const bool packed=tag==packedWeave && modeOf(id)==Mode::Weave &&
                          (cfg.compactUpdates || (cfg.compactStart && !received[id]));
        // H.265 4:4:4 only after this viewer said it can show it. On the
        // Internet it can overtake the host's own answer, so only an answer
        // without it counts against it.
        const bool full=tag==quint8(Codec::HEVC444) && modeOf(id)==Mode::Studio && Decoder::supportsHevc444() && (allowedAbilities&StudioHevc) &&
                        (!peerAbilities || (peerAbilities&StudioHevc) || cfg.mode!=Mode::Studio);
        // The same for VP9 and AV1. They can still be on their way when the
        // host no longer states them, after a change of the mode.
        const auto other=tag==quint8(Codec::VP9)?Vp9Video:tag==quint8(Codec::AV1)?Av1Video:Ability(0);
        const bool agreed=other && ((abilities()|unable)&other) && (!peerAbilities || (peerStated&other));
        if (!packed && tag>quint8(Codec::Weave) && !(tag==quint8(Codec::Deep) && Decoder::supportsDeep()) && !full && !agreed) return false;
        Packet p{packed?Codec::Weave:Codec(tag),get<quint32>(b,1),get<quint32>(b,5),{},packed};
        if (p.sequence!=received[id]+1 || p.sequence-acknowledged[id]>(net?10u:2u)) return false;
        received[id] = p.sequence;
        if (net) receivedAt[id][p.sequence%receivedAt[id].size()]=micros();
        b.remove(0,9); p.data = std::move(b);
        return receivers[id]->push(std::move(p));
    }
    if (kind==Cursor && b.size()==8) {
        // In the picture of the display, or -1 for both. Nothing sends one that is far outside of all displays.
        const QPoint at(get<qint32>(b),get<qint32>(b,4));
        if (qMin(at.x(),at.y())<-65536 || qMax(at.x(),at.y())>65536) return false;
        emit cursor(id,at);
        return true;
    }
    if (kind==Shape && modern && !id) return receiveShape(b);
    if (kind==Hold && b.size()==1 && can(FreePointer)) {emit pointerHeld(b[0]);return true;}
    if (kind==Opus && cfg.audio && modern) {
        if (!soundDecoder) soundDecoder=std::make_unique<SoundDecoder>();
        b=soundDecoder->decode(b);
        if (b.isEmpty()) return true;
        kind=Pcm;
    }
    if (kind==Pcm && cfg.audio && b.size()%4==0) {
        if (!muted && audio) audio->play(b);
        if (!muted && audible(b)) if (const auto now=micros();now-std::exchange(heardAt,now)>3000000) emit soundBegan();
        if (!muted && audioCapture && (negotiated ? !toolsRevoked && (cfg.options.tools&Recording) : mayRecord)
            && !b.isEmpty() && b.size()<=65536 && queuedSound<32) {
            ++queuedSound;emit systemSound(audioCapture,b);
        }
        return true;
    }
    return false;
}
void Link::confirmPairing(QByteArray info) {
    if (hosting && phase==Phase::Live && pairedHello && !viewerIdentity.isEmpty() && info.size()<=128) {
        pairedHello=false;
        send(HostInfo,0,info);
        controls->kept=!info.isEmpty() && info[0]; // Not one that was let in for this time only.
        stateAbilities();tellCards();
    }
}
void Link::acceptSaved(Config config) {
    if (!hosting || !saved || authenticatedPeer.size()!=32 || phase!=Phase::Approval) return;
    if (!config.supportedDisplays() || config.options.managed) return stop(tr("Check the displays and pair again."));
    cfg=std::move(config);
    settleMode();
    approve();
}
// Without video the picture is lossless. Phones decode video, but not with
// all the colors of Studio, so they get Motion.
void Link::settleMode() {
    // One without H.264 may still show Motion as VP9. It says so once the
    // session starts, and until then this is Weave. See Sender::work().
    if (cfg.mode==Mode::Motion) cfg.otherVideo=!supportsVideo;
    if (!supportsVideo && (cfg.mode==Mode::Studio || cfg.mode==Mode::Motion)) cfg.mode=Mode::Weave;
    if (ordinaryVideo && cfg.mode==Mode::Studio) cfg.mode=Mode::Motion;
}
void Link::approveWatching() {
    if (!hosting || saved || phase!=Phase::Approval) return;
    cfg=cfg.watching();
    approve();
}
void Link::approve() {
    if (!hosting || phase!=Phase::Approval) return;
    if (saved && (authenticatedPeer.size()!=32 || !cfg.supportedDisplays())) return;
    if (micros()>=limit || (cfg.options.managed && micros()>=leaseUntil))
        return stop(tr("Approval expired. Create a fresh invitation."));
    QByteArray offer;
    cfg.compactStart=false;
    cfg.compactUpdates=false;
    cfg.liveControls=false;
#if defined(_WIN32) || defined(__APPLE__)
    cfg.unicodeInput=cfg.control;
#else
    cfg.unicodeInput=cfg.control && textSupported();
#endif
    hasTools=bool(cfg.options.tools&(allTools|Usb));
    keepLimits();
    offer.append(char(cfg.screens.size()));
    offer.append(char(int(cfg.control)|(int(cfg.audio)<<1)|4|(int(cfg.hostMic)<<3)|(int(cfg.viewerMic)<<4)|
                      (hasTools?96:0)|(cfg.unicodeInput?128:0)));
    offer.append(char(cfg.mode)); offer.append(char(cfg.fps));
    for (int i=0;i<cfg.screens.size();++i) {
        const auto size=cfg.streamSize(i);
        put(offer,quint16(size.width())); put(offer,quint16(size.height()));
    }
    cfg.securityKeys=false;
#ifdef _WIN32
    constexpr auto platform=KeyboardHost::Windows;
    cfg.securityKeys=extendedKeys && cfg.control && (hostIdentity || saved) && !cfg.options.managed &&
        (cfg.unattended || QSettings().value("allowWindowsSecurity",false).toBool()) && windowsSecurityAvailable();
#elif defined(__APPLE__)
    constexpr auto platform=KeyboardHost::Apple;
#else
    constexpr auto platform=KeyboardHost::X11;
#endif
    offerSentAt=micros();
    send(Offer,cfg.securityKeys?5:extendedKeys?int(platform):0,offer);
    if (net) { phase=Phase::Starting;limit=micros()+15000000;openEarly(); }
    else if (socket) begin();
}
// Opening a capture takes about as long as the viewer needs to answer. One that
// fails now is replaced when the session starts, and that one says why.
void Link::openEarly() {
    if (phase!=Phase::Starting || controls->resuming || cfg.otherVideo) return;
    pipe=std::make_shared<NetPipe>(net);
    for (int i=0;i<cfg.screens.size();++i) {
        Sound sound;
#ifdef __APPLE__
        if (cfg.audio && !i) sound=soundSender();
#endif
        auto *worker=new Sender(cfg,i,std::move(sound),source,pipe);senders[i].reset(worker);
        worker->setObjectName(cfg.displayName(i));
        worker->hold();
        worker->start(QThread::HighestPriority);
    }
}
// What this side may do. Permissions and the platform limit the host's part.
Abilities Link::abilities() const {
    Abilities result=FreePointer|PenInput|ManyScreens|Gamepads|PrivacyMode|DeepColor|DisplayModes|PowerControl|ResumeVisit|
        ArrangeDisplays|SecureShell|OwnShell|SmartKeys|FinerWeave|ScreenWishes|Webcams|PictureChoice|Introduces|InputBlock|PointerPlace|Wakes|Brings|OtherSessions|OutOfReach;
#ifndef FLUX_MOBILE
    result|=SideSwitch;
#endif
    // A host tells only when several viewers can share its displays.
    if (!hosting || displayUsers) result|=DisplayUsers;
    result|=ColorProfiles; // A host that cannot read one says so.
    // Marks on camera video come with the camera tool, which the host grants.
    if (!hosting || (cfg.options.tools&Camera)) result|=AnchoredPointers;
    // Printed documents travel with files, and the host must be able to add a printer.
    if (!hosting || ((cfg.options.tools&Files) && canAddPrinters())) result|=RemotePrinting;
    // USB devices of the viewer travel as the Usb tool, which the host grants.
    if (!hosting || (cfg.options.tools&Usb)) result|=UsbDevices;
    // Text that both write touches nothing on either computer. A workspace that allows no chat allows none of it.
    if (documents && (!hosting || (!toolsRevoked && (!cfg.options.managed || (cfg.options.tools&Chat))))) result|=SharedDocuments;
    // Administrator access needs a Windows host that can start its helper. See elevationlink.cpp.
    if (!hosting || elevationOffered()) result|=ElevatedInput;
    if (!hosting || (elevationOffered() && elevation.accounts)) result|=AdminSignIn;
    if (!hosting && (!deepColor || !Decoder::supportsDeep())) result&=~Abilities(DeepColor);
#ifdef __APPLE__
    if (hosting && cfg.control && source==&capture) result|=HostPointer;
#endif
#ifndef FLUX_MOBILE
    if (!hosting) result|=HostPointer; // A phone has no pointer of its own to give this shape.
#endif
    // Studio as H.265 4:4:4: a host with an encoder that may make it, and a
    // viewer that can decode it.
    if (cfg.mode==Mode::Studio && (hosting ? Encoder::supportsHevc444() : Decoder::supportsHevc444())) result|=StudioHevc;
    // Motion in other codecs, where a host has no graphics card for H.264 or a better one.
    // A viewer that may choose the picture can come to that later.
    const bool motion=cfg.mode==Mode::Motion || cfg.otherVideo || cfg.pictureChoice;
    if (hosting ? motion && Encoder::supportsVp9() : Decoder::supportsVp9()) result|=Vp9Video;
    if (hosting ? motion && Encoder::supportsAv1() : Decoder::supportsAv1()) result|=Av1Video;
    // A finger has no place before it touches, so nothing moves from where it is.
    if (!hosting || controls->phone.here) result|=PhoneHost;
    if (hosting && controls->phone.here) result&=~Abilities(FreePointer);
    if (hosting) result&=~hostWithheld();
    if (hosting) {
#if !(defined(_WIN32) || defined(__APPLE__)) || defined(FLUX_LITE)
        result&=~Abilities(DeepColor);
#endif
        if (cfg.mode!=Mode::Motion) result&=~Abilities(DeepColor);
        if (!cfg.control) result&=~Abilities(FreePointer|PenInput|SmartKeys);
        if (!penSupported()) result&=~Abilities(PenInput);
        if (!screenFactory || cfg.options.managed) result&=~Abilities(ManyScreens);
        if (!cfg.gamepads || !padFactory) result&=~Abilities(Gamepads);
        if (!cfg.viewerCam || !VirtualCamera::possible()) result&=~Abilities(Webcams);
        if (!cfg.privacy || !cfg.control || revoked || !coverFactory) result&=~Abilities(PrivacyMode|InputBlock);
        else result&=coverKinds|~Abilities(PrivacyMode|InputBlock);
        if (blockEnded) result&=~Abilities(InputBlock);
        // One display, or one that the system chose, has nothing to follow.
        if (std::all_of(cfg.screens.begin(),cfg.screens.end(),[](const Display &d){return d.portal;})) result&=~Abilities(PointerPlace);
    }
    return result&allowedAbilities&~unable;
}
void Link::stateAbilities() {
    if (!hosting || phase!=Phase::Live || !statesAbilities || statedAbilities==abilities()) return;
    statedAbilities=abilities();
    QByteArray own;put(own,quint32(statedAbilities));put(own,quint32(statedAbilities>>32));
    // Earlier viewers leave out what follows.
    own.append(char(toolsHeld && !negotiated ? cfg.options.tools&Recording : 0));
    send(Able,0,own);
    emit sidesPossible(can(SideSwitch));
}
void Link::sayAbilities() {
    const auto all=abilities();
    QByteArray later=laterPing.toByteArray();put(later,quint32(all>>32));
    QByteArray own=abilityPing.toByteArray();put(own,quint32(all));
    if (send(Ping,0,later)) send(Ping,0,own);
}
void Link::setDeepColor(bool on) {
    if (std::exchange(deepColor,on)!=on && !hosting && phase==Phase::Live && (peerAbilities&DeepColor)) sayAbilities();
}
void Link::enableGamepads(PadFactory factory) {
    padFactory=std::move(factory);
    if (!padFactory) dropPads();
    stateAbilities();
}
void Link::enablePrivacy(CoverFactory factory,Abilities kinds) {
    coverFactory=std::move(factory);coverKinds=kinds;
    stateAbilities();
}
void Link::setPrivacy(bool on) {
    if (!hosting && phase==Phase::Live && can(PrivacyMode)) send(Privacy,0,QByteArray(1,char(on)));
}
void Link::setInputBlock(bool on) {
    if (!hosting && phase==Phase::Live && can(InputBlock)) send(Machine,0,QByteArray(1,char(HostWire::AskInputBlock))+char(on));
}
void Link::coverDisplays(Cover::Style style) {
    if (cover) uncover(Uncovered::Asked); // The other kind takes its place.
    coverStyle=style;
    cover=coverFactory(style,[this,number=++covers](Cover::Event event){
        QMetaObject::invokeMethod(this,[this,number,event]{coverEvent(number,event);},Qt::QueuedConnection);
    });
    if (!cover) qCWarning(lcInput).noquote()<<tag()<<(style==Cover::Dark?"could not cover the displays for privacy mode.":"could not block the keyboard and mouse here.");
    if (!cover) uncover(Uncovered::Unavailable);
}
void Link::coverEvent(quint32 number,Cover::Event event) {
    if (phase!=Phase::Live || number!=covers || !cover) return;
    if (event==Cover::Up) {
        if (coverStyle==Cover::Clear) {
            qCInfo(lcInput).noquote()<<tag()<<"blocks the keyboard and mouse here.";
            send(Machine,0,QByteArray(1,char(HostWire::InputBlocked))+QByteArray("\1\0",2));
            emit inputBlockChanged(true,Uncovered::Asked);
            return;
        }
        qCInfo(lcInput).noquote()<<tag()<<"turned privacy mode on.";
        covered=true;
        send(Privacy,0,QByteArray("\1\0",2));
        emit privacyChanged(true,Uncovered::Asked);
        return;
    }
    const bool clear=coverStyle==Cover::Clear;
    // Whoever is here wants to use this computer. The visit goes on beside them.
    if (clear && event==Cover::EndedHere) blockEnded=true;
    uncover(event==Cover::Failed?Uncovered::Unavailable:event==Cover::Lost?Uncovered::Lost:Uncovered::EndedThere);
    if (clear) {
        if (phase==Phase::Live && blockEnded) stateAbilities();
        return;
    }
    // Whoever held Escape there locked the computer and wants us gone.
    if (event==Cover::EndedHere) {
        routine=true;
        stop(tr("Someone at this computer ended the session."));
    }
}
void Link::uncover(Uncovered why) {
    const char *reasons[]={"the viewer asked","the cover is unavailable","the cover was lost","someone at this computer ended it"};
    if (cover || covered) {
        const auto line=QString("%1 %2: %3.").arg(tag(),QString::fromLatin1(coverStyle==Cover::Clear?"gives the keyboard and mouse here back":"turned privacy mode off"),
                                                 QString::fromLatin1(reasons[int(why)]));
        if (why==Uncovered::Unavailable || why==Uncovered::Lost) qCWarning(lcInput).noquote()<<line;
        else qCInfo(lcInput).noquote()<<line;
    }
    cover.reset();covered=false;
    QByteArray state(2,0);state[1]=char(why);
    if (coverStyle==Cover::Clear) {
        coverStyle=Cover::Dark;
        send(Machine,0,QByteArray(1,char(HostWire::InputBlocked))+state);
        if (phase==Phase::Live) emit inputBlockChanged(false,why);
        return;
    }
    send(Privacy,0,state);
    if (phase==Phase::Live) emit privacyChanged(false,why);
}
void Link::dropPads() {
    virtualPads.reset();
    if (std::none_of(pads.begin(),pads.end(),[](const PadSlot &p){return p.connected;})) return;
    pads.fill({});
    emit padsChanged(0);
}
void Link::pad(int index,bool connected,PadState state) {
    if (hosting || phase!=Phase::Live || index<0 || index>=maxPads) return;
    pads[index]={connected,true,state};
    sendPads();
}
void Link::sendPads() {
    if (hosting || phase!=Phase::Live || stalledAt) return;
    bool waiting=false;
    for (int i=0;i<maxPads;++i) {
        auto &p=pads[i];
        if (!can(Gamepads)) {p.unsent=p.connected;continue;}
        if (p.unsent) p.unsent=!send(Pad,0,packPad(i,p.connected,p.state));
        waiting|=p.unsent;
    }
    // Each message holds the whole state, so only the latest has to arrive.
    if (waiting) QTimer::singleShot(15,this,&Link::sendPads);
}
Sound Link::soundSender() {
    return [this](QByteArray b){
        if (muted || b.isEmpty() || b.size()>65536 || pendingAudio.load()>=6) return;
        ++pendingAudio;
        QMetaObject::invokeMethod(this,[this,b=std::move(b)]{
            --pendingAudio;
            if (!muted && phase==Phase::Live && (net || (socket && socket->bytesToWrite()+socket->encryptedBytesToWrite()<524288)))
                sendSound(b);
        },Qt::QueuedConnection);
    };
}
void Link::sendSound(const QByteArray &pcm) {
    // Many programs keep playing silence. Nobody has to hear it twice.
    const bool silent=std::all_of(pcm.begin(),pcm.end(),[](char c){return !c;});
    silence=silent?silence+pcm.size():0;
    if (silence>192000/4) return;
    // Exact sound where there is room for it, Opus where there isn't.
    const auto kbps=net && pipe ? pipe->flow().rate*8/1000 : 0;
    if (modern && supportsVideo && net && !noOpus && SoundEncoder::available()) {
        if (!compact && kbps && kbps<15000) compact=true;
        else if (compact && kbps>30000) compact=false;
    } else compact=false;
    if (!compact) {
        soundEncoder.reset();
        send(Pcm,0,pcm);
        return;
    }
    const int wanted=kbps<700?48:kbps<3000?96:128;
    // Leave the encoder alone unless the connection has really changed.
    if (!soundEncoder || wanted*2<=soundKbps || wanted>=soundKbps*2) {
        soundKbps=wanted;
        soundEncoder=std::make_unique<SoundEncoder>(wanted);
        if (!soundEncoder->ready()) {soundEncoder.reset();noOpus=true;send(Pcm,0,pcm);return;}
    }
    for (const auto &packet:soundEncoder->add(pcm)) {
        send(Opus,0,packet);
        if (phase!=Phase::Live) return;
    }
}
void Link::begin() {
    phase = Phase::Live; lastRead = ticked = micros();
    activeAt=startedAt=lastRead;
    if (hosting) EndLock::began(this);
    // A visit that comes back keeps its clocks. See hostlink.cpp.
    if (hosting && controls->resuming) {startedAt=controls->awaiting.started;activeAt=controls->awaiting.active;}
    originals=int(cfg.screens.size());
    {
        // What this session is, to read every later line against.
        QStringList sizes;
        for (int i=0;i<cfg.screens.size();++i) {
            const auto size=hosting?cfg.streamSize(i):cfg.screens[i].pixels;
            sizes<<QString("%1x%2").arg(size.width()).arg(size.height());
        }
        const char *modes[]={"Motion","Studio","Exact","Weave"};
        QStringList parts{QString("%1 display(s) of %2").arg(sizes.size()).arg(sizes.join(", ")),
                          QString("%1 at up to %2 fps").arg(QString::fromLatin1(modes[int(cfg.mode)&3])).arg(cfg.fps)};
        if (hosting) parts<<QString("%1 Mbps per display").arg(cfg.mbps);
        parts<<(cfg.control?"keyboard and mouse":"view only");
        if (cfg.audio) parts<<"system sound";
        if (cfg.hostMic || cfg.viewerMic) parts<<"microphones";
        if (hasTools) parts<<"session tools";
        if (cfg.options.durationSeconds) parts<<QString("at most %1 min").arg(cfg.options.durationSeconds/60);
        if (cfg.options.idleSeconds) parts<<QString("%1 min idle limit").arg(cfg.options.idleSeconds/60);
        if (cfg.options.managed) parts<<"approved by the team";
        if (cfg.unattended) parts<<"before sign-in";
        const QString transport=net ? QString(saved?"saved access over the internet":"internet")+
                                      (currentRoute.isEmpty()?QString():", "+currentRoute.toLower()) : QString("local network");
        const QString verb=hosting && controls->resuming?"continues":"started";
        qCInfo(lcSession).noquote()<<QString("%1 %2 (%3): %4.").arg(tag(),verb,transport,parts.join(", "));
    }
    if (hosting) {
        if (!net) pipe=std::make_shared<LocalPipe>();
        else if (!pipe) pipe=std::make_shared<NetPipe>(net);
    } else {
        send(Ping,0,secondGeneration);
        if (phase!=Phase::Live) return;
        sayAbilities();
        if (phase!=Phase::Live) return;
    }
    if (!hosting && hasTools) {
        send(Collaboration,0,extended?"?2":"?");
        if (phase!=Phase::Live) return;
    }
    rates.fill(cfg.fps);
    if (!hosting && cfg.liveControls) {
        requestRate(0,cfg.fps);
        if (phase!=Phase::Live) return;
    }
    if (cfg.hostMic || cfg.viewerMic) {
        microphones=std::make_unique<Microphones>(hosting,cfg,audioFactory);
        connect(microphones.get(),&Microphones::changed,this,&Link::microphonesChanged);
        connect(microphones.get(),&Microphones::warning,this,&Link::warning);
        connect(microphones.get(),&Microphones::negotiate,this,[this](const QByteArray &b){
            if (phase==Phase::Live) send(MicState,0,b);
        });
        connect(microphones.get(),&Microphones::transmit,this,[this](const QByteArray &b){
            if (phase==Phase::Live && (net || (socket && socket->bytesToWrite()+socket->encryptedBytesToWrite()<131072)))
                send(MicPcm,0,b);
        });
    }
    emit started(cfg,hosting);
    if (phase!=Phase::Live) return;
    // Opening sound can take a moment, and the picture does not wait for it.
    for (int i=0; i<cfg.screens.size(); ++i) startDisplay(i);
    if (phase!=Phase::Live) return;
    if (cfg.audio) {
        audio = audioFactory ? audioFactory() : std::make_unique<Audio>();
        bool ok = true;
        if (!hosting) ok = audio->start();
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
        else ok = audio->start(soundSender());
#else
        else if (audioFactory) ok = audio->start(soundSender());
#endif
        if (!ok) { audio.reset(); emit warning(tr("System audio is unavailable on this device.")); }
    }
    watchDisplays();
    // Several viewers may share the displays. Tell this one who else uses them.
    if (hosting && displayUsers && !userCheck) {
        userCheck=new QTimer(this);
        connect(userCheck,&QTimer::timeout,this,[this]{
            if (phase!=Phase::Live || !can(DisplayUsers)) return;
            toldUsers.resize(cfg.screens.size());
            for (int i=0;i<cfg.screens.size();++i) {
                // A display that left starts over if it comes back.
                if (!present(i)) {toldUsers[i].clear();continue;}
                auto name=displayUsers(cfg.screens[i]);
                // Control messages carry at most 128 bytes. Cut whole characters.
                while (name.toUtf8().size()>120) name.chop(name.size()>1 && name.back().isLowSurrogate() ? 2 : 1);
                if (name==toldUsers[i]) continue;
                toldUsers[i]=name;send(Users,i,name.toUtf8());
            }
        });
        userCheck->start(250);
    }
    // A legacy host will simply echo the opaque probe. Send extension
    // messages only after both endpoints have explicitly opted in.
    if (!hosting && cfg.screens.size()<maxDisplays) send(Ping,0,"FXVDS001");
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
    if (hosting && source==&capture) {
        std::array<QPoint,maxDisplays> last;
        last.fill(QPoint(-1,-1));
        connect(pointer,&QTimer::timeout,this,[this,last]() mutable {
            // Gone because of the typing: the viewer keeps the one that it has.
            const auto pos = cursorPosition();
            const bool kept = shapeSent && typingPointer.keep(pos.x()<=-100000,typedAt,motions,micros());
#ifdef __APPLE__
            // Pictures of a Mac include the pointer until the viewer has its
            // shape and draws it. It then moves with the mouse there, and
            // moving it no longer takes a new picture.
            if (!modern || !cfg.control || !can(HostPointer)) return;
            if (!kept) sendShape();
            if (!shapeSent) return;
            for (auto &s:senders) if (s) s->drawPointer(false);
#else
            if (modern && cfg.control && !kept) sendShape();
#endif
            for (int i=0; i<cfg.screens.size() && !kept; ++i) {
                if (!rates[i]) continue;
                const auto &r = cfg.screens[i].bounds;
                QPoint p = r.contains(pos) ? pos-r.topLeft() : QPoint(-1,-1);
                if (p.x()>=0 && (cfg.resolution || cfg.screens[i].pixels!=r.size())) {
                    const auto size=cfg.streamSize(i);
                    p=QPoint(p.x()*size.width()/r.width(),p.y()*size.height()/r.height());
                }
                if (p==last[i]) continue;
                last[i]=p;
                QByteArray b; put(b,qint32(p.x())); put(b,qint32(p.y())); send(Cursor,i,b);
            }
            if (!cfg.control || revoked || phase!=Phase::Live) return;
            keepPen();
            if (can(FreePointer) && hold.update(pointerState(),motions,micros())) send(Hold,0,QByteArray(1,char(hold.held())));
        });
        pointer->setTimerType(Qt::PreciseTimer); pointer->start(12);
    }
#endif
}
// The viewer draws the host's own pointer at the position of its mouse, so
// the pointer itself never waits for the network.
void Link::sendShape() {
    const auto shape=flux::pointerShape(pointerKey);
    if (!shape.key || shape.key==pointerKey) return;
    pointerKey=shape.key;
    tellShape(shape);
}
void Link::tellShape(const PointerShape &shape) {
    QByteArray b;
    const auto image=shape.image.convertToFormat(QImage::Format_ARGB32);
    if (shape.system<0 && visibleShape(image) && image.width()<=128 && image.height()<=128) {
        const QByteArray pixels(reinterpret_cast<const char *>(image.constBits()),image.sizeInBytes());
        const auto name=qHash(pixels,size_t(image.width()));
        const bool again=sentShapes.contains(name);
        b.append(char(again?2:1));put(b,quint64(name));
        if (!again) {
            put(b,quint16(image.width()));put(b,quint16(image.height()));
            put(b,quint16(shape.hot.x()));put(b,quint16(shape.hot.y()));
            b.append(qCompress(pixels,9));
            // A viewer that remembers all it can starts over, as this side
            // does. One without HostPointer takes no more of them instead.
            const bool full=sentShapes.size()>=keptShapes;
            if (b.size()>maxTool || (full && !(peerAbilities&HostPointer))) b.clear();
            else {
                if (full) sentShapes.clear();
                sentShapes.insert(name);
            }
        }
    }
    // An arrow stands in for a shape that can't be sent. The one before would
    // be wrong, and may have been none at all.
    if (b.isEmpty()) {b.append(char(0));b.append(char(shape.system>=0 ? shape.system : int(Qt::ArrowCursor)));}
    send(Shape,0,b);
    shapeSent=true;
}
bool Link::receiveShape(const QByteArray &b) {
    if (b.size()==2 && b[0]==0) {
        if (quint8(b[1])<=Qt::LastCursor && quint8(b[1])!=Qt::BitmapCursor) emit pointerShape(quint8(b[1]),{},{});
        return true;
    }
    if (b.size()<9 || (b[0]!=1 && b[0]!=2)) return false;
    const auto name=get<quint64>(b,1);
    if (b[0]==2) {
        const auto known=shapes.constFind(name);
        if (known!=shapes.constEnd()) emit pointerShape(-1,known->first,known->second);
        return true;
    }
    if (b.size()<17) return false;
    const int w=get<quint16>(b,9),h=get<quint16>(b,11);
    const QPoint hot(get<quint16>(b,13),get<quint16>(b,15));
    if (!w || !h || w>128 || h>128 || hot.x()>=w || hot.y()>=h) return false;
    // qUncompress trusts the stated size, so check that first.
    if (b.size()<21 || get<quint32>(b,17)!=quint32(w*h*4)) return false;
    const auto pixels=qUncompress(b.mid(17));
    if (pixels.size()!=w*h*4) return false;
    const auto image=QImage(reinterpret_cast<const uchar *>(pixels.constData()),w,h,w*4,QImage::Format_ARGB32).copy();
    if (shapes.size()>=keptShapes) shapes.clear(); // So does the host, see tellShape().
    shapes.insert(name,{image,hot});
    emit pointerShape(-1,image,hot);
    return true;
}
void Link::startDisplay(int i) {
    const bool temporary=cfg.screens.at(i).virtualScreen;
    const auto serial=places[i].serial;
    // The viewer comes back at once, to whatever displays there are then.
    const bool returns=cfg.unattended || (hosting && (saved || cfg.resumable) && cfg.control);
    auto failure=[this,i,temporary,serial,returns](const QString &reason){
        if (hosting && (lookAgain(i,serial,reason) || desktopEnded(i,reason))) return;
        if (phase==Phase::Live && serial==places[i].serial)
            qCWarning(lcSession).noquote()<<tag()<<"lost"<<cfg.displayName(i)+":"<<reason
                <<(temporary?"The virtual screen closes.":returns?"The visit ends, and the viewer may come back by itself.":"The session ends.");
        if (!temporary) return returns ? leave() : stop(reason);
        if (phase!=Phase::Live || serial!=places[i].serial) return;
        emit warning(reason);
        if (hosting) closeScreen(i,true);
        else removeVirtualScreen(i);
    };
    if (hosting) {
        queueProfile(i); // A virtual screen while the viewer matches colors.
        watchDesktop(i);
        auto *worker=senders[i].get(); // Of openEarly().
        const bool early=worker && !worker->failed();
        if (!early) {
            Sound sound;
#ifdef __APPLE__
            if (cfg.audio && !i) sound = soundSender();
#endif
            worker = new Sender(cfg,i,std::move(sound),source,pipe); senders[i].reset(worker);
            worker->setObjectName(cfg.displayName(i)); // Names its lines in the log.
        }
        if (net) worker->path(pathRttUs,true);
        if (mostRate) worker->setFrameRate(rateOf(i));
        if (modern) worker->upgrade();
        if (statesAbilities) worker->deepen(can(DeepColor),can(StudioHevc),can(FinerWeave),{supportsVideo,can(Vp9Video),can(Av1Video)});
        connect(worker,&Sender::failure,this,[this,i,worker,failure](const QString &reason){
            if (senders[i].get()==worker) failure(reason);
        });
        connect(worker,&Sender::packet,this,[this,i,serial,previous=QString(),pipe=pipe](Packet p,QString name) mutable {
            // From here on the transport counts these bytes itself.
            const auto passed=qScopeGuard([&]{if (p.codec==Codec::Weave2) pipe->passing-=p.data.size();});
            if (phase!=Phase::Live || serial!=places[i].serial) return;
            if (p.data.size()>maxVideoBytes-9) {
                qCWarning(lcVideo).noquote()<<tag()<<"made a frame of"<<Log::size(p.data.size())<<"for"<<cfg.displayName(i)
                                            <<"with"<<name+", over the limit of"<<Log::size(maxVideoBytes-9)+".";
                return stop(tr("Frame too large. Reduce the share resolution."));
            }
            QByteArray head; head.append(p.packed?char(packedWeave):char(p.codec)); put(head,p.sequence); put(head,p.encodeUs);
            if (p.codec==Codec::Weave2) {put(head,p.inputs);head.append(char(p.whole));}
            send(Video,i,p.data.view(),head,!p.whole);
            if (name!=previous) {
                qCInfo(lcVideo).noquote()<<tag()<<"encodes"<<cfg.displayName(i)<<"with"<<name+".";
                previous = name; emit encoder(i,name);
            }
        });
        if (!early) worker->start(QThread::HighestPriority);
        // It failed just before anyone listened. Another one says why.
        else if (!worker->release(cfg)) return startDisplay(i);
    } else {
        auto *worker = new Receiver(cfg.screens[i].pixels,net?10:2,modeOf(i)==Mode::Weave || modeOf(i)==Mode::Exact); receivers[i].reset(worker);
        worker->setObjectName(cfg.displayName(i));
        connect(worker,&Receiver::failure,this,failure);
        connect(worker,&Receiver::unable,this,&Link::giveUpCodec);
        connect(worker,&Receiver::picture,this,[this,i,serial](Picture p){
            if (serial==places[i].serial) submit(i,std::move(p));
        });
        worker->start(QThread::HighestPriority);
    }
}
void Link::requestRate(int id,int fps) {
    if (hosting || phase!=Phase::Live || !cfg.liveControls || !present(id) ||
        fps<0 || fps>cfg.fps) return;
    rates[id]=fps;
    QByteArray b; b.append(char(fps)); b.append(char(muted.load()));
    send(Preferences,id,b);
}
void Link::limitRate(int most) {
    if (std::exchange(mostRate,qMax(0,most))==most || !hosting || phase!=Phase::Live || stalledAt) return;
    for (int i=0;i<cfg.screens.size();++i) if (senders[i]) senders[i]->setFrameRate(rateOf(i));
}
void Link::mute(bool enabled) {
    if (hosting || phase!=Phase::Live || !cfg.audio) return;
    muted=enabled;
    requestRate(0,rates[0]);
}
void Link::revokeControl() {
    // One that is not here yet, such as after a lost connection, only watches when it comes.
    if (hosting && phase<Phase::Starting) {cfg.control=cfg.gamepads=cfg.privacy=false;cfg.options.tools&=~Clipboard;}
    if (!hosting || phase!=Phase::Live) return;
    // A viewer that only views may still ask about this computer. That ends too.
    withdrawHostControls();
    if (phase!=Phase::Live || !(cfg.control || cfg.gamepads) || revoked) return;
    qCInfo(lcSession).noquote()<<tag()<<"took back keyboard, mouse and gamepad control.";
    revoked=true;forgetComputer();
    if (cfg.gamepads) {
        cfg.gamepads=false;
        dropPads();
        stateAbilities();
    }
    if (!cfg.control) {emit controlRevoked();return;}
    if (cover) uncover(Uncovered::Asked);
    stateAbilities();
    if (phase!=Phase::Live) return;
    inputSink(cfg.screens.first(),{Action::Release});
    dropElevation(ElevationWire::Ended);
    if (phase!=Phase::Live) return;
    tellPhone();
    if (phase!=Phase::Live) return;
    emit controlRevoked();
    if (cfg.liveControls) send(Revoke,0);
}
void Link::selectMicrophones(bool send,bool listen,QByteArray output) {
    if (phase==Phase::Live && microphones) microphones->select(send,listen,std::move(output));
}
void Link::revokeMicrophones() {
    if (phase==Phase::Live && microphones) microphones->revoke();
    if (phase==Phase::Live && hosting) withdrawResume();
}
void Link::input(int id,Input e) {
    if (hosting || phase!=Phase::Live || !cfg.control || revoked || !present(id)) return;
    if (e.action==Action::Text && (!cfg.unicodeInput || !textScalar(e.code))) return;
    if (e.action==Action::WindowsSecurity && !cfg.securityKeys) return;
    if ((e.action==Action::Pan || e.action==Action::Locks) && !can(SmartKeys)) return;
    if ((e.action==Action::KeyDown || e.action==Action::KeyUp) && cfg.keyboardHost==KeyboardHost::Legacy)
        e.code&=~keypadFlag;
    QByteArray b;
    if (e.action==Action::Pen) {
        if (!can(PenInput)) return;
        b.append(char(e.pen.flags));put(b,e.x);put(b,e.y);put(b,e.pen.pressure);put(b,e.pen.rotation);
        b.append(char(e.pen.tiltX));b.append(char(e.pen.tiltY));
        send(PenPoint,id,b);
        return;
    }
    const bool button=e.action==Action::Down || e.action==Action::Up;
    if ((e.free || (button && e.code>3)) && !can(FreePointer)) return;
    if (e.action==Action::Release) waitingInput.clear();
    const bool behind=!waitingInput.isEmpty(),crowded=behind || (socket && socket->bytesToWrite()+socket->encryptedBytesToWrite()>8192);
    if (e.action==Action::Move && e.free) {
        // A later position replaces an earlier one, but nothing replaces a
        // distance. What does not fit now travels with the next one.
        owed+=e.distance();
        if (crowded || owed.isNull()) return;
        const auto part=[](int v){return qBound(-32767,v,32767);};
        e=Input::moveBy({part(owed.x()),part(owed.y())});
    } else if (e.action==Action::Move && crowded) return;
    b.append(char(quint8(e.action)|(e.free?freeAction:0))); put(b,e.x); put(b,e.y); put(b,e.code);
    if (!behind && send(Control,id,b)) {
        if (e.action==Action::Move && e.free) owed-=e.distance();
        return;
    }
    // Only the queue of this computer is full. While the other one does not answer, nothing is kept for later.
    if (e.action==Action::Move || !net || stalledAt || phase!=Phase::Live || waitingInput.size()>=100000) return;
    waitingInput.append({id,b});
    if (!behind) QTimer::singleShot(4,this,&Link::sendWaitingInput);
}
void Link::sendWaitingInput() {
    if (phase!=Phase::Live || revoked) waitingInput.clear();
    waitingInput.removeIf([this](const auto &one){return !present(one.first);});
    while (!stalledAt && !waitingInput.isEmpty() && send(Control,waitingInput.first().first,waitingInput.first().second)) waitingInput.removeFirst();
    if (!waitingInput.isEmpty()) QTimer::singleShot(4,this,&Link::sendWaitingInput);
}
void Link::submit(int id,Picture picture) {
    if (phase!=Phase::Live) return;
    // At most one GUI delivery per display. The decoder still consumes all
    // reference updates. Cumulative ACKs retire skipped submissions.
    if (submitted[id]!=acknowledged[id]) {
        auto &next=latest[id];
        picture.bytes+=next.bytes;
        if (picture.missing && next.sequence && !next.missing) next.sequence=picture.sequence; // What there is to show still comes.
        else next=std::move(picture);
        return;
    }
    submitted[id]=picture.sequence;
    if (picture.missing) return presented(id,picture.sequence);
    emit frame(id,std::move(picture));
}
// Viewer: a decoder turned out not to work here. The host sends the picture in
// another way once it hears that, and starts it with a whole one.
void Link::giveUpCodec(Codec codec) {
    const Abilities what=codec==Codec::VP9?Vp9Video:codec==Codec::AV1?Av1Video:codec==Codec::Deep?DeepColor:codec==Codec::HEVC444?StudioHevc:Ability(0);
    if (phase!=Phase::Live || !what || (unable&what)==what) return;
    unable|=what;
    qCWarning(lcVideo).noquote()<<tag()<<"asks for another kind of video, as this computer does not decode"
        <<(codec==Codec::VP9?"VP9.":codec==Codec::AV1?"AV1.":codec==Codec::Deep?"HDR.":"H.265 4:4:4.");
    sayAbilities();
}
void Link::presented(int id,quint32 seq) {
    if (hosting || phase!=Phase::Live || !present(id) || seq<=acknowledged[id] || seq!=submitted[id]) return;
    acknowledged[id] = seq;
    QByteArray b; put(b,seq);
    if (net) put(b,quint32(qMin<qint64>(60000000,micros()-receivedAt[id][seq%receivedAt[id].size()])));
    send(Ack,id,b);
    if (latest[id].sequence) submit(id,std::exchange(latest[id],Picture{}));
}
// The offer bit is ignored by earlier viewers. Only send extension traffic
// after a new viewer opts in, including when a revocation races negotiation.
bool Link::handleTool(const QByteArray &data) {
    if (!hasTools || data.isEmpty() || data.size()>maxTool) return false;
    if (!negotiated && hosting && (data=="?" || data=="?2")) {
        if (toolsHeld) {heldQuestion=data;return true;}
        negotiated=true;
        extended=data=="?2";
        cfg.options.tools&=(extended?allTools:legacyTools)|(extended && can(UsbDevices)?int(Usb):0);
        const int mask=toolsRevoked?0:cfg.options.tools;
        send(Collaboration,0,QByteArray("=")+char(mask));
        if (extended) emit extendedTools();
        emit toolsChanged(mask);
        return true;
    }
    if (!negotiated && !hosting && data.size()==2 && data.front()=='=' &&
        !(quint8(data[1])&~((extended?allTools:legacyTools)|(extended && (abilities()&UsbDevices)?int(Usb):0)))) {
        negotiated=true;
        cfg.options.tools=quint8(data[1]);
        if (extended) {
            bulkReady=true;
            send(Collaboration,0,"+");
        }
        if (extended) emit extendedTools();
        emit toolsChanged(cfg.options.tools);
        return true;
    }
    if (!negotiated) return false;
    // Keep initial host offers on the ordered control stream until we know
    // the viewer received its grant. Media can otherwise overtake the grant.
    if (extended && hosting && !bulkReady && data=="+") {bulkReady=true;return true;}
    if (!hosting && data=="!") {
        toolsRevoked=true;
        emit toolsChanged(0);
        return true;
    }
    if (toolsRevoked) return true;
    if (hosting && data[0]==Recording) {
        if (recordingEnded) return true; // It was on its way.
        if (data.size()==2 && data[1]=='2') endsRecordings=true;
    }
    if (!permitted(cfg.options.tools,data)) return false;
    const auto now=micros();
    if (now-toolWindow>=1000000) {toolWindow=now;toolCount=filePackets=0;}
    // Keep the original limits for chat, offers and all other session tools.
    // A USB device sends many pieces too, and they count like file blocks.
    // So do larger contents of the clipboard, which go the way of a file.
    const int at=extended && data[0]==Files ? 1 : extended && data[0]==Clipboard && data[1]==0 && data.size()>3 && (data[2]==1 || data[2]==2) ? 3 : 0;
    // And all that goes between a program and a shared folder once that is open, see WideDrive.
    const bool fileBlock=quint8(data[0])==Usb || (at &&
        ((data.size()>at+9 && (data[at]=='D' || data[at]=='C')) || (data.size()==at+17 && data[at]=='W'))) ||
        (at==1 && data.size()>2 && data[1]=='M' && data[2]!='H');
    // Files of a newer version come as fast as the connection allows. As many
    // as FileWindow lets out may wait here, and a few other messages.
    if (pendingTools>=1100 || (fileBlock ? ++filePackets>65536 : ++toolCount>1024)) {
        qCWarning(lcSession).noquote()<<tag()<<QString("got more tool messages than it allows: %1 waiting, %2 file blocks and %3 others "
                                                       "in the last second.").arg(pendingTools).arg(filePackets).arg(toolCount);
        return false;
    }
    if (guidance(data) && !can(AnchoredPointers)) return true;
    ++pendingTools;
    activeAt=now;
    emit toolReceived(data);
    return true;
}
void Link::sendTool(QByteArray data) {
    if (phase!=Phase::Live || !negotiated || toolsRevoked || !permitted(cfg.options.tools,data)) return;
    if (guidance(data) && !can(AnchoredPointers)) return;
    activeAt=micros();
    auto kind=Collaboration;
    if (bulkReady && (data[0]==Files || (data[0]==Clipboard && data[1]==0))) kind=Bulk;
    // USB requests and replies yield to the display and input like files do.
    if (bulkReady && quint8(data[0])==Usb && data[1]=='U') kind=Bulk;
    // Video may be dropped on a slow network. Placing and removing marks may not.
    if (bulkReady && data[0]==Camera && !QByteArrayView("ADN").contains(data[1])) kind=CameraFrame;
    if (kind==CameraFrame && socket && socket->bytesToWrite()+socket->encryptedBytesToWrite()>131072) return;
    if (kind==Bulk && net) return haul(std::move(data));
    send(kind,0,data);
}
// The transport takes files as fast as the connection does. The rest waits
// here, in order. Each sender bounds how much that can be, see FileWindow.
void Link::haul(QByteArray data) {
    if (freight.size()>=2048) {
        qCWarning(lcNet).noquote()<<tag()<<"has"<<freight.size()<<"messages with files waiting for the network.";
        return stop(tr("Network queues are full. Lower the stream rate and reconnect."));
    }
    freight.append(std::move(data));
    if (freight.size()==1) unload();
}
void Link::unload() {
    while (net && !freight.isEmpty()) {
        const auto &next=freight.first();
        const int taken=fx_send_parts(net,Bulk,0,int(freight.size()>1),nullptr,0,
                                      reinterpret_cast<const uint8_t *>(next.constData()),size_t(next.size()));
        if (taken<0) return freight.clear(); // It says why in a moment.
        if (!taken) {
            if (!unloading) {
                unloading=new QTimer(this);
                unloading->setSingleShot(true);unloading->setTimerType(Qt::PreciseTimer);unloading->setInterval(1);
                connect(unloading,&QTimer::timeout,this,&Link::unload);
            }
            return unloading->start();
        }
        freight.removeFirst();
    }
}
void Link::revokeTools() {
    if (phase!=Phase::Live || !hosting || !hasTools || toolsRevoked) return;
    toolsRevoked=true;
    if (negotiated) send(Collaboration,0,"!");
    emit toolsChanged(0);
    if (phase==Phase::Live && documents) {stateAbilities();tellDocuments();}
    if (phase==Phase::Live) withdrawResume();
}
// The rest of the session tools stays. A viewer from before knows only the end
// of all of them, and one that did not ask for any yet cannot be told.
void Link::withdrawRecording() {
    if (phase!=Phase::Live || !hosting || toolsRevoked || !(cfg.options.tools&Recording)) return;
    if (!negotiated && toolsHeld) return stop({});
    if (negotiated && !endsRecordings) return revokeTools();
    sendTool(QByteArray(1,char(Recording))+"X");
    cfg.options.tools&=~Recording;recordingEnded=true;
}
void Link::holdTools(bool hold) {
    toolsHeld=hold;
    if (!hold && !heldQuestion.isEmpty() && phase==Phase::Live) handleTool(std::exchange(heldQuestion,{}));
}
void Link::renewLease(qint64 until) {
    if (hosting && cfg.options.managed) leaseUntil=until;
}
void Link::probe(qint64 now) {
    probes[nextProbe++%probes.size()]=now;
    QByteArray b;put(b,now);send(Ping,0,b);
}
void Link::watchLag() {
    const int usual=std::exchange(typical,0),worst=std::exchange(slowest,0);
    const auto news=lag.look(worst);
    if (news==LagWatch::News::None) return;
    const auto line=pipe?" "+pipe->summary():QString();
    const auto pictures=worst?QString("Pictures take %1 ms, the slowest %2 ms.").arg(usual/1000).arg(worst/1000):QString("Nothing moves.");
    if (news==LagWatch::News::Slow) qCWarning(lcSession).noquote()<<tag()+": It lags. "+pictures+line;
    else if (news==LagWatch::News::Quick) qCInfo(lcSession).noquote()<<tag()+QString(": It is quick again after %1 s. ").arg(lag.lasted())+pictures+line;
    else qCInfo(lcSession).noquote()<<tag()+": "+pictures+line;
}
void Link::tick() {
    const auto now = micros();
    const auto late=ticked ? now-ticked-1000000 : 0;
    ticked=now;
    if (phase==Phase::Rendezvous && now>limit) return stop(tr("Connection timed out. Check your network and try again."));
    if (phase!=Phase::Live && limit && now>limit) {
        routine=hosting && phase==Phase::Listening; // Nobody used the invitation.
        return stop(tr("The connection request or approval expired."));
    }
    if ((phase==Phase::Auth || phase==Phase::Handshake) && now-lastRead>10000000)
        return fail(tr("Connection timed out. Check the invitation and network."));
    // The rules can change while someone is here. The transport looks after its own connections.
    if (hosting && socket && phase!=Phase::Handshake && !Guard::admits(socket->peerAddress()))
        return stop(tr("The viewer is at an address that may not connect here."));
    if (phase==Phase::Live) watchLag();
    if (phase==Phase::Live) {
        if (hosting) {
            if (screenDeadline && now>=screenDeadline) {
                if (extra==Extra::Requested) answerVirtualScreen(false);
                else if (extra==Extra::Offered) return stop(tr("Virtual screen negotiation expired."));
                if (phase!=Phase::Live) return;
            }
            hostTick(now);
            if (phase!=Phase::Live) return;
            const auto &o=cfg.options;
            if (o.managed && now>=leaseUntil) {routine=true;return stop(tr("Team authorization expired."));}
            if (o.durationSeconds && now-startedAt>=qint64(o.durationSeconds)*1000000) {
                routine=true;
                return stop(tr("Session duration limit reached."));
            }
            if (o.idleSeconds && now-activeAt>=qint64(o.idleSeconds)*1000000) {
                routine=true;
                return stop(tr("Session closed after inactivity."));
            }
        }
        if (late>1500000) {
            // This computer was busy, or asleep. What arrived meanwhile is
            // still unread, so the silence says nothing about the network.
            qCWarning(lcSession).noquote()<<tag()<<"was held up for"<<Log::duration(late/1000)<<"on this computer.";
            return probe(now);
        }
        if (now-lastRead>15000000 || (stalledAt && now-stalledAt>15000000)) {
            return lost();
        }
        if (!stalledAt && now-lastRead>=3000000) {
            if (!hosting && cfg.control && !revoked) input(0,{Action::Release});
            if (phase!=Phase::Live) return;
            stalledAt=now;
            if (hosting && cfg.control && !revoked) inputSink(cfg.screens.first(),{Action::Release});
            if (virtualPads) for (int i=0;i<maxPads;++i) if (pads[i].connected) virtualPads->set(i,true,{});
            for (auto &s:senders) if (s) s->setFrameRate(0);
            emit warning(tr("Connection interrupted. Waiting for the network..."));
            emit stalled(true,resumeArmed());
        }
        probe(now);
    }
}
}
