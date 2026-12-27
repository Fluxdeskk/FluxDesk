// A phone as the host, seen from the viewer: its buttons in the session menu,
// what they send, what the phone takes back or no longer offers, malformed
// messages, and an earlier version that knows nothing of it. Real connections
// with a made-up phone. The phone's own side is in tests/hosting.cpp.
#include "phonehost.h"
#include "hostcontrol.h"
#include "viewingsession.h"
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QMenu>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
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
struct Pattern final : Capture {
    QImage image;
    int n=0;
    explicit Pattern(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
constexpr int every=(1<<phoneActs)-1;
struct Pair {
    QList<Input> received;
    QList<PhoneAct> pressed;
    Link host{+[](const flux::Display &d,int,Sound){return std::unique_ptr<Capture>(std::make_unique<Pattern>(d));},{},[this](const flux::Display &,Input e){if (e.action!=Action::Locks) received.append(e);}}; // Windows also tells which lock keys are on.
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QList<PhoneState> told;
    QSize shown;
    bool ended=false;
    Config cfg;
    Pair() {
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.mbps=40;cfg.control=true;
        cfg.screens={{"phone","Screen",{0,0,1080,2400},{720,1600}}};
    }
    void start(PhoneState state) {
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this]{ended=true;});
        QObject::connect(&viewer,&Link::phoneOffered,&session,[this](PhoneState s){told.append(s);});
        QObject::connect(&viewer,&Link::frame,&session,[this](int,Picture p){shown=p.image().size();});
        QObject::connect(&session,&ViewingSession::input,&session,&ViewingSession::deliver);
        host.enablePhone(state,[this](PhoneAct act){pressed.append(act);});
        host.host(cfg,QHostAddress::LocalHost,0);
        check(until(8000,[&]{return shown.isValid() && !session.windows().isEmpty();}),"no picture");
    }
    QMenu *menu() {
        auto *m=session.windows().first()->findChild<QMenu *>("phoneMenu");
        check(m,"there is no menu for a phone");
        return m;
    }
    bool offered() {return !menu()->parentWidget()->isHidden();}
    void press(PhoneAct act) {
        auto *a=menu()->findChild<QAction *>(QString("phone%1").arg(int(act)));
        check(a,"a button of the phone is not in the menu");
        a->trigger();
    }
    ~Pair() {viewer.stop();host.stop();}
};
void wire() {
    for (const PhoneState &s:{PhoneState{},PhoneState{every,false},PhoneState{1,true}}) check(W::readPhoneState(W::phoneState(s))==s,"a state does not read back");
    for (int i=1;i<=phoneActs;++i) check(W::readPhoneAct(W::phoneAct(PhoneAct(i)))==PhoneAct(i),"a button does not read back");
    const auto s=W::phoneState({every,true}),a=W::phoneAct(PhoneAct::Lock);
    const auto broken=[](QByteArray b,int at,int value){b[at]=char(value);return b;};
    for (const auto &bad:{QByteArray(),s.chopped(1),s+'x',broken(s,0,41),broken(s,1,1<<phoneActs),broken(s,1,255),broken(s,2,2),broken(s,2,255)})
        check(!W::readPhoneState(bad),"a malformed state was read");
    for (const auto &bad:{QByteArray(),a.chopped(1),a+'x',broken(a,0,40),broken(a,1,0),broken(a,1,phoneActs+1),broken(a,1,255)})
        check(!W::readPhoneAct(bad),"a malformed button was read");
}
void buttons() {
    Pair p;p.start({every,false});
    check(until(5000,[&]{return p.offered();}) && p.told.last()==PhoneState{every,false},"the viewer hears of no phone");
    check(p.menu()->actions().size()==phoneActs,"a button is missing");
    // In the order in which they were pressed, and nothing else reaches the phone.
    for (int i=1;i<=phoneActs;++i) p.press(PhoneAct(i));
    check(until(5000,[&]{return p.pressed.size()==phoneActs;}),"a button did not arrive");
    for (int i=0;i<phoneActs;++i) check(p.pressed[i]==PhoneAct(i+1),"the wrong button");
    check(p.received.isEmpty(),"a button also became input");
    // A finger has no relative motion.
    check(!(p.session.windows().first()->allowed()&FreePointer) && (p.session.windows().first()->allowed()&PhoneHost),"the wrong abilities");
    // More than anyone can press is left out, and the session goes on.
    p.pressed.clear();
    for (int i=0;i<200;++i) p.viewer.requestPhone(PhoneAct::VolumeUp);
    QElapsedTimer clock;clock.start();
    check(until(3000,[&]{return !p.pressed.isEmpty();}),"no button after a moment");
    until(400,[]{return false;});
    check(p.pressed.size()<=40 && !p.ended,"a flood of buttons");
    // Some of them stop working, such as after its owner turned control off.
    p.host.enablePhone({phoneBit(PhoneAct::VolumeUp),false},[&](PhoneAct act){p.pressed.append(act);});
    check(until(5000,[&]{return p.menu()->actions().size()==1;}),"the menu keeps a button that is gone");
    until(1100,[]{return false;});p.pressed.clear();
    p.viewer.requestPhone(PhoneAct::Lock);p.viewer.requestPhone(PhoneAct::VolumeUp);
    check(until(5000,[&]{return !p.pressed.isEmpty();}) && p.pressed==QList<PhoneAct>{PhoneAct::VolumeUp},"a button that is gone still works");
    // Taken back for the rest of the session.
    p.host.revokeControl();
    check(until(5000,[&]{return !p.offered();}),"the menu stays without control");
    until(1100,[]{return false;});p.pressed.clear();
    p.viewer.requestPhone(PhoneAct::VolumeUp);
    check(!until(500,[&]{return !p.pressed.isEmpty();}) && !p.ended,"a button works without control");
}
void watching() {
    Pair p;p.cfg.control=false;p.start({every,true});
    check(until(5000,[&]{return !p.told.isEmpty();}) && p.told.last()==PhoneState{0,true} && !p.offered(),"someone who only watches gets buttons");
    p.viewer.requestPhone(PhoneAct::Home);
    check(!until(500,[&]{return !p.pressed.isEmpty();}) && !p.ended,"someone who only watches pressed a button");
}
void locked() {
    // Its owner turns control off before they say yes, and reads that nobody gets it then. So nobody does, also after it is on again.
    Pair p;
    Config got;
    bool live=false,early=false;
    p.cfg.options.tools=Files|Clipboard;
    const auto press=[&](PhoneAct act){p.pressed.append(act);};
    QObject::connect(&p.viewer,&Link::started,&p.session,[&](const Config &c){got=c;live=true;});
    QObject::connect(&p.viewer,&Link::finished,&p.session,[&]{p.ended=true;});
    QObject::connect(&p.host,&Link::invitation,&p.viewer,&Link::join);
    QObject::connect(&p.host,&Link::pending,&p.host,[&]{
        p.host.enablePhone({0,true},press);p.host.enablePhone({every,false},press);
        early=live;p.host.approve();
    });
    p.host.enablePhone({every,false},press);
    p.host.host(p.cfg,QHostAddress::LocalHost,0);
    check(until(8000,[&]{return live || p.ended;}) && live && !early,"no session after control was turned off");
    check(!got.control && got.toolsOffered,"control is offered although it was turned off, or files are not");
    p.viewer.input(0,{Action::Down,32768,32768,1});p.viewer.input(0,{Action::Up,32768,32768,1});p.viewer.requestPhone(PhoneAct::Home);
    check(!until(500,[&]{return !p.received.isEmpty() || !p.pressed.isEmpty();}) && !p.ended,"someone controls a phone whose owner turned that off");
}
void earlier() {
    // It gets the picture and can tap, and never hears of a phone.
    Pair p;p.viewer.limitAbilities(0xffffffffu);p.start({every,false});
    check(!until(1500,[&]{return !p.told.isEmpty() || p.offered();}) && !p.ended,"an earlier viewer was told of a phone");
    emit p.session.windows().first()->input({Action::Down,32768,32768,1});
    emit p.session.windows().first()->input({Action::Up,32768,32768,1});
    check(until(5000,[&]{return std::any_of(p.received.begin(),p.received.end(),[](const Input &e){return e.action==Action::Up && e.code==1;});}),"an earlier viewer cannot tap");
}
void computer() {
    // An ordinary host says nothing about it, whatever a viewer asks.
    Pair p;
    QObject::connect(&p.host,&Link::pending,&p.host,&Link::approve);
    QObject::connect(&p.host,&Link::invitation,&p.viewer,&Link::join);
    QObject::connect(&p.viewer,&Link::started,&p.session,[&](Config c){p.session.start(c,1);});
    QObject::connect(&p.viewer,&Link::finished,&p.session,[&]{p.ended=true;});
    p.host.host(p.cfg,QHostAddress::LocalHost,0);
    check(until(8000,[&]{return !p.session.windows().isEmpty() && (p.session.windows().first()->allowed()&FreePointer);}),"no session with a computer");
    check(!p.offered() && !(p.session.windows().first()->allowed()&PhoneHost),"a computer looks like a phone");
    p.viewer.requestPhone(PhoneAct::Home);
    check(!until(500,[&]{return p.ended;}),"asking a computer ended the session");
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("PhoneHostTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    try {
        wire();buttons();watching();locked();earlier();computer();
        qInfo()<<"A phone as the host: its buttons, taking them back, malformed messages and earlier versions";
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
