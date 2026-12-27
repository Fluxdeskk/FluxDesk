#include "knock.h"
#include "link.h"
#include "log.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QFutureWatcher>
#include <QMessageAuthenticationCode>
#include <QMetaEnum>
#include <QNetworkProxy>
#include <QTimer>
#include <QtConcurrentRun>
#include <QtEndian>
#include <openssl/crypto.h>
#include <openssl/rand.h>

namespace flux {
namespace Front {
QByteArray message(char kind,const QByteArray &content) {
    char size[2];
    qToBigEndian(quint16(content.size()+1),size);
    return QByteArray(size,2)+kind+content;
}
bool take(QByteArray &buffer,char &kind,QByteArray &content) {
    kind=0;
    if (buffer.size()<2) return true;
    const int size=qFromBigEndian<quint16>(buffer.constData());
    if (size<1 || size>longest) return false;
    if (buffer.size()<2+size) return true;
    kind=buffer[2];content=buffer.mid(3,size-1);
    buffer.remove(0,2+size);
    return true;
}
QByteArray mark(const QByteArray &hostKey,const QByteArray &random) {
    return QMessageAuthenticationCode::hash("FluxDesk address v1\n"+random,hostKey,QCryptographicHash::Sha256).left(16);
}
QByteArray farMark(const QByteArray &internet,const QByteArray &local,const QByteArray &random) {
    return mark(internet.size()==32?internet:QCryptographicHash::hash("FluxDesk no other identity"+local,QCryptographicHash::Sha256),random);
}
Pake::Secret vouched() {
    const auto part=[](const char *text){return QCryptographicHash::hash(text,QCryptographicHash::Sha256);};
    return {part("FluxDesk account v1 w0"),part("FluxDesk account v1 w1")};
}
QByteArray context(Way way,const QByteArray &hello,const QByteArray &greeting) {
    return "FluxDesk address v1\n"+QByteArray(1,char(way))+hello+greeting;
}
}
namespace {
// A name in a far network and a computer that wakes up take their time.
constexpr int patience=12000;
}
Knock::Knock(QObject *parent):QObject(parent),deadline(new QTimer(this)) {
    deadline->setSingleShot(true);
    connect(deadline,&QTimer::timeout,this,[this]{fail(line && !entering?Problem::Other:Problem::Silent);});
}
Knock::~Knock() {drop();}
bool Knock::there(const QString &text,const std::atomic<quint8> &stop) {
    const auto place=Places::typed(text);
    if (!place) return false;
    for (const auto &ip:Places::find(place->host).mid(0,2)) {
        if (stop.load()) return false;
        QTcpSocket socket;
        socket.setProxy(QNetworkProxy::NoProxy);
        socket.connectToHost(ip,place->port?place->port:Front::port);
        if (!socket.waitForConnected(2500)) continue;
        QByteArray random(16,0),buffer,content;
        RAND_bytes(reinterpret_cast<uchar *>(random.data()),16);
        socket.write(Front::message('H',Front::name+QByteArray(1,char(Front::version))+random));
        for (char kind=0;!stop.load();) {
            if (!Front::take(buffer,kind,content)) break;
            if (kind) return kind=='G' && content.startsWith(Front::name);
            if (!socket.waitForReadyRead(2500)) break;
            buffer+=socket.read(Front::longest);
        }
    }
    return false;
}
void Knock::drop() {
    ++round;
    deadline->stop();
    if (line) calls.append(std::exchange(line,nullptr));
    for (auto *socket:std::exchange(calls,{})) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    buffer.clear();prover.reset();question.reset();sealed=0;
    for (auto *secret:{&sending,&receiving,&secretKey}) {
        if (!secret->isEmpty()) OPENSSL_cleanse(secret->data(),size_t(secret->size()));
        secret->clear();
    }
    password.fill(QChar(0));password.clear();
}
void Knock::cancel() {drop();entering=asking=false;}
void Knock::fail(Problem problem) {
    qCInfo(lcSession).noquote()<<"No access by the address"<<typed.text()+":"<<QMetaEnum::fromType<Problem>().valueToKey(int(problem));
    cancel();
    emit failed(problem);
}
void Knock::start(const Places::Typed &place) {
    cancel();
    typed=place;addresses.clear();at.clear();greeting.clear();marks.clear();device={};flags=0;pause=0;
    deadline->start(patience);
    auto *work=new QFutureWatcher<QList<QHostAddress>>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,mine=round]{
        work->deleteLater();
        if (mine!=round) return;
        addresses=work->result().mid(0,4);
        if (!addresses.isEmpty()) return dial();
        const auto ip=typed.ip();
        fail(ip.isNull()?Problem::Unknown:Places::tailscale(ip)?Problem::NoTailscale:Problem::Internet);
    });
    work->setFuture(QtConcurrent::run([host=place.host]{return Places::find(host);}));
}
// All addresses at once. The first computer that answers is the one.
void Knock::dial() {
    random.resize(16);
    if (RAND_bytes(reinterpret_cast<uchar *>(random.data()),16)!=1) return fail(Problem::Failed);
    hello=Front::name+QByteArray(1,char(Front::version))+random;
    deadline->start(patience);
    for (const auto &ip:addresses) {
        auto *socket=new QTcpSocket(this);
        socket->setProxy(QNetworkProxy::NoProxy);
        calls.append(socket);
        connect(socket,&QTcpSocket::connected,this,[this,socket]{connected(socket);});
        connect(socket,&QTcpSocket::errorOccurred,this,[this,socket](QAbstractSocket::SocketError){
            if (socket==line) {
                // It hung up. With an answer still in the buffer, that comes first.
                if (socket->bytesAvailable()) read();
                if (socket==line) fail(flags || entering?Problem::Failed:Problem::Other);
                return;
            }
            calls.removeAll(socket);socket->deleteLater();
            if (calls.isEmpty() && !line) fail(Problem::Silent);
        });
        socket->connectToHost(ip,typed.port?typed.port:Front::port);
    }
}
void Knock::connected(QTcpSocket *socket) {
    if (line) return;
    // On a Mac Qt calls a connection that is refused at once connected first, with nobody at the other end. Its error follows.
    if (!socket->peerPort()) return;
    calls.removeAll(socket);line=socket;
    for (auto *other:std::exchange(calls,{})) {other->disconnect(this);other->abort();other->deleteLater();}
    at=socket->peerAddress();
    connect(line,&QTcpSocket::readyRead,this,&Knock::read);
    line->write(Front::message('H',hello));
}
void Knock::read() {
    const int mine=round;
    buffer+=line->read(4*Front::longest);
    while (mine==round) {
        char kind;QByteArray content;
        if (!Front::take(buffer,kind,content)) return fail(Problem::Other);
        if (!kind) return;
        if (!handle(kind,content) && mine==round) return fail(entering?Problem::Failed:Problem::Other);
    }
}
bool Knock::is(const QByteArray &hostKey) const {
    return hostKey.size()==32 && marks.size()==32 && marks.contains(Front::mark(hostKey,random));
}
bool Knock::handle(char kind,const QByteArray &content) {
    if (kind=='N') {
        if (content.size()!=3 || !entering) return false;
        pause=qMin<int>(qFromBigEndian<quint16>(content.constData()+1),3600);
        switch (quint8(content[0])) {
        case Front::Wrong: fail(Problem::Wrong);return true;
        case Front::Wait: fail(Problem::Wait);return true;
        case Front::InUse: fail(Problem::InUse);return true;
        case Front::Closed: fail(Problem::Nothing);return true;
        case Front::Code: fail(Problem::Code);return true;
        case Front::Declined: fail(Problem::Declined);return true;
        }
        return false;
    }
    if (kind=='G' && greeting.isEmpty()) {
        const int head=int(Front::name.size());
        if (content.size()!=head+2+32+Pake::saltSize+2 || !content.startsWith(Front::name) || quint8(content[head])!=Front::version) return false;
        greeting=content;flags=quint8(content[head+1]);marks=content.mid(head+2,32);salt=content.mid(head+34,Pake::saltSize);
        pause=qMin<int>(qFromBigEndian<quint16>(content.constData()+content.size()-2),3600);
        if (!anywhere && !Places::tailscale(at)) flags&=quint8(~Front::Account);
        if (!entering) {
            // Whoever is here may need a while to type the password.
            const auto keep=greeting;
            drop();greeting=keep;
            emit answered();
            return true;
        }
        if (flags&Front::Busy) {fail(Problem::InUse);return true;}
        if (asking) {
            question=std::make_unique<Asking>();
            if (!(flags&Front::Asks)) {fail(Problem::Nothing);return true;}
            if (!question->valid()) return false;
            line->write(Front::message('S',QByteArray(1,char(Front::ByAsking))+question->promise()));
            return true;
        }
        if (password.isEmpty()) {
            if (!(flags&Front::Account)) {fail(Problem::Nothing);return true;}
            prove(Front::vouched());
            return true;
        }
        if (!(flags&Front::Password)) {fail(Problem::Nothing);return true;}
        if (pause) {fail(Problem::Wait);return true;}
        auto *work=new QFutureWatcher<Pake::Secret>(this);
        connect(work,&QFutureWatcherBase::finished,this,[this,work,mine=round]{
            work->deleteLater();
            if (mine==round) prove(work->result());
        });
        work->setFuture(QtConcurrent::run([text=password,salt=salt]{return Pake::secret(text,salt);}));
        return true;
    }
    if (kind=='A' && question && sending.isEmpty()) {
        const auto result=question->finish(content,question->share(),question->promise(),hello+greeting);
        if (!result) return false;
        sending=Pake::direction(result->key,"FluxDesk address viewer");
        receiving=Pake::direction(result->key,"FluxDesk address host");
        line->write(Front::message('P',question->share()+question->opening()+Pake::seal(sending,sealed++,Saved::ownLabel())));
        deadline->start((Front::patience+10)*1000);
        emit digits(result->digits);
        return true;
    }
    if (kind=='A' && prover && sending.isEmpty()) {
        const auto proof=prover->finish(content);
        // The computer proves first. Without that, someone else is in between
        // or the password is another one, and which of them nobody can tell.
        if (proof.isEmpty()) {fail(Problem::Wrong);return true;}
        sending=Pake::direction(prover->key(),"FluxDesk address viewer");
        receiving=Pake::direction(prover->key(),"FluxDesk address host");
        prover.reset();
        line->write(Front::message('P',proof));
        return true;
    }
    if (kind=='I' && asking && !receiving.isEmpty()) {
        QByteArray text;
        if (!Pake::open(receiving,0,content,text)) return false;
        const auto invitation=QString::fromUtf8(text);
        if (!Invite::parse(invitation).valid()) return false;
        cancel();
        emit invited(invitation);
        return true;
    }
    if (kind=='K' && !asking && !receiving.isEmpty() && device.key.isEmpty()) {
        QByteArray info;
        if (!Pake::open(receiving,0,content,info)) return false;
        device=Saved::fromHost(info);
        secretKey=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),device.key);
        const auto key=Saved::publicKey(secretKey);
        if (device.key.isEmpty() || key.isEmpty()) return false;
        const bool code=(flags&Front::Second) && !password.isEmpty() && !ignoring;
        if (code) line->write(Front::message('C',Pake::seal(sending,sealed++,second.toLatin1().leftJustified(6,'0',true))));
        line->write(Front::message('V',Pake::seal(sending,sealed++,key+QByteArray(1,char(remember))+Saved::ownLabel())));
        return true;
    }
    if (kind=='O' && !device.key.isEmpty()) {
        QByteArray until;
        if (!Pake::open(receiving,1,content,until) || until.size()!=8) return false;
        auto result=device;
        // Clocks differ, so only how long it lasts counts.
        const auto lasts=qFromBigEndian<qint64>(until.constData());
        if (lasts<0 || lasts>366*86400) return false;
        result.until=lasts?QDateTime::currentSecsSinceEpoch()+lasts:0;
        result.place=typed.text();
        cancel();
        emit admitted(result);
        return true;
    }
    return false;
}
void Knock::prove(const Pake::Secret &secret) {
    const auto way=password.isEmpty()?Front::ByAccount:Front::ByPassword;
    prover=std::make_unique<Pake::Prover>(secret,Front::context(way,hello,greeting));
    const auto share=prover->share();
    if (share.isEmpty()) return fail(Problem::Failed);
    line->write(Front::message('S',QByteArray(1,char(way))+share));
}
void Knock::enter(const QString &text,bool keep,const QString &code) {
    cancel();
    greeting.clear();device={};
    entering=true;asking=asked=false;remember=keep;password=text;second=code;
    begin();
}
void Knock::ask() {
    cancel();
    greeting.clear();device={};
    entering=asking=asked=true;password.clear();second.clear();
    begin();
}
void Knock::begin() {
    // Once it answered, the same address will again.
    if (!at.isNull()) addresses={at};
    if (addresses.isEmpty()) return fail(Problem::Silent);
    dial();
}
}
