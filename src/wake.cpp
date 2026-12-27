#include "wake.h"
#include "log.h"
#include "places.h"
#include <QNetworkInterface>
#include <QUdpSocket>
#include <QtEndian>

namespace flux::Wake {
namespace {
constexpr int cardBytes=11;
// A real card has a number of its own, and not one for a group or for everyone.
bool real(const QByteArray &mac) {return mac.size()==6 && !(mac[0]&1) && mac!=QByteArray(6,0);}
QHostAddress everyoneAt(const Card &card) {
    return QHostAddress(card.ip.toIPv4Address()|(card.bits>=32?0:~0u>>card.bits));
}
}
QList<Card> own() {
    QList<Card> wired,wireless;
    for (const auto &face:QNetworkInterface::allInterfaces()) {
        const auto flags=face.flags();
        if (!flags.testFlags(QNetworkInterface::IsUp|QNetworkInterface::IsRunning) || flags.testAnyFlags(QNetworkInterface::IsLoopBack|QNetworkInterface::IsPointToPoint)) continue;
        if (face.type()!=QNetworkInterface::Ethernet && face.type()!=QNetworkInterface::Wifi) continue;
        const auto mac=QByteArray::fromHex(face.hardwareAddress().remove(':').toLatin1());
        // Those that software makes up carry this mark, as for virtual machines. Nothing listens there during sleep.
        if (!real(mac) || ((mac[0]&2) && face.type()!=QNetworkInterface::Wifi)) continue;
        for (const auto &entry:face.addressEntries()) if (entry.ip().protocol()==QAbstractSocket::IPv4Protocol && !entry.ip().isLinkLocal() &&
                                                          entry.prefixLength()>=8 && entry.prefixLength()<=30) {
            (face.type()==QNetworkInterface::Wifi?wireless:wired).append({mac,entry.ip(),entry.prefixLength()});
            break;
        }
    }
    return (wired+wireless).mid(0,mostCards);
}
QByteArray pack(const QList<Card> &cards) {
    QByteArray data;
    for (const auto &c:cards.mid(0,mostCards)) if (real(c.mac)) {
        // Some networks give every computer a public address. A card is called there as well, but never from elsewhere.
        char ip[4];
        qToBigEndian(c.ip.isPrivateUse()?c.ip.toIPv4Address():0u,ip);
        data+=c.mac+QByteArray(ip,4)+char(c.bits);
    }
    return data;
}
std::optional<QList<Card>> unpack(const QByteArray &data) {
    if (data.size()%cardBytes || data.size()>cardBytes*mostCards) return {};
    QList<Card> cards;
    for (qsizetype at=0;at<data.size();at+=cardBytes) {
        const Card c{data.mid(at,6),QHostAddress(qFromBigEndian<quint32>(data.constData()+at+6)),quint8(data[at+10])};
        if (!real(c.mac) || c.bits<8 || c.bits>30) return {};
        // Someone else told us, so nothing but a private network counts.
        if (!c.ip.toIPv4Address() || c.ip.isPrivateUse()) cards.append(c);
    }
    return cards;
}
QByteArray packet(const QByteArray &mac) {return QByteArray(6,char(0xff))+mac.repeated(16);}
int call(const QList<Card> &cards) {
    int calls=0;
    const auto here=Places::adapters();
    const auto say=[&](QUdpSocket &from,const QHostAddress &to) {
        for (const auto &c:cards) for (const quint16 port:ports) calls+=from.writeDatagram(packet(c.mac),to,port)==102;
    };
    // From each card of this computer, as the system would only use one of them.
    for (const auto &a:here) if (a.ip.protocol()==QAbstractSocket::IPv4Protocol && !a.broadcast.isNull()) {
        QUdpSocket from;
        if (!from.bind(a.ip,0)) continue;
        say(from,a.broadcast);
        say(from,QHostAddress(QHostAddress::Broadcast));
    }
    // A router on the way, as between two offices, may let a call through that names the network there.
    QUdpSocket from;
    if (from.bind(QHostAddress(QHostAddress::AnyIPv4),0)) for (const auto &c:cards) {
        if (!c.ip.toIPv4Address() || std::any_of(here.begin(),here.end(),[&](const Places::Adapter &a){return a.ip.isInSubnet(c.ip,c.bits);})) continue;
        calls+=from.writeDatagram(packet(c.mac),everyoneAt(c),ports.first())==102;
    }
    qCInfo(lcNet)<<"Called"<<cards.size()<<"network card(s) of a sleeping computer with"<<calls<<"packet(s).";
    return calls;
}
}
