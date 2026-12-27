// Waking a computer over the network: the call itself, which cards count, and
// what a session tells: only to saved devices that may use the computer, and
// a call for another computer only from them. Real connections on this
// computer with made-up cards. Nothing here wakes anything.
#include "hostcontrol.h"
#include "link.h"
#include "saveddevices.h"
#include "wake.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QSslSocket>
#include <QStandardPaths>
#include <QThread>
#include <QUdpSocket>
#include <stdexcept>
using namespace flux;
namespace W=HostWire;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
Wake::Card card(const char *mac,const char *ip,int bits=24) {return {QByteArray::fromHex(mac),QHostAddress(QString(ip)),bits};}
void words() {
    const QList<Wake::Card> two{card("001122334455","192.168.1.20"),card("a0b0c0d0e0f0","10.1.2.3",16)};
    const auto data=Wake::pack(two);
    check(data.size()==22 && Wake::unpack(data)==two,"cards do not read back");
    check(Wake::unpack({})->isEmpty() && Wake::pack({}).isEmpty(),"no cards");
    check(Wake::pack(two+two+two).size()==44,"more cards than one message has");
    const auto broken=[&](int at,char value){auto x=data;x[at]=value;return x;};
    // For everyone, without a number, and a network that is none.
    for (const auto &bad:{data.chopped(1),data+'x',data.repeated(3),broken(0,char(0xff)),broken(0,1),QByteArray(11,0),broken(10,0),broken(10,7),broken(10,31),broken(10,char(255))})
        check(!Wake::unpack(bad),"damaged cards were read");
    // Where every computer has a public address, a card can be called there only, and the others still count.
    for (const char *ip:{"129.187.5.4","100.72.3.9","203.0.113.7","224.0.0.1"}) {
        const auto read=Wake::unpack(Wake::pack({card("001122334455",ip),two[1]}));
        check(read && read->size()==2 && read->first().mac==two[0].mac && !read->first().ip.toIPv4Address() && read->last()==two[1],"a card with a public address");
    }
    auto far=data;far.replace(6,4,QByteArray::fromHex("08080808"));
    check(Wake::unpack(far) && *Wake::unpack(far)==two.mid(1),"a card somewhere on the internet counts");
    const auto packet=Wake::packet(two[0].mac);
    check(packet.size()==102 && packet.startsWith(QByteArray(6,char(0xff))) && packet.mid(6)==two[0].mac.repeated(16),"the call has another form than cards listen for");
    for (const auto &c:Wake::own()) check(c.mac.size()==6 && c.bits>=8 && c.ip.protocol()==QAbstractSocket::IPv4Protocol,"a card of this computer");
    // The call reaches the network, and so this computer as well.
    QUdpSocket ear;
    check(ear.bind(QHostAddress(QHostAddress::AnyIPv4),0),"a port");
    Wake::ports={ear.localPort()};
    if (!Wake::call({two[0]})) {qInfo()<<"This computer has no network to call on.";return;}
    check(until(3000,[&]{return ear.hasPendingDatagrams();}),"the call does not go out");
    QByteArray heard(ear.pendingDatagramSize(),0);ear.readDatagram(heard.data(),heard.size());
    check(heard==packet,"something else goes out");
}
struct Still final : Capture {
    QImage image;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> still(const flux::Display &d,int,Sound) {return std::make_unique<Still>(d);}
QByteArray secretOf(char c) {return QByteArray(32,c);}
struct Visit {
    Link host{&still,{},[](const flux::Display &,Input){}};
    Link viewer;
    QByteArray told;
    int calls=0;
    QList<Wake::Card> called;
    bool live=false,ended=false;
    Abilities shared=0;
    explicit Visit(bool control,bool saved=true,Abilities viewers=~Abilities(0)) {
        // The first one has a public address, as in some universities. That must not end the session.
        host.cardSource=[]{return QList<Wake::Card>{card("001122334455","129.187.5.4"),card("001122334466","192.168.1.20")};};
        host.caller=[this](const QList<Wake::Card> &cards){++calls;called=cards;};
        viewer.limitAbilities(viewers);
        QObject::connect(&viewer,&Link::cardsTold,&viewer,[this](const QByteArray &cards){told=cards;});
        QObject::connect(&viewer,&Link::started,&viewer,[this]{live=true;});
        QObject::connect(&viewer,&Link::finished,&viewer,[this]{ended=true;});
        QObject::connect(&viewer,&Link::abilitiesChanged,&viewer,[this](Abilities now){shared=now;});
        QObject::connect(&viewer,&Link::frame,&viewer,[this](int id,const Picture &p){viewer.presented(id,p.sequence);});
        Config cfg;
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.mbps=40;cfg.control=control;cfg.relays=RelayAccess::Disabled;
        cfg.screens={{"one","One",{0,0,640,360},{640,360}}};
        if (saved) {
            QObject::connect(&host,&Link::returning,&host,[this,cfg]{host.acceptSaved(cfg);});
            const auto mine=Saved::publicKey(secretOf('h'));
            host.openSaved(Saved::port(mine),secretOf('h'),Saved::publicKey(secretOf('v')),RelayAccess::Disabled);
            viewer.openSaved(0,secretOf('v'),mine,RelayAccess::Disabled,{QHostAddress::LocalHost});
        } else {
            QObject::connect(&host,&Link::pending,&host,&Link::approve);
            QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
            host.host(cfg,QHostAddress::LocalHost,0);
        }
        check(until(30000,[this]{return live && shared;}),"no session");
    }
    ~Visit() {viewer.stop();host.stop();}
};
void sessions() {
    const auto asleep=Wake::pack({card("a0b0c0d0e0f0","192.168.1.77")});
    {
        Visit v(true);
        check(until(4000,[&]{return !v.told.isEmpty();}) && Wake::unpack(v.told)->first().mac==QByteArray::fromHex("001122334455"),"a saved device does not hear how to wake this computer");
        v.viewer.wakeThere(asleep);
        check(until(4000,[&]{return v.calls==1;}) && Wake::pack(v.called)==asleep,"it does not call the other computer");
        // A flood of them is one call.
        for (int i=0;i<200;++i) v.viewer.wakeThere(asleep);
        check(!until(1200,[&]{return v.calls>1 || v.ended;}),"every wish is a call, or too many end the session");
        v.viewer.wakeThere("nonsense");v.viewer.wakeThere({});
        check(!until(500,[&]{return v.ended;}),"it sent something damaged");
    }
    // Someone who may only watch, a visitor with an invitation, and an earlier version.
    for (int kind=0;kind<3;++kind) {
        Visit v(kind!=0,kind!=1,kind==2?~Abilities(Wakes):~Abilities(0));
        v.viewer.wakeThere(asleep);
        check(!until(1500,[&]{return !v.told.isEmpty() || v.calls || v.ended;}) && !(v.shared&Wakes),"someone else hears of the network cards here, or calls from here");
    }
}
}
int main(int argc,char **argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxWakeCheck");
    QSslSocket::setActiveBackend("openssl");
    try {
        words();sessions();
        qInfo()<<"Waking computers passed";
    } catch (const std::exception &e) {
        qCritical()<<"Failed:"<<e.what();
        return 1;
    }
    return 0;
}
