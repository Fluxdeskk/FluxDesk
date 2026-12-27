// Addresses that need no relay, and the proof of a permanent password. The
// numbers for the proof are those of RFC 9383, appendix C.
#include "link.h"
#include "pake.h"
#include "places.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
static QHostAddress ip(const char *text) {return QHostAddress(QString::fromLatin1(text));}
static QByteArray hex(const char *text) {return QByteArray::fromHex(text);}

static void kinds() {
    for (const char *yes:{"100.64.0.1","100.127.255.254","::ffff:100.100.1.1","fd7a:115c:a1e0::5"})
        check(Places::tailscale(ip(yes)) && Places::direct(ip(yes)),"An address of Tailscale was not recognized");
    for (const char *no:{"100.63.255.255","100.128.0.1","10.64.0.1","fd7a:115c:a1e1::5","8.8.8.8"})
        check(!Places::tailscale(ip(no)),"Something else was taken for Tailscale");
    for (const char *yes:{"10.0.0.1","172.16.0.1","192.168.4.4","fd00::1"}) check(Places::direct(ip(yes)),"A private address was refused");
    for (const char *no:{"8.8.8.8","172.32.0.1","169.254.3.3","127.0.0.1","2001:db8::1","fe80::1","0.0.0.0","::",""})
        check(!Places::direct(ip(no)),"An address that is not private passed");
}
static void ways() {
    using R=Places::Reach;
    const QList<Places::Adapter> home{{ip("192.168.1.7"),24,ip("192.168.1.255")}};
    const auto tailnet=home+QList<Places::Adapter>{{ip("100.90.1.2"),32,{}},{ip("fd7a:115c:a1e0::9"),128,{}}};
    const QList<Places::Adapter> six{{ip("fd7a:115c:a1e0::9"),128,{}}};
    check(Places::reach(ip("192.168.1.20"),home)==R::Yes && Places::reach(ip("192.168.1.255"),home)==R::Perhaps,"The own network");
    check(Places::reach(ip("10.8.0.4"),home)==R::Perhaps && Places::reach(ip("10.8.0.4"),{})==R::No,"A network behind a router");
    check(Places::reach(ip("100.90.7.7"),home)==R::No && Places::reach(ip("100.90.7.7"),tailnet)==R::Yes &&
          Places::reach(ip("fd7a:115c:a1e0::1"),tailnet)==R::Yes && Places::reach(ip("100.90.7.7"),six)==R::Yes,"Tailscale");
    check(Places::reach(ip("8.8.8.8"),tailnet)==R::No && Places::reach(ip("127.0.0.1"),{})==R::Yes,"The internet and this computer");
    // A public address is fine while it is on the same network.
    check(Places::reach(ip("203.0.113.9"),{{ip("203.0.113.4"),28,{}}})==R::Yes,"A network with public addresses");

    // Another computer names what an earlier version takes, and we read both meanings.
    const auto lan=Places::told(ip("192.168.1.20"),50000),over=Places::told(ip("100.90.7.7"),50000);
    check(lan.toHex()=="c0a80114c350" && over.toHex()=="0a5a0707c350","The short form of an address changed");
    for (const char *no:{"8.8.8.8","fd7a:115c:a1e0::1","127.0.0.1"}) check(Places::told(ip(no),50000).isEmpty(),"An address that can't be told was told");
    check(Places::told(ip("10.1.1.1"),80).isEmpty(),"A port of the system was told");
    bool sure=false;
    check(Places::routes(lan+over,&sure,home)==Places::route(ip("192.168.1.20"),50000)+Places::route(ip("10.90.7.7"),50000) && sure,
          "Routes from a home network");
    check(Places::routes(lan+over,&sure,tailnet)==Places::route(ip("192.168.1.20"),50000)+Places::route(ip("100.90.7.7"),50000)+
          Places::route(ip("10.90.7.7"),50000),"Routes from Tailscale");
    check(!Places::routes(Places::told(ip("10.8.0.4"),50000),&sure,home).isEmpty() && !sure,"Routes behind a router");
    check(Places::routes(hex("08080808c350")+hex("c0a801140050"),&sure,home).isEmpty(),"A public address or a low port became a route");
    check(Places::route(ip("10.0.0.7"),50000).toHex()=="00000000000000000000ffff0a000007c350" &&
          Places::route(ip("fd7a:115c:a1e0::5"),50001).toHex()=="fd7a115ca1e000000000000000000005c351","The long form of an address changed");
    QByteArray many;
    for (int i=0;i<20;++i) Places::add(many,Places::route(QHostAddress(quint32(0x0a000001+i%12)),50000));
    check(many.size()==Places::mostRoutes*Places::routeSize,"Too many routes, or the same one twice");
}
static void typing() {
    const auto text=[](const char *given){const auto t=Places::typed(QString::fromUtf8(given));return t?t->text():QString("no");};
    for (const char *same:{"192.168.1.20","192.168.1.20:43133","100.101.102.103","mac-mini","mac-mini.local","DESKTOP_7F2","pc.tail1234.ts.net:5000",
                           "[fd7a:115c:a1e0::5]","[fd7a:115c:a1e0::5]:43133","müller-pc"})
        check(text(same)==QString::fromUtf8(same),"An address or a name was not understood");
    check(text(" fd7a:115c:a1e0::5 ")=="[fd7a:115c:a1e0::5]" && text("office.")=="office","Another way to write one");
    for (const char *no:{"","482109375516","4821-0937-5516","192.168.1","192.168.1.300","10.1","0.0.0.0","255.255.255.255","224.0.0.1","a b","-pc","pc-","a..b",
                         "pc:0","pc:70000","pc:","pc:12x","[10.0.0.1]","[fd00::1","fd00::1:zz","http://pc","pc/1","ana@pc","flux://auto/x"})
        check(text(no)=="no","Something else was taken for a computer");
    check(Places::find("192.0.2.77").isEmpty() && Places::find("127.0.0.1").size()==1 && Places::found("127.0.0.1").size()==1,"An address on the internet");
    check(Places::found("nobody-asked-for-this").isEmpty(),"A name that was never looked up");
    // Looking up a name that nobody has takes five seconds on some networks.
    QElapsedTimer since;since.start();
    check(Places::find("nobody-has-this-name.local",200).isEmpty() && Places::find("nobody-has-this-name.local",200).isEmpty() && since.elapsed()<2000,
          "A name that nobody has holds things up");
    const auto here=Places::find("localhost",5000); // Before found(): in one expression, which comes first is open.
    check(Places::find("127.0.0.1",0).size()==1 && !here.isEmpty() && here==Places::found("localhost"),"A search with a limit finds less");
}
static void links() {
    const QByteArray pin(16,'p'),key(16,'k');
    const auto six=Invite{ip("fd7a:115c:a1e0::5"),43132,pin,key,{}};
    check(six.valid() && six.text().startsWith("flux://[fd7a:115c:a1e0::5]:43132/"),"A link to Tailscale with IPv6");
    const auto back=Invite::parse(six.text());
    check(back.valid() && back.address==six.address && back.port==43132 && back.pin==pin && back.key==key,"Reading that link");
    check(!Invite{ip("2001:db8::1"),43132,pin,key,{}}.valid(),"A link to the internet with IPv6");
    const auto four=Invite{ip("100.90.7.7"),43132,pin,key,{}};
    check(Invite::parse(four.text()).address==four.address,"A link to Tailscale with IPv4");
    // As another computer on Tailscale writes it. FluxDesk 1.0 accepts this one.
    Invite any;
    any.key=key;any.internet=key+QByteArray(32,'i')+char(255)+Places::told(ip("100.90.7.7"),50000);
    check(any.valid() && any.localOnly() && Invite::parse(any.text()).internet==any.internet,"An automatic link with Tailscale");
}
static void standard() {
    const QByteArray context("SPAKE2+-P256-SHA256-HKDF-SHA256-HMAC-SHA256 Test Vectors"),salt(Pake::saltSize,'s');
    const Pake::Secret secret{hex("bb8e1bbcf3c48f62c08db243652ae55d3e5586053fca77102994f23ad95491b3"),
                              hex("7e945f34d78785b8a3ef44d0df5a1a97d6b3b460409a345ca7830387a74b1dba")};
    const auto x=hex("d1232c8e8693d02368976c174e2088851b8365d0d79a9eee709c6a05a2fad539"),y=hex("717a72348a182085109c8d3917d6c43d59b224dc6a7fc4f0483232fa6516d8b3");
    const auto share=hex("04ef3bd051bf78a2234ec0df197f7828060fe9856503579bb1733009042c15c0c1de127727f418b5966afadfdd95a6e4591d171056b333dab97a79c7193e341727");
    const auto record=Pake::record(secret,salt);
    check(record.l==hex("04eb7c9db3d9a9eb1f8adab81b5794c1f13ae3e225efbe91ea487425854c7fc00f00bfedcbd09b2400142d40a14f2064ef31dfaa903b91d1faea7093d835966efd"),
          "The record of a password");
    Pake::Prover viewer(secret,context,x);
    Pake::Verifier host(Pake::Record::unpack(record.pack()),context,y);
    check(viewer.share()==share,"The viewer's share");
    const auto answer=host.answer(share);
    check(answer==hex("04c0f65da0d11927bdf5d560c69e1d7d939a05b0e88291887d679fcadea75810fb5cc1ca7494db39e82ff2f50665255d76173e09986ab46742c798a9a68437b048"
                      "9747bcc4f8fe9f63defee53ac9b07876d907d55047e6ff2def2e7529089d3e68"),"The computer's share and proof");
    check(host.key().isEmpty() && viewer.key().isEmpty(),"A key before any proof");
    const auto proof=viewer.finish(answer);
    check(proof==hex("926cc713504b9b4d76c9162ded04b5493e89109f6d89462cd33adc46fda27527"),"The viewer's proof");
    check(host.finish(proof) && host.key()==viewer.key() && host.key()==hex("0c5f8ccd1413423a54f6c1fb26ff01534a87f893779c6e68666d772bfd91f3e7"),"The key");
}
static void passwords() {
    QElapsedTimer clock;clock.start();
    const auto record=Pake::record(QString::fromUtf8("Zoë’s garden 42"));
    qInfo()<<"A guess takes"<<clock.elapsed()<<"ms";
    check(record.valid() && Pake::record("x").salt!=record.salt && Pake::Record::unpack(record.pack()).l==record.l,"A record");
    check(!Pake::record(QString()).valid() && !Pake::Record::unpack(QByteArray(20,'x')).valid(),"An empty password or a damaged record");
    const auto meet=[&](const QString &typed,const QByteArray &mine,const QByteArray &theirs) {
        Pake::Prover viewer(Pake::secret(typed,record.salt),mine);
        Pake::Verifier host(record,theirs);
        const auto proof=viewer.finish(host.answer(viewer.share()));
        return !proof.isEmpty() && host.finish(proof) && viewer.key()==host.key() && viewer.key().size()==32;
    };
    // The same letters from another keyboard, and a space that a phone made special.
    check(meet(QString::fromUtf8("Zoë’s garden 42"),"c","c") && meet(QString::fromUtf8("Zoe\u0308’s\u00a0garden 42"),"c","c"),"The right password");
    check(!meet(QString::fromUtf8("Zoe’s garden 42"),"c","c") && !meet("","c","c"),"A wrong password");
    check(!meet(QString::fromUtf8("Zoë’s garden 42"),"c","d"),"Someone in between changed what was said before");

    // What someone could send instead of a share.
    const auto good=Pake::Prover(Pake::secret("a",record.salt),"c").share();
    auto off=good;off[40]=char(off[40]^1);
    for (const auto &bad:{QByteArray(),QByteArray(1,0),QByteArray(65,0),off,good.left(64),hex("02")+good.mid(1,32)})
        check(Pake::Verifier(record,"c").answer(bad).isEmpty(),"The computer answered to nonsense");
    Pake::Verifier once(record,"c");
    check(!once.answer(good).isEmpty() && once.answer(good).isEmpty() && !once.finish(QByteArray(32,0)) && !once.finish({}) && once.key().isEmpty(),
          "Two guesses in one try");
    Pake::Prover viewer(Pake::secret("a",record.salt),"c");
    check(viewer.finish(QByteArray(97,0)).isEmpty() && viewer.key().isEmpty(),"The viewer believed nonsense");
}
static void letters() {
    const auto key=Pake::direction(QByteArray(32,'k'),"FluxDesk test"),other=Pake::direction(QByteArray(32,'k'),"FluxDesk tesT");
    check(key.size()==32 && key!=other && Pake::direction("short","x").isEmpty(),"Keys for each direction");
    const auto sealed=Pake::seal(key,3,"hello");
    QByteArray plain;
    check(sealed.size()==5+16 && Pake::open(key,3,sealed,plain) && plain=="hello","A sealed message");
    auto changed=sealed;changed[1]=char(changed[1]^1);
    check(!Pake::open(key,4,sealed,plain) && !Pake::open(other,3,sealed,plain) && !Pake::open(key,3,changed,plain) && !Pake::open(key,3,"x",plain) &&
          plain.isEmpty(),"A message that was changed, repeated or meant for someone else");
    check(Pake::open(key,0,Pake::seal(key,0,{}),plain) && plain.isEmpty(),"An empty message");
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxAddressCheck");
    try {
        kinds();ways();typing();links();
        standard();passwords();letters();
        qInfo()<<"Addresses and passwords passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical()<<e.what();
        return 1;
    }
}
