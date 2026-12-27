// Privacy mode and the block of the keyboard and mouse on Linux: the steps of a
// cover with parts that only pretend, the service that holds back the devices,
// and the parts for X11 on a server of its own. By hand, on a real desktop:
//   FluxCoverCheck --real dark|clear [SECONDS]   covers this desktop
//   FluxCoverCheck --crash [both]                darkens it and dies, also with the process that looks after it
//   FluxCoverCheck --repair                      what the next start of the app does then
//   FluxCoverCheck --devices                     blocks the devices here, as root
//   FluxCoverCheck --service UID                 does it for the app of that person, as root
#include "coverparts.h"
#include "endlock.h"
#include "evdevhold.h"
#include "holdservice.h"
#include "privacy.h"
#include "virtualscreen.h"
#include "x11.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocalSocket>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <csignal>
#include <dlfcn.h>
#include <functional>
#include <stdexcept>
#include <unistd.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/XInput.h>
#undef None
#undef Status
using namespace flux;
static void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
template<class F> static bool until(int ms,F done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {if (clock.elapsed()>ms) return false;QCoreApplication::processEvents(QEventLoop::AllEvents,5);QThread::msleep(5);}
    return true;
}
constexpr qint64 second=1000000;
// Parts that write down what happens to them.
struct Room {
    QStringList log;
    bool keys=false,holds=true,takes=true,darkens=true,stays=true,hides=true,guards=true,isLocked=false,locks=true,lifts=true,finished=false;
    qint64 escape=0,touched=0;
    bool ended=false,dark=false,held=false,shown=false,full=false,peeks=false,guarded=false;
    int left=0,lockedTimes=0;
    QVector<Cover::Event> told;
};
struct FakeHold final : Hold {
    Room &r;
    explicit FakeHold(Room &x):r(x) {}
    ~FakeHold() override {if (r.held) r.log<<"free";r.held=false;}
    bool pressed() override {return r.keys;}
    bool begin(QString *why) override {if (!r.takes) {*why="taken";return false;}r.held=true;r.log<<"hold";return true;}
    bool step() override {escape=r.escape;touched=r.touched;ended=r.ended;return r.holds;}
};
struct FakeShade final : Shade {
    Room &r;
    explicit FakeShade(Room &x):r(x) {}
    ~FakeShade() override {if (r.dark && r.lifts) r.log<<"UNLIFTED";}
    bool lift() override {
        if (r.dark && r.lifts) {r.log<<"light";r.dark=false;}
        return !r.dark;
    }
    bool begin(QString *why) override {if (!r.darkens) {*why="no tables";return false;}r.dark=true;r.log<<"dark";return true;}
    bool step() override {return r.stays;}
    void peek(bool on) override {
        // Bright only while the notice hides everything.
        if (on && !(r.shown && r.full)) r.log<<"SEEN";
        r.peeks=on;
    }
    QJsonObject before() override {if (r.dark) r.log<<"LATE";return {{"kind","test"}};}
};
struct FakeSign final : Sign {
    Room &r;
    explicit FakeSign(Room &x):r(x) {}
    ~FakeSign() override {r.shown=false;}
    bool show(bool everything,int left) override {if (!r.shown) r.log<<(everything?"notice":"line");r.shown=true;r.full=everything && r.hides;r.left=left;return r.full;}
    void hide() override {
        if (r.shown) r.log<<"away";
        if (r.peeks && r.dark) r.log<<"SEEN"; // Once it is over, the lock screen is there.
        r.shown=false;
    }
};
struct Visit {
    Room r;
    qint64 now=second;
    std::unique_ptr<LinuxCurtain> c;
    explicit Visit(Cover::Style style,std::function<void(Room &)> set={},bool sign=true,std::function<bool()> turn={}) {
        if (set) set(r);
        CoverParts p;
        p.turn=std::move(turn);
        p.hold=[this]{return std::make_unique<FakeHold>(r);};
        p.shade=[this]{return std::make_unique<FakeShade>(r);};
        if (sign) p.sign=[this]{return std::make_unique<FakeSign>(r);};
        p.lock=[this]{++r.lockedTimes;r.log<<"lock";if (r.locks) r.isLocked=true;};
        p.locked=[this]{return r.isLocked;};
        p.guard=[this](const QJsonObject &before)->std::shared_ptr<Keeper> {
            if (!r.guards || before.value("kind")!="test") return {};
            r.guarded=true;r.log<<"guard";
            return std::shared_ptr<Keeper>(new Keeper,[this](Keeper *k){r.finished=k->done;delete k;r.guarded=false;});
        };
        c=std::make_unique<LinuxCurtain>(std::move(p),[this](Cover::Event e){r.told.append(e);if (e==Cover::Up) r.log<<"up";},style);
    }
    bool run(double seconds) {
        for (const auto end=now+qint64(seconds*second);now<end;now+=20000) if (!c->step(now)) return false;
        return true;
    }
};
static void steps() {
    {
        Visit v(Cover::Dark);
        check(v.run(3) && v.r.dark && v.r.held && v.r.guarded && !v.r.shown,"the displays do not go dark");
        check(v.r.log.join(' ')=="hold notice guard dark away up" && v.r.told==QVector{Cover::Up},"the order is "+v.r.log.join(' '));
        // Someone here presses a key and sees why nothing happens. Then it is dark again.
        v.r.touched=v.now;v.run(.5);
        check(v.r.shown && v.r.peeks && v.r.dark,"a key shows nothing");
        v.run(3);
        check(!v.r.shown && !v.r.peeks,"the notice stays");
        v.r.touched=v.now;v.run(1);
        check(!v.r.shown,"every key shows the notice");
        // Escape counts down, and letting go stops it.
        v.r.escape=v.r.touched=v.now;v.run(1.5);
        check(v.r.shown && v.r.left==2,QString("the countdown is at %1").arg(v.r.left));
        v.r.escape=0;v.run(2);
        check(v.r.told==QVector{Cover::Up} && !v.r.shown && v.r.dark,"letting go of Escape does not count");
        v.r.escape=v.now;
        check(!v.run(4) && v.r.lockedTimes==1 && v.r.told==QVector{Cover::Up,Cover::EndedHere},"Escape does not end it");
        check(!v.r.dark && !v.r.held && !v.r.guarded && !v.r.log.contains("SEEN"),"something is left, or someone saw the screen: "+v.r.log.join(' '));
        check(v.r.log.indexOf("lock")<v.r.log.indexOf("light"),"light before the lock");
    }
    {
        // A lock that never comes lifts it after a while, and says so in the log.
        Visit v(Cover::Dark,[](Room &r){r.locks=false;});
        v.run(3);v.r.escape=v.now;
        check(v.run(7),"it does not wait for the lock");
        check(!v.run(3) && v.r.lockedTimes==3 && !v.r.dark && !v.r.held,QString("no lock: %1 tries").arg(v.r.lockedTimes));
    }
    {
        // The viewer leaves, and this computer locks first.
        Visit v(Cover::Dark);
        v.run(3);v.c->lock();v.c->lift();
        check(!v.run(1) && v.r.lockedTimes==1 && v.r.told==QVector{Cover::Up} && v.r.log.indexOf("lock")<v.r.log.indexOf("light"),"leaving does not lock first");
        Visit w(Cover::Dark);
        w.run(3);w.c->lift();
        check(!w.run(1) && !w.r.lockedTimes && !w.r.dark && !w.r.held,"leaving keeps something");
        Visit x(Cover::Dark);
        x.run(1);x.c->lift();
        check(!x.run(1) && x.r.told.isEmpty() && !x.r.dark && !x.r.held && !x.r.shown,"leaving early keeps something");
    }
    const auto fails=[](const char *what,std::function<void(Room &)> set) {
        Visit v(Cover::Dark,set);
        check(!v.run(6) && v.r.told==QVector{Cover::Failed} && !v.r.dark && !v.r.held && !v.r.shown,QString("%1: %2").arg(what,v.r.log.join(' ')));
    };
    fails("devices that cannot be taken",[](Room &r){r.takes=false;});
    fails("a display that stays bright",[](Room &r){r.darkens=false;});
    fails("nothing that brings the light back",[](Room &r){r.guards=false;});
    fails("a device that gets through while people read",[](Room &r){r.holds=false;});
    for (const bool shade:{false,true}) {
        Visit v(Cover::Dark);
        v.run(3);(shade?v.r.stays:v.r.holds)=false;
        const auto lost=v.now;
        while (v.r.told.size()<2 && v.c->step(v.now)) v.now+=20000;
        check(v.r.told==QVector{Cover::Up,Cover::Lost} && v.now-lost<100000,"a cover that has a hole is not told at once");
        check(!v.run(6) && v.r.lockedTimes && !v.r.dark && !v.r.held && !v.r.log.contains("SEEN"),"something stays after a cover was lost");
        check(v.r.log.indexOf("lock")<v.r.log.indexOf("light") && v.r.log.indexOf("lock")<v.r.log.indexOf("free"),"a lost cover shows the screen without the lock: "+v.r.log.join(' '));
        // Where only the keyboard and mouse were blocked, there is nothing to hide.
        Visit w(Cover::Clear);
        w.run(1);w.r.holds=false;
        check(!w.run(1) && w.r.told==QVector{Cover::Up,Cover::Lost} && !w.r.lockedTimes,"the end of a block locks");
    }
    {
        // Displays that do not get bright again are left to the guard.
        Visit v(Cover::Dark);
        v.run(3);v.c->lift();v.run(1);
        check(!v.r.dark && v.r.finished,"the guard is not told that it is done");
        Visit w(Cover::Dark);
        w.run(3);w.r.lifts=false;w.c->lift();w.run(1);
        check(w.r.dark && !w.r.finished && !w.r.guarded && !w.r.held,"the guard thinks that it is done while a display is dark");
    }
    {
        // One at a time. The next one touches nothing and says nothing before the first is gone.
        bool free=false;
        Visit v(Cover::Dark,{},true,[&]{return free;});
        check(v.run(8) && v.r.log.isEmpty() && v.r.told.isEmpty(),"two at once: "+v.r.log.join(' '));
        free=true;
        check(v.run(3) && v.r.dark && v.r.told==QVector{Cover::Up},"the next one does not start");
        Visit w(Cover::Dark,{},true,[]{return false;});
        w.run(1);w.c->lift();
        check(!w.run(1) && w.r.log.isEmpty() && w.r.told.isEmpty(),"one that waits cannot be called off");
        Visit x(Cover::Dark,{},true,[]{return false;});
        check(!x.run(25) && x.r.told==QVector{Cover::Failed} && x.r.log.isEmpty(),"it waits forever for another visit");
    }
    {
        // A key that is down goes up first.
        Visit v(Cover::Dark,[](Room &r){r.keys=true;});
        check(v.run(1) && !v.r.held,"it does not wait for a key");
        v.r.keys=false;
        check(v.run(3) && v.r.dark,"it waits forever");
        Visit w(Cover::Dark,[](Room &r){r.keys=true;});
        check(w.run(6) && w.r.dark,"a key that stays down keeps it from starting");
    }
    {
        // A notice that cannot hide everything never lets anyone look.
        Visit v(Cover::Dark,[](Room &r){r.hides=false;});
        v.run(3);v.r.touched=v.now;v.run(2);
        check(!v.r.peeks && !v.r.log.contains("SEEN"),"people here can look behind the notice");
        v.r.ended=true;
        check(!v.run(2) && v.r.told.last()==Cover::EndedHere && v.r.lockedTimes==1,"the service cannot end it");
        Visit w(Cover::Dark,{},false);
        check(w.run(1) && w.r.dark && w.r.told==QVector{Cover::Up},"it needs a notice");
    }
    {
        // Only the keyboard and mouse: nothing gets dark, and nothing has to be locked.
        Visit v(Cover::Clear);
        check(v.run(1) && v.r.held && !v.r.dark && v.r.shown && !v.r.full && v.r.told==QVector{Cover::Up},"the block does not start");
        v.r.escape=v.now;
        check(!v.run(4) && v.r.told==QVector{Cover::Up,Cover::EndedHere} && !v.r.lockedTimes && !v.r.held && !v.r.shown,"Escape does not end the block");
        Visit w(Cover::Clear);
        w.run(1);w.c->lock();w.c->lift();
        check(!w.run(1) && !w.r.lockedTimes && !w.r.held,"the block keeps something");
    }
    qInfo()<<"The steps of a cover: well";
}
// What the service says to the app of the person at the screen, and to others.
static void service(const QString &folder) {
    Room r;
    bool may=true;
    useHoldSocket(folder+"/hold");
    check(!servicePossible(),"a service that is not there");
    HoldService all(folder+"/hold",[&](uid_t who){return may && who==::getuid();},[&]{return std::make_unique<FakeHold>(r);});
    check(all.listening(),"the service cannot listen");
    // The app waits for the answer on a thread of its own.
    const auto ask=[&](Hold &hold,QString *why) {
        bool done=false,ok=false;
        auto *t=QThread::create([&]{ok=hold.begin(why);});
        QObject::connect(t,&QThread::finished,qApp,[&]{done=true;});
        t->start();until(6000,[&]{return done;});t->wait();delete t;
        return ok;
    };
    // So does the look whether it is there.
    const auto offered=[]{
        bool done=false,ok=false;
        auto *t=QThread::create([&]{ok=servicePossible();});
        QObject::connect(t,&QThread::finished,qApp,[&]{done=true;});
        t->start();until(4000,[&]{return done;});t->wait();delete t;
        return ok;
    };
    QString why;
    check(offered(),"the service does not answer");
    {
        auto hold=serviceHold();
        check(ask(*hold,&why) && r.held,"the service does not take the devices: "+why);
        check(until(1000,[&]{return hold->step() && !hold->escape && !hold->touched;}),"it says nothing");
        r.touched=1;
        check(until(1000,[&]{return hold->step() && hold->touched;}),"a key is not told");
        r.escape=micros();
        check(until(1000,[&]{return hold->step() && hold->escape;}),"Escape is not told");
        r.escape=0;
        check(until(1000,[&]{return hold->step() && !hold->escape;}),"letting go is not told");
        // One at a time.
        auto second=serviceHold();
        check(!ask(*second,&why),"two of them");
        check(r.held && hold->step(),"the second one ends the first");
        // It ends in the service, once the app has locked this computer or if it hangs.
        r.escape=micros();
        check(until(4500,[&]{return hold->step() && hold->ended;}) && r.held,"Escape does not end it, or someone could type before the lock");
        check(!until(3000,[&]{return !r.held;}) && until(6000,[&]{return !r.held;}),"an app that hangs keeps the devices");
    }
    r={};
    {
        auto hold=serviceHold();
        check(ask(*hold,&why) && r.held,"no time after Escape");
        r.escape=micros();
        check(until(4500,[&]{return hold->step() && hold->ended;}),"Escape does not end it again");
        hold.reset(); // The lock is there.
        check(until(1000,[&]{return !r.held;}),"they stay blocked behind the lock");
    }
    r={};
    {
        auto hold=serviceHold();
        check(ask(*hold,&why) && r.held,"no second time");
        hold.reset(); // As when the app crashes.
        check(until(1000,[&]{return !r.held;}),"the devices stay taken without the app");
    }
    {
        auto hold=serviceHold();
        check(ask(*hold,&why) && r.held,"no third time");
        may=false; // Another person is at the screen now.
        check(!offered(),"it is offered to someone else");
        check(until(2500,[&]{return !r.held;}),"it holds the devices of someone else");
        check(until(500,[&]{return !hold->step();}),"the app thinks that it still holds them");
        auto other=serviceHold();
        check(!ask(*other,&why) && !r.held,"someone else may have them");
        may=true;
    }
    {
        r.takes=false;
        auto hold=serviceHold();
        check(!ask(*hold,&why) && !r.held,"devices that cannot be taken");
        r.takes=true;
        {
            // One letter is all it may say. A program that says more loses the devices.
            QLocalSocket odd;
            odd.connectToServer(folder+"/hold");
            r.takes=true;
            check(odd.waitForConnected(1000) && until(1000,[&]{return odd.bytesAvailable()>0;}) && odd.read(1)=="r","nobody is greeted");
            odd.write("h");odd.flush();
            check(until(2000,[&]{return r.held;}),"the letter does nothing");
            odd.write(QByteArray(100000,'h'));odd.flush();
            check(until(2000,[&]{return !r.held;}),"a program that never stops talking keeps the devices");
        }
        for (const QByteArray &words:{QByteArray("x"),QByteArray("hh"),QByteArray(5000,'h'),QByteArray("\0",1)}) {
            QLocalSocket odd;
            odd.connectToServer(folder+"/hold");
            check(odd.waitForConnected(1000),"no connection");
            odd.write(words);odd.flush();
            until(200,[]{return false;});
            check(!r.held,"it takes them for odd words");
        }
        {
            // Many at once cost it nothing, and it still answers afterwards.
            std::vector<std::unique_ptr<QLocalSocket>> many;
            for (int i=0;i<40;++i) {many.push_back(std::make_unique<QLocalSocket>());many.back()->connectToServer(folder+"/hold");until(10,[]{return false;});}
            check(until(2000,[&]{return std::count_if(many.begin(),many.end(),[](const auto &s){return s->state()==QLocalSocket::ConnectedState;})<=8;}),"it keeps every connection");
        }
        until(100,[]{return false;});
        {
            auto after=serviceHold();
            check(ask(*after,&why) && r.held,"it does not answer after many connections");
        }
        QLocalSocket quiet;
        quiet.connectToServer(folder+"/hold");
        check(until(5000,[&]{return quiet.state()==QLocalSocket::UnconnectedState;}),"someone who says nothing keeps a place");
    }
    useHoldSocket({});
    qInfo()<<"The service that holds back the devices: well";
}
static int errors(::Display *,XErrorEvent *) {return 0;}
struct Tables {
    ::Display *x;
    XRRScreenResources *res;
    explicit Tables(::Display *d):x(d),res(XRRGetScreenResourcesCurrent(d,DefaultRootWindow(d))) {}
    ~Tables() {XRRFreeScreenResources(res);}
    // 1 all black, 0 all with colors, -1 mixed or without tables.
    int dark() const {
        int black=0,bright=0;
        for (int i=0;i<res->ncrtc;++i) {
            auto *info=XRRGetCrtcInfo(x,res,res->crtcs[i]);
            const bool on=info && info->mode;
            if (info) XRRFreeCrtcInfo(info);
            if (!on) continue;
            auto *g=XRRGetCrtcGamma(x,res->crtcs[i]);
            if (!g || g->size<2) {if (g) XRRFreeGamma(g);return -1;}
            (g->red[g->size-1] || g->green[g->size-1] || g->blue[g->size-1]?bright:black)++;
            XRRFreeGamma(g);
        }
        return black && !bright?1:bright && !black?0:-1;
    }
};
// `press` stands for a finger on a real keyboard. Returns 77 where a part is missing.
// Covers as a session makes them, one right after the other: the second begins
// while the first still waits for the lock.
static void two(::Display *x,const std::function<void(const char *,bool)> &press,const std::function<int()> &keys,const Tables &t) {
    QStringList log;
    const auto tell=[&log](const QString &who){return [&log,who](Cover::Event e){
        QMetaObject::invokeMethod(qApp,[&log,who,e]{log<<who+(e==Cover::Up?" up":e==Cover::Failed?" failed":e==Cover::Lost?" lost":" ended");});
    };};
    const auto finger=[&]{press("a",true);press("a",false);QThread::msleep(120);return keys();};
    static int locks=0; // Covers after this one lock as well.
    EndLock::lock=[]{++locks;};
    auto first=coverDisplays("The first",Cover::Dark,tell("first"));
    check(first && until(6000,[&]{return log.contains("first up");}) && t.dark()==1 && !finger(),"the first cover: "+log.join(", "));
    {
        // A key brings the notice. The monitors get bright only once it hides
        // everything, also where a compositor fades it in.
        check(until(6000,[&]{return t.dark()==1;}),"the notice stays"); // The key above brought it.
        XSetWindowAttributes white{};
        white.override_redirect=True;white.background_pixel=0xffffff;
        const auto open=XCreateWindow(x,DefaultRootWindow(x),0,0,unsigned(DisplayWidth(x,0)),unsigned(DisplayHeight(x,0)),0,CopyFromParent,InputOutput,CopyFromParent,CWOverrideRedirect|CWBackPixel,&white);
        XMapRaised(x,open);XSync(x,False);until(7000,[&]{return false;}); // A key is not answered again so soon.
        const auto whole=[x](int row){
            auto *image=XGetImage(x,DefaultRootWindow(x),0,row,unsigned(DisplayWidth(x,0)),1,AllPlanes,ZPixmap);
            int light=0;
            for (int c=0;image && c<image->width;++c) light+=(XGetPixel(image,c,0)&0xff)>40;
            if (image) XDestroyImage(image);
            return light==0;
        };
        int looks=0,glimpses=0;
        QStringList story;
        const auto begun=micros();
        const auto look=[&]{
            const bool light=t.dark()==0,notice=whole(9),seen=light && !notice && t.dark()==0;
            looks+=light;glimpses+=seen;
            const auto now=QString("%1, %2").arg(light?"light":"dark",notice?"notice":"screen");
            if (story.isEmpty() || !story.last().endsWith(now)) story<<QString("%1 ms %2").arg((micros()-begun)/1000).arg(now);
            return false;
        };
        for (int i=0;i<4;++i) {
            press("esc",true);
            until(700,look);
            press("esc",false);
            until(900,look);
        }
        check(looks && !glimpses,QString("people here can look at the screen %1 times of %2: %3 (%4)").arg(glimpses).arg(looks).arg(story.join("; "),log.join(", ")));
        until(1500,[]{return false;});
        XDestroyWindow(x,open);XSync(x,False);
        check(t.dark()==1,"it does not get dark after the notice");
    }
    first->lock();first.reset();
    auto second=coverDisplays("The second",Cover::Dark,tell("second"));
    check(second && !until(3500,[&]{return log.contains("second up");}) && t.dark()==1 && locks,"the second does not wait for the lock: "+log.join(", "));
    check(until(9000,[&]{return log.size()>1;}) && log.last()=="second up","the second cover: "+log.join(", "));
    check(t.dark()==1 && !finger(),"the second cover says that it is dark and blocked, and it is not");
    // Its Escape is heard.
    press("esc",true);
    check(until(4500,[&]{return log.last()=="second ended";}),"nobody can end the second cover");
    press("esc",false);
    keys();
    // With the notice in front, until this computer is locked or cannot be.
    check(until(9000,[&]{return finger()==1;}) && t.dark()==0,"after two covers it stays dark, or the keys stay blocked");
    second.reset();
    qInfo()<<"One cover after the other on X11: well";
}
// The monitors change while it is dark, and the desktop sets its colors again each time.
static void changes(::Display *x) {
    QProcess desktop;
    desktop.start(QCoreApplication::applicationFilePath(),{"--colors"});
    check(desktop.waitForReadyRead(5000),"nothing sets the colors");
    QStringList log;
    auto cover=coverDisplays("A viewer",Cover::Dark,[&log](Cover::Event e){QMetaObject::invokeMethod(qApp,[&log,e]{log<<QString::number(int(e));});});
    check(cover && until(6000,[&]{return !log.isEmpty();}) && log.first()=="0","no cover before the changes");
    int screens=0;
    for (int i=0;i<4;++i) {
        // A screen that the viewer adds, where this server has space for one, and a monitor that goes off and on.
        auto added=createVirtualScreen(std::make_shared<std::atomic_bool>(false));
        screens+=added.lease!=nullptr;
        until(300,[]{return false;});
        added={};
        until(300,[]{return false;});
        Tables t(x);
        for (int n=0;n<t.res->ncrtc;++n) if (auto *info=XRRGetCrtcInfo(x,t.res,t.res->crtcs[n]);info && info->mode) {
            XRRSetCrtcConfig(x,t.res,t.res->crtcs[n],CurrentTime,info->x,info->y,0,RR_Rotate_0,nullptr,0);
            XRRSetCrtcConfig(x,t.res,t.res->crtcs[n],CurrentTime,info->x,info->y,info->mode,info->rotation,info->outputs,info->noutput);
            XSync(x,False);
        }
        until(500,[]{return false;});
        check(log.size()==1 && Tables(x).dark()==1,QString("change %1 of the monitors ends the cover: %2").arg(i).arg(log.join(' ')));
    }
    qInfo()<<"Changes of the monitors on X11: well, with"<<screens<<"added screens";
    cover.reset();
    until(1000,[]{return false;});
    desktop.kill();desktop.waitForFinished(2000);
    check(Tables(x).dark()==0,"it stays dark after the changes");
}
static int x11(const std::function<void(const char *,bool)> &press,bool mustDarken) {
    auto *x=openX11();
    check(x,"no X server");
    XSetErrorHandler(errors);
    const auto window=XCreateSimpleWindow(x,DefaultRootWindow(x),0,0,300,200,0,0,0);
    XSelectInput(x,window,KeyPressMask|StructureNotifyMask);
    XMapWindow(x,window);XSync(x,False);
    QThread::msleep(300);
    XSetInputFocus(x,window,RevertToParent,CurrentTime);XSync(x,False);
    const auto keys=[&]{int n=0;XSync(x,False);while (XPending(x)) {XEvent e;XNextEvent(x,&e);n+=e.type==KeyPress;}return n;};
    const auto a=XKeysymToKeycode(x,XK_a);
    const auto viewer=[&]{XTestFakeKeyEvent(x,a,True,0);XTestFakeKeyEvent(x,a,False,0);XSync(x,False);QThread::msleep(60);};
    const auto finger=[&]{press("a",true);press("a",false);QThread::msleep(120);};
    keys();finger();
    check(keys()==1,"a key here does not arrive before");
    QString why;
    check(x11HoldPossible(&why),why);
    {
        auto hold=x11Hold();
        check(until(2000,[&]{return !hold->pressed();}),"a key seems to be down");
        check(hold->begin(&why),why);
        finger();
        check(!keys(),"a key here gets through");
        check(hold->step() && hold->touched && !hold->escape,"a key here is not noticed");
        viewer();
        check(keys()==1,"a key of the viewer does not get through");
        // Another connection cannot take what this one has, and says so.
        check(!x11Hold()->begin(&why),"two of them have the same keyboard");
        hold.reset();
        finger();
        check(keys()==1,"the keys here stay blocked");
        // Someone holds a key when it begins. The desktop hears that it goes up.
        press("a",true);QThread::msleep(80);
        hold=x11Hold();
        check(hold->begin(&why) && !hold->pressed(),"a key that was held stays pressed: "+why);
        press("a",false);hold.reset();QThread::msleep(80);keys();
        // A click on the small notice goes to what is behind it.
        XWindowAttributes about;
        XGetWindowAttributes(x,DefaultRootWindow(x),&about);
        XMoveResizeWindow(x,window,0,0,unsigned(about.width),300);XRaiseWindow(x,window);
        XSelectInput(x,window,KeyPressMask|StructureNotifyMask|ButtonPressMask);XSync(x,False);
        auto sign=x11Sign("A viewer");
        check(sign->show(false,0),"no small notice");
        const int row=about.height/40+20;
        int wide=0;
        until(2500,[&]{ // A compositor may fade it in.
            auto *image=XGetImage(x,DefaultRootWindow(x),0,row,unsigned(about.width),1,AllPlanes,ZPixmap);
            wide=0;
            for (int c=0;image && c<about.width;++c) wide+=(XGetPixel(image,c,0)&0xffffff)!=0;
            if (image) XDestroyImage(image);
            return wide>about.width/3;
        });
        check(wide>about.width/3,QString("the small notice is %1 pixels wide").arg(wide));
        XTestFakeMotionEvent(x,-1,about.width/2,row,0);XTestFakeButtonEvent(x,1,True,0);XTestFakeButtonEvent(x,1,False,0);XSync(x,False);QThread::msleep(100);
        int clicks=0;
        while (XPending(x)) {XEvent e;XNextEvent(x,&e);clicks+=e.type==ButtonPress;}
        check(clicks==1,"the small notice takes the clicks of the viewer");
        XSetInputFocus(x,window,RevertToParent,CurrentTime);XSync(x,False);
    }
    qInfo()<<"The keyboard and mouse on X11: well";
    if (!x11ShadePossible(&why)) {
        check(!mustDarken,why);
        qInfo().noquote()<<"This X server does not darken anything:"<<why;
        XCloseDisplay(x);
        return 0;
    }
    Tables t(x);
    // Xvfb starts without any.
    if (t.dark()==1) for (int i=0;i<t.res->ncrtc;++i) if (const int size=XRRGetCrtcGammaSize(x,t.res->crtcs[i]);size>1) {
        auto *g=XRRAllocGamma(size);
        for (int n=0;n<size;++n) g->red[n]=g->green[n]=g->blue[n]=quint16(n*65535/(size-1));
        XRRSetCrtcGamma(x,t.res->crtcs[i],g);XRRFreeGamma(g);
    }
    XSync(x,False);
    check(t.dark()==0,"it is dark already");
    {
        auto shade=x11Shade();
        check(shade->begin(&why) && t.dark()==1,"it does not get dark: "+why);
        shade->peek(true);
        check(t.dark()==0,"a look does not make it bright");
        shade->peek(false);
        check(t.dark()==1,"it stays bright after a look");
        // Another program sets the colors once, such as for the night.
        const auto before=shade->before();
        x11PutBack(before);
        check(t.dark()==0 && until(1000,[&]{return shade->step() && t.dark()==1;}),"it does not get dark again");
        QElapsedTimer clock;clock.start();
        check(until(2500,[&]{x11PutBack(before);QThread::msleep(70);return !shade->step();}) && t.dark()==1,"it does not notice a program that keeps the colors, or gives up on the dark");
        // After a crash, also a monitor that nobody wrote down gets its light back.
        x11PutBack({{"kind","x11"},{"display",before.value("display")}});
        check(t.dark()==0,"a monitor that came later stays black");
    }
    check(t.dark()==0,"it stays dark");
    two(x,press,keys,t);
    changes(x);
    // The one that covers dies. The process beside it brings the light back.
    QProcess crash;
    crash.setProcessChannelMode(QProcess::ForwardedChannels);
    crash.start(QCoreApplication::applicationFilePath(),{"--crash"});
    check(until(8000,[&]{return t.dark()==1;}),"the other process does not make it dark");
    check(until(8000,[&]{return crash.state()==QProcess::NotRunning;}) && crash.exitStatus()==QProcess::CrashExit,"it did not crash");
    check(until(5000,[&]{return t.dark()==0;}),"it stays dark after a crash");
    // Both die. The next start repairs it.
    crash.start(QCoreApplication::applicationFilePath(),{"--crash","both"});
    check(until(8000,[&]{return t.dark()==1;}) && until(8000,[&]{return crash.state()==QProcess::NotRunning;}),"the second crash");
    QThread::msleep(700);
    check(t.dark()==1,"something else made it bright");
    repairCover();
    check(t.dark()==0,"the next start does not make it bright");
    {
        // The notice covers all of it.
        auto sign=x11Sign("A viewer");
        check(sign->show(true,3),"the notice does not hide everything");
        auto *image=XGetImage(x,DefaultRootWindow(x),0,0,unsigned(DisplayWidth(x,0)),unsigned(DisplayHeight(x,0)),AllPlanes,ZPixmap);
        check(image,"no picture");
        int text=0;
        for (int y=0;y<image->height;y+=2) for (int c=0;c<image->width;c+=2) text+=(XGetPixel(image,c,y)&0xff)>60;
        check(text>50 && text<image->width*image->height/40,QString("the notice has %1 bright spots").arg(text));
        XDestroyImage(image);
        sign->hide();
    }
    qInfo()<<"Dark displays on X11: well";
    XCloseDisplay(x);
    return 0;
}
// Sets the colors of all monitors again after each change of them, as GNOME on X11 does.
static int colors() {
    auto *x=openX11();
    if (!x) return 1;
    int events=0,errors=0;
    XRRQueryExtension(x,&events,&errors);
    XRRSelectInput(x,DefaultRootWindow(x),RRScreenChangeNotifyMask|RRCrtcChangeNotifyMask);
    XSync(x,False);
    printf("ready\n");fflush(stdout);
    for (;;) {
        XEvent event;
        XNextEvent(x,&event);
        while (XPending(x)) XNextEvent(x,&event);
        x11PutBack({{"kind","x11"},{"display",DisplayString(x)}});
    }
}
// Darkens everything here and dies at once.
static int crash(bool both) {
    QString why;
    auto parts=coverParts("A viewer",Cover::Dark,&why);
    auto shade=parts?parts->shade():nullptr;
    auto guard=shade?guardLight(shade->before()):nullptr;
    if (!guard || !shade->begin(&why)) {qCritical().noquote()<<why;return 1;}
    QThread::msleep(1200);
    if (both) {
        QProcess::execute("pkill",{"-9","-P",QString::number(::getpid())});
        QThread::msleep(200);
    }
    ::kill(::getpid(),SIGKILL);
    return 1;
}
static int real(const QStringList &words) {
    const auto style=words.value(0)=="clear"?Cover::Clear:Cover::Dark;
    QString why;
    if (!coverSupported(style,&why)) {qCritical().noquote()<<"Not possible here:"<<why<<(coverNeedsSetup(style)?"The setup is missing.":"");return 1;}
    QElapsedTimer clock;clock.start();
    int result=-1;
    bool up=false;
    auto cover=coverDisplays("A viewer",style,[&](Cover::Event e){
        QMetaObject::invokeMethod(qApp,[&,e]{
            qInfo().noquote()<<QString("%1 ms: %2").arg(clock.elapsed()).arg(e==Cover::Up?"up":e==Cover::Failed?"failed":e==Cover::Lost?"lost":"ended here");
            if (e==Cover::Up) up=true;else result=e==Cover::EndedHere?0:1;
        });
    });
    if (!cover) return 1;
    until(qMax(1,words.value(1,"10").toInt())*1000,[&]{return result>=0;});
    cover.reset();
    until(500,[]{return false;});
    return result>=0?result:!up;
}
static int devices() {
    if (!evdevPossible()) {qCritical()<<"No access to the devices here.";return 1;}
    auto hold=evdevHold();
    QString why;
    until(2500,[&]{return !hold->pressed();});
    if (!hold->begin(&why)) {qCritical().noquote()<<why;return 1;}
    qInfo()<<"Blocked. Escape held for three seconds ends it.";
    const auto end=micros()+20*second;
    qint64 seen=0;
    while (micros()<end) {
        if (!hold->step()) {qCritical()<<"lost";return 1;}
        if (hold->touched!=seen) {seen=hold->touched;qInfo()<<"A key or button here.";}
        if (hold->escape && micros()-hold->escape>holdToEnd) {qInfo()<<"Ended by Escape.";return 0;}
        QThread::msleep(20);
    }
    return 0;
}
int main(int argc,char **argv) {
    QCoreApplication::setOrganizationName("FluxDesk");QCoreApplication::setApplicationName("FluxDesk cover test");
    if (argc==2 && !qstrcmp(argv[1],"--cover-guard")) return guardCover();
    const QStringList words=[&]{QStringList l;for (int i=1;i<argc;++i) l<<argv[i];return l;}();
    try {
        if (words.value(0)=="--real") {QApplication app(argc,argv);return real(words.mid(1));}
        if (words.value(0)=="--crash") {QApplication app(argc,argv);return crash(words.value(1)=="both");}
        if (words.value(0)=="--colors") {QCoreApplication app(argc,argv);return colors();}
        if (words.value(0)=="--repair") {QApplication app(argc,argv);repairCover();return 0;}
        if (words.value(0)=="--devices") {QCoreApplication app(argc,argv);return devices();}
        if (words.value(0)=="--service") {
            QCoreApplication app(argc,argv);
            QDir().mkpath(QFileInfo(holdSocket()).path());
            HoldService one(holdSocket(),[uid=words.value(1).toUInt()](uid_t who){return who==uid;},&evdevHold);
            return one.listening()?app.exec():1;
        }
        QTemporaryDir folder;
        if (words.value(0)=="--steps" || words.isEmpty()) {
            // Its own files, so that a real app here keeps what it wrote.
            QFile::setPermissions(folder.path(),QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
            qputenv("XDG_RUNTIME_DIR",folder.path().toLocal8Bit());
        }
        // An X server of its own, whose keyboard only this test uses.
        QProcess server;
        if (words.isEmpty() && !QStandardPaths::findExecutable("Xvfb").isEmpty()) {
            server.setStandardErrorFile("/dev/null");
            server.start("Xvfb",{"-displayfd","1","-screen","0","1280x800x24","-nolisten","tcp"});
            check(server.waitForStarted(5000) && server.waitForReadyRead(10000),"Xvfb does not start");
            qputenv("DISPLAY",":"+server.readLine().trimmed());
            qputenv("QT_QPA_PLATFORM","xcb");qunsetenv("WAYLAND_DISPLAY");qputenv("XDG_SESSION_TYPE","x11");
        } else if (words.value(0)!="--x11") qputenv("QT_QPA_PLATFORM","offscreen");
        const auto end=qScopeGuard([&]{if (server.state()!=QProcess::NotRunning) {server.terminate();if (!server.waitForFinished(3000)) server.kill();}});
        QApplication app(argc,argv);
        if (words.value(0)!="--x11") {steps();service(folder.path());}
        if (words.value(0)=="--steps") return 0;
        if (words.value(0)=="--x11") {
            // By hand: a command that presses and lets go of a real key, "... a down" and "... esc up".
            const auto command=words.mid(1);
            check(!command.isEmpty(),"no command that presses a key");
            return x11([command](const char *key,bool down){QProcess::execute(command.first(),command.mid(1)+QStringList{key,down?"down":"up"});},true);
        }
        if (server.state()==QProcess::NotRunning) {qInfo()<<"Without Xvfb, the parts for X11 were not tried.";return 0;}
        // The server's own keyboard, which is not the one for programs.
        auto *x=openX11();
        auto *xi=dlopen("libXi.so.6",RTLD_NOW);
        check(x && xi,"no input extension");
        const auto list=reinterpret_cast<decltype(&XListInputDevices)>(dlsym(xi,"XListInputDevices"));
        const auto open=reinterpret_cast<decltype(&XOpenDevice)>(dlsym(xi,"XOpenDevice"));
        int count=0;
        auto *all=list(x,&count);
        XDevice *keyboard=nullptr;
        for (int i=0;i<count && !keyboard;++i) if (QByteArray(all[i].name)=="Xvfb keyboard" || QByteArray(all[i].name)=="Virtual keyboard") keyboard=open(x,all[i].id);
        check(keyboard,"Xvfb has no keyboard of its own");
        const auto a=XKeysymToKeycode(x,XK_a),escape=XKeysymToKeycode(x,XK_Escape);
        const int code=x11([&](const char *key,bool down){XTestFakeDeviceKeyEvent(x,keyboard,*key=='a'?a:escape,down,nullptr,0,0);XSync(x,False);},false);
        XCloseDisplay(x);
        return code;
    } catch (const std::exception &e) {qCritical()<<"FAILED:"<<e.what();return 1;}
}
