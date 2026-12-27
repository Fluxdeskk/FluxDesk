#include "places.h"
#include <QDeadlineTimer>
#include <QHash>
#include <QHostInfo>
#include <QMutex>
#include <QNetworkInterface>
#include <QThreadPool>
#include <QWaitCondition>
#include <QtEndian>
#include <algorithm>
#include <memory>

namespace flux::Places {
namespace {
bool shared(quint32 ip) {return ip>>22==(100u<<24|64u<<16)>>22;}
QHostAddress plain(const QHostAddress &ip) {
    // A socket for both kinds names an IPv4 address as an IPv6 one.
    bool mapped=false;
    const auto old=ip.toIPv4Address(&mapped);
    return mapped?QHostAddress(old):ip;
}
QMutex guard;
QHash<QString,QList<QHostAddress>> known;
}
bool tailscale(const QHostAddress &address) {
    const auto ip=plain(address);
    if (ip.protocol()==QAbstractSocket::IPv4Protocol) return shared(ip.toIPv4Address());
    static const QHostAddress network("fd7a:115c:a1e0::");
    return ip.protocol()==QAbstractSocket::IPv6Protocol && ip.isInSubnet(network,48);
}
bool direct(const QHostAddress &address) {
    const auto ip=plain(address);
    if (ip.protocol()==QAbstractSocket::IPv4Protocol) return ip.isPrivateUse() || tailscale(ip);
    return ip.protocol()==QAbstractSocket::IPv6Protocol && ip.isUniqueLocalUnicast();
}
QList<Adapter> adapters() {
    QList<Adapter> result;
    for (const auto &net:QNetworkInterface::allInterfaces()) {
        if (!net.flags().testFlag(QNetworkInterface::IsUp) || net.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
        for (const auto &entry:net.addressEntries()) if (!entry.ip().isLinkLocal()) {
            auto ip=entry.ip();ip.setScopeId({});
            result.append({ip,entry.prefixLength(),entry.broadcast()});
        }
    }
    return result;
}
Reach reach(const QHostAddress &address,const QList<Adapter> &own) {
    const auto ip=plain(address);
    if (ip.isLoopback()) return Reach::Yes;
    for (const auto &a:own) {
        // Eight bits less is no network, but all of the internet.
        if (a.ip.protocol()!=ip.protocol() || a.prefix<8 || ip==a.broadcast) continue;
        if (ip.isInSubnet(a.ip,a.prefix)) return Reach::Yes;
    }
    // Everyone on Tailscale has an address without neighbors. Elsewhere, the
    // same addresses belong to other customers of a carrier.
    if (tailscale(ip)) return std::any_of(own.begin(),own.end(),[](const Adapter &a){return tailscale(a.ip);})?Reach::Yes:Reach::No;
    return direct(ip) && !own.isEmpty()?Reach::Perhaps:Reach::No;
}
QByteArray told(const QHostAddress &address,quint16 port) {
    const auto ip=plain(address);
    if (ip.protocol()!=QAbstractSocket::IPv4Protocol || !direct(ip) || port<1024) return {};
    auto number=ip.toIPv4Address();
    if (shared(number)) number=(number&0x00ffffff)|10u<<24;
    QByteArray result(toldSize,0);
    qToBigEndian(number,result.data());qToBigEndian(port,result.data()+4);
    return result;
}
QByteArray route(const QHostAddress &address,quint16 port) {
    const auto ip=plain(address);
    const auto bytes=ip.toIPv6Address(); // Maps an IPv4 one.
    QByteArray result(routeSize,0);
    memcpy(result.data(),&bytes,16);
    qToBigEndian(port,result.data()+16);
    return result;
}
void add(QByteArray &routes,const QByteArray &more) {
    for (int i=0;i+routeSize<=more.size() && routes.size()<mostRoutes*routeSize;i+=routeSize) {
        const auto one=more.mid(i,routeSize);
        bool there=false;
        for (int j=0;j<routes.size() && !there;j+=routeSize) there=routes.mid(j,routeSize)==one;
        if (!there) routes+=one;
    }
}
QByteArray routes(const QByteArray &told,bool *sure,const QList<Adapter> &own) {
    QByteArray near,far;
    for (int i=0;i+toldSize<=told.size();i+=toldSize) {
        const auto number=qFromBigEndian<quint32>(told.constData()+i);
        const auto port=qFromBigEndian<quint16>(told.constData()+i+4);
        QList<QHostAddress> forms{QHostAddress(number)};
        if (const auto other=(number&0x00ffffff)|100u<<24;number>>24==10 && shared(other)) forms.append(QHostAddress(other));
        for (const auto &ip:forms) if (direct(ip) && port>=1024) {
            const auto way=reach(ip,own);
            if (way!=Reach::No) add(way==Reach::Yes?near:far,route(ip,port));
        }
    }
    if (sure) *sure=!near.isEmpty();
    add(near,far);
    return near;
}
QString Typed::text() const {
    const auto name=host.contains(':')?'['+host+']':host;
    return port?name+':'+QString::number(port):name;
}
std::optional<Typed> typed(const QString &given) {
    auto text=given.trimmed();
    if (text.isEmpty() || text.size()>260) return {};
    Typed result;
    const auto number=[&](const QString &digits) {
        bool ok=false;
        const int value=digits.toInt(&ok);
        if (!ok || value<1 || value>65535 || digits.size()>5) return false;
        result.port=quint16(value);
        return true;
    };
    if (text.startsWith('[')) {
        const auto end=text.indexOf(']');
        if (end<0 || (end+1<text.size() && (text[end+1]!=':' || !number(text.mid(end+2))))) return {};
        result.host=text.mid(1,end-1);
        if (result.ip().protocol()!=QAbstractSocket::IPv6Protocol) return {};
    } else if (text.count(':')>1) {
        result.host=text;
        if (result.ip().protocol()!=QAbstractSocket::IPv6Protocol) return {};
    } else {
        const auto colon=text.indexOf(':');
        if (colon>=0 && !number(text.mid(colon+1))) return {};
        result.host=colon<0?text:text.left(colon);
    }
    if (const auto ip=result.ip();!ip.isNull()) {
        // Qt also takes 10.1 or a single number, which is a typo here.
        if (ip.protocol()==QAbstractSocket::IPv4Protocol && result.host.count('.')!=3) return {};
        if (ip.isMulticast() || ip==QHostAddress(QHostAddress::AnyIPv4) || ip==QHostAddress(QHostAddress::AnyIPv6) || ip.isBroadcast()) return {};
        return result;
    }
    // A name, in letters of any language. Digits and dashes alone are a code.
    if (result.host.endsWith('.')) result.host.chop(1);
    bool letter=false;
    for (const auto &part:result.host.split('.')) {
        if (part.isEmpty() || part.size()>63 || part.startsWith('-') || part.endsWith('-')) return {};
        for (const auto c:part) {
            letter=letter || c.isLetter();
            if (!c.isLetterOrNumber() && c!='-' && c!='_') return {};
        }
    }
    if (!letter) return {};
    return result;
}
QList<QHostAddress> find(const QString &host) {
    QList<QHostAddress> all;
    if (const QHostAddress ip(host);!ip.isNull()) all.append(ip);
    else all=QHostInfo::fromName(host).addresses();
    const auto own=adapters();
    QList<QHostAddress> result,later;
    for (auto ip:all) {
        ip=plain(ip);
        if (ip.isLinkLocal() || result.contains(ip) || later.contains(ip)) continue;
        const auto way=reach(ip,own);
        if (way==Reach::Yes) result.append(ip);
        else if (way==Reach::Perhaps) later.append(ip);
    }
    result+=later;
    const QMutexLocker lock(&guard);
    if (known.size()>64) known.clear();
    known.insert(host.toLower(),result);
    return result;
}
QList<QHostAddress> find(const QString &host,int limit) {
    if (limit<0 || !QHostAddress(host).isNull()) return find(host);
    // One search for each name, and everyone who asks meanwhile waits for it.
    struct Search {QWaitCondition over;bool done=false;};
    static QHash<QString,std::shared_ptr<Search>> running;
    static QThreadPool names;
    names.setMaxThreadCount(32); // They only wait, and a name that nobody knows takes long.
    const auto name=host.toLower();
    const QDeadlineTimer until(limit);
    QMutexLocker lock(&guard);
    auto search=running.value(name);
    if (!search) {
        running.insert(name,search=std::make_shared<Search>());
        names.start([host,name,search]{
            find(host);
            const QMutexLocker lock(&guard);
            running.remove(name);
            search->done=true;search->over.wakeAll();
        });
    }
    while (!search->done && search->over.wait(&guard,until)) {}
    return known.value(name);
}
QList<QHostAddress> found(const QString &host) {
    if (const QHostAddress ip(host);!ip.isNull()) return {plain(ip)};
    const QMutexLocker lock(&guard);
    return known.value(host.toLower());
}
}
