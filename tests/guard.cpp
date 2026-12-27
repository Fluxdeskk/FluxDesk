// From which addresses others may connect: what counts as an address, both
// kinds of connections and saved devices with rules that turn this computer's
// own addresses away or let them in, rules that change during a session, the
// way in by address, and the setting. Real connections on this computer.
#include "guard.h"
#include "home.h"
#include "knock.h"
#include "parts.h"
#include "reception.h"
#include "saveddevices.h"
#include <QApplication>
#include <QButtonGroup>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTcpServer>
#include <QThread>
#include <stdexcept>
using namespace flux;
using Guard::Rules;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(2);
    }
    return true;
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
const Rules nobodyHere{Rules::Except,{"0.0.0.0/0","::/0"}},onlyFar{Rules::Only,{"203.0.113.0/24"}},onlyHere{Rules::Only,{"0.0.0.0/0"}};
void enforce(const Rules &rules) {Guard::enforce({rules.text()});}
void words() {
    for (const auto &good:{"192.168.1.7","192.168.1.0/24","::1","fd00::/8","0.0.0.0/0","2001:DB8::1"}) check(Guard::wrong({good})<0,"an address is none");
    for (const auto &bad:{"","only","not","desk","192.168.1","192.168.1.0/33","192.168.1.0/24/1","1.2.3.4\nonly","1.2.3.4-1.2.3.9","fe80::1%en0"," "}) check(Guard::wrong({"10.0.0.1",bad})==1,"something else is an address");
    check(Rules::split(" 10.0.0.1,10.0.0.2;\n\n10.0.0.1\t::1 ")==QStringList{"10.0.0.1","10.0.0.2","::1"},"what someone pasted");
    for (const auto &rules:{Rules(),Rules{Rules::Only,{}},onlyFar,nobodyHere}) check(Rules::read(rules.text())==rules,"rules do not read back");
    for (const auto &bad:{QByteArray("\n"),QByteArray("10.0.0.1"),QByteArray("only\nhere"),QByteArray("only\nnot\n10.0.0.1"),QByteArray("Only\n10.0.0.1"),"only\n"+QByteArray("1.1.1.1\n").repeated(Guard::mostPlaces+1),QByteArray("only\n\xff\xfe")})
        check(!Rules::read(bad),"damaged rules were read");
    const auto admits=[](const char *ip){return Guard::admits(QHostAddress(QString(ip)));};
    enforce({Rules::Only,{"192.168.1.0/24","fd00::/8"}});
    check(admits("192.168.1.9") && admits("fd00::9") && !admits("192.168.2.9") && !admits("127.0.0.1") && !Guard::admits({}) && Guard::kinds()==3,"only these");
    // An address of IPv4 arrives in this way where one socket has both kinds.
    check(admits("::ffff:192.168.1.9") && !admits("::ffff:192.168.2.9"),"the other way to write it");
    enforce({Rules::Except,{"192.168.1.9"}});
    check(!admits("192.168.1.9") && admits("192.168.1.8") && admits("::1") && Guard::kinds()==3,"all but these");
    // Two lists, as before anyone signs in: both count.
    Guard::enforce({Rules{Rules::Only,{"10.0.0.0/8"}}.text(),Rules{Rules::Except,{"10.0.0.9"}}.text()});
    check(admits("10.0.0.8") && !admits("10.0.0.9") && !admits("11.0.0.8") && Guard::kinds()==1,"both lists");
    Guard::enforce({QByteArray(),QByteArray()});
    check(admits("8.8.8.8") && Guard::kinds()==3,"no rules");
    Guard::enforce({"only\nnonsense"});
    check(!admits("127.0.0.1") && !Guard::kinds(),"damaged rules let someone in");
    Guard::enforce({});
    for (const auto &net:Guard::networks()) check(Guard::wrong({net})<0 && net.contains('/'),"a network of this computer");
}
struct Pair {
    Link host{&still};
    std::unique_ptr<Link> viewer;
    bool quic,ended=false,hostEnded=false;
    int frames=0;
    QString why,hostWhy,code;
    explicit Pair(bool quic,RelayAccess relays=RelayAccess::Disabled):quic(quic) {
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&host,[this](const QString &text){code=text;});
        QObject::connect(&host,&Link::finished,&host,[this](const QString &text){hostEnded=true;hostWhy=text;});
        Config cfg;
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.mbps=40;cfg.screens={{"one","One",{0,0,640,360},{640,360}}};
        if (quic) {cfg.relays=relays;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(9000,[this]{return !code.isEmpty();}),"no invitation");
    }
    bool comes(int ms=15000) {
        ended=false;why.clear();
        const int before=frames;
        viewer=std::make_unique<Link>();
        auto *v=viewer.get();
        QObject::connect(v,&Link::finished,v,[this](const QString &text){ended=true;why=text;});
        QObject::connect(v,&Link::frame,v,[this,v](int id,const Picture &p){++frames;v->presented(id,p.sequence);});
        v->join(code);
        return until(ms,[&]{return ended || frames>before+2;}) && !ended;
    }
    ~Pair() {if (viewer) viewer->stop();host.stop();}
};
void sessions(bool quic) {
    {
        Pair p(quic);
        enforce(nobodyHere);
        check(!p.comes() && p.why.contains("certain addresses") && !p.hostEnded,"an address that is turned away came in, or was not told why");
        // The invitation is still good for others.
        enforce({});
        check(p.comes(),"nobody comes in after someone was turned away");
        // Now it counts for whoever is here.
        QElapsedTimer clock;clock.start();
        enforce(nobodyHere);
        check(until(6000,[&]{return p.ended && p.hostEnded;}) && p.hostWhy.contains("may not connect"),"it stays although its address is turned away now");
        qInfo()<<"Left after"<<clock.elapsed()<<"ms:"<<p.why;
    }
    enforce(onlyFar);
    {
        Pair p(quic);
        QElapsedTimer clock;clock.start();
        check(!p.comes(25000) && p.why.contains("certain addresses") && !p.hostEnded,"an address that is not among those allowed came in");
        qInfo()<<"Turned away after"<<clock.elapsed()<<"ms:"<<p.why;
    }
    enforce(onlyHere);
    {
        Pair p(quic);
        check(p.comes(),"an allowed address did not get in");
        // It gets a moment, in case its network is only changing.
        if (quic) enforce(onlyFar);
        else enforce(nobodyHere);
        check(until(25000,[&]{return p.ended && p.hostEnded;}),"it stays although only others may");
    }
    enforce({});
}
// By hand, over a real relay: it hides the address, so a list of allowed ones
// lets nobody in that way, and one of refused ones can't recognize anyone.
void relayed() {
    qputenv("FLUXDESK_RELAY_ONLY","1");qputenv("FLUXDESK_PUBLIC_RELAYS","1");
    enforce({Rules::Only,{"0.0.0.0/0","::/0"}});
    {
        Pair p(true,RelayAccess::Automatic);
        QElapsedTimer clock;clock.start();
        check(!p.comes(30000) && p.why.contains("relay hides") && !p.hostEnded,"a hidden address came in, or was not told why");
        qInfo()<<"Turned away after"<<clock.elapsed()<<"ms:"<<p.why;
        enforce({});
        check(p.comes(30000),"nobody comes in through a relay without rules");
        enforce({Rules::Only,{"0.0.0.0/0","::/0"}});clock.start();
        check(until(25000,[&]{return p.ended;}) && clock.elapsed()>10000,"it stays although a relay hides where it is");
        qInfo()<<"Left after"<<clock.elapsed()<<"ms:"<<p.why;
    }
    enforce(nobodyHere);
    Pair p(true,RelayAccess::Automatic);
    check(p.comes(30000),"rules that turn addresses away stopped someone they can't recognize");
}
QByteArray secretOf(char c) {return QByteArray(32,c);}
void saved() {
    const auto host=secretOf('h'),viewer=secretOf('v');
    Link hall(&still);
    int came=0;
    QObject::connect(&hall,&Link::visitorArrived,&hall,[&](quint64 visitor,const QByteArray &){++came;Link::turnAway(visitor);});
    enforce(onlyFar);
    const auto port=quint16(Saved::port(Saved::publicKey(host)));
    hall.openSaved(port,host,Saved::publicKey(viewer),RelayAccess::Disabled,{},true);
    const auto visit=[&](int ms){
        Link link;
        QString why;bool ended=false;
        QObject::connect(&link,&Link::finished,&link,[&](const QString &text){ended=true;why=text;});
        link.openSaved(0,viewer,Saved::publicKey(host),RelayAccess::Disabled,{QHostAddress::LocalHost});
        const int before=came;
        until(ms,[&]{return ended || came>before;});
        link.stop();
        return why;
    };
    const auto why=visit(40000);
    check(!came && why.contains("certain addresses"),"a saved device from elsewhere came in, or was not told why");
    enforce({});
    visit(20000);
    check(came==1,"a saved device does not get in again");
    hall.stop();
}
void byAddress() {
    QTcpServer free;check(free.listen(QHostAddress::LocalHost),"a port");const auto port=free.serverPort();free.close();
    Reception reception;
    reception.setPlace(QHostAddress::LocalHost,port);
    Reception::House house;house.local=Saved::publicKey(secretOf('h'));house.internet=Saved::publicKey(secretOf('i'));house.known=true;
    reception.update(house);check(reception.listening(),"nobody answers");
    Knock knock;
    int answered=0;std::optional<Knock::Problem> problem;
    QObject::connect(&knock,&Knock::answered,&knock,[&]{++answered;});
    QObject::connect(&knock,&Knock::failed,&knock,[&](Knock::Problem p){problem=p;});
    const auto asks=[&]{
        answered=0;problem.reset();
        knock.start(*Places::typed("127.0.0.1:"+QString::number(port)));
        check(until(9000,[&]{return answered || problem;}),"no answer at all");
        return answered>0;
    };
    enforce(nobodyHere);check(!asks(),"an address that is turned away gets an answer");
    enforce(onlyFar);check(!asks(),"an address that is not among those allowed gets an answer");
    enforce(onlyHere);check(asks(),"an allowed address gets no answer");
    enforce({});check(asks(),"no answer without rules");
}
void setting() {
    QSettings().remove("addresses");
    check(Guard::kept()==Rules(),"rules without a setting");
    Home home;
    auto *open=home.findChild<QPushButton *>("addresses");
    check(open && open->text()=="Everyone","the setting is missing");
    const auto sheet=[&]{
        open->click();
        auto *d=home.findChild<QDialog *>("addressDialog");
        check(d,"no dialog");
        return d;
    };
    auto *d=sheet();
    const auto rule=[](QDialog *in){return static_cast<parts::Segments *>(in->findChild<QFrame *>("addressRule"));};
    auto *who=rule(d);
    auto *list=d->findChild<QPlainTextEdit *>("addressList");
    auto *problem=d->findChild<QLabel *>("error");
    auto *save=d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    check(who && list && problem && list->isHidden(),"the parts of the dialog");
    who->group->button(1)->click();
    check(!list->isHidden(),"nowhere to write the addresses");
    save->click();check(!problem->isHidden(),"an empty list was taken");
    list->setPlainText("192.168.1.0/24, everyone");
    save->click();check(!problem->isHidden() && problem->text().contains("everyone") && Guard::kept()==Rules(),"a wrong address was taken");
    list->setPlainText("192.168.1.0/24, 10.0.0.7\n10.0.0.7");
    save->click();
    check(until(2000,[&]{return !home.findChild<QDialog *>("addressDialog");}),"the dialog stays open");
    check(Guard::kept()==Rules{Rules::Only,{"192.168.1.0/24","10.0.0.7"}} && open->text()=="Only 2" && !Guard::admits(QHostAddress("10.0.0.8")) && Guard::admits(QHostAddress("10.0.0.7")),"the rules are not in force");
    d=sheet();rule(d)->group->button(0)->click();
    d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    check(Guard::kept()==Rules() && !QSettings().contains("addresses") && Guard::admits(QHostAddress("10.0.0.8")) && open->text()=="Everyone","the rules stay");
    // Someone damaged them: rather nobody than everyone.
    QSettings().setValue("addresses","only everyone");
    check(Guard::kept()==Rules{Rules::Only,{}},"damaged rules let everyone in");
    QSettings().remove("addresses");
}
}
int main(int argc,char **argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxGuardCheck");
    QSettings().clear();
    QSslSocket::setActiveBackend("openssl");
    const auto clean=qScopeGuard([]{Guard::enforce({});QSettings().clear();});
    try {
        if (app.arguments().contains("--relay")) relayed();
        else if (app.arguments().contains("--quic")) {sessions(true);saved();}
        else {words();sessions(false);byAddress();setting();}
        qInfo()<<"Addresses that may connect passed";
    } catch (const std::exception &e) {
        qCritical()<<"Failed:"<<e.what();
        return 1;
    }
    return 0;
}
