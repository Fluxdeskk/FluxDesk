#pragma once
#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QString>
#include <optional>

// Where a computer can be reached without a relay: at a private address, on
// Tailscale, or through another VPN. Its twin is net/src/places.rs.
//
// What computers tell each other, in links, codes, saved access and Teams, is
// a list of six bytes each: an IPv4 address and a port. FluxDesk 1.0 refuses
// the whole list if one address is not private. So an address of 100.64.0.0/10,
// where Tailscale lives, is written there as 10.64.0.0/10. An earlier version
// leaves it out, and this one tries both while it is on such a network itself.
//
// Between here and the transport a route has 18 bytes: an IPv6 address, where
// an IPv4 one is mapped into it, and the port.
namespace flux::Places {
constexpr int toldSize=6,routeSize=18,mostRoutes=8;
// 100.64.0.0/10 and fd7a:115c:a1e0::/48. A few other VPNs use the first one too.
bool tailscale(const QHostAddress &ip);
// Private to a network, so nobody can have it on the internet.
bool direct(const QHostAddress &ip);

struct Adapter {
    QHostAddress ip;
    int prefix=0;
    QHostAddress broadcast;
};
QList<Adapter> adapters(); // Those that are up, without the loopback one.
// Perhaps: a router between here and there would have to know the way, as
// with a VPN between two offices.
enum class Reach { No, Perhaps, Yes };
Reach reach(const QHostAddress &ip,const QList<Adapter> &own=adapters());

QByteArray told(const QHostAddress &ip,quint16 port); // Empty for one that can't be told.
QByteArray route(const QHostAddress &ip,quint16 port);
// Every way that a list from another computer can mean here, without those
// that surely lead nowhere. `sure`: at least one is on a network of ours.
QByteArray routes(const QByteArray &told,bool *sure=nullptr,const QList<Adapter> &own=adapters());
// Adds routes that are not in the list yet, up to what the transport takes.
void add(QByteArray &routes,const QByteArray &more);

// An address or a name that someone typed.
struct Typed {
    QString host;      // Without brackets.
    quint16 port=0;    // Zero unless it was given.
    QString text() const;
    QHostAddress ip() const {return QHostAddress(host);} // Null for a name.
};
std::optional<Typed> typed(const QString &text);
// The addresses behind it that may be dialed: on networks of ours or private.
// A name can take seconds, so call it off the main thread.
QList<QHostAddress> find(const QString &host);
// The same for whoever has other ways there as well: a name that nobody knows
// takes five seconds. After `limit` ms this gives what is known already, and
// the search goes on for the next time. Without a limit it waits.
QList<QHostAddress> find(const QString &host,int limit);
// What find() last said about this name, at once.
QList<QHostAddress> found(const QString &host);
}
