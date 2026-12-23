#include "code.h"
#include "language.h"
#include "link.h"
#include "log.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QNetworkInterface>
#include <QThreadPool>
#include <QUdpSocket>
#include <QtConcurrentRun>
#include <QtEndian>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdexcept>

extern "C" {
void *fx_code_open(const uint8_t *secret,int options);
void fx_code_offer(const void *,const uint8_t *text,size_t size);
quint16 fx_code_port(const void *);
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
    static QThreadPool threads;
    static const bool ready=[]{threads.setMaxThreadCount(4);return true;}();
    Q_UNUSED(ready);
    return threads;
}
struct Answer {
    int size=0;
    QByteArray text;
};
bool ours(const QHostAddress &ip) {
    if (!ip.isPrivateUse()) return false;
    for (const auto &net:QNetworkInterface::allInterfaces())
        for (const auto &entry:net.addressEntries())
            if (entry.ip().protocol()==QAbstractSocket::IPv4Protocol && ip.isInSubnet(entry.ip(),entry.prefixLength())) return true;
    return false;
}
struct Nearby {
    QByteArray route;
    int which=-1; // Of the secrets, as a code has one for each day.
};
// Ask everyone on our networks who shows this code. The answer names a port.
Nearby askAround(const QList<QByteArray> &tags,const std::atomic<quint8> &stop) {
    QUdpSocket socket;
    if (!socket.bind(QHostAddress(QHostAddress::AnyIPv4),0)) return {};
    QList<QHostAddress> places;
    for (const auto &net:QNetworkInterface::allInterfaces()) {
        if (!net.flags().testFlag(QNetworkInterface::IsUp) || net.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
        for (const auto &entry:net.addressEntries())
            if (entry.ip().isPrivateUse() && !entry.broadcast().isNull()) places.append(entry.broadcast());
    }
    QElapsedTimer clock;clock.start();
    for (int round=0;round<3 && !stop.load();++round) {
        for (const auto &place:places) for (const auto &tag:tags) socket.writeDatagram(question+tag,place,Code::nearbyPort);
        for (const qint64 until=(round+1)*130;clock.elapsed()<until && !stop.load();) {
            if (!socket.waitForReadyRead(int(qMax<qint64>(1,until-clock.elapsed())))) continue;
            while (socket.hasPendingDatagrams()) {
                QByteArray data(qMin<qint64>(socket.pendingDatagramSize(),64),0);
                QHostAddress from;
                data.resize(qMax<qint64>(0,socket.readDatagram(data.data(),data.size(),&from)));
                from=QHostAddress(from.toIPv4Address());
                if (data.size()!=reply.size()+18 || !data.startsWith(reply)) continue;
                const int which=int(tags.indexOf(data.mid(reply.size(),16)));
                const auto port=data.right(2);
                if (which<0 || qFromBigEndian<quint16>(port.constData())<1024 || !ours(from)) continue;
                char ip[4];qToBigEndian(from.toIPv4Address(),ip);
                return {QByteArray(ip,4)+port,which};
            }
        }
    }
    return {};
}
Answer lookUp(const QString &digits,RelayAccess relays,const std::atomic<quint8> &stop) {
    const auto days=Code::days(QDateTime::currentSecsSinceEpoch());
    auto other=QtConcurrent::run(&pool(),&Code::secret,digits,days[1]);
    QList<QByteArray> tags,secrets;
    for (auto secret:{Code::secret(digits,days[0]),other.result()}) {
        if (secret.size()!=transportPart+16) return {-2,{}};
        secrets.append(secret.left(transportPart));tags.append(secret.mid(transportPart));
    }
    if (stop.load()) return {-1,{}};
    // The other computer may be in the same room, even without the internet.
    const auto nearby=qgetenv("FLUXDESK_RELAY_ONLY")=="1"?Nearby():askAround(tags,stop);
    qCInfo(lcSession).noquote()<<"Looks for the computer that shows a code. It"<<(nearby.which<0?"did not answer on this network.":"answered on this network.");
    // Two identities at one address would get in each other's way.
    const auto keys=nearby.which<0?secrets.join():secrets[nearby.which];
    QByteArray text(2048,0);
    const int size=fx_code_find(bytes(keys),size_t(keys.size()/transportPart),bytes(nearby.route),size_t(nearby.route.size()),options(relays),
                                &stop,reinterpret_cast<uint8_t *>(text.data()),size_t(text.size()));
    return {size,text.left(qMax(0,size))};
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
    connect(nearby,&QUdpSocket::readyRead,this,&CodeDesk::answerNearby);
}
void CodeDesk::answerNearby() {
    while (nearby->hasPendingDatagrams()) {
        QByteArray data(qMin<qint64>(nearby->pendingDatagramSize(),64),0);
        QHostAddress from;quint16 port=0;
        data.resize(qMax<qint64>(0,nearby->readDatagram(data.data(),data.size(),&from,&port)));
        // Only to those who know the code, and no more than they sent.
        const auto place=fx_code_port(desk);
        if (!place || data.size()!=question.size()+16 || !data.startsWith(question) ||
            CRYPTO_memcmp(data.constData()+question.size(),tag.constData(),16)) continue;
        char at[2];qToBigEndian(place,at);
        nearby->writeDatagram(reply+tag+QByteArray(at,2),from,port);
    }
}
void CodeDesk::offer(const QString &invitation) {
    words=invitation.toUtf8();
    if (desk) fx_code_offer(desk,bytes(words),size_t(words.size()));
}
void CodeSearch::start(const QString &digits,RelayAccess relays) {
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
    watcher->setFuture(QtConcurrent::run(&pool(),[digits,relays,mine=stop]{return lookUp(digits,relays,*mine);}));
}
void CodeSearch::cancel() {
    if (stop) stop->store(1);
    stop.reset();
}
}
