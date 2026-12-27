#include "code.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include "places.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QThread>
#include <QScopeGuard>
#include <QThreadPool>
#include <QUdpSocket>
#include <QtConcurrentRun>
#include <QtEndian>
#include <array>
#include <memory>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdexcept>

extern "C" {
void *fx_code_open(const uint8_t *secret,int options);
void fx_code_offer(const void *,const uint8_t *text,size_t size);
quint16 fx_code_port(const void *,int six);
void fx_code_close(void *);
int fx_code_find(const uint8_t *secrets,size_t count,const uint8_t *routes,size_t size,int options,
                 const std::atomic<quint8> *cancel,uint8_t *out,size_t room);
}
namespace flux {
namespace {
constexpr int transportPart=48;
const QByteArray question("FXCODE1?"),reply("FXCODE1!");
const uint8_t *bytes(const QByteArray &data) {return reinterpret_cast<const uint8_t *>(data.constData());}
int options(RelayAccess relays) {return Link::savedOptions(Link::directOnly()?RelayAccess::Disabled:relays);}
// Damm's table. It catches every wrong digit and every swap of two neighbors.
int check(const QString &digits) {
    static constexpr quint8 table[10][10]={
        {0,3,1,7,5,9,8,6,4,2},{7,0,9,2,1,5,4,8,6,3},{4,2,0,6,8,7,1,3,5,9},{1,7,5,0,9,8,3,4,2,6},{6,1,2,3,0,4,5,9,7,8},
        {3,6,7,4,2,0,9,5,8,1},{5,8,6,9,7,2,0,1,3,4},{8,9,4,5,3,6,2,0,1,7},{9,4,3,8,6,1,7,2,0,5},{2,5,8,1,4,3,6,7,9,0}};
    int state=0;
    for (const auto c:digits) state=table[state][c.digitValue()];
    return state;
}
// Slow derivations and searches wait here, not in the pool everything shares.
QThreadPool &pool() {
    // What came first is cleaned up last when the app ends. So OpenSSL is still there while the last of these finishes.
    // Without an option, this would do nothing.
    [[maybe_unused]] static const int before=OPENSSL_init_crypto(OPENSSL_INIT_LOAD_CRYPTO_STRINGS,nullptr);
    static QThreadPool threads;
    static const bool ready=[]{threads.setMaxThreadCount(4);return true;}();
    Q_UNUSED(ready);
    return threads;
}
struct Answer {
    int size=0;
    QByteArray text;
};
struct Nearby {
    QByteArray route;
    int which=-1; // Of the secrets, as a code has one for each day.
};
// Ask everyone on our networks who shows this code, and the computers in
// `also`, which a call to everyone does not reach. The answer names a port.
Nearby askAround(const QList<QByteArray> &tags,const QList<QHostAddress> &also,const std::atomic<quint8> &stop) {
    const auto own=Places::adapters();
    auto places=also;
    for (const auto &a:own) if (a.ip.isPrivateUse() && !a.broadcast.isNull()) places.append(a.broadcast);
    QUdpSocket old,six; // One socket for both could not call everyone.
    if (!old.bind(QHostAddress(QHostAddress::AnyIPv4),0)) return {};
    if (std::any_of(also.begin(),also.end(),[](const QHostAddress &ip){return ip.protocol()==QAbstractSocket::IPv6Protocol;}))
        six.bind(QHostAddress(QHostAddress::AnyIPv6),0);
    QElapsedTimer clock;clock.start();
    // Someone on Tailscale can be far away, where nobody else is.
    const int rounds=also.isEmpty()?3:8;
    for (int round=0;round<rounds && !stop.load();++round) {
        for (const auto &place:places) for (const auto &tag:tags)
            (place.protocol()==QAbstractSocket::IPv6Protocol?six:old).writeDatagram(question+tag,place,Code::nearbyPort);
        for (const qint64 until=(round+1)*130;clock.elapsed()<until && !stop.load();) {
            old.waitForReadyRead(int(qMax<qint64>(1,six.isValid()?20:until-clock.elapsed())));
            if (six.isValid()) six.waitForReadyRead(1);
            for (auto *socket:{&old,&six}) while (socket->isValid() && socket->hasPendingDatagrams()) {
                QByteArray data(qMin<qint64>(socket->pendingDatagramSize(),64),0);
                QHostAddress from;
                data.resize(qMax<qint64>(0,socket->readDatagram(data.data(),data.size(),&from)));
                from.setScopeId({});
                if (data.size()!=reply.size()+18 || !data.startsWith(reply)) continue;
                const int which=int(tags.indexOf(data.mid(reply.size(),16)));
                const auto port=qFromBigEndian<quint16>(data.constData()+data.size()-2);
                // Whoever answers from elsewhere was not asked.
                if (which<0 || port<1024 || !(also.contains(from) || (Places::direct(from) && Places::reach(from,own)==Places::Reach::Yes))) continue;
                return {Places::route(from,port),which};
            }
        }
    }
    return {};
}
Answer lookUp(const QString &digits,RelayAccess relays,const QList<QHostAddress> &also,const std::atomic<quint8> &stop) {
    const auto days=Code::days(QDateTime::currentSecsSinceEpoch());
    auto other=QtConcurrent::run(&pool(),&Code::secret,digits,days[1]);
    QList<QByteArray> tags,secrets;
    for (auto secret:{Code::secret(digits,days[0]),other.result()}) {
        if (secret.size()!=transportPart+16) return {-2,{}};
        secrets.append(secret.left(transportPart));tags.append(secret.mid(transportPart));
    }
    if (stop.load()) return {-1,{}};
    // The other computer may be in the same room, even without the internet. Most
    // are not, so the relays are asked beside that unless somebody here answers at
    // once. The first one to find it ends the others, which nobody waits for.
    struct Part {std::atomic<quint8> enough{0};std::atomic_bool over{false};bool begun=false;Nearby nearby;Answer answer{-1,{}};};
    static QThreadPool searches;
    searches.setMaxThreadCount(8); // They only wait, three for each code.
    const auto parts=std::array{std::make_shared<Part>(),std::make_shared<Part>(),std::make_shared<Part>()};
    const auto &[around,near,far]=parts;
    const auto find=[relays](const std::shared_ptr<Part> &part,const QByteArray &keys,const QByteArray &route) {
        part->begun=true;
        searches.start([part,keys,route,relays]{
            QByteArray text(2048,0);
            const int size=fx_code_find(bytes(keys),size_t(keys.size()/transportPart),bytes(route),size_t(route.size()),options(relays),
                                        &part->enough,reinterpret_cast<uint8_t *>(text.data()),size_t(text.size()));
            part->answer={size,text.left(qMax(0,size))};part->over=true;
        });
    };
    const auto end=qScopeGuard([&]{for (const auto &part:parts) part->enough=1;});
    const bool here=qgetenv("FLUXDESK_RELAY_ONLY")!="1";
    if (here) searches.start([part=around,tags,also]{part->nearby=askAround(tags,also,part->enough);part->over=true;});
    else around->over=true;
    QElapsedTimer clock;clock.start();
    for (bool heard=false;;QThread::msleep(5)) {
        if (stop.load()) return {-1,{}};
        for (const auto &part:{near,far}) if (part->over && part->answer.size>0) return part->answer;
        if (around->over && !heard) {
            heard=true;
            const auto &at=around->nearby;
            qCInfo(lcSession).noquote()<<"Looks for the computer that shows a code. It"<<(at.which<0?"did not answer on this network.":"answered on this network.");
            // Two identities at one address would get in each other's way.
            if (at.which>=0) find(near,secrets[at.which],at.route);
        }
        if (!far->begun && (clock.elapsed()>=60 || (heard && !near->begun))) find(far,secrets.join(),{});
        if (heard && (!near->begun || near->over) && far->over) return near->begun?near->answer:far->answer;
    }
}
}
QString Code::create() {
    QString result;
    while (result.size()<length-1) {
        uchar value=0;
        // An operating system without random numbers cannot keep anything secret.
        if (RAND_bytes(&value,1)!=1) throw std::runtime_error("No random numbers for a connection code");
        if (value>=250 || (result.isEmpty() && value%10==0)) continue; // Every digit is equally likely.
        result+=QChar('0'+value%10);
    }
    return result+QChar('0'+check(result));
}
QString Code::digits(const QString &text) {
    QString result;
    for (const auto c:text) {
        if (c.digitValue()>=0 && c.category()==QChar::Number_DecimalDigit) result+=QChar('0'+c.digitValue());
        else if (!c.isSpace() && c.category()!=QChar::Punctuation_Dash && c.category()!=QChar::Other_Format && c!=QChar(0x2212)) return {};
    }
    return result;
}
bool Code::valid(const QString &digits) {
    if (digits.size()!=length) return false;
    for (const auto c:digits) if (c<'0' || c>'9') return false;
    return !check(digits);
}
QString Code::grouped(const QString &digits) {
    QString result;
    for (int i=0;i<digits.size();++i) {
        if (i && i%4==0) result+=' ';
        result+=digits[i];
    }
    return result;
}
QString Code::trouble(const QString &digits) {
    if (digits.size()>length) return tr("A code has %1 digits. This one has %2.").arg(length).arg(digits.size());
    if (digits.size()==length && !valid(digits)) return tr("This code has a typo. Compare it with the other screen.");
    return {};
}
qint64 Code::day() {return QDateTime::currentSecsSinceEpoch()/86400;}
QList<qint64> Code::days(qint64 seconds) {
    const auto day=seconds/86400;
    return {day,seconds%86400<43200?day-1:day+1};
}
QByteArray Code::secret(const QString &digits,qint64 day) {
    // A code is short, so guessing has to be expensive: 128 MiB of memory and
    // about a third of a second for each try. The day keeps lists of all codes
    // from being worth the effort.
    QByteArray key(transportPart+16,0);
    const auto code=digits.toLatin1(),salt="FluxDesk connection code v1\n"+QByteArray::number(day);
    if (EVP_PBE_scrypt(code.constData(),size_t(code.size()),bytes(salt),size_t(salt.size()),1<<17,8,1,192*1024*1024,
                       reinterpret_cast<uchar *>(key.data()),size_t(key.size()))!=1) {
        qCWarning(lcSession)<<"Could not derive the secret of a connection code. This needs 128 MB of free memory.";
        return {};
    }
    return key;
}
CodeDesk::CodeDesk(RelayAccess relays,QObject *parent):QObject(parent),digits(Code::create()),relays(relays) {
    Link::hear();
    auto *watcher=new QFutureWatcher<QByteArray>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
        watcher->deleteLater();
        open(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run(&pool(),&Code::secret,digits,Code::day()));
}
CodeDesk::~CodeDesk() {
    // Closing waits for the endpoint.
    if (desk) pool().start([old=desk]{fx_code_close(old);});
}
void CodeDesk::open(const QByteArray &secret) {
    if (secret.size()!=transportPart+16) return void(emit failed());
    desk=fx_code_open(bytes(secret),options(relays));
    if (!desk) {qCWarning(lcSession)<<"Could not wait for people with the connection code.";return void(emit failed());}
    if (!words.isEmpty()) fx_code_offer(desk,bytes(words),size_t(words.size()));
    tag=secret.mid(transportPart);
    if (qgetenv("FLUXDESK_RELAY_ONLY")=="1") return;
    nearby=new QUdpSocket(this);
    if (!nearby->bind(QHostAddress(QHostAddress::AnyIPv4),Code::nearbyPort,QUdpSocket::ShareAddress|QUdpSocket::ReuseAddressHint)) {
        qCInfo(lcSession).noquote()<<"The connection code can't be found on this network without the internet:"<<nearby->errorString()+".";
        nearby->deleteLater();nearby=nullptr;
        return;
    }
    connect(nearby,&QUdpSocket::readyRead,this,[this]{answerNearby(nearby,false);});
    // Tailscale can be without IPv4. Nobody misses this where there is no IPv6.
    auto *six=new QUdpSocket(nearby);
    if (six->bind(QHostAddress(QHostAddress::AnyIPv6),Code::nearbyPort,QUdpSocket::ShareAddress|QUdpSocket::ReuseAddressHint))
        connect(six,&QUdpSocket::readyRead,this,[this,six]{answerNearby(six,true);});
}
void CodeDesk::answerNearby(QUdpSocket *from,bool six) {
    while (from->hasPendingDatagrams()) {
        QByteArray data(qMin<qint64>(from->pendingDatagramSize(),64),0);
        QHostAddress who;quint16 port=0;
        data.resize(qMax<qint64>(0,from->readDatagram(data.data(),data.size(),&who,&port)));
        // Only to those who know the code, and no more than they sent.
        const auto place=fx_code_port(desk,six);
        if (!place || data.size()!=question.size()+16 || !data.startsWith(question) ||
            CRYPTO_memcmp(data.constData()+question.size(),tag.constData(),16)) continue;
        char at[2];qToBigEndian(place,at);
        from->writeDatagram(reply+tag+QByteArray(at,2),who,port);
    }
}
void CodeDesk::offer(const QString &invitation) {
    words=invitation.toUtf8();
    if (desk) fx_code_offer(desk,bytes(words),size_t(words.size()));
}
void CodeSearch::start(const QString &digits,RelayAccess relays,const QList<QHostAddress> &also) {
    cancel();
    Link::hear();
    stop=std::make_shared<std::atomic<quint8>>(quint8(0));
    auto *watcher=new QFutureWatcher<Answer>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,mine=stop]{
        watcher->deleteLater();
        if (mine->load()) return;
        const auto answer=watcher->result();
        if (answer.size>0) emit found(QString::fromUtf8(answer.text));
        else emit failed(answer.size==-2?Problem::Offline:answer.size==-3?Problem::NoWay:Problem::NotFound);
    });
    watcher->setFuture(QtConcurrent::run(&pool(),[digits,relays,also,mine=stop]{return lookUp(digits,relays,also,*mine);}));
}
void CodeSearch::cancel() {
    if (stop) stop->store(1);
    stop.reset();
}
}
