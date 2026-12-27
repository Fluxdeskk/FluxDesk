#include "reception.h"
#include "guard.h"
#include "totp.h"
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
constexpr int freeQuestions=2,freeExchanges=2; // After the third there is a wait.
}
int Reception::Memory::Limit::wait(qint64 now) const {return now<last?0:int(std::clamp<qint64>(until-now,0,3600));}
void Reception::Memory::Limit::count(qint64 now,int free) {
    if (now<last || now-qMax(until,last)>3600) times=0;
    last=now;until=++times>free?now+qMin(3600,60<<qMin(times-free-1,6)):0;
}
void Reception::Memory::Limit::takeBack(int free) {
    times=qMax(0,times-1);
    if (times<=free) until=0;
}
struct Reception::Guest {
    QTcpSocket *socket=nullptr;
    QByteArray buffer,hello,greeting,sending,receiving;
    QString account;    // Whose computer it is, if that is one we let in.
    Front::Way way=Front::ByPassword;
    std::unique_ptr<Pake::Verifier> verifier;
    enum class Step { Hello, Asking, Share, Proof, Deciding, Card, Done } step=Step::Hello;
    bool needsCode=false,coded=false; // Of the authenticator app.
    QTimer *limit=nullptr;
    // Who asks the person here.
    std::unique_ptr<Asking> asking;
    QByteArray promise;
    quint64 question=0;
    int opened=0; // Sealed messages of theirs so far.
};
Reception::Reception(QObject *parent,std::shared_ptr<Memory> with):QObject(parent),memory(with?std::move(with):std::make_shared<Memory>()),clock([]{return QDateTime::currentSecsSinceEpoch();}) {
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
        const bool admitted=Guard::admits(from);
        const auto same=std::count_if(guests.begin(),guests.end(),[place=Entrance::Tries::place(from)](const Guest *g){
            return Entrance::Tries::place(g->socket->peerAddress())==place;
        });
        if (!near || !admitted || guests.size()>=mostGuests || same>=mostFromOne) {
            qCInfo(lcAccess).noquote()<<"Turned away"<<from.toString()<<(!near?"because it is not on a private network.":!admitted?"because its address may not connect here.":"because too many are asking at once.");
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
        guest->limit=new QTimer(socket);guest->limit->setSingleShot(true);
        connect(guest->limit,&QTimer::timeout,this,[this,guest]{leave(guest);});
        guest->limit->start(patience);
        read(guest);
    }
}
void Reception::leave(Guest *guest) {
    if (!guests.remove(guest)) return;
    // Our proof already tells whoever asks that the password is wrong, so they hang up here.
    if (guest->step==Guest::Step::Proof && guest->way==Front::ByPassword) refuse(guest);
    // Asking and leaving, again and again, keeps the person here busy as well.
    // The first time may be a mistake.
    if (guest->step==Guest::Step::Deciding) {unwelcome(guest->socket->peerAddress(),1);emit withdrawn(guest->question);}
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
    const auto wait=memory->tries.wait(guest->socket->peerAddress(),clock());
    quint8 flags=0;
    if (house.rules.password.valid()) flags|=Front::Password;
    if (house.code) flags|=Front::ShowsCode;
    if (!guest->account.isEmpty()) flags|=Front::Account;
    if (house.busy) flags|=Front::Busy;
    if (house.rules.password.valid() && !house.rules.second.isEmpty()) flags|=Front::Second;
    if (house.asks) flags|=Front::Asks;
    const auto random=guest->hello.right(16);
    QByteArray nothing(16,0);
    RAND_bytes(reinterpret_cast<uchar *>(nothing.data()),16);
    char pause[2];
    qToBigEndian(quint16(wait),pause);
    guest->greeting=Front::name+char(Front::version)+char(flags)+Front::mark(house.local,random)+
        Front::farMark(house.internet,house.local,random)+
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
    if (kind=='S' && guest->step==Step::Share && content.size()==1+Asking::promiseSize && quint8(content[0])==Front::ByAsking) {
        guest->way=Front::ByAsking;
        if (!house.asks) {decline(guest,Front::Closed);return true;}
        // One question at a time is enough for a person.
        if (house.busy || std::any_of(guests.begin(),guests.end(),[guest](const Guest *g){return g!=guest && g->way==Front::ByAsking && g->step!=Step::Done && g->step!=Step::Hello;})) {
            decline(guest,Front::InUse);
            return true;
        }
        if (const int wait=pause(from)) {decline(guest,Front::Wait,wait);return true;}
        guest->asking=std::make_unique<Asking>();
        if (!guest->asking->valid()) return false;
        guest->promise=content.mid(1);
        guest->step=Step::Proof;
        // Until a question comes of it.
        memory->exchanges.count(clock(),freeExchanges);
        guest->socket->write(Front::message('A',guest->asking->share()));
        return true;
    }
    if (kind=='P' && guest->step==Step::Proof && guest->way==Front::ByAsking) {
        const int head=Asking::shareSize+Asking::openingSize;
        const auto share=content.left(Asking::shareSize);
        // Another share than the one it promised would come from someone in between.
        if (content.size()<=head || !Asking::keeps(guest->promise,share,content.mid(Asking::shareSize,Asking::openingSize))) return false;
        const auto result=guest->asking->finish(guest->asking->share(),share,guest->promise,guest->hello+guest->greeting);
        QByteArray name;
        if (!result) return false;
        guest->sending=Pake::direction(result->key,"FluxDesk address host");
        guest->receiving=Pake::direction(result->key,"FluxDesk address viewer");
        if (!Pake::open(guest->receiving,guest->opened++,content.mid(head),name) || name.isEmpty() || name.size()>64) return false;
        guest->asking.reset();
        memory->exchanges.takeBack(freeExchanges);
        guest->step=Step::Deciding;guest->question=++questions;
        guest->limit->start(Front::patience*1000);
        qCInfo(lcAccess).noquote()<<Saved::cleaned(QString::fromUtf8(name))<<"at"<<from.toString()<<"asks to be let in.";
        emit asked({guest->question,Saved::cleaned(QString::fromUtf8(name)),from.toString(),result->digits});
        return true;
    }
    if (kind=='S' && guest->step==Step::Share) {
        if (content.size()!=1+Pake::shareSize || quint8(content[0])>Front::ByAccount) return false;
        guest->way=Front::Way(content[0]);
        const bool password=guest->way==Front::ByPassword;
        if (password?!house.rules.password.valid():guest->account.isEmpty()) {decline(guest,Front::Closed);return true;}
        if (house.busy) {decline(guest,Front::InUse);return true;}
        if (password) {
            if (const int wait=memory->tries.wait(from,clock())) {decline(guest,Front::Wait,wait);return true;}
            // Our proof tells whether the guess was right, so it counts now.
            memory->tries.begin(from,clock());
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
        // With a code beside it, the password alone is not right yet.
        guest->needsCode=guest->way==Front::ByPassword && !house.rules.second.isEmpty();
        if (guest->way==Front::ByPassword && !guest->needsCode) memory->tries.right(from);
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
    if (kind=='C' && guest->step==Step::Card && guest->needsCode && !guest->coded) {
        QByteArray code;
        if (!Pake::open(guest->receiving,guest->opened++,content,code) || code.size()!=6) return false;
        const auto step=Totp::check(house.rules.second,QString::fromLatin1(code),clock(),memory->lastCode);
        if (!step) {
            qCWarning(lcAccess).noquote()<<"Someone at"<<from.toString()<<"has the password of this computer, but not the code of the authenticator app.";
            emit refused(from.toString());
            decline(guest,Front::Code);
            return true;
        }
        memory->lastCode=*step;guest->coded=true;
        memory->tries.right(from);
        return true;
    }
    if (kind=='V' && guest->step==Step::Card) {
        // An earlier version knows no codes, and hears that this way is closed.
        if (guest->needsCode && !guest->coded) {decline(guest,Front::Closed);return true;}
        QByteArray card;
        if (!Pake::open(guest->receiving,guest->opened++,content,card) || card.size()<34 || card.size()>33+64) return false;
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
int Reception::pause(const QHostAddress &from) const {
    const auto now=clock();
    return std::max({memory->turned.value(Entrance::Tries::place(from)).wait(now),memory->questions.wait(now),memory->exchanges.wait(now)});
}
void Reception::unwelcome(const QHostAddress &from,int free) {
    if (memory->turned.size()>=256) memory->turned.clear();
    memory->turned[Entrance::Tries::place(from)].count(clock(),free);
    memory->questions.count(clock(),freeQuestions);
}
void Reception::decline(quint64 id) {
    for (auto *guest:QSet<Guest *>(guests)) if (guest->step==Guest::Step::Deciding && guest->question==id) {
        unwelcome(guest->socket->peerAddress());
        qCInfo(lcAccess).noquote()<<"The person here turned"<<guest->socket->peerAddress().toString()<<"down.";
        return decline(guest,Front::Declined);
    }
}
void Reception::later(quint64 id) {
    for (auto *guest:QSet<Guest *>(guests)) if (guest->step==Guest::Step::Deciding && guest->question==id) {
        // Nobody saw a number, so it can't be tried like that either.
        memory->exchanges.count(clock(),freeExchanges);
        return decline(guest,Front::InUse);
    }
}
bool Reception::give(quint64 id,const QString &invitation) {
    for (auto *guest:QSet<Guest *>(guests)) if (guest->step==Guest::Step::Deciding && guest->question==id) {
        memory->turned.remove(Entrance::Tries::place(guest->socket->peerAddress()));memory->questions={};
        const auto message=Front::message('I',Pake::seal(guest->sending,0,invitation.toUtf8()));
        if (message.size()>Front::longest) {decline(guest,Front::Failed);return false;}
        guest->step=Guest::Step::Done;
        guest->socket->write(message);
        guest->socket->disconnectFromHost();
        return true;
    }
    return false;
}
}
