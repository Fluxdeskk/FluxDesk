// Several saved devices visit this computer at the same time, one leaves and
// the others stay, access that is taken away ends a visit, and the computer is
// reached while it views another one. A computer that sleeps is called and opens
// once it is awake. A real main window and real connections
// on this computer, with made-up displays and nothing that touches the pointer.
#include "collaboration.h"
#include "endlock.h"
#include "halls.h"
#include "home.h"
#include "hostcontrol.h"
#include "loopguard.h"
#include "participants.h"
#include "saveddevices.h"
#include "sessionrecorder.h"
#include "viewingsession.h"
#include "wake.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSslSocket>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUdpSocket>
#include <optional>
#include <stdexcept>
using namespace flux;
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
const flux::Display screen{"one","One",{0,0,640,360},{640,360}};
QByteArray secretOf(char c) {return QByteArray(32,c);}
Saved::Device deviceOf(char c,const char *name,bool control=true) {
    Saved::Device d;
    d.key=Saved::publicKey(secretOf(c));d.name=name;d.local=true;d.control=control;d.everyDisplay=true;d.files=true;
    return d;
}
// One of the devices, as another computer would come.
struct Visit {
    Link link;
    bool live=false,ended=false,control=false;
    int frames=0,power=0;
    bool mayAdd=false;
    QString why,sees;
    Visit(char c,const QByteArray &host,const QByteArray &computer={}) {
        link.setComputer(computer);
        QObject::connect(&link,&Link::started,&link,[this](const Config &c,bool){live=true;control=c.control;});
        QObject::connect(&link,&Link::finished,&link,[this](const QString &reason){ended=true;why=reason;});
        QObject::connect(&link,&Link::virtualScreenAction,&link,[this](QString,bool on){mayAdd=on;});
        QObject::connect(&link,&Link::powerOffered,&link,[this](int actions){power=actions;});
        QObject::connect(&link,&Link::displayUser,&link,[this](int,QString name){sees=name;});
        QObject::connect(&link,&Link::frame,&link,[this](int id,const Picture &p){++frames;link.presented(id,p.sequence);});
        link.openSaved(0,secretOf(c),host,RelayAccess::Disabled,{QHostAddress::LocalHost});
    }
    bool sees_picture(int ms=15000) {const int before=frames;return until(ms,[&]{return ended || frames>before+2;}) && !ended;}
    ~Visit() {link.stop();}
};
}
namespace flux { struct VisitsTest {
    static void prepare() {
        Home::eyes=[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture> {return std::make_unique<Still>(d);};
        Home::seen=[]{return QVector<flux::Display>{screen};};
        Home::permitted=[](bool,QString &){return true;};
        host(); // The first approval of a device makes this key.
    }
    static QByteArray host() {return Saved::publicKey(Saved::seed(Saved::hostRole(true),true));}
    static void several() {
        auto trusted=deviceOf('c',"Work PC");trusted.powerControls=true;
        for (const auto &d:{deviceOf('a',"Laptop"),deviceOf('b',"Tablet",false),trusted,deviceOf('d',"Old PC"),deviceOf('e',"Fifth")}) check(Saved::save(d,true),"could not allow a device");
        Home home;home.show();
        check(until(3000,[&]{return home.halls->open(0);}),"nobody listens");
        Visit a('a',host());
        check(a.sees_picture() && a.control,"the first device does not see the screen");
        check(until(3000,[&]{return home.sharing && home.link && home.halls->open(0);}),"the first visit closed the door");
        // The second comes while the first works. Each has its own permissions.
        Visit b('b',host());
        check(b.sees_picture() && !b.control && !a.ended,"a second device does not get in beside the first");
        check(until(3000,[&]{return home.visitors()==2 && home.viewersButton->text().contains('2');}),"the second is not under Viewers");
        Visit c('c',host()),d('d',host());
        check(c.sees_picture() && d.sees_picture() && a.sees_picture() && b.sees_picture() && until(3000,[&]{return home.visitors()==4;}),"four devices at once");
        // Without systemd-logind, as in a container, nothing can restart this computer, so nobody is offered it.
        const auto power=powerControl();
        const bool restarts=power && power->actions();
        check(until(3000,[&]{return a.mayAdd && c.mayAdd && d.mayAdd && bool(c.power)==restarts;}) && !b.mayAdd && !b.power && !d.power,
              "a further device does not get what it was allowed, or gets more");
        // There is an end to it, far above this, and whoever comes too late hears why.
        Participants::maxGuests=3;
        Visit e('e',host());
        check(until(15000,[&]{return e.ended;}) && e.why.contains("as many viewers") && !e.live && home.visitors()==4,"a fifth device got in, or does not hear why not");
        // One leaves. The place is free, the others notice nothing.
        c.link.stop();
        check(until(8000,[&]{return home.visitors()==3;}) && a.sees_picture() && b.sees_picture() && d.sees_picture(),"others were cut off when one left");
        // Access that is taken away ends a visit at once.
        check(Saved::remove(deviceOf('d',"Old PC"),true),"could not remove access");
        home.refreshDevices();
        // The device hears of it first, and the window here once the encoder has stopped.
        check(until(8000,[&]{return d.ended && home.visitors()==2;}) && a.sees_picture(),"a device without access is still here");
        Visit again('d',host());
        check(until(35000,[&]{return again.ended;}) && !again.live,"a device came back without access");
        // The first one leaves. The other stays, and the next one gets its place with all of its features.
        a.link.stop();
        check(until(8000,[&]{return !home.link && home.visitors()==1;}) && b.sees_picture() && home.sharing && home.busy(),"the others went with the first");
        Visit next('a',host());
        check(next.sees_picture() && b.sees_picture() && until(3000,[&]{return home.link!=nullptr;}) && home.visitors()==2,"nobody can take the first place again");
        next.link.stop();
        check(until(8000,[&]{return !home.link && home.visitors()==1;}) && b.sees_picture(),"the second time the first left");
        b.link.stop();
        check(until(8000,[&]{return !home.sharing && !home.participants && !home.busy();}) && home.pages->currentIndex()!=3,"the window still says that someone is here");
        // As if nothing had been.
        Visit last('b',host());
        check(last.sees_picture(),"nobody can come after everyone left");
        // The person here ends it for all of them.
        Visit two('a',host());
        check(two.sees_picture() && home.visitors()==2,"two again");
        // Control is taken from one of them. It stays, and has to ask next time.
        bool lost=false;
        QObject::connect(&two.link,&Link::controlRevoked,&two.link,[&]{lost=true;});
        for (auto *b:home.participants->findChildren<QPushButton *>()) if (b->text()==QObject::tr("Revoke control") && !b->isHidden()) b->click();
        check(until(5000,[&]{return lost;}),"control was not taken away");
        const auto left=Saved::devices(true);
        check(std::none_of(left.begin(),left.end(),[](const Saved::Device &d){return d.name=="Laptop";}),"it could come back with control at once");
        home.refreshDevices();
        check(!until(1500,[&]{return two.ended;}) && home.visitors()==2,"the visit ended with its saved access");
        home.end();
        check(until(8000,[&]{return last.ended && two.ended && !home.busy();}),"stopping does not reach everyone");
        // A setting that needs a new listener waits until the last one has left.
        check(until(5000,[&]{return home.halls->open(0);}),"nobody listens afterwards");
    }
    // Two computers that control each other would send the pointer around in circles.
    static void circles() {
        const auto far=QByteArray(32,'z'),farId=Saved::publicKey(far);
        const auto me=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),farId);
        const auto answers=[&](Link &other) {
            QObject::connect(&other,&Link::returning,&other,[&other]{
                Config cfg;cfg.screens.append(screen);cfg.control=true;cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;other.acceptSaved(cfg);
            });
            other.setComputer("X");
            other.openSaved(Saved::port(farId),far,Saved::publicKey(me),RelayAccess::Disabled);
        };
        const auto still=[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);};
        Saved::Device there;there.name="Computer X";there.key=farId;there.local=true;there.place="127.0.0.1";
        Home home;home.show();
        {
            Link other(still,{},[](const flux::Display &,Input){});
            answers(other);
            home.reconnect(there);
            check(until(20000,[&]{return home.sessions.size()==1 && !home.link;}),"could not view the other computer");
            Visit b('b',host(),"X");
            check(b.sees_picture() && home.sessions.size()==1,"someone there cannot even watch");
            // Someone at that computer opens this one, which controls it.
            Visit a('a',host(),"X");
            check(until(15000,[&]{return a.ended;}) && a.why.contains("circles") && home.sessions.size()==1 && !home.sessions[0]->ending() && !b.ended,
                  "two computers control each other, or the wrong one ended");
            // A third one may.
            Visit c('a',host(),"Y");
            check(c.sees_picture() && home.sessions.size()==1,"a third computer is refused");
            home.sessions[0]->end();
            check(until(10000,[&]{return home.sessions.isEmpty();}),"the view did not end");
        }
        check(until(8000,[&]{return !home.visitors();}),"visits did not end");
        {
            // The other way around: X controls this computer, and someone here opens X.
            Visit a('a',host(),"X");
            check(a.sees_picture() && until(5000,[]{return !LoopGuard::visitors().isEmpty();}),"X does not control this computer");
            check(LoopGuard::visitors()==LoopGuard::question()+LoopGuard::answer(LoopGuard::question(),"X"),"who controls this computer is wrong");
            {
                Link other(still,{},[](const flux::Display &,Input){}),mine;
                QString why;
                QObject::connect(&mine,&Link::finished,&mine,[&](const QString &text){why=text;});
                answers(other);
                mine.openSaved(0,me,farId,RelayAccess::Disabled,{QHostAddress::LocalHost});
                check(until(20000,[&]{return why.contains("circles");}) && !a.ended,"this computer controls the one that controls it");
            }
            // As the app does for visits through the service from before sign-in.
            a.link.stop();
            Link second;
            QString why;
            QObject::connect(&second,&Link::started,&second,[&]{const auto question=QByteArray(16,'q');second.avoid(question+LoopGuard::answer(question,"W")+LoopGuard::answer(question,"X"));});
            QObject::connect(&second,&Link::finished,&second,[&](const QString &text){why=text;});
            Link again(still,{},[](const flux::Display &,Input){});
            answers(again);
            second.openSaved(0,me,farId,RelayAccess::Disabled,{QHostAddress::LocalHost});
            check(until(20000,[&]{return why.contains("circles");}),"visits through the service do not count");
        }
    }
    // A device that may do so brings another one of its person, which gets the same and goes with it.
    // The question of a stranger is open here. A saved device still gets in, and the stranger hears that there is no room.
    static void asking() {
        QSettings().setValue("findable",true);
        check(Saved::save(deviceOf('a',"Laptop"),true),"could not allow the device");
        Home home;home.show();home.beFound();
        check(until(3000,[&]{return home.halls->open(0) && home.porch && home.porch->listening();}),"nobody listens");
        Knock knock;std::optional<Knock::Problem> problem;
        QObject::connect(&knock,&Knock::answered,&knock,[&]{knock.ask();});
        QObject::connect(&knock,&Knock::failed,&knock,[&](Knock::Problem p){problem=p;});
        knock.start(*Places::typed("127.0.0.1:"+QString::number(home.porch->port())));
        check(until(10000,[&]{return !home.visitorDialog.isNull();}),"nobody asks the person here");
        Visit a('a',host());
        check(a.sees_picture() && home.visitorDialog.isNull() && !home.letting,"the question of a stranger keeps a saved device out");
        check(until(5000,[&]{return bool(problem);}) && problem==Knock::Problem::InUse,"the stranger hears something else");
        a.link.stop();
        check(until(8000,[&]{return !home.busy();}),"not back to waiting");
        QSettings().remove("findable");
    }
    static void bringing() {
        const auto device=[&](char c) {
            const auto all=Saved::devices(true);
            const auto it=std::find_if(all.begin(),all.end(),[&](const Saved::Device &d){return d.key==Saved::publicKey(secretOf(c));});
            return it==all.end()?std::optional<Saved::Device>():std::optional<Saved::Device>(*it);
        };
        auto laptop=deviceOf('a',"Laptop");laptop.powerControls=true;
        check(Saved::save(laptop,true) && Saved::save(deviceOf('b',"Tablet"),true),"could not allow the devices");
        Home home;home.show();
        check(until(3000,[&]{return home.halls->open(0);}),"nobody listens");
        Visit a('a',host()),b('b',host());
        int may=-1;QHash<QByteArray,bool> answers;
        QObject::connect(&a.link,&Link::mayBring,&a.link,[&](bool on){may=on;});
        QObject::connect(&a.link,&Link::brought,&a.link,[&](const QByteArray &key,bool in){answers[key]=in;});
        check(a.sees_picture() && b.sees_picture(),"the devices do not see the screen");
        // Nobody allowed it, so a wish has no effect.
        const auto phone=Saved::publicKey(secretOf('p'));
        a.link.bring(phone,"Phone");
        check(!until(1500,[&]{return may>=0 || device('p');}),"a device brings another one although nobody allowed that");
        check(Saved::permit(laptop,&Saved::Device::brings,true),"could not allow it");home.refreshDevices();
        check(until(5000,[&]{return may==1;}),"it does not hear that it may");
        a.link.bring(phone,"Phone\n<b>");a.link.bring(Saved::publicKey(secretOf('b')),"Tablet");
        check(until(5000,[&]{return answers.size()==2;}) && answers[phone] && device('p'),"it was not let in");
        const auto got=*device('p');
        check(got.control && got.powerControls && got.everyDisplay && got.files && !got.brings && got.broughtBy==laptop.key && got.name=="Phone b" && !device('b')->brings && device('b')->broughtBy.isEmpty(),
              "it has other permissions than the one that brought it");
        check(until(5000,[&]{return home.halls->open(0);}),"nobody listens");
        Visit p('p',host());
        check(p.sees_picture() && p.control && a.sees_picture(),"the one that was brought does not get in");
        // Someone here takes it out. The one that brought it can't bring it back, only someone here can allow it again.
        check(Saved::remove(*device('p'),true) && !device('p') && device('a'),"it is not taken out");home.refreshDevices();
        check(until(8000,[&]{return p.ended;}),"it is still here");
        answers.clear();a.link.bring(phone,"Phone");
        check(until(5000,[&]{return answers.contains(phone);}) && !answers[phone] && !device('p') && Saved::takenOut(phone),"one that was taken out is brought back");
        auto again=deviceOf('p',"Phone");again.broughtBy=laptop.key;
        check(Saved::save(deviceOf('p',"Phone"),true) && !Saved::takenOut(phone) && Saved::remove(*device('p'),true) && Saved::takenOut(phone) && Saved::save(again,true),"it never can be allowed again");
        // One that may come for a while only does not let others in.
        auto passing=*device('a');passing.until=QDateTime::currentSecsSinceEpoch()+3600;
        check(Saved::save(passing,true),"could not limit it");home.refreshDevices();
        check(until(5000,[&]{return may==0;}),"it may still bring others");
        a.link.bring(Saved::publicKey(secretOf('r')),"Watch");
        check(!until(1500,[&]{return device('r').has_value();}),"others stay longer than the one that brings them");
        passing.until=0;check(Saved::save(passing,true),"could not lift the limit");home.refreshDevices();
        check(until(5000,[&]{return may==1;}),"it may not bring others again");
        // Without the permission nobody more comes, and those who did stay.
        check(Saved::permit(*device('a'),&Saved::Device::brings,false),"could not take it back");home.refreshDevices();
        check(until(5000,[&]{return may==0;}),"it does not hear that it may not");
        a.link.bring(Saved::publicKey(secretOf('q')),"Watch");
        check(!until(1500,[&]{return device('q').has_value();}) && device('p'),"it still brings others");
        // They go when the one that brought them goes.
        check(Saved::remove(*device('a'),true) && !device('p') && device('b'),"the one it brought stays without it");
        home.refreshDevices();
        check(until(8000,[&]{return a.ended;}) && b.sees_picture(),"they are still here");
        b.link.stop();
        check(until(8000,[&]{return !home.busy();}),"not back to waiting");
    }
    // "No more recording" counts for this visit, for the next ones of the same device, and for nobody else.
    static void recording() {
        const auto may=[](char c) {
            const auto all=Saved::devices(true);
            return std::any_of(all.begin(),all.end(),[&](const Saved::Device &d){return d.key==Saved::publicKey(secretOf(c)) && d.recording;});
        };
        for (auto d:{deviceOf('a',"Laptop"),deviceOf('b',"Tablet")}) {d.recording=true;check(Saved::save(d,true),"could not allow a device");}
        // As the button in the session tools for one of them does.
        const auto refuse=[](const QString &title) {
            for (auto *w:QApplication::topLevelWidgets()) if (auto *t=qobject_cast<Collaboration *>(w);t && t->windowTitle()==title)
                for (auto *b:t->findChildren<QPushButton *>()) if (b->text()==QObject::tr("Allow no more recording") && b->isEnabled()) {b->click();return true;}
            return false;
        };
        Home home;home.show();
        check(until(3000,[&]{return home.halls->open(0);}),"nobody listens");
        {
            Visit a('a',host());
            Collaboration first(&a.link,false);
            check(a.sees_picture() && until(5000,[&]{return first.recordings()->allowed();}),"the first device may not record");
            Visit b('b',host());
            Collaboration second(&b.link,false);
            check(b.sees_picture() && until(5000,[&]{return second.recordings()->allowed();}),"the second device may not record");
            check(refuse(QObject::tr("Primary viewer")),"no button for the first device");
            check(until(5000,[&]{return !first.recordings()->allowed();}) && !may('a') && a.sees_picture(),"the first device may still record, or had to go");
            check(second.recordings()->allowed() && may('b'),"the second device lost it as well");
            check(refuse("FluxDesk · Tablet") && until(5000,[&]{return !second.recordings()->allowed();}) && !may('b') && b.sees_picture(),"the second device may still record, or had to go");
        }
        check(until(8000,[&]{return !home.busy();}) && until(3000,[&]{return home.halls->open(0);}),"not back to waiting");
        {
            // One of an earlier version only knows the end of all tools. That counts for this visit, and the next ones lose recording alone.
            auto old=deviceOf('d',"Old PC");old.recording=old.clipboard=true;
            check(Saved::save(old,true),"could not allow the old device");home.refreshDevices();home.listenForSaved();
            const auto keeps=[] {
                const auto all=Saved::devices(true);
                return std::any_of(all.begin(),all.end(),[](const Saved::Device &d){return d.key==Saved::publicKey(secretOf('d')) && d.files && d.clipboard;});
            };
            Visit d('d',host());
            int mask=-1;QObject::connect(&d.link,&Link::toolsChanged,&d.link,[&](int tools){mask=tools;});
            check(d.sees_picture() && until(5000,[&]{return mask>0;}) && may('d') && keeps(),"the old device has no tools");
            check(refuse(QObject::tr("Primary viewer")) && until(5000,[&]{return !mask;}) && !may('d'),"the old device may still record");
            check(!until(500,[&]{return !keeps();}),"it lost files and the clipboard for its next visits as well");
        }
        check(until(8000,[&]{return !home.busy();}) && until(3000,[&]{return home.halls->open(0);}),"not back to waiting");
        Visit again('a',host());
        Collaboration later(&again.link,false);
        check(again.sees_picture() && !until(1500,[&]{return later.recordings()->allowed();}),"it may record again without anyone allowing that");
        again.link.stop();
        check(until(8000,[&]{return !home.busy();}),"not back to waiting");
    }
    // The computer locks once the last one has left, if one of them was to leave it locked.
    static void locking() {
        int locks=0;
        const auto before=std::exchange(EndLock::lock,[&]{++locks;});
        const auto done=qScopeGuard([&]{EndLock::lock=before;});
        auto careful=deviceOf('a',"Laptop");careful.lockAfter=true;
        check(Saved::save(careful,true) && Saved::save(deviceOf('b',"Tablet",false),true),"could not allow the devices");
        Home home;home.show();
        {
            Visit a('a',host());
            check(a.sees_picture(),"the first device does not see the screen");
            {
                Visit b('b',host());
                check(b.sees_picture(),"nor does the second");
                a.link.stop();
                check(!until(1500,[&]{return locks>0;}) && !b.ended,"it locked while someone still works here");
            }
            check(until(8000,[&]{return locks==1;}),"it stays open after the last one left");
        }
        {
            // One without that wish leaves it as it is.
            Visit b('b',host());
            check(b.sees_picture(),"the second device cannot come again");
            b.link.stop();
            check(!until(1500,[&]{return locks>1;}),"it locked although nobody wanted that");
        }
        check(until(8000,[&]{return !home.busy();}),"not back to waiting");
        // A connection that breaks is given a moment.
        const int one=1,two=2;
        EndLock::began(&one);EndLock::ended(&one,true,true);
        check(EndLock::waiting() && !until(500,[&]{return locks>1;}),"it did not wait for the one that was cut off");
        EndLock::began(&two);
        check(!EndLock::waiting(),"it still waits although that one is back");
        EndLock::ended(&two,false,false);
        check(until(3000,[&]{return locks==2;}),"the wish of the one before was forgotten");
        Saved::remove(careful,true);Saved::remove(deviceOf('b',"Tablet"),true);
    }
    static void whileViewing() {
        // This computer views another one.
        const auto far=QByteArray(32,'z'),farId=Saved::publicKey(far);
        const auto me=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),farId);
        Link other([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[](const flux::Display &,Input){});
        QObject::connect(&other,&Link::returning,&other,[&other]{
            Config cfg;cfg.screens.append(screen);cfg.control=true;cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;other.acceptSaved(cfg);
        });
        other.openSaved(Saved::port(farId),far,Saved::publicKey(me),RelayAccess::Disabled);
        Home home;home.show();
        Saved::Device there;there.name="Third computer";there.key=farId;there.local=true;there.place="127.0.0.1";
        home.reconnect(there);
        check(until(20000,[&]{return home.sessions.size()==1 && !home.link;}),"could not view the other computer");
        check(home.halls->open(0),"viewing closed the door");
        home.hide();
        Visit a('a',host());
        check(a.sees_picture() && home.sessions.size()==1 && !home.sessions[0]->ending(),"not reachable while it views another computer");
        check(!home.isVisible(),"the main window came in front of the other computer");
        Visit b('b',host());
        check(b.sees_picture() && a.sees_picture() && home.visitors()==2,"a second one while viewing");
        // The view ends, the visits go on.
        home.sessions[0]->end();
        check(until(10000,[&]{return home.sessions.isEmpty();}) && a.sees_picture() && b.sees_picture(),"the visits ended with the view");
        a.link.stop();b.link.stop();
        check(until(10000,[&]{return !home.busy() && home.halls->open(0);}),"not back to waiting");
    }
    // A computer in the list that sleeps is called, and its session opens once it is awake.
    static void waking() {
        const auto far=QByteArray(32,'w'),farId=Saved::publicKey(far);
        const auto me=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),farId);
        QUdpSocket ear;
        check(ear.bind(QHostAddress(QHostAddress::AnyIPv4),0),"a port");
        Wake::ports={ear.localPort()};
        const auto mac=QByteArray::fromHex("001122334455");
        if (!Wake::call({{mac,QHostAddress("192.168.1.20"),24}})) {qInfo()<<"This computer has no network to call on.";return;}
        Saved::Device there;there.name="Sleeping PC";there.key=farId;there.local=true;there.place="127.0.0.1";
        there.cards=Wake::pack({{mac,QHostAddress("192.168.1.20"),24}});
        check(Saved::save(there,false),"could not save the computer");
        Home home;home.show();
        home.checkPresence();
        check(until(20000,[&]{return home.presenceOf(there)==Presence::Offline;}),"a computer that sleeps does not look like one");
        QMenu menu;home.computerMenu(there,&menu);
        check(menu.findChild<QAction *>("wakeComputer"),"its menu has no way to wake it");
        const auto calls=[&]{int n=0;while (ear.hasPendingDatagrams()) {QByteArray heard(ear.pendingDatagramSize(),0);ear.readDatagram(heard.data(),heard.size());n+=heard==Wake::packet(mac);}return n;};
        until(300,[]{return false;});calls();
        home.openComputer(there);
        check(until(5000,[&]{return calls()>0;}),"nobody calls it");
        check(home.comeback && home.comeback->waking && home.sessions.isEmpty(),"it does not wait for the computer");
        // It is awake now.
        Link other([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[](const flux::Display &,Input){});
        QObject::connect(&other,&Link::returning,&other,[&other]{
            Config cfg;cfg.screens.append(screen);cfg.control=true;cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;other.acceptSaved(cfg);
        });
        other.openSaved(Saved::port(farId),far,Saved::publicKey(me),RelayAccess::Disabled);
        check(until(40000,[&]{return home.sessions.size()==1 && !home.link;}) && !home.comeback,"the session does not open once it is awake");
        home.sessions[0]->end();
        check(until(10000,[&]{return home.sessions.isEmpty();}),"the view did not end");
        Saved::remove(there,false);
    }
};}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QStandardPaths::setTestModeEnabled(true);
    const bool viewing=app.arguments().contains("--viewing");
    app.setOrganizationName("FluxDeskTest");app.setApplicationName(QString("Visits-%1").arg(app.applicationPid()));
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    VisitsTest::prepare();
    int result=0;
    try {
        styleApp();
        // The visitors are allowed in both runs.
        if (viewing) for (const auto &d:{deviceOf('a',"Laptop"),deviceOf('b',"Tablet",false)}) Saved::save(d,true);
        if (viewing) {VisitsTest::whileViewing();VisitsTest::circles();VisitsTest::locking();VisitsTest::waking();VisitsTest::asking();VisitsTest::bringing();}else {VisitsTest::several();VisitsTest::recording();}
        qInfo()<<(viewing?"Reached while viewing another computer":"Several saved devices at the same time");
    } catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    QSettings().clear();
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    return result;
}
