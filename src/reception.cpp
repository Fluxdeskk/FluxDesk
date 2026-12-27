#include "reception.h"
#include "log.h"
#include "tailscale.h"
#include <QDateTime>
#include <QNetworkProxy>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtEndian>
#include <openssl/rand.h>
#include <algorithm>

namespace flux {
namespace {
constexpr int mostGuests=16,mostFromOne=4,patience=20000;
}
struct Reception::Guest {
    QTcpSocket *socket=nullptr;
    QByteArray buffer,hello,greeting,sending,receiving;
    QString account;    // Whose computer it is, if that is one we let in.
    Front::Way way=Front::ByPassword;
    std::unique_ptr<Pake::Verifier> verifier;
    enum class Step { Hello, Asking, Share, Proof, Card, Done } step=Step::Hello;
};
Reception::Reception(QObject *parent):QObject(parent),clock([]{return QDateTime::currentSecsSinceEpoch();}) {
    whois=[this](QObject *context,const QHostAddress &from,quint16 port,const QHostAddress &here,std::function<void(QString)> then) {
        // Only a connection that arrived through Tailscale says whose it is.
        // One from this very computer is of any of its accounts and programs,
        // while Tailscale would name the person who set it up.
        const auto own=Places::adapters();
        if (!Places::tailscale(from) || !Places::tailscale(here) || from==here ||
            std::any_of(own.begin(),own.end(),[&](const Places::Adapter &a){return a.ip.isEqual(from,QHostAddress::TolerantConversion);})) return then({});
        Tailscale::whois(context,from,port,house.trusted,std::move(then));
    };
}
Reception::~Reception() {
    for (auto *guest:std::exchange(guests,{})) {guest->socket->disconnect(this);guest->socket->abort();delete guest;}
}
bool Reception::listening() const {return server && server->isListening();}
quint16 Reception::port() const {return server?server->serverPort():0;}
void Reception::update(const House &now) {
    const bool changed=house.rules.pack()!=now.rules.pack() || house.local!=now.local;
    house=now;
    // Whoever is in the middle of it came under other rules.
    if (changed || !house.open()) for (auto *guest:QSet<Guest *>(guests)) leave(guest);
    if (!house.open()) {
        delete std::exchange(server,nullptr);
        told=false;
        return;
    }
    if (listening()) return;
    if (!server) {
        server=new QTcpServer(this);
        server->setProxy(QNetworkProxy::NoProxy);
        server->setMaxPendingConnections(mostGuests);
        connect(server,&QTcpServer::newConnection,this,&Reception::arrive);
    }
    // Some systems have no IPv6 at all.
    if (server->listen(ip_,port_) || (ip_==QHostAddress(QHostAddress::Any) && server->listen(QHostAddress::AnyIPv4,port_))) {
        qCInfo(lcAccess).noquote()<<"Answers computers that connect by address on port"<<server->serverPort()
                                  <<(house.rules.password.valid()?"with a password":"without a password")<<"and"<<house.rules.accounts.size()<<"Tailscale account(s).";
        told=false;
    } else if (!std::exchange(told,true))
        qCWarning(lcAccess).noquote()<<"This computer can't be reached by its address, as port"<<port_<<"is not free:"<<server->errorString()+".";
}
void Reception::arrive() {
    while (auto *socket=server?server->nextPendingConnection():nullptr) {
        const auto from=socket->peerAddress();
        // Not even a computer with a public address answers the internet.
        const bool near=from.isLoopback() || Places::direct(from) || Places::reach(from)==Places::Reach::Yes;
        const auto same=std::count_if(guests.begin(),guests.end(),[place=Entrance::Tries::place(from)](const Guest *g){
            return Entrance::Tries::place(g->socket->peerAddress())==place;
        });
        if (!near || guests.size()>=mostGuests || same>=mostFromOne) {
            qCInfo(lcAccess).noquote()<<"Turned away"<<from.toString()<<(near?"because too many are asking at once.":"because it is not on a private network.");
            socket->abort();socket->deleteLater();
            continue;
        }
        auto *guest=new Guest;
        guest->socket=socket;
        guests.insert(guest);
        socket->setReadBufferSize(4*Front::longest);
        connect(socket,&QTcpSocket::readyRead,this,[this,guest]{read(guest);});
        connect(socket,&QTcpSocket::disconnected,this,[this,guest]{leave(guest);});
        // Nobody holds a place without saying anything.
        QTimer::singleShot(patience,socket,[this,guest]{leave(guest);});
        read(guest);
    }
}
void Reception::leave(Guest *guest) {
    if (!guests.remove(guest)) return;
    // Our proof already tells whoever asks that the password is wrong, so they hang up here.
    if (guest->step==Guest::Step::Proof && guest->way==Front::ByPassword) refuse(guest);
    guest->socket->disconnect(this);
    guest->socket->abort();
    guest->socket->deleteLater();
    delete guest;
}
void Reception::refuse(Guest *guest) {
    const auto from=guest->socket->peerAddress().toString();
    qCWarning(lcAccess).noquote()<<"Someone at"<<from<<"does not have the password of this computer.";
    emit refused(from);
}
void Reception::decline(Guest *guest,quint8 why,int seconds) {
    char pause[2];
    qToBigEndian(quint16(qBound(0,seconds,3600)),pause);
    guest->step=Guest::Step::Done;
    guest->socket->write(Front::message('N',QByteArray(1,char(why))+QByteArray(pause,2)));
    guest->socket->disconnectFromHost(); // Once that is on its way.
}
void Reception::read(Guest *guest) {
    guest->buffer+=guest->socket->read(4*Front::longest);
    if (guest->buffer.size()>4*Front::longest) return leave(guest); // Nobody has that much to say.
    while (guests.contains(guest) && guest->step!=Guest::Step::Asking) {
        char kind;QByteArray content;
        if (!Front::take(guest->buffer,kind,content)) return leave(guest);
        if (!kind || guest->step==Guest::Step::Done) return;
        if (!handle(guest,kind,content)) return leave(guest);
    }
}
void Reception::greet(Guest *guest) {
    const auto wait=tries.wait(guest->socket->peerAddress(),clock());
    quint8 flags=0;
    if (house.rules.password.valid()) flags|=Front::Password;
    if (house.code) flags|=Front::ShowsCode;
    if (!guest->account.isEmpty()) flags|=Front::Account;
    if (house.busy) flags|=Front::Busy;
    const auto random=guest->hello.right(16);
    QByteArray nothing(16,0);
    RAND_bytes(reinterpret_cast<uchar *>(nothing.data()),16);
    char pause[2];
    qToBigEndian(quint16(wait),pause);
    guest->greeting=Front::name+char(Front::version)+char(flags)+Front::mark(house.local,random)+
        (house.internet.size()==32?Front::mark(house.internet,random):nothing)+
        (house.rules.password.valid()?house.rules.password.salt:nothing)+QByteArray(pause,2);
    guest->step=Guest::Step::Share;
    guest->socket->write(Front::message('G',guest->greeting));
}
bool Reception::handle(Guest *guest,char kind,const QByteArray &content) {
    using Step=Guest::Step;
    const auto from=guest->socket->peerAddress();
    if (kind=='H' && guest->step==Step::Hello) {
        if (content.size()!=Front::name.size()+17 || !content.startsWith(Front::name) || !content[Front::name.size()]) return false;
        guest->hello=content;
        guest->step=Step::Asking;
        if (house.rules.accounts.isEmpty()) {
            greet(guest);
            return true;
        }
        const auto address=from.toString();
        const auto now=clock();
        if (const auto it=known.constFind(address);it!=known.constEnd() && it->at<=now && now-it->at<10) {
            if (house.rules.accounts.contains(it->account)) guest->account=it->account;
            greet(guest);
            return true;
        }
        // It may leave in the meantime, and the answer still counts for the next.
        whois(this,from,guest->socket->peerPort(),guest->socket->localAddress(),
              [this,guest,address,socket=QPointer<QTcpSocket>(guest->socket)](const QString &account){
            if (known.size()>=256) known.clear();
            known.insert(address,{account,clock()});
            if (!socket || !guests.contains(guest) || guest->socket!=socket || guest->step!=Guest::Step::Asking) return;
            if (house.rules.accounts.contains(account)) guest->account=account;
            greet(guest);
            read(guest);
        });
        return true;
    }
    if (kind=='S' && guest->step==Step::Share) {
        if (content.size()!=1+Pake::shareSize || quint8(content[0])>Front::ByAccount) return false;
        guest->way=Front::Way(content[0]);
        const bool password=guest->way==Front::ByPassword;
        if (password?!house.rules.password.valid():guest->account.isEmpty()) {decline(guest,Front::Closed);return true;}
        if (house.busy) {decline(guest,Front::InUse);return true;}
        if (password) {
            if (const int wait=tries.wait(from,clock())) {decline(guest,Front::Wait,wait);return true;}
            // Our proof tells whether the guess was right, so it counts now.
            tries.begin(from,clock());
        }
        guest->verifier=std::make_unique<Pake::Verifier>(password?house.rules.password:Pake::record(Front::vouched(),QByteArray(Pake::saltSize,0)),
                                                         Front::context(guest->way,guest->hello,guest->greeting));
        const auto answer=guest->verifier->answer(content.mid(1));
        if (answer.isEmpty()) return false;
        guest->step=Step::Proof;
        guest->socket->write(Front::message('A',answer));
        return true;
    }
    if (kind=='P' && guest->step==Step::Proof) {
        if (!guest->verifier->finish(content)) {
            if (guest->way==Front::ByPassword) refuse(guest);
            decline(guest,Front::Wrong);
            return true;
        }
        if (guest->way==Front::ByPassword) tries.right(from);
        guest->sending=Pake::direction(guest->verifier->key(),"FluxDesk address host");
        guest->receiving=Pake::direction(guest->verifier->key(),"FluxDesk address viewer");
        guest->verifier.reset();
        // The address that just worked comes first, then the others.
        QList<QHostAddress> own{guest->socket->localAddress()};
        for (const auto &a:Places::adapters()) if (!own.contains(a.ip)) own.append(a.ip);
        guest->step=Step::Card;
        guest->socket->write(Front::message('K',Pake::seal(guest->sending,0,Saved::hostInfo(house.local,true,own))));
        return true;
    }
    if (kind=='V' && guest->step==Step::Card) {
        QByteArray card;
        if (!Pake::open(guest->receiving,0,content,card) || card.size()<34 || card.size()>33+64) return false;
        auto device=house.rules.device();
        device.key=card.left(32);
        device.name=Saved::cleaned(QString::fromUtf8(card.mid(33)));
        // Tailscale is asked again each time, so nothing has to last.
        const bool lasts=guest->way==Front::ByPassword && card[32]==1;
        const qint64 seconds=lasts?0:Saved::comeBackSeconds;
        device.until=seconds?QDateTime::currentSecsSinceEpoch()+seconds:0;
        if (house.busy || !admit || !admit(device)) {
            decline(guest,house.busy?Front::InUse:Front::Failed);
            return true;
        }
        qCInfo(lcAccess).noquote()<<device.name<<"("+Log::fingerprint(device.key)+") at"<<from.toString()<<"came in with"
                                  <<(guest->way==Front::ByPassword?QString("the password."):"the Tailscale account "+guest->account+".");
        emit entered(device.name,guest->way==Front::ByPassword?QString():guest->account);
        char until[8];
        qToBigEndian(seconds,until);
        guest->step=Step::Done;
        guest->socket->write(Front::message('O',Pake::seal(guest->sending,1,QByteArray(until,8))));
        guest->socket->disconnectFromHost();
        return true;
    }
    return false;
}
}
