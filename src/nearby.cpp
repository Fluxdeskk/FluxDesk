#include "nearby.h"
#include "guard.h"
#include "knock.h"
#include "log.h"
#include "places.h"
#include "saveddevices.h"
#include <QRandomGenerator>
#include <QSysInfo>
#include <QUdpSocket>
#include <QtEndian>

namespace flux {
namespace {
const QByteArray asks("FXNEAR1?"),tells("FXNEAR1!");
constexpr int most=64,perSecond=40; // Computers in a list, and answers.
constexpr qint64 fresh=35000000;
int system() {
#if defined(Q_OS_WIN)
    return 1;
#elif defined(Q_OS_MACOS)
    return 2;
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    return 3;
#else
    return 0;
#endif
}
}
bool Nearby::Computer::is(const QByteArray &hostKey) const {
    if (hostKey.size()!=32 || marks.size()!=32) return false;
    const auto mine=Front::mark(hostKey,random);
    return marks.left(16)==mine || marks.mid(16)==mine;
}
QString Nearby::Computer::place() const {return address.toString()+(port==Front::port?QString():':'+QString::number(port));}
QByteArray Nearby::question(const QByteArray &random) {return (asks+random).leftJustified(longest,0);}
QByteArray Nearby::answer(const QByteArray &question,int system,quint16 port,const QByteArray &local,const QByteArray &internet,const QString &name) {
    if (question.size()!=longest || !question.startsWith(asks)) return {};
    const auto random=question.mid(asks.size(),16);
    const auto other=Front::farMark(internet,local,random);
    char at[2];
    qToBigEndian(port,at);
    auto text=name.toUtf8();
    while (text.size()>longest-tells.size()-16-3-32) text=QString::fromUtf8(text).chopped(1).toUtf8();
    return tells+random+char(system)+QByteArray(at,2)+Front::mark(local,random)+other+text;
}
std::optional<Nearby::Computer> Nearby::read(const QByteArray &answer) {
    const int head=int(tells.size())+16+3+32;
    if (answer.size()<=head || answer.size()>longest || !answer.startsWith(tells)) return {};
    Computer c;
    c.random=answer.mid(tells.size(),16);
    c.system=quint8(answer[tells.size()+16]);
    c.port=qFromBigEndian<quint16>(answer.constData()+tells.size()+17);
    c.marks=answer.mid(tells.size()+19,32);
    c.name=Saved::cleaned(QString::fromUtf8(answer.mid(head)));
    if (c.system>3 || c.port<1024 || c.name.isEmpty()) return {};
    return c;
}
void NearbyDesk::update(const QByteArray &local,const QByteArray &internet,quint16 port) {
    local_=local;internet_=internet;port_=port;
    if (local.size()!=32) {delete std::exchange(socket,nullptr);told=false;return;}
    if (socket) return;
    socket=new QUdpSocket(this);
    if (!socket->bind(QHostAddress(QHostAddress::AnyIPv4),Nearby::port,QAbstractSocket::ShareAddress|QAbstractSocket::ReuseAddressHint)) {
        if (!std::exchange(told,true)) qCWarning(lcAccess).noquote()<<"Others on this network can't find this computer:"<<socket->errorString()+".";
        delete std::exchange(socket,nullptr);
        return;
    }
    told=false;second.start();
    connect(socket,&QUdpSocket::readyRead,this,&NearbyDesk::hear);
    qCInfo(lcAccess)<<"Others on this network can find this computer.";
}
void NearbyDesk::hear() {
    // Someone who sends without end must not keep the window busy. What is left comes with the next turn.
    for (int turn=0;turn<64 && socket && socket->hasPendingDatagrams();++turn) {
        QByteArray data(qMin<qint64>(socket->pendingDatagramSize(),Nearby::longest+1),0);
        QHostAddress from;
        quint16 port=0;
        data.resize(qMax<qint64>(0,socket->readDatagram(data.data(),data.size(),&from,&port)));
        from.setScopeId({});
        if (second.elapsed()>=1000) {second.start();answers=0;}
        if (data.size()!=Nearby::longest || !data.startsWith(asks) || answers>=perSecond) continue;
        // Nobody from elsewhere, and nobody whose address may not connect.
        if (!from.isLoopback()) {
            if (!Places::direct(from)) continue;
            if (!looked.isValid() || looked.elapsed()>=2000) {cards=Places::adapters();looked.start();}
            if (Places::reach(from,cards)!=Places::Reach::Yes) continue;
        }
        if (!Guard::admits(from)) continue;
        ++answers;
        socket->writeDatagram(Nearby::answer(data,system(),port_,local_,internet_,Saved::cleaned(QSysInfo::machineHostName())),from,port);
    }
}
NearbySearch::NearbySearch(QObject *parent):QObject(parent),timer(new QTimer(this)) {
    timer->setSingleShot(true);
    connect(timer,&QTimer::timeout,this,&NearbySearch::ask);
}
void NearbySearch::start() {
    if (socket) return;
    socket=new QUdpSocket(this);
    if (!socket->bind(QHostAddress(QHostAddress::AnyIPv4),0)) {delete std::exchange(socket,nullptr);return;}
    connect(socket,&QUdpSocket::readyRead,this,&NearbySearch::hear);
    round=0;
    ask();
}
void NearbySearch::stop() {
    timer->stop();
    delete std::exchange(socket,nullptr);
}
void NearbySearch::ask() {
    if (!socket) return;
    const auto now=micros();
    if (entries.removeIf([now](const Entry &e){return now-e.at>fresh;})) emit changed();
    randoms[1]=std::exchange(randoms[0],QByteArray(16,0));
    for (auto &c:randoms[0]) c=char(QRandomGenerator::system()->generate());
    const auto text=Nearby::question(randoms[0]);
    for (const auto &a:Places::adapters()) if (a.ip.isPrivateUse() && !a.broadcast.isNull()) socket->writeDatagram(text,a.broadcast,Nearby::port);
    if (self) socket->writeDatagram(text,QHostAddress(QHostAddress::LocalHost),Nearby::port);
    // The first question can get lost, and then every ten seconds is enough.
    timer->start(++round<3?600:10000);
}
void NearbySearch::hear() {
    bool news=false;
    const auto own=Places::adapters();
    for (int turn=0;turn<64 && socket && socket->hasPendingDatagrams();++turn) {
        QByteArray data(qMin<qint64>(socket->pendingDatagramSize(),Nearby::longest+1),0);
        QHostAddress from;
        data.resize(qMax<qint64>(0,socket->readDatagram(data.data(),data.size(),&from)));
        from.setScopeId({});
        auto computer=Nearby::read(data);
        if (!computer || (computer->random!=randoms[0] && computer->random!=randoms[1])) continue;
        const bool here=from.isLoopback() || std::any_of(own.begin(),own.end(),[&](const Places::Adapter &a){return a.ip==from;});
        if (here?!self:!(Places::direct(from) && Places::reach(from,own)==Places::Reach::Yes)) continue;
        computer->address=from;
        const auto it=std::find_if(entries.begin(),entries.end(),[&](const Entry &e){return e.computer.address==from && e.computer.port==computer->port;});
        if (it!=entries.end()) {news|=it->computer.name!=computer->name;*it={*computer,micros()};}
        else if (entries.size()<most) {entries.append({*computer,micros()});news=true;}
    }
    if (news) emit changed();
}
QList<Nearby::Computer> NearbySearch::found() const {
    QList<Nearby::Computer> list;
    for (const auto &e:entries) list.append(e.computer);
    std::sort(list.begin(),list.end(),[](const Nearby::Computer &a,const Nearby::Computer &b){return a.name.localeAwareCompare(b.name)<0;});
    return list;
}
}
