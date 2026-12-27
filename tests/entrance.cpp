// Coming in by address, without anyone at the other computer: the limit on
// wrong passwords, both sides of the meeting (knock.h and reception.h), what
// Tailscale says, and a session that starts with the access someone earned.
#include "qr.h"
#include "totp.h"
#include "entrance.h"
#include "home.h"
#include "knock.h"
#include "reception.h"
#include "tailscale.h"
#include <QCryptographicHash>
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QDebug>
#include <QSslSocket>
#include <QtConcurrentRun>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
static bool until(int limit,const std::function<bool()> &done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {
        if (clock.elapsed()>limit) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        QThread::msleep(2);
    }
    return true;
}
// A picture that changes, instead of anyone's screen.
class Synthetic final : public Capture {
    QImage image{640,480,QImage::Format_RGB32};
    int n=0;
public:
    bool acquire(int ms) override {QThread::msleep(ulong(qBound(1,ms,30)));image.fill(QColor(40,++n%200,90));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
static const QString right=QStringLiteral("olive-train-49 moon");
static QHostAddress ip(const char *text) {return QHostAddress(QString::fromLatin1(text));}

static void limits() {
    Entrance::Tries tries;
    const auto one=ip("192.168.1.9"),other=ip("192.168.1.10");
    qint64 now=1000000;
    for (int i=0;i<Entrance::Tries::free;++i) {check(!tries.wait(one,now),"A person who mistypes had to wait");tries.begin(one,now);}
    check(tries.wait(one,now)==60 && tries.wait(ip("::ffff:192.168.1.9"),now+20)==40 && !tries.wait(other,now),"The first wait");
    now+=60;check(!tries.wait(one,now),"A wait that never ends");
    for (const int next:{300,900,3600,3600}) {tries.begin(one,now);check(tries.wait(one,now)==next,"Waiting longer each time");now+=next;}
    tries.begin(one,now);tries.right(one);check(!tries.wait(one,now),"The right password ends the wait");
    // One computer has all addresses of its network with IPv6.
    for (int i=0;i<Entrance::Tries::free;++i) tries.begin(QHostAddress(QString("fd00:1:2:3::%1").arg(i+1)),now);
    check(tries.wait(ip("fd00:1:2:3::ffff"),now)>0 && !tries.wait(ip("fd00:1:2:4::1"),now),"Addresses of one computer");
    // Many computers together get no further.
    Entrance::Tries many;
    int let=0;
    for (int i=0;i<500;++i) if (const QHostAddress from(quint32(0x0a000000+i));!many.wait(from,now)) {many.begin(from,now);++let;}
    check(let==Entrance::Tries::hourly && many.wait(other,now)==3600 && !many.wait(other,now+3600),"The limit for all together");
    check(!many.wait(ip("100.90.1.2"),now) && !many.wait(ip("fd7a:115c:a1e0::2"),now),"Someone on the local network locked Tailscale out");
}
static void words() {
    for (const char *weak:{"","short1","password","Passw0rd1","12345678","aaaaaaaaaa","abcdefgh","qwertyuiop"," olive-train-49","letmein99","abababababab"})
        check(!Entrance::weakness(weak).isEmpty(),"An easy password was accepted");
    for (const auto &good:{right,QString("correct horse battery staple"),QString("Tk8#vq2Lw"),QString::fromUtf8("größe-Nacht-7")})
        check(Entrance::weakness(good).isEmpty(),"A good password was refused");
    QSet<QString> seen;
    for (int i=0;i<200;++i) {const auto s=Entrance::suggestion();check(s.size()==14 && Entrance::weakness(s).isEmpty(),"A suggestion");seen.insert(s);}
    check(seen.size()==200,"Suggestions repeat");
    for (const char *yes:{"ana@example.com","a.b+c@sub.example.org","octo@github"}) check(Entrance::account(yes),"An account was refused");
    for (const char *no:{"","tagged-devices","Ana@example.com","ana","a b@c.d","@x","a@","a@b,c"}) check(!Entrance::account(no),"Something else was taken for an account");

    Entrance::Settings s;
    s.password=Pake::record(right);s.accounts={"ana@example.com"};s.files=false;s.powerControls=false;
    const auto back=Entrance::Settings::unpack(s.pack());
    check(back.password.pack()==s.password.pack() && back.accounts==s.accounts && !back.files && !back.powerControls && back.control && back.clipboard && back.open(),
          "The settings changed when saved");
    check(!Entrance::Settings::unpack("{}").open() && !Entrance::Settings::unpack("x").open() && !Entrance::Settings::unpack("{\"format\":1}").control && !Entrance::Settings().open(),"Damaged settings let someone in");
    s.control=false;
    const auto device=s.device();
    check(!device.control && !device.clipboard && !device.files && !device.displayChanges && device.byItself && device.everyDisplay && device.local,"Only looking");
}
static void saved() {
    check(!Entrance::settings().open(),"On from the start");
    Entrance::Settings s;s.password=Pake::record(right);
    check(Entrance::save(s) && Entrance::settings().password.pack()==s.password.pack(),"Saving");
    // Others on this computer see the mark. It must not be something to try passwords on.
    const auto mark=Unattended::mark(Entrance::settings());
    check(Entrance::settings().salt.size()==16 && mark!=Unattended::mark(s),"The mark tells about the password");
    check(Entrance::save(s) && Unattended::mark(Entrance::settings())==mark,"Saving the same again is another mark");
#ifndef Q_OS_WIN
    const auto file=QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("reconnect/entrance");
    check(QFile::permissions(file)==(QFile::ReadOwner|QFile::WriteOwner|QFile::ReadUser|QFile::WriteUser),"Others can read it");
    QFile::setPermissions(file,QFile::permissions(file)|QFile::ReadOther);
    check(!Entrance::settings().open(),"A file that others can read was trusted");
    QFile::setPermissions(file,QFile::ReadOwner|QFile::WriteOwner);
#endif
    auto guest=s.device();
    guest.key=QByteArray(32,'g');guest.name="Guest";
    Saved::Device person;
    person.key=QByteArray(32,'p');person.name="Person";person.control=person.files=true;person.displays={"x"};
    check(Saved::save(guest,true) && Saved::save(person,true) && Saved::devices(true).size()==2,"Two devices");
    // Another permission applies to who came in by themselves, and to nobody else.
    s.files=false;check(Entrance::save(s),"Saving permissions");
    auto now=Saved::devices(true);
    for (const auto &d:now) check(d.files==!d.byItself && d.clipboard,"Permissions of the others changed");
    check(Saved::setClipboard(person,false) && std::ranges::any_of(Saved::devices(true),[](const auto &d){return !d.byItself && !d.clipboard;}),"No clipboard");
    check(Saved::revokeTools(person) && std::ranges::none_of(Saved::devices(true),[](const auto &d){return !d.byItself && d.files;}),"No tools");
    // Another password sends them away.
    s.password=Pake::record("another-train 77");
    check(Entrance::save(s) && Saved::devices(true).size()==1 && !Saved::devices(true).first().byItself,"The old password still let someone in");
    // A visit that is not remembered ends, and may come back for a while.
    guest.until=QDateTime::currentSecsSinceEpoch()+60;
    check(Saved::save(guest,true),"One visit");
    Saved::visitBegins(guest,true);
    const auto until=[&]{for (const auto &d:Saved::devices(true)) if (d.byItself) return d.until-QDateTime::currentSecsSinceEpoch();return qint64(-1);};
    check(until()>86400,"A long visit was cut off");
    Saved::settleVisits();check(until()>0 && until()<=Saved::comeBackSeconds,"After a crash");
    guest.until=QDateTime::currentSecsSinceEpoch()-1;
    check(Saved::save(guest,true) && until()==-1,"Access that ended");
    // Whoever changes that by hand is not let in at all.
    guest.until=0;check(Saved::save(guest,true),"Again");
    QSettings prefs;auto rows=prefs.value("reconnect/allowed").toList();
    for (auto &r:rows) {auto m=r.toMap();m.insert("control",!m.value("control").toBool());r=m;}
    prefs.setValue("reconnect/allowed",rows);prefs.sync();
    check(Saved::devices(true).isEmpty(),"Permissions that someone wrote in by hand");
    // Whoever was allowed by someone here keeps that, whatever they come with later.
    prefs.remove("reconnect/allowed");
    Saved::Device hand;hand.key=QByteArray(32,'h');hand.name="By hand";hand.control=true;hand.everyDisplay=true;hand.duration=600;
    auto comes=s.device();comes.key=hand.key;comes.name="By password";comes.until=QDateTime::currentSecsSinceEpoch()+900;
    check(Saved::save(hand,true) && Saved::welcome(comes),"Coming in as someone known");
    check(Saved::devices(true).size()==1 && !Saved::devices(true).first().byItself && !Saved::devices(true).first().until && Saved::devices(true).first().duration==600,
          "The password replaced what someone here had allowed");
    comes.key=QByteArray(32,'n');comes.powerControls=false;
    check(Saved::welcome(comes) && Saved::devices(true).size()==2,"Someone new");
    // Another choice for all of them changes that one thing, and brings nothing back that one alone had lost.
    auto fewer=s;fewer.clipboard=!s.clipboard;
    check(Entrance::save(fewer),"Another choice");
    for (const auto &d:Saved::devices(true)) if (d.byItself) check(!d.powerControls && d.clipboard==fewer.clipboard && d.control,"A permission that was taken away is back");
    check(Entrance::save(s) && Saved::removeByItself()==1,"Back again");
    prefs.remove("reconnect/allowed");check(Entrance::save({}) && !Entrance::settings().open(),"Turning it off");
}
static void answers() {
    const QByteArray status=R"({"BackendState":"Running","Self":{"UserID":7,"TailscaleIPs":["100.90.1.1","fd7a:115c:a1e0::1"]},
        "User":{"7":{"LoginName":"Ana@Example.com"},"8":{"LoginName":"bo@example.com"}},"Peer":{
        "a":{"HostName":"Office PC","DNSName":"office-pc.tail1.ts.net.","OS":"windows","UserID":7,"TailscaleIPs":["100.90.1.2","fd7a:115c:a1e0::2"],"Online":false},
        "b":{"HostName":"studio","DNSName":"","OS":"macOS","UserID":7,"TailscaleIPs":["100.90.1.3"],"Online":true},
        "c":{"HostName":"phone","DNSName":"phone.tail1.ts.net.","OS":"iOS","UserID":7,"TailscaleIPs":["100.90.1.4"],"Online":true},
        "d":{"HostName":"bo","DNSName":"bo.tail1.ts.net.","OS":"linux","UserID":8,"TailscaleIPs":["100.90.1.5"],"Online":true},
        "e":{"HostName":"srv","DNSName":"srv.tail1.ts.net.","OS":"linux","UserID":7,"Tags":["tag:server"],"TailscaleIPs":["100.90.1.6"],"Online":true},
        "f":{"HostName":"odd","DNSName":"odd.tail1.ts.net.","OS":"linux","UserID":7,"TailscaleIPs":["8.8.8.8"],"Online":true}}})";
    const auto network=Tailscale::readNetwork(status);
    check(network.running && network.account=="ana@example.com" && network.own.size()==2,"This computer on Tailscale");
    check(network.computers.size()==2 && network.computers[0].name=="studio" && network.computers[0].online && network.computers[1].name=="office-pc" &&
          network.computers[1].place=="100.90.1.2" && !network.computers[1].online,"The computers of this person");
    check(!Tailscale::readNetwork("{\"BackendState\":\"Stopped\"}").running && !Tailscale::readNetwork("nonsense").running,"Without Tailscale");
    const auto who=[](const char *node,const char *from){return Tailscale::readAccount(QByteArray("{\"Node\":")+node+R"(,"UserProfile":{"LoginName":"Ana@example.com"}})",ip(from));};
    check(who(R"({"Addresses":["100.90.1.2/32","fd7a:115c:a1e0::2/128"]})","100.90.1.2")=="ana@example.com","Whose computer it is");
    check(who(R"({"Addresses":["100.90.1.2/32"],"Tags":["tag:x"]})","100.90.1.2").isEmpty() && who(R"({"Addresses":["100.90.1.9/32"]})","100.90.1.2").isEmpty() &&
          who("{}","100.90.1.2").isEmpty() && Tailscale::readAccount("",ip("100.90.1.2")).isEmpty(),"Nobody in particular");
#ifndef Q_OS_WIN
    // The program itself, as Tailscale installs it.
    QTemporaryDir dir;QFile file(dir.filePath("tailscale"));
    check(file.open(QIODevice::WriteOnly) && file.write("#!/bin/sh\n[ \"$1\" = whois ] && [ \"$3\" = 100.90.1.2:5000 ] && echo '{\"Node\":{\"Addresses\":[\"100.90.1.2/32\"]},"
        "\"UserProfile\":{\"LoginName\":\"ana@example.com\"}}' && exit 0\necho no >&2; exit 1\n")>0,"A program");
    file.close();file.setPermissions(QFile::ReadOwner|QFile::ExeOwner|QFile::WriteOwner);
    Tailscale::setProgram(file.fileName());
    QStringList said;
    QObject context;
    for (const char *from:{"100.90.1.2","100.90.1.3","192.168.1.2"}) Tailscale::whois(&context,ip(from),5000,false,[&](const QString &name){said.append(name);});
    check(until(6000,[&]{return said.size()==3;}) && said.count("ana@example.com")==1 && said.count(QString())==2,"Asking Tailscale");
    Tailscale::setProgram(dir.filePath("missing"));said.clear();
    Tailscale::look(&context,[&](const Tailscale::Network &n){said.append(n.running?"yes":"no");});
    check(until(6000,[&]{return !said.isEmpty();}) && said.first()=="no","A program that is gone");
    Tailscale::setProgram({});
#endif
}
struct Visit {
    Knock knock;
    int answered=0;
    std::optional<Knock::Problem> problem;
    std::optional<Saved::Device> device;
    Visit() {
        QObject::connect(&knock,&Knock::answered,&knock,[this]{++answered;});
        QObject::connect(&knock,&Knock::failed,&knock,[this](Knock::Problem p){problem=p;});
        QObject::connect(&knock,&Knock::admitted,&knock,[this](Saved::Device d){device=d;});
    }
    bool start(quint16 port) {
        answered=0;problem.reset();device.reset();
        knock.start(*Places::typed("127.0.0.1:"+QString::number(port)));
        return until(8000,[this]{return answered || problem;}) && answered;
    }
    bool enter(const QString &password,bool remember=true,const QString &code={}) {
        problem.reset();device.reset();
        knock.enter(password,remember,code);
        return until(9000,[this]{return device || problem;}) && device;
    }
};
// The codes of authenticator apps, with the examples of RFC 6238, and the
// picture that a phone reads them from.
static void codes() {
    const QByteArray key("12345678901234567890");
    for (const auto &[at,code]:QList<std::pair<qint64,QString>>{{59,"287082"},{1111111109,"081804"},{1111111111,"050471"},{1234567890,"005924"},{2000000000,"279037"}})
        check(Totp::code(key,at/30)==code,"A code is not what every authenticator app makes of the key");
    check(Totp::text(key)=="GEZD GNBV GY3T QOJQ GEZD GNBV GY3T QOJQ" && Totp::parse(Totp::text(key).toLower())==key && Totp::parse("GEZD-GNBV-GY3TQOJQGEZDGNBVGY3TQOJQ")==key,"A key that someone types");
    check(Totp::parse("").isEmpty() && Totp::parse("GEZD").isEmpty() && Totp::parse("GEZD GNBV GY3T QOJ1").isEmpty() && Totp::parse(QString(400,'A')).isEmpty(),"What is no key");
    const qint64 now=1234567890;
    check(Totp::check(key,"005924",now,0)==now/30 && Totp::check(key,"005924",now+29,0) && Totp::check(key,"005924",now-30,0) && !Totp::check(key,"005924",now+90,0),"How long a code works");
    check(!Totp::check(key,"005924",now,now/30) && !Totp::check(key,"",now,0) && !Totp::check(key,"5924",now,0) && !Totp::check({},"005924",now,0) && !Totp::check(key,QString(6,QChar(0x661)),now,0),"A code works twice, or something else is one");
    const auto one=Totp::create();
    check(one.size()==Totp::size && one!=Totp::create() && Totp::parse(Totp::text(one))==one,"A new key");
    // Read with a camera's software once, and the same ever since.
    // A long name in any script still gives a picture.
    for (const auto &name:{QString(80,QChar(0x0416)),QString(40,QChar(0x4e2d)),QString::fromUtf8("🖥").repeated(30),QString()})
        check(!Qr::modules(Totp::address(key,name).toUtf8()).isNull() && Totp::address(key,name).startsWith("otpauth://totp/FluxDesk:"),"A long name leaves no picture");
    const auto drawn=Qr::modules(Totp::address(key,"DESK-1 (café)").toUtf8());
    check(drawn.width()==41 && Qr::modules("a").width()==21 && Qr::modules(QByteArray(213,'x')).width()==57 && Qr::modules(QByteArray(214,'x')).isNull(),"The size of a picture");
    QByteArray bits;
    for (int y=0;y<drawn.height();++y) for (int x=0;x<drawn.width();++x) bits+=drawn.pixelColor(x,y).lightness()<128?'1':'0';
    const auto sum=QCryptographicHash::hash(bits,QCryptographicHash::Sha256).toHex().left(16);
    if (qEnvironmentVariableIsSet("FLUX_QR")) {
        for (const auto &t:{Totp::address(key,"DESK-1 (café)").toUtf8(),QByteArray("a"),QByteArray(60,'z'),QByteArray(150,'q'),QByteArray(180,'w'),QByteArray(213,'x')})
            Qr::picture(t,600).save(qEnvironmentVariable("FLUX_QR")+QString("/qr-%1.png").arg(t.size()));
        qInfo()<<"QR"<<sum;
    }
    check(sum=="f7599a0f1b2ec3dd","The picture for the phone is another one");
    // In the settings. A key that is damaged closes this way instead of opening it wider.
    Entrance::Settings s;s.password=Pake::record("olive-train-49 moon");s.second=one;
    check(Entrance::Settings::unpack(s.pack()).second==one && Entrance::Settings::unpack(s.pack()).password.valid(),"The key is not kept");
    auto broken=s.pack();broken.replace(one.toBase64(),"AAAA");
    check(!Entrance::Settings::unpack(broken).password.valid(),"A damaged key turned the codes off");
}
static void meeting() {
    const auto host=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true)),internet=Saved::publicKey(Saved::seed(Saved::Identity::InternetHost,true));
    QTcpServer free;check(free.listen(QHostAddress::LocalHost),"A port");const auto port=free.serverPort();free.close();
    Reception reception;
    QList<Saved::Device> let;
    qint64 later=0;
    reception.clock=[&]{return QDateTime::currentSecsSinceEpoch()+later;};
    reception.setPlace(QHostAddress::LocalHost,port);
    reception.admit=[&](const Saved::Device &d){let.append(d);return true;};
    Visit v;
    check(!v.start(port) && v.problem==Knock::Problem::Silent,"A computer that is closed answered");
    Reception::House house;house.local=host;house.internet=internet;
    reception.update(house);check(!reception.listening(),"It listens without a way in");
    house.known=true;reception.update(house);
    check(v.start(port) && v.knock.is(host) && v.knock.is(internet) && !v.knock.is(QByteArray(32,'x')) && !v.knock.is({}) && !v.knock.wantsPassword() &&
          !v.knock.showsCode() && !v.knock.knowsAccount(),"A computer that only its own devices recognize");
    check(!v.enter(right) && v.problem==Knock::Problem::Nothing,"A password where there is none");
    const std::atomic<quint8> go{0};
    const auto there=[&](quint16 at){
        auto work=QtConcurrent::run([&go,at]{return Knock::there("127.0.0.1:"+QString::number(at),go);});
        check(until(8000,[&]{return work.isFinished();}),"A check that never ends");
        return work.result();
    };
    check(there(port) && !there(1),"Whether FluxDesk answers there");
    house.rules.password=Pake::record(right);house.rules.powerControls=false;reception.update(house);
    check(v.start(port) && v.knock.wantsPassword() && !v.knock.seconds(),"It wants a password");
    int wrong=0;QObject::connect(&reception,&Reception::refused,&reception,[&]{++wrong;});
    check(!v.enter("olive-train-49 Moon") && v.problem==Knock::Problem::Wrong && let.isEmpty(),"A wrong password");
    check(until(3000,[&]{return wrong==1;}),"Nobody hears of a wrong password");
    check(v.enter(right) && let.size()==1,"The right password");
    const auto &got=*v.device;
    const auto mine=Saved::publicKey(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),host));
    check(got.key==host && got.local && !got.until && got.place=="127.0.0.1:"+QString::number(port) && !got.name.isEmpty(),"What the viewer got");
    check(let[0].key==mine && let[0].control && let[0].clipboard && let[0].files && !let[0].powerControls && let[0].everyDisplay && let[0].byItself && !let[0].until,
          "What the computer keeps");
    check(v.enter(right,false) && v.device->until>0 && let.last().until>0 && let.last().until<=QDateTime::currentSecsSinceEpoch()+Saved::comeBackSeconds,"One visit only");
    // After five wrong ones even the right one waits. The one before was right, so counting starts over.
    for (int i=0;i<Entrance::Tries::free;++i) check(!v.enter("wrong password") && v.problem==Knock::Problem::Wrong,"Wrong again");
    check(!v.enter(right) && v.problem==Knock::Problem::Wait && v.knock.seconds()>50 && v.start(port) && v.knock.seconds()>50,"No limit on wrong passwords");
    later=61;check(v.enter(right),"The wait never ends");
    // Someone is there already, or it cannot take anyone now.
    house.busy=true;reception.update(house);
    check(v.start(port) && v.knock.busy() && !v.enter(right) && v.problem==Knock::Problem::InUse,"Someone came in during a visit");
    house.busy=false;reception.update(house);
    reception.admit=[](const Saved::Device &){return false;};
    check(!v.enter(right) && v.problem==Knock::Problem::Failed,"The computer could not take it");
    reception.admit=[&](const Saved::Device &d){let.append(d);return true;};
    // With a code of an authenticator app beside the password.
    house.rules.second=Totp::create();reception.update(house);later+=4000;
    const auto now=[&](int steps=0){return Totp::code(house.rules.second,reception.clock()/30+steps);};
    check(v.start(port) && v.knock.wantsPassword() && v.knock.wantsSecond(),"It does not ask for a code");
    const auto had=let.size();
    wrong=0;
    check(!v.enter(right,true,"000000") && v.problem==Knock::Problem::Code && !v.enter(right) && v.problem==Knock::Problem::Code && let.size()==had,"The password alone was enough");
    check(until(3000,[&]{return wrong==2;}),"Nobody hears that someone has the password");
    check(!v.enter("wrong password",true,now()) && v.problem==Knock::Problem::Wrong,"The code alone was enough");
    const auto used=now();
    check(v.enter(right,true,used) && let.size()==had+1,"The password and the code");
    check(!v.enter(right,true,used) && v.problem==Knock::Problem::Code,"A code worked twice");
    later+=60;
    check(v.enter(right,true,now(-1)),"A clock that is half a minute late");
    // Guessing codes has the same limit as guessing passwords.
    later+=60;
    int tries=0;
    while (tries<20 && !v.enter(right,true,"000000") && v.problem==Knock::Problem::Code) ++tries;
    check(tries==Entrance::Tries::free && v.problem==Knock::Problem::Wait,"No limit on wrong codes");
    later+=4000;
    // An earlier version only sends its card, and hears that this way is closed.
    {
        Knock old;
        std::optional<Knock::Problem> said;
        QObject::connect(&old,&Knock::failed,&old,[&](Knock::Problem p){said=p;});
        QObject::connect(&old,&Knock::answered,&old,[&]{old.forgetSecond();old.enter(right,true);});
        old.start(*Places::typed("127.0.0.1:"+QString::number(port)));
        check(until(9000,[&]{return bool(said);}) && said==Knock::Problem::Nothing,"An earlier version got in without a code, or waits for ever");
    }
    house.rules.second.clear();reception.update(house);later+=4000;
    check(v.start(port) && !v.knock.wantsSecond() && v.enter(right),"Without the codes again");
    // Tailscale says whose computer it is, each time anew.
    house.rules.password={};house.rules.accounts={"ana@example.com"};reception.update(house);
    QString whose="ana@example.com";
    reception.whois=[&](QObject *,const QHostAddress &,quint16,const QHostAddress &,std::function<void(QString)> then){then(whose);};
    check(v.start(port) && !v.knock.knowsAccount() && !v.enter({}) && v.problem==Knock::Problem::Nothing,"Tailscale vouched without Tailscale");
    v.knock.anywhere=true;
    check(v.start(port) && v.knock.knowsAccount() && !v.knock.wantsPassword() && v.enter({}) && v.device->until>0 && let.last().until>0,"A chosen account");
    // What it said counts for a moment.
    whose="bo@example.com";later+=11;check(v.start(port) && !v.knock.knowsAccount() && !v.enter({}) && v.problem==Knock::Problem::Nothing,"Another account");
    // Whoever says a lot while Tailscale is asked has to go.
    std::function<void(QString)> late;
    reception.whois=[&](QObject *,const QHostAddress &,quint16,const QHostAddress &,std::function<void(QString)> then){late=std::move(then);};
    later+=11;
    {
        QTcpSocket s;s.connectToHost(QHostAddress::LocalHost,port);
        check(until(3000,[&]{return s.state()==QAbstractSocket::ConnectedState;}),"It stopped listening");
        s.write(Front::message('H',Front::name+QByteArray(1,1)+QByteArray(16,'r')));
        check(until(3000,[&]{return bool(late);}),"Tailscale was not asked");
        for (int i=0;i<64;++i) s.write(QByteArray(1024,'x'));
        check(until(4000,[&]{return s.state()==QAbstractSocket::UnconnectedState;}),"It takes anything while it waits");
        late("ana@example.com"); // Too late for that one.
    }
    reception.whois=[&](QObject *,const QHostAddress &,quint16,const QHostAddress &,std::function<void(QString)> then){then(whose);};
    whose={};later+=11;check(v.start(port) && !v.knock.knowsAccount() && !v.enter({}),"No account");
    // A code on its screen.
    house.rules={};house.code=true;reception.update(house);
    check(v.start(port) && v.knock.showsCode() && !v.knock.wantsPassword(),"It shows a code");

    // What others may send. Nothing of it may open the door or stop it.
    house.code=false;house.rules.password=Pake::record(right);reception.update(house);
    const auto before=let.size();
    const auto hello=Front::message('H',Front::name+QByteArray(1,1)+QByteArray(16,'r'));
    for (const auto &junk:{QByteArray("GET / HTTP/1.1\r\n\r\n"),QByteArray(2,0),QByteArray("\xff\xff",2)+QByteArray(600,'x'),Front::message('H',"FluxDesk"),
                           Front::message('V',QByteArray(50,'v')),hello+Front::message('S',QByteArray(66,0)),hello+Front::message('S',QByteArray(1,1)+QByteArray(65,4)),
                           hello+hello,hello+Front::message('P',QByteArray(32,0)),Front::message('H',"Another!"+QByteArray(17,1))}) {
        QTcpSocket s;s.connectToHost(QHostAddress::LocalHost,port);
        check(until(3000,[&]{return s.state()==QAbstractSocket::ConnectedState;}),"It stopped listening");
        s.write(junk);
        check(until(4000,[&]{return s.state()==QAbstractSocket::UnconnectedState;}),"It keeps talking to someone who makes no sense");
    }
    check(let.size()==before,"Nonsense opened the door");
    // Too many at once wait outside.
    QList<QTcpSocket *> crowd;
    for (int i=0;i<12;++i) {crowd.append(new QTcpSocket);crowd.last()->connectToHost(QHostAddress::LocalHost,port);}
    check(until(4000,[&]{return std::ranges::count_if(crowd,[](auto *s){return s->state()==QAbstractSocket::ConnectedState;})==4;}),"One computer took every place");
    qDeleteAll(crowd);until(100,[]{return false;});
    later+=100000;check(v.start(port) && v.enter(right),"It works after all that");
    // Something else on that port.
    QTcpServer web;check(web.listen(QHostAddress::LocalHost),"Another server");
    QObject::connect(&web,&QTcpServer::newConnection,&web,[&]{while (auto *s=web.nextPendingConnection()) s->write("HTTP/1.1 400 Bad\r\n\r\n");});
    check(!v.start(web.serverPort()) && v.problem==Knock::Problem::Other,"A web server was taken for FluxDesk");
}
static Config picture() {
    Config cfg;
    cfg.screens={{"synthetic","Synthetic",{0,0,640,480},{640,480}}};
    cfg.mode=Mode::Weave;cfg.fps=30;cfg.mbps=20;
    return cfg;
}
// The launcher itself: an address, a wrong and a right password, and a session.
static void session() {
    qputenv("FLUXDESK_VISIT_SELF","1");
    const auto seed=Saved::seed(Saved::Identity::LocalHost,true),host=Saved::publicKey(seed);
    QTcpServer free;check(free.listen(QHostAddress::LocalHost),"A port");const auto port=free.serverPort();free.close();
    Link link([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Synthetic>();});
    QByteArray came;
    QObject::connect(&link,&Link::returning,&link,[&](QByteArray key){
        came=key;
        auto cfg=picture();cfg.control=false;
        link.acceptSaved(cfg);
    });
    bool live=false;
    QObject::connect(&link,&Link::started,&link,[&]{live=true;});
    // Nobody is allowed yet, and it listens all the same.
    link.openSaved(Saved::port(host),seed,{},RelayAccess::Disabled);
    Reception reception;reception.setPlace(QHostAddress::LocalHost,port);
    QByteArray allowed;
    reception.admit=[&](const Saved::Device &d){allowed=d.key;link.allowSaved(d.key);return true;};
    Reception::House house;house.local=host;house.rules.password=Pake::record(right);
    reception.update(house);

    Home home;home.resize(1120,720);home.show();
    QLineEdit *field=nullptr;
    for (auto *e:home.findChildren<QLineEdit *>()) if (e->accessibleName()=="Code from the other computer") field=e;
    check(field,"The field on Home");
    field->setText("127.0.0.1:"+QString::number(port));
    QMetaObject::invokeMethod(field,"returnPressed");
    const auto dialog=[&]{return home.findChild<QDialog *>("addressPassword");};
    if (!until(8000,[&]{return dialog();})) {
        for (auto *l:home.findChildren<QLabel *>()) if (l->isVisible() && !l->text().isEmpty()) qInfo().noquote()<<l->objectName()<<l->text();
        check(false,"Home did not ask for the password");
    }
    const auto type=[&](const QString &text){
        auto *d=dialog();
        d->findChild<QLineEdit *>()->setText(text);
        check(d->findChild<QCheckBox *>("rememberComputer")->isChecked(),"It forgets computers by default");
        d->findChild<QPushButton *>("primary")->click();
        until(300,[&]{return !dialog();});
    };
    type("not this one");
    check(until(8000,[&]{auto *d=dialog();return d && d->findChild<QLabel *>("error");}),"A wrong password was not asked again");
    type(right);
    check(until(20000,[&]{return live;}),"The password opened no session");
    check(came==allowed && !came.isEmpty(),"Someone else came");
    const auto kept=Saved::devices(false);
    check(kept.size()==1 && kept[0].key==host && kept[0].place=="127.0.0.1:"+QString::number(port) && !kept[0].until,"The computer is not in the list");
    link.stop();
    until(400,[]{return false;});
    qInfo()<<"Address, password and session passed";
}
int main(int argc,char **argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName(app.arguments().contains("--session")?"FluxEntranceSession":"FluxEntranceCheck"); // Both may run at once.
    QSettings().clear();
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    QSslSocket::setActiveBackend("openssl");
    int result=0;
    try {
        if (!app.arguments().contains("--session")) {
            limits();words();saved();answers();codes();meeting();
            qInfo()<<"Coming in by address passed";
        } else session();
    } catch (const std::exception &e) {
        qCritical()<<e.what();
        result=1;
    }
    QSettings().clear();
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    return result;
}
