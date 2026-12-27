// What two current versions add to a session: several virtual screens, games
// that hold the mouse, and pens. Real connections, capture workers, viewer
// windows and menus. Displays, pixels and the host's input are made up, so this
// never touches the desktop.
#include "collaboration.h"
#include "sessionrecorder.h"
#include "pointerlock.h"
#include "pointershape.h"
#include "secrettyping.h"
#include "sharedinput.h"
#include "viewingsession.h"
#include "participants.h"
#include "team.h"
#include "touch.h"
#include "virtualscreen.h"
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPointingDevice>
#include <QStandardPaths>
#include <QSettings>
#include <QTabletEvent>
#include <QTemporaryDir>
#include <QThread>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <algorithm>
#include <random>
#include <stdexcept>
#include <thread>
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <windowsx.h>
#include <cfgmgr32.h>
#include <winioctl.h>
#endif

using namespace flux;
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
// Each display has one color, so a frame shows which capture it came from.
QRgb colorOf(const QString &id) {return qRgb(40+int(qHash(id)%180),60+int(qHash(id+"g")%180),80+int(qHash(id+"b")%160));}
struct Pattern final : Capture {
    QImage image;
    bool bad;
    int n=0;
    explicit Pattern(const flux::Display &d):image(d.pixels,QImage::Format_RGB32),bad(d.id=="bad") {image.fill(colorOf(d.id));}
    bool acquire(int) override {
        if (bad) throw std::runtime_error("Simulated hotplug failure");
        image.setPixel(0,0,qRgb(++n%256,1,2));
        return true;
    }
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> pattern(const flux::Display &d,int,Sound) {return std::make_unique<Pattern>(d);}
// A corner of noise that changes every frame, so that each frame is several
// kilobytes and a session that cannot pace itself stops within one.
struct Noise final : Capture {
    QImage image;
    std::mt19937 random{7};
    explicit Noise(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(colorOf(d.id));}
    bool acquire(int) override {
        for (int y=0;y<64;++y) for (int x=0;x<64;++x) image.setPixel(x,y,0xff000000u|(random()&0xffffffu));
        return true;
    }
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> noise(const flux::Display &d,int,Sound) {return std::make_unique<Noise>(d);}
// A connected pair on this computer, with the viewer's windows.
struct Pair {
    QList<std::pair<QString,Input>> input;
    // On Windows a window with the focus also tells which lock keys are on here.
    Link host{&pattern,{},[this](const flux::Display &d,Input e){if (e.action!=Action::Locks) input.append({d.id,e});}};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QMap<int,QRgb> shown;
    QMap<int,int> frames;
    quint32 abilities=0;
    bool ended=false;
    QString warning;
    void connectAll(bool quic,Config cfg) {
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this](QString why){ended=true;warning=why;});
        QObject::connect(&viewer,&Link::warning,&session,[this](QString text){warning=text;});
        QObject::connect(&viewer,&Link::abilitiesChanged,&session,[this](quint32 a){abilities=a;});
        QObject::connect(&viewer,&Link::displayRemoved,&session,[this](int i){shown.remove(i);frames.remove(i);});
        QObject::connect(&viewer,&Link::frame,&session,[this](int i,Picture p){
            const auto image=p.image();
            shown[i]=image.pixel(image.width()/2,image.height()/2);++frames[i];
        });
        cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
        if (cfg.screens.isEmpty()) cfg.screens.append({"original","Original",{0,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(quic?15000:6000,[&]{return frames.value(0)>0;}),"no picture of the original display");
    }
    ~Pair() {viewer.stop();host.stop();}
};
// One internet link admits three more people after the first, without asking
// again, while the first one's session lasts. Another one is turned away.
void groupInvitation() {
    struct Visitor {
        Link link;
        ViewingSession session{&link,"Local",nullptr};
        int frames=0;
        bool ended=false;
        QString why,user;  // Who else uses the display, as the host says.
    };
    auto group=std::make_shared<SharedInput>([](const flux::Display &,Input){});
    std::function<QString(const flux::Display &)> others;
    Link host{&noise,{},group->participant("Viewer 1",&others)};
    host.displayUsers=others;
    std::vector<std::unique_ptr<Link>> guests;
    std::vector<std::unique_ptr<Visitor>> visitors;
    QString invitation;
    int approvals=0,turnedAway=0;
    Config cfg;
    cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;cfg.relays=RelayAccess::Disabled;cfg.guests=3;
    cfg.screens.append({"original","Original",{0,0,320,180},{320,180}});
    QObject::connect(&host,&Link::invitation,&host,[&](QString text){invitation=text;});
    QObject::connect(&host,&Link::pending,&host,[&]{++approvals;host.approve();});
    QObject::connect(&host,&Link::guestArrived,&host,[&](quint64 guest,QString text){
        if (int(guests.size())>=cfg.guests) {++turnedAway;return Link::turnAway(guest,true);}
        std::function<QString(const flux::Display &)> told;
        // The fourth has a name longer than a control message may carry.
        const auto name=guests.size()==2 ? QString(60,QChar(0x6f22)) : QString("Viewer %1").arg(guests.size()+2);
        auto session=std::make_unique<Link>(&noise,Microphones::Factory{},group->participant(name,&told));
        session->displayUsers=told;
        QObject::connect(session.get(),&Link::pending,session.get(),&Link::approve);
        session->adopt(cfg,text,guest);
        guests.push_back(std::move(session));
    });
    host.hostInternet(cfg);
    check(until(15000,[&]{return !invitation.isEmpty();}),"no invitation");
    const auto join=[&]{
        auto *v=visitors.emplace_back(std::make_unique<Visitor>()).get();
        QObject::connect(&v->link,&Link::started,&v->session,[v](Config c){v->session.start(c,1);});
        QObject::connect(&v->link,&Link::frame,&v->session,[v](int,Picture){++v->frames;});
        QObject::connect(&v->link,&Link::finished,&v->session,[v](QString why){v->ended=true;v->why=why;});
        QObject::connect(&v->link,&Link::displayUser,&v->session,[v](int id,QString name){if (!id) v->user=name;});
        v->link.join(invitation);
        return v;
    };
    auto *first=join();
    check(until(15000,[&]{return first->frames>0;}),"the first viewer saw nothing");
    for (int i=0;i<3;++i) {
        auto *v=join();
        check(until(15000,[&]{return v->frames>0 || v->ended;}) && !v->ended,"a viewer with the same link saw nothing");
    }
    check(approvals==1 && guests.size()==3,"the later viewers needed approval");
    // Each session paces its own pictures. They keep coming for everyone.
    {
        std::vector<int> before;
        for (const auto &v:visitors) before.push_back(v->frames);
        check(until(10000,[&]{
            for (std::size_t i=0;i<visitors.size();++i) if (visitors[i]->frames<before[i]+15) return false;
            return true;
        }),"pictures stopped for a viewer who came with the link");
    }
    // Whoever moves on the display uses it, and the others hear who that is.
    auto *second=visitors[1].get();
    second->link.input(0,{Action::Move,100,100});
    check(until(5000,[&]{return first->user=="Viewer 2" && visitors[2]->user=="Viewer 2";}) && second->user.isEmpty(),
          "the others did not hear who uses the display");
    first->link.input(0,{Action::Move,50,50});
    check(until(5000,[&]{return second->user=="Viewer 1" && first->user.isEmpty();}),"taking the display back was not told");
    // A long name arrives cut to whole characters, and ends nobody's session.
    visitors[3]->link.input(0,{Action::Move,60,60});
    check(until(5000,[&]{return first->user.startsWith(QChar(0x6f22));}) && first->user.toUtf8().size()<=120 &&
          first->user==QString(first->user.size(),QChar(0x6f22)),"a long name was not cut to whole characters");
    check(std::none_of(visitors.begin(),visitors.end(),[](const auto &v){return v->ended;}),"a long name ended a session");
    auto *fifth=join();
    check(until(15000,[&]{return fifth->ended;}) && turnedAway==1 && fifth->why.contains("as many viewers"),
          "a fifth viewer got in, or was not told why");
    check(std::none_of(visitors.begin(),visitors.end()-1,[](const auto &v){return v->ended;}),"turning one away ended another");
    // They came through the first viewer's session and end with it.
    first->link.stop();
    check(until(15000,[&]{return std::all_of(visitors.begin(),visitors.end(),[](const auto &v){return v->ended;});}),
          "viewers stayed after the first one left");
    for (auto &guest:guests) guest->stop();
    host.stop();
    qInfo()<<"One link let three more viewers in without approval, turned a fifth away and ended with the first";
}
// People who open the link while the first viewer still waits for approval
// wait too, and join once it is given. Taking control back from those who came
// with the link works while they join and afterwards.
void groupInvitationHeld() {
    struct Visitor {
        Link link;
        ViewingSession session{&link,"Local",nullptr};
        int frames=0,tools=-1;
        bool ended=false,revoked=false,silenced=false; // The last one: it may no longer record.
    };
    std::atomic_int moves=0;
    auto group=std::make_shared<SharedInput>([&](const flux::Display &,Input e){moves+=e.action==Action::Move;});
    Link host{&pattern,{},group->participant("Viewer 1")};
    Team team(nullptr,QString());
    Config cfg;
    cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;cfg.relays=RelayAccess::Disabled;cfg.guests=3;cfg.options.tools=Chat|Recording;
    cfg.screens.append({"original","Original",{0,0,320,180},{320,180}});
    Participants room(&team,cfg,QHostAddress(),0,nullptr,&pattern,group);
    room.holdGuests(true);
    QString invitation;
    bool asked=false;
    QObject::connect(&host,&Link::invitation,&host,[&](QString text){invitation=text;});
    QObject::connect(&host,&Link::pending,&host,[&]{asked=true;});
    QObject::connect(&host,&Link::guestArrived,&room,[&](quint64 guest,QString text){room.adopt(guest,text);});
    host.hostInternet(cfg);
    check(until(15000,[&]{return !invitation.isEmpty();}),"no invitation");
    std::vector<std::unique_ptr<Visitor>> visitors;
    const auto join=[&]{
        auto *v=visitors.emplace_back(std::make_unique<Visitor>()).get();
        QObject::connect(&v->link,&Link::started,&v->session,[v](Config c){v->session.start(c,1);});
        QObject::connect(&v->link,&Link::frame,&v->session,[v](int,Picture){++v->frames;});
        QObject::connect(&v->link,&Link::finished,&v->session,[v](QString){v->ended=true;});
        QObject::connect(&v->link,&Link::controlRevoked,&v->session,[v]{v->revoked=true;});
        QObject::connect(&v->link,&Link::toolsChanged,&v->session,[v](int mask){v->tools=mask;});
        QObject::connect(&v->link,&Link::toolReceived,&v->session,[v](const QByteArray &message){v->silenced|=message==QByteArray(1,char(Recording))+"X";});
        v->link.join(invitation);
        return v;
    };
    auto *first=join();
    check(until(15000,[&]{return asked;}),"the first viewer did not ask to join");
    auto *second=join();
    // The host takes its time to compare the code. Viewers otherwise give up after 10 seconds.
    until(12000,[&]{return second->ended;});
    check(!second->ended && !second->frames,"a viewer with the link gave up, or got in before the first one");
    host.approve();room.holdGuests(false);
    check(until(15000,[&]{return first->frames>0 && second->frames>0;}),"the viewer with the link never joined");
    auto *third=join();
    check(until(15000,[&]{return third->frames>0;}),"a later viewer with the link did not join");
    second->link.input(0,{Action::Move,10,10});
    check(until(5000,[&]{return moves>0;}),"a viewer with the link could not use the display");
    room.revokeLinkControl();
    check(until(5000,[&]{return second->revoked && third->revoked;}) && !first->revoked,
          "taking control back missed those who came with the link");
    const int before=moves;
    second->link.input(0,{Action::Move,20,20});third->link.input(0,{Action::Move,30,30});
    first->link.input(0,{Action::Move,40,40});
    check(until(5000,[&]{return moves==before+1;}) && !until(500,[&]{return moves>before+1;}),
          "someone without control still moved the pointer");
    // So it is with recording.
    check(until(5000,[&]{return second->tools==(Chat|Recording) && third->tools==(Chat|Recording);}),"those who came with the link may not record");
    room.withdrawLinkRecording();
    check(until(5000,[&]{return second->silenced && third->silenced;}) && !second->ended && !third->ended,"those who came with the link may still record");
    auto *fourth=join();
    check(until(15000,[&]{return fourth->frames>0 && fourth->tools>=0;}),"a viewer after the revocation did not join");
    check(fourth->tools==Chat,"a viewer who came later may record");
    const int now=moves;
    fourth->link.input(0,{Action::Move,50,50});
    check(!until(1000,[&]{return moves>now;}),"a viewer who came after the revocation got control");
    for (auto &v:visitors) v->link.stop();
    host.stop();
    qInfo()<<"Viewers with the link waited for the first approval, and lost control with the first revocation";
}
void severalScreens(bool quic) {
    Pair pair;
    std::atomic_int created=0,released=0;
    std::atomic_bool slow=false,hold=false;
    int prompts=0;
    QString offer;
    bool ready=false;
    std::atomic<int> wide{0};
    pair.host.enableVirtualScreen([&](const CancelScreen &cancelled){
        const int n=++created;
        wide=virtualSizes().first().width();
        if (slow) for (int i=0;i<3000 && hold && !cancelled->load();++i) QThread::msleep(2);
        auto lease=std::shared_ptr<void>(new int(n),[&](void *p){delete static_cast<int *>(p);++released;});
        const auto id=QString("v%1").arg(n);
        return VirtualScreen{{id,"Virtual screen",{320*n,0,320,180},{320,180}},lease,{}};
    });
    QObject::connect(&pair.host,&Link::virtualScreenRequested,&pair.session,[&]{++prompts;pair.host.answerVirtualScreen(true);});
    QObject::connect(&pair.viewer,&Link::virtualScreenAction,&pair.session,[&](QString text,bool on){offer=text;ready=on;});
    pair.connectAll(quic,{});
    const int patience=quic?12000:5000;
    auto wait=[&](auto condition,const char *why){
        if (!until(patience,condition)) qWarning()<<why<<offer<<ready<<pair.shown.keys()<<pair.warning<<created.load()<<released.load();
        check(condition(),why);
    };
    auto window=[&](int id)->Viewer *{
        for (auto *w:pair.session.windows()) if (w->displayIndex()==id) return w;
        return nullptr;
    };
    auto add=[&](int expected){
        wait([&]{return ready;},"another screen was not offered");
        window(0)->findChild<QAction *>("virtualScreen")->trigger();
        const auto color=colorOf(QString("v%1").arg(created.load()+(slow?0:1)));
        wait([&]{return pair.shown.value(expected)==color && window(expected);},"a screen shows the wrong picture");
    };
    wait([&]{return pair.abilities&ManyScreens;},"several screens were not negotiated");
    for (int i=1;i<=3;++i) {
        add(i);
        check(pair.session.windows().size()==i+1 && offer.startsWith("Add"),"a window is missing");
    }
    auto *list=window(0)->findChild<QMenu *>("removeScreens");
    check(list && list->actions().size()==3 && list->actions().at(1)->text()=="Virtual screen 2" &&
          window(2)->findChild<QAction *>("removeScreen") && window(2)->windowTitle().contains("Virtual screen 2"),"screens cannot be told apart");
    pair.viewer.input(2,{Action::Move,10,20});
    wait([&]{return !pair.input.isEmpty() && pair.input.last().first=="v2";},"input went to another screen");
    // Take the middle one away. The others keep their windows and pictures.
    window(2)->findChild<QAction *>("removeScreen")->trigger();
    wait([&]{return released==1 && !window(2) && pair.session.windows().size()==3;},"the middle screen stayed");
    check(window(1) && window(3) && window(3)->windowTitle().contains("Virtual screen 3"),"the wrong window closed");
    const int one=pair.frames.value(1),three=pair.frames.value(3);
    wait([&]{return pair.frames.value(1)>one+2 && pair.frames.value(3)>three+2;},"another screen froze");
    pair.viewer.input(3,{Action::Move,10,20});
    wait([&]{return pair.input.last().first=="v3";},"input moved to another screen");
    check(!window(0)->findChild<QAction *>("display3") && window(0)->findChild<QAction *>("display4"),"the menu still lists it");
    // Its number is used again, by a new capture.
    add(2);
    add(4);
    wait([&]{return !ready && offer=="No more virtual screens";},"the limit is not shown");
    pair.viewer.requestVirtualScreen();
    check(prompts==5 && created==5,"a screen beyond the limit was requested");
    // Windows of tests have a made-up monitor, which is too small to fit.
    check(wide==1920,"a wish that cannot be had was passed on");
    pair.host.removeVirtualScreen();
    wait([&]{return released==2 && !window(4) && pair.session.windows().size()==4 && ready;},"the host could not remove the newest screen");
    // Remove one while another is being created. It waits for its turn.
    slow=hold=true;
    window(0)->findChild<QAction *>("virtualScreen")->trigger();
    wait([&]{return created==6;},"creation did not start");
    pair.viewer.removeVirtualScreen(1);
    until(150,[]{return false;});
    check(released==2,"a screen went away while the desktop was changing");
    hold=false;
    wait([&]{return pair.shown.value(4)==colorOf("v6") && released==3 && !window(1);},"changes did not settle");
    wait([&]{return ready;},"another screen was not offered after the changes");
    check(!pair.ended && pair.frames.value(0)>3,"the session ended");
    pair.viewer.stop();pair.host.stop();
    check(until(patience,[&]{return released==created;}),"a monitor leaked after the session");
    qInfo()<<"Several virtual screens, their numbers, limit, order of changes and cleanup passed"<<(quic?"over QUIC":"");
}
// The size of a new virtual screen follows the monitor that will show it.
void wishedSize(bool quic) {
    check(fittingScreen({1920,1080},1)==QSize(1920,1080) && fittingScreen({2560,1440},1)==QSize(2560,1440) && fittingScreen({1366,768},1)==QSize(1366,768),
          "an ordinary monitor is not fitted");
    check(fittingScreen({3840,2160},2)==QSize(1920,1080) && fittingScreen({5120,2880},2)==QSize(2560,1440) && fittingScreen({3456,2234},2)==QSize(1728,1116),
          "a fine monitor does not show it exactly twice as large");
    check(qint64(fittingScreen({3840,2160},1).width())*fittingScreen({3840,2160},1).height()<=2560*1600 && fittingScreen({800,800},1).isEmpty() && fittingScreen({},1).isEmpty(),
          "too large or too small");
    check(virtualSizes()==QVector<QSize>({{1920,1080},{1280,720}}),"the usual sizes");
    for (const bool old:{false,true}) {
        // The session gives its screens back at its very end.
        std::atomic<int> got{0};
        std::atomic<bool> released{false};
        Pair pair;
        if (old) pair.host.limitAbilities(~quint32(ScreenWishes));
        pair.host.enableVirtualScreen([&](const CancelScreen &){
            const auto size=virtualSizes().first();
            got=size.width()*10000+size.height();
            return VirtualScreen{{"v1","Virtual screen",{QPoint(4000,0),size},size},std::shared_ptr<void>(new int(1),[&](void *p){delete static_cast<int *>(p);released=true;}),{}};
        });
        QObject::connect(&pair.host,&Link::virtualScreenRequested,&pair.session,[&]{pair.host.answerVirtualScreen(true);});
        bool ready=false;
        QObject::connect(&pair.viewer,&Link::virtualScreenAction,&pair.session,[&](QString,bool on){ready=on;});
        pair.connectAll(quic,{});
        check(until(quic?12000:5000,[&]{return ready && pair.abilities;}),"no offer of a virtual screen");
        QMetaObject::invokeMethod(&pair.viewer,[&]{pair.viewer.requestVirtualScreen({2560,1440});});
        check(until(8000,[&]{return pair.session.windows().size()==2;}),"the virtual screen did not come");
        check(got==(old?19201080:25601440),old?"an earlier host got a wish":"the wish did not arrive");
        check(!pair.ended,"the session ended over a wish");
    }
}
void holdRule() {
    using enum PointerState;
    qint64 now=1000000;
    {
        // A program hides the pointer while someone types. The viewer keeps it.
        TypingPointer p;
        qint64 now=5000000;
        // A key at the time before this step.
        const auto typed=[&](bool hidden,int moves,qint64 later){const auto key=std::exchange(now,now+later);return p.keep(hidden,key,moves,now);};
        check(!p.keep(false,0,7,now) && !p.keep(true,0,7,now+=20000),"a pointer that was hidden without typing stays");
        typed(false,7,20000);
        const auto key=now;
        check(p.keep(true,key,7,now+=30000) && p.keep(true,key,7,now+=60000000),"the pointer vanishes while someone types");
        // It comes back with the mouse, a little late.
        check(p.keep(true,key,9,now+=20000) && p.keep(true,key,12,now+=400000) && !p.keep(false,key,14,now+=20000),"the pointer vanishes as the mouse moves");
        // A game that was started with a key goes on hiding it.
        check(typed(true,14,100000) && typed(true,20,100000) && !typed(true,60,700000) && !typed(true,60,1000),
              "a game cannot hide the pointer after a key");
        // A film hides it a while after the key that started it.
        typed(false,60,1000);
        const auto play=now;
        check(!p.keep(true,play,60,now+=2500000),"a film cannot hide the pointer");
    }
    PointerHold typing;
    check(!typing.update(Hidden,10,now) && !typing.update(Hidden,10,now+=2000000),"hiding alone counts as holding");
    check(!typing.update(Hidden,11,now+=12000) && !typing.update(Shown,12,now+=12000),"one motion counts as holding");
    // A busy computer may take half a second to show the pointer again.
    PointerHold slow;
    quint32 moves=0;
    for (int i=0;i<40;++i) check(!slow.update(Hidden,moves+=2,now+=12000),"a slow program counts as holding");
    check(!slow.update(Shown,moves,now+=12000) && !slow.held(),"it held the pointer after all");
    for (const auto state:{Held,Hidden}) {
        PointerHold game;
        const auto begun=now;
        bool changed=game.update(state,moves,now);
        while (!changed && now-begun<3000000) changed=game.update(state,moves+=2,now+=12000);
        check(changed && game.held() && !game.update(state,moves,now+=12000),"a held pointer was missed");
        check(state==Held ? now-begun<200000 : now-begun>800000 && now-begun<1200000,"it was held too early or too late");
        check(game.update(Shown,moves,now+=12000) && !game.held() && !game.update(Shown,moves,now),"release was missed");
    }
}
// Pointers as Windows describes them, which Qt turned into almost nothing.
void pointerPictures() {
    // The usual text cursor turns pixels around: a mask that keeps everything.
    const QSize size(32,32);
    std::vector<bool> keep(1024,true);
    std::vector<QRgb> color(1024,0);
    for (int y=6;y<26;++y) color[size_t(y*32+16)]=0xffffff;
    const auto text=pointerPicture(size,keep,color);
    check(text.size()==size && visibleShape(text) && text.pixel(16,10)==0xff000000u && text.pixel(15,10)==0xffffffffu && !qAlpha(text.pixel(3,3)),
          "a text cursor cannot be seen");
    // An arrow without transparency has a mask as well.
    std::fill(keep.begin(),keep.end(),true);std::fill(color.begin(),color.end(),0);
    for (int y=0;y<12;++y) for (int x=0;x<=y;++x) {keep[size_t(y*32+x)]=false;color[size_t(y*32+x)]=x==0||x==y?0x000000:0xf0f0f0;}
    const auto arrow=pointerPicture(size,keep,color);
    check(arrow.pixel(0,5)==0xff000000u && arrow.pixel(2,5)==0xfff0f0f0u && !qAlpha(arrow.pixel(20,20)),"a mask was misread");
    // With an alpha channel that alone counts.
    std::fill(color.begin(),color.end(),0x00123456);
    for (int i=0;i<64;++i) color[size_t(i)]=0x80ff0000;
    const auto smooth=pointerPicture(size,keep,color);
    check(smooth.pixel(1,0)==0x80ff0000u && !qAlpha(smooth.pixel(1,20)) && visibleShape(smooth),"the alpha channel was lost");
    QImage nothing(32,32,QImage::Format_ARGB32);nothing.fill(Qt::transparent);
    check(!visibleShape(nothing) && !visibleShape({}) && pointerPicture({32,32},{},{}).isNull(),"nothing counts as a pointer");
}
// A whole text at once, as an agent or a phone types it, is more than the queue to
// the network holds. It arrives in order, and the session goes on.
void wholeText(bool quic) {
    Pair pair;
    pair.connectAll(quic,{});
    const auto keys=[&]{return std::count_if(pair.input.begin(),pair.input.end(),[](const auto &one){return one.second.action==Action::KeyDown;});};
    constexpr int many=5000;
    for (int i=0;i<many;++i) pair.viewer.input(0,{Action::KeyDown,0,0,Qt::Key_A+i%26});
    pair.viewer.input(0,{Action::Down,7,8,1});
    check(until(60000,[&]{return keys()==many && pair.input.last().second.action==Action::Down;}),"part of a long text is missing");
    int next=0;
    for (const auto &one:std::as_const(pair.input)) if (one.second.action==Action::KeyDown) check(one.second.code==Qt::Key_A+next++%26,"a long text arrived in another order");
    check(!pair.ended,"a long text ended the session");
    // Letting everything go also stops what is still on its way out.
    pair.input.clear();
    for (int i=0;i<many;++i) pair.viewer.input(0,{Action::KeyDown,0,0,Qt::Key_A+i%26});
    pair.viewer.input(0,{Action::Release});
    check(until(60000,[&]{return !pair.input.isEmpty() && pair.input.last().second.action==Action::Release;}),"nobody let go");
    until(200,[]{return false;});
    check(pair.input.last().second.action==Action::Release && !pair.ended && (!quic || keys()<many),"keys arrived after everything was let go");
    qInfo()<<"A long text at once, its order and its end passed"<<(quic?"over QUIC":"");
}
void freePointer(bool quic) {
    for (const bool old:{false,true}) {
        Pair pair;
        if (old) pair.host.limitAbilities(0);
        pair.connectAll(quic,{});
        if (!old) check(until(5000,[&]{return pair.abilities&FreePointer;}),"relative motion was not negotiated");
        auto last=[&]{return pair.input.isEmpty()?Input{Action::Release}:pair.input.last().second;};
        pair.viewer.input(0,Input::moveBy({5,-700}));
        pair.viewer.input(0,{Action::Down,0,0,1,true});
        pair.viewer.input(0,{Action::Scroll,0,0,-120,true});
        pair.viewer.input(0,{Action::Down,0,0,4});
        Input ink{Action::Pen,1000,65535};
        ink.pen={PenState::Near|PenState::Touching|PenState::Eraser,40000,359,-60,90};
        pair.viewer.input(0,ink);
        pair.viewer.input(0,{Action::Move,7,8});
        check(until(4000,[&]{return last().action==Action::Move && !last().free && last().x==7;}),"input stopped");
        if (old) {
            check(pair.input.size()==1 && !pair.ended,"an earlier host received something it does not know");
            continue;
        }
        check(penSupported()==(pair.input.size()==6),"a message is missing");
        const auto got=[&](int i){return pair.input.at(i).second;};
        check(got(0).free && got(0).distance()==QPoint(5,-700) && got(1).free && got(1).code==1 &&
              got(2).free && got(2).code==-120 && !got(3).free && got(3).code==4,"relative input changed on the way");
        if (penSupported()) check(got(4).action==Action::Pen && got(4).x==1000 && got(4).y==65535 && got(4).pen==ink.pen,
                                  "the pen changed on the way");
        // Distances add up while the transport is busy. Positions do not.
        const auto before=pair.input.size();
        for (int i=0;i<50;++i) pair.session.deliver(0,Input::moveBy({3,-2}));
        pair.session.deliver(0,{Action::Move,1,1});
        pair.session.deliver(0,{Action::Move,2,2});
        check(until(4000,[&]{return last().x==2 && !last().free;}),"motion stopped");
        QPoint sum;
        int positions=0;
        for (auto i=before;i<pair.input.size();++i) {
            if (got(int(i)).free) sum+=got(int(i)).distance();
            else ++positions;
        }
        check(sum==QPoint(150,-100) && positions==1,"motion was lost or repeated");
        // Nothing more after the host takes control away.
        pair.host.revokeControl();
        check(until(4000,[&]{return last().action==Action::Release;}),"revocation did not release input");
        const auto quiet=pair.input.size();
        pair.viewer.input(0,Input::moveBy({1,1}));pair.viewer.input(0,ink);
        until(200,[]{return false;});
        check(pair.input.size()==quiet && !pair.ended,"input after revocation");
    }
    qInfo()<<"Relative motion, side buttons and pen agreement, order, totals and revocation passed"<<(quic?"over QUIC":"");
}
void sharedPen() {
    QList<Input> output;
    auto group=std::make_shared<SharedInput>([&](const flux::Display &,Input e){output.append(e);});
    auto a=group->participant(),b=group->participant();
    Input ink{Action::Pen,100,200};
    ink.pen.flags=PenState::Near|PenState::Touching;
    // Whoever uses the display last has the pen. The one before lifts theirs.
    a({},ink);b({},ink);
    check(output.size()==3 && !output[1].pen.flags && output[1].x==100 && output[2].pen.flags,"two people held the pen");
    a({},{Action::Release});
    check(output.size()==3,"one person lifted another's pen");
    b({},{Action::Release});
    check(output.size()==4 && output.last().action==Action::Pen && !output.last().pen.flags && output.last().x==100,"the pen stayed down");
    a({},ink);
    check(output.size()==5,"the pen was not free again");
    group->pause(true);
    check(output.last().action==Action::Release,"a prompt did not lift the pen");
    group->pause(false);
    // A button held in a game is released where the pointer is.
    a({},{Action::Down,0,0,5,true});a({},{Action::Release});
    check(output.last().action==Action::Up && output.last().free && output.last().code==5,"release moved the pointer");
}
// A vault secret reaches the host as Unicode text input, only while the session allows it.
// The host's input goes to a list, never to this computer.
void typeSecret() {
    check(SecretTyping::scalars("a\tb").isEmpty() && SecretTyping::scalars("line\nbreak").isEmpty() && SecretTyping::scalars({}).isEmpty()
          && SecretTyping::scalars(QString(SecretTyping::maxLength+1,'x')).isEmpty() && SecretTyping::scalars(QString(1,QChar(0xd800))).isEmpty()
          && SecretTyping::scalars(QString::fromUtf8("p\xc3\xa4ss \xf0\x9f\x8c\x8d")).size()==6,"typeable text");
    Pair pair;
    pair.connectAll(false,{});
    const auto secret=QString::fromUtf8("P\xc3\xa4\x35\x35-w\xc3\xb6rd \xf0\x9f\x8c\x8d!");
    QList<qint32> expected;
    for (auto c:secret.toUcs4()) expected<<qint32(c);
    auto typed=[&]{
        QList<qint32> codes;
        for (const auto &[display,e]:pair.input) if (e.action==Action::Text) codes<<e.code;
        return codes;
    };
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    check(pair.session.acceptsText() && SecretTyping::type(&pair.session,secret),"typing refused");
    check(until(5000,[&]{return typed()==expected;}),"typed text differs");
    check(std::any_of(pair.input.begin(),pair.input.end(),[](const auto &in){return in.second.action==Action::Release;}),"held keys not released");
#else
    // This host platform offers no Unicode text input, so nothing may be sent.
    check(!pair.session.acceptsText() && !SecretTyping::type(&pair.session,secret),"typed without text input");
#endif
    check(!SecretTyping::type(&pair.session,"two\nlines") && !SecretTyping::type(nullptr,"x"),"unsafe text typed");
    pair.host.revokeControl();
    check(until(5000,[&]{return !pair.session.canControl();}),"control not revoked");
    const auto before=typed().size();
    check(!SecretTyping::type(&pair.session,"after"),"typed after revocation");
    QThread::msleep(100);QCoreApplication::processEvents();
    check(typed().size()==before,"text arrived after revocation");
    qInfo()<<"Vault secrets typed as Unicode text only while the session allows it";
}
void viewerInput() {
    Config cfg;cfg.control=cfg.liveControls=true;
    cfg.screens.append({"test","test",{},{640,360}});
    Viewer window(0,cfg);
    window.setAttribute(Qt::WA_DeleteOnClose,false);
    window.resize(640,360);window.show();window.activateWindow();
    QList<Input> sent;
    QObject::connect(&window,&Viewer::input,&window,[&](Input e){if (e.action!=Action::Release) sent.append(e);});
    auto *canvas=window.findChild<QWidget *>("desktop");
    auto *lock=canvas->findChild<PointerLock *>();
    check(until(2000,[&]{return window.isActiveWindow();}) && lock,"no active window");
    const QPointingDevice stylus("test pen",1,QInputDevice::DeviceType::Stylus,QPointingDevice::PointerType::Pen,
        QInputDevice::Capability::Position|QInputDevice::Capability::Pressure|QInputDevice::Capability::XTilt,1,2);
    const QPointingDevice rubber("test eraser",2,QInputDevice::DeviceType::Stylus,QPointingDevice::PointerType::Eraser,
        QInputDevice::Capability::Position|QInputDevice::Capability::Pressure,1,2);
    auto pen=[&](QEvent::Type type,const QPointingDevice &device,QPointF at,double pressure,Qt::MouseButtons held){
        QTabletEvent e(type,&device,at,canvas->mapToGlobal(at),pressure,30,-12,0,-90,0,Qt::NoModifier,Qt::LeftButton,held);
        QApplication::sendEvent(canvas,&e);
        return e.isAccepted();
    };
    // Earlier hosts get an ordinary mouse, which Qt makes from ignored events.
    check(!pen(QEvent::TabletPress,stylus,{10,10},.5,Qt::LeftButton) && sent.isEmpty(),"a pen without support");
    window.setAbilities(FreePointer|PenInput);
    check(pen(QEvent::TabletMove,stylus,{320,180},0,Qt::NoButton) && sent.last().pen.flags==PenState::Near &&
          !sent.last().pen.pressure,"a pen above the tablet");
    check(pen(QEvent::TabletPress,stylus,{639,359},.5,Qt::LeftButton) && sent.last().action==Action::Pen &&
          sent.last().x==65535 && sent.last().y==65535 && sent.last().pen.flags==(PenState::Near|PenState::Touching) &&
          qAbs(int(sent.last().pen.pressure)-32768)<3 && sent.last().pen.tiltX==30 && sent.last().pen.tiltY==-12 &&
          sent.last().pen.rotation==270,"pressure or tilt");
    pen(QEvent::TabletMove,rubber,{20,20},1,Qt::LeftButton|Qt::RightButton);
    check(sent.last().pen.flags==15 && sent.last().pen.pressure==65535,"eraser or side button");
    QTabletEvent away(QEvent::TabletLeaveProximity,&rubber,{},{},0,0,0,0,0,0,Qt::NoModifier,Qt::NoButton,Qt::NoButton);
    QApplication::sendEvent(qApp,&away);
    check(sent.last().action==Action::Pen && !sent.last().pen.flags,"the pen did not leave");
    auto click=[&](Qt::MouseButton button){
        QMouseEvent down(QEvent::MouseButtonPress,{50,50},canvas->mapToGlobal(QPointF(50,50)),button,button,Qt::NoModifier);
        QApplication::sendEvent(canvas,&down);
        QMouseEvent up(QEvent::MouseButtonRelease,{50,50},canvas->mapToGlobal(QPointF(50,50)),button,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&up);
    };
    auto shortcut=[&](int key,Qt::KeyboardModifiers mods){
        QKeyEvent down(QEvent::KeyPress,key,mods);QApplication::sendEvent(&window,&down);
        QKeyEvent up(QEvent::KeyRelease,key,mods);QApplication::sendEvent(&window,&up);
    };
    sent.clear();click(Qt::BackButton);
    check(sent.size()==2 && sent[0].code==4 && !sent[0].free,"back button");
    // A program on the host holds the pointer, so this window holds the mouse,
    // unless that is somewhere else.
    QCursor::setPos(canvas->mapToGlobal(QPoint(canvas->width()+90,canvas->height()+90)));
    window.setPointerHeld(true);
    check(!lock->active(),"the mouse was taken from another place");
    window.setPointerHeld(false);
    QCursor::setPos(canvas->mapToGlobal(canvas->rect().center()));
    window.setPointerHeld(true);
    check(lock->active() && canvas->cursor().shape()==Qt::BlankCursor,"the mouse was not held");
    sent.clear();click(Qt::LeftButton);
    emit lock->moved({4,-9});
    check(sent.size()==3 && sent[0].free && sent[0].action==Action::Down && sent[2].free && sent[2].distance()==QPoint(4,-9),
          "clicks in a game moved the pointer");
    window.showFullScreen();QCoreApplication::processEvents();
    sent.clear();shortcut(Qt::Key_Escape,Qt::NoModifier);
    check(window.isFullScreen() && sent.size()==2 && sent[0].code==Qt::Key_Escape,"Escape did not reach the game");
    shortcut(Qt::Key_G,Qt::ControlModifier|Qt::AltModifier);
    check(!lock->active(),"the shortcut did not release the mouse");
    window.setPointerHeld(true);
    check(!lock->active(),"the mouse was taken again at once");
    window.setPointerHeld(false);window.setPointerHeld(true);
    check(lock->active(),"the next game could not hold the mouse");
    shortcut(Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);
    check(!lock->active(),"the menu cannot be used while the mouse is held");
    shortcut(Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);
    check(until(1000,[&]{return lock->active();}),"the mouse was not held again");
    window.setPointerHeld(false);
    check(!lock->active(),"the mouse stayed held");
    shortcut(Qt::Key_G,Qt::ControlModifier|Qt::AltModifier);
    check(lock->active(),"the mouse cannot be held by hand");
    window.revokeControl();
    check(!lock->active(),"the mouse stayed held without control");
    window.showNormal();
    window.disconnect();
    qInfo()<<"Pen pressure, tilt, eraser, side buttons and holding the mouse passed";
}
void padReports() {
    PadState s{PadState::Up|PadState::A|PadState::Guide,7,255,-32768,32767,-1,1},back;
    int index=0;bool connected=false;
    check(unpackPad(packPad(3,true,s),index,connected,back) && index==3 && connected && back==s,"a controller changed on the way");
    for (const auto &bad:{QByteArray(),QByteArray(13,0),QByteArray(14,4),QByteArray(15,0)})
        check(!unpackPad(bad,index,connected,back),"a damaged controller message was accepted");
    // The same hands on each kind of report: left stick up and to the left,
    // cross, R1, options, left trigger half way and the direction pad down.
    const auto report=[](int size,int id,int sticks,int triggers,int buttons){
        QByteArray r(size,0);
        r[0]=char(id);
        r[sticks]=0;r[sticks+1]=0;r[sticks+2]=char(255);r[sticks+3]=char(255);
        r[triggers]=char(128);
        r[buttons]=char(0x24);r[buttons+1]=0x22;r[buttons+2]=1;
        return r;
    };
    const PadState expected{PadState::Down|PadState::A|PadState::RightShoulder|PadState::Start|PadState::Guide,128,0,-32768,32767,32767,-32768};
    struct Case {quint16 product;bool wireless;QByteArray data;};
    for (const auto &c:{Case{0x05c4,false,report(64,0x01,1,8,5)},Case{0x09cc,true,report(547,0x11,3,10,7)},Case{0x09cc,true,report(547,0x01,1,8,5)},
                        Case{0x0ce6,false,report(64,0x01,1,5,8)},Case{0x0df2,true,report(78,0x31,2,6,9)},Case{0x0ce6,true,report(78,0x01,1,8,5)}})
        check(parsePlayStation(c.product,c.wireless,c.data,back) && back==expected,"a PlayStation report was misread");
    check(!parsePlayStation(0x05c4,false,QByteArray(64,2),back) && !parsePlayStation(0x0ce6,true,QByteArray::fromHex("3100"),back) &&
          !parsePlayStation(0x05c4,false,{},back),"an unknown report was accepted");
}
void gamepads(bool quic) {
    struct Fake final : VirtualPads {
        struct State {bool connected=false;PadState state;};
        struct Log {QList<std::pair<int,State>> calls;Rumble rumble;int made=0,gone=0;};
        Log &log;
        explicit Fake(Log &l,Rumble r):log(l) {++log.made;log.rumble=std::move(r);}
        ~Fake() override {++log.gone;log.rumble={};}
        void set(int index,bool connected,const PadState &state) override {log.calls.append({index,{connected,state}});}
    };
    Fake::Log log;
    const PadFactory factory=[&](VirtualPads::Rumble r){return std::make_unique<Fake>(log,std::move(r));};
    Pair pair;
    QList<int> shaken,counts;
    QObject::connect(&pair.viewer,&Link::padRumble,&pair.session,[&](int i,int strong,int weak){shaken={i,strong,weak};});
    QObject::connect(&pair.host,&Link::padsChanged,&pair.session,[&](int n){counts.append(n);});
    Config cfg;cfg.gamepads=true;
    pair.connectAll(quic,cfg);
    auto wait=[&](auto condition,const char *why){check(until(quic?10000:4000,condition),why);};
    wait([&]{return pair.abilities&FreePointer;},"no abilities");
    check(!(pair.abilities&Gamepads),"gamepads were offered before they can be used");
    // Plugged in here before the other computer is ready for it.
    PadState early;early.leftX=500;
    pair.viewer.pad(1,true,early);
    until(100,[]{return false;});
    check(log.calls.isEmpty(),"a controller was used too early");
    pair.host.enableGamepads(factory);
    wait([&]{return (pair.abilities&Gamepads) && log.calls.size()==1;},"a waiting controller was forgotten");
    check(log.calls[0].first==1 && log.calls[0].second.connected && log.calls[0].second.state==early && counts==QList<int>{1},"the wrong controller arrived");
    PadState s;
    for (int i=1;i<=200;++i) {s.rightY=qint16(i);s.buttons=i%2?PadState::B:0;pair.viewer.pad(0,true,s);}
    wait([&]{return log.calls.last().second.state==s;},"the last state did not arrive");
    check(std::count_if(log.calls.begin(),log.calls.end(),[](const auto &c){return c.second.state.buttons==PadState::B;})==100,"a press was lost");
    log.rumble(0,200,30);
    wait([&]{return shaken==QList<int>{0,200,30};},"vibration did not come back");
    pair.viewer.pad(1,false,{});
    wait([&]{return !log.calls.last().second.connected && counts.last()==1 && counts.size()==3;},"an unplugged controller stayed");
    pair.host.revokeControl();
    check(log.gone==1 && counts.last()==0,"revocation kept a controller");
    wait([&]{return !(pair.abilities&Gamepads);},"the viewer still offers gamepads");
    const auto calls=log.calls.size();
    pair.viewer.pad(0,true,s);
    until(150,[]{return false;});
    check(log.calls.size()==calls && log.made==1 && !pair.ended,"a controller came back after revocation");
    qInfo()<<"Gamepads before and after permission, every press, vibration, unplugging and revocation passed"<<(quic?"over QUIC":"");
}
#ifdef Q_OS_WIN
// Opt-in. Attaches the real gamepad bus, then reads the virtual controllers the
// way a game does: one through XInput, and a DualShock 4 through HID.
class TestDualShock {
    HANDLE bus=INVALID_HANDLE_VALUE;
    static constexpr ULONG serial=12;
    bool call(DWORD number,DWORD access,void *data,DWORD size,bool answer=false) {
        OVERLAPPED state{};state.hEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        DWORD got=0;
        DeviceIoControl(bus,CTL_CODE(FILE_DEVICE_BUS_EXTENDER,0x801+number,METHOD_BUFFERED,access),data,size,answer?data:nullptr,answer?size:0,nullptr,&state);
        const bool done=WaitForSingleObject(state.hEvent,8000)==WAIT_OBJECT_0;
        if (!done) CancelIoEx(bus,&state);
        const bool ok=GetOverlappedResult(bus,&state,&got,TRUE) && done;
        CloseHandle(state.hEvent);
        return ok;
    }
public:
    bool plug() {
        GUID id{0x96E42B22,0xF5E9,0x42F8,{0xB0,0x43,0xED,0x0F,0x93,0x2F,0x01,0x4F}};
        wchar_t path[512]{};
        if (CM_Get_Device_Interface_ListW(&id,nullptr,path,512,CM_GET_DEVICE_INTERFACE_LIST_PRESENT)!=CR_SUCCESS) return false;
        bus=CreateFileW(path,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
        struct {ULONG size=16,number=serial;int kind=2;USHORT vendor=0x054c,product=0x05c4;} target;
        struct {ULONG size=8,number=serial;} ready;
        return call(0,FILE_WRITE_DATA,&target,16) && call(3,FILE_WRITE_DATA,&ready,8);
    }
    bool send(std::array<UCHAR,9> report) {
        struct {ULONG size=20,number=serial;UCHAR report[12]{};} message;
        std::copy(report.begin(),report.end(),message.report);
        return call(0x202,FILE_WRITE_DATA,&message,20);
    }
    // Blocks until something shakes it. Strong and weak.
    QPoint motors() {
        struct {ULONG size=16,number=serial;UCHAR weak=0,strong=0,light[3]{};UCHAR rest[3]{};} message;
        return call(0x203,FILE_WRITE_DATA,&message,16,true)?QPoint(message.strong,message.weak):QPoint(-1,-1);
    }
    ~TestDualShock() {
        struct {ULONG size=8,number=serial;} gone;
        if (bus!=INVALID_HANDLE_VALUE) {call(1,FILE_WRITE_DATA,&gone,8);CloseHandle(bus);}
    }
};
void realPads() {
    const auto never=std::make_shared<std::atomic_bool>(false);
    const bool installed=padsReady();
    QElapsedTimer clock;clock.start();
    auto bus=openPadBus(true,never);
    qInfo()<<"Gamepad bus"<<bus.ready<<bus.error<<clock.elapsed()<<"ms"<<(installed?"(already installed)":"(added for this test)");
    check(bus.ready && padsReady(),"no gamepad bus");
    const auto sources=padSources();
    std::array<PadSource::Pad,maxPads> seen;
    auto find=[&](PadSource &source,const PadState &s){
        seen={};source.poll(seen);
        for (int i=0;i<maxPads;++i) if (seen[size_t(i)].connected && seen[size_t(i)].state==s) return i;
        return -1;
    };
    std::atomic<int> shaken{0};
    {
        auto pads=createVirtualPads([&](int i,quint8 strong,quint8 weak){if (strong) shaken=i<<16|strong<<8|weak;});
        check(pads!=nullptr,"no virtual controllers");
        PadState s{PadState::A|PadState::Left|PadState::Guide|PadState::RightStick,40,255,-32768,32767,12345,-9};
        clock.restart();
        pads->set(2,true,s);
        int place=-1;
        check(until(20000,[&]{return (place=find(*sources[0],s))>=0;}),"XInput does not see the controller");
        qInfo()<<"XInput sees it as controller"<<place+1<<"after"<<clock.elapsed()<<"ms";
        // How long one change takes to come out at the other end.
        QList<qint64> times;
        for (int n=0;n<200;++n) {
            s.leftX=qint16(n*100);s.buttons^=PadState::B;
            QElapsedTimer one;one.start();
            pads->set(2,true,s);
            while (find(*sources[0],s)<0 && one.elapsed()<500) {}
            times.append(one.nsecsElapsed()/1000);
        }
        std::sort(times.begin(),times.end());
        qInfo()<<"Change to XInput, median / p95 (us)"<<times[100]<<times[190];
        check(times[190]<100000,"changes get lost");
        sources[0]->rumble(place,200,30);
        check(until(3000,[&]{return shaken==(2<<16|200<<8|30);}),"no vibration");
        sources[0]->rumble(place,0,0);
        pads->set(2,false,{});
        check(until(8000,[&]{QThread::msleep(300);return find(*sources[0],s)<0 && !seen[size_t(place)].connected;}),"the controller stayed");
    }
    {
        TestDualShock pad;
        check(pad.plug(),"no DualShock 4");
        // Left stick up and left, cross and down, R1 and options, PS, triggers.
        // Windows needs a moment before the first report gets through.
        const PadState expected{PadState::Down|PadState::A|PadState::RightShoulder|PadState::Start|PadState::Guide,128,255,-32768,32767,32767,-32768};
        int place=-1;
        const bool found=until(15000,[&]{pad.send({0,0,255,255,0x24,0x22,1,128,255});return (place=find(*sources[1],expected))>=0;});
        if (!found) for (const auto &p:seen) if (p.connected) qInfo()<<"Read"<<Qt::hex<<p.state.buttons<<Qt::dec<<p.state.left<<p.state.right<<p.state.leftX<<p.state.leftY<<p.state.rightX<<p.state.rightY;
        check(found,"the DualShock 4 was misread");
        auto answer=QtConcurrent::run([&]{QPoint m;for (int i=0;i<4 && m!=QPoint(200,30);++i) m=pad.motors();return m;});
        for (int i=0;i<20 && !answer.isFinished();++i) {sources[1]->rumble(place,200,30);until(100,[]{return false;});}
        qInfo()<<"DualShock 4 as controller"<<place+1<<"vibration"<<answer.result();
        check(answer.result()==QPoint(200,30),"no DualShock 4 vibration");
    }
    bus={};
    check(installed || until(15000,[]{return !padsReady();}),"the gamepad bus stayed");
    qInfo()<<"Virtual controllers work with XInput, and a DualShock 4 is read with vibration. The bus is gone again";
}
// Opt-in. Switches to a second desktop and back, the way Windows shows its
// sign-in screen. Capture and input have to follow.
void realDesktop() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    static std::atomic_int asked{0},keys{0},clicks{0};
    followInputDesktop([]{++asked;});
    const auto screen=displays().first();
    std::atomic<QRgb> middle{0};
    std::atomic_int frames{0};
    std::atomic_bool done{false};
    QString failure;
    std::thread reader([&]{
        try {
            auto source=capture(screen,0,{});
            while (!done) if (source->acquire(50)) {
                const auto image=source->pixels();
                middle=image.pixel(image.width()/2,image.height()/2)&0xffffff;++frames;
                source->release();
            }
        } catch (const std::exception &e) {failure=e.what();}
    });
    auto finish=qScopeGuard([&]{done=true;reader.join();});
    check(until(5000,[&]{return frames>0;}),"no picture of the ordinary desktop");
    const auto home=OpenInputDesktop(0,FALSE,GENERIC_ALL);
    const auto other=CreateDesktopW(L"FluxDeskTest",nullptr,nullptr,0,GENERIC_ALL,nullptr);
    check(home && other,"cannot create a desktop");
    constexpr COLORREF blue=RGB(24,64,140);
    DWORD thread=0;
    std::atomic_bool shown{false};
    std::thread painter([&]{
        SetThreadDesktop(other);
        thread=GetCurrentThreadId();
        WNDCLASSW type{};type.lpszClassName=L"FluxDesktopTest";type.hInstance=GetModuleHandleW(nullptr);
        type.hbrBackground=CreateSolidBrush(blue);
        type.lpfnWndProc=[](HWND w,UINT m,WPARAM a,LPARAM b)->LRESULT {
            if (m==WM_KEYDOWN && a=='K') ++keys;
            if (m==WM_LBUTTONDOWN) ++clicks;
            return DefWindowProcW(w,m,a,b);
        };
        RegisterClassW(&type);
        auto window=CreateWindowExW(WS_EX_TOPMOST,type.lpszClassName,L"",WS_POPUP|WS_VISIBLE,screen.bounds.x(),screen.bounds.y(),
            screen.bounds.width(),screen.bounds.height(),nullptr,nullptr,type.hInstance,nullptr);
        ::UpdateWindow(window);SetForegroundWindow(window);SetFocus(window);
        shown=true;
        MSG m;
        while (GetMessageW(&m,nullptr,0,0)>0) {TranslateMessage(&m);DispatchMessageW(&m);}
        DestroyWindow(window);
    });
    auto back=qScopeGuard([&]{
        SwitchDesktop(home);PostThreadMessageW(thread,WM_QUIT,0,0);painter.join();
        CloseDesktop(other);CloseDesktop(home);
    });
    check(until(3000,[&]{return shown.load();}),"no window on the second desktop");
    const auto expected=qRgb(24,64,140)&0xffffff;
    QElapsedTimer clock;clock.start();
    check(SwitchDesktop(other),"Windows refused to switch");
    const bool followed=until(6000,[&]{return middle==expected;});
    const auto away=clock.elapsed();
    inject(screen,{Action::Down,32768,32768,1});inject(screen,{Action::Up,32768,32768,1});
    inject(screen,{Action::KeyDown,0,0,Qt::Key_K});inject(screen,{Action::KeyUp,0,0,Qt::Key_K});
    inject(screen,{Action::WindowsSecurity});
    const bool received=until(2000,[&]{return keys==1 && clicks==1 && asked==1;});
    const auto pointer=cursorPosition();
    clock.restart();
    SwitchDesktop(home);
    const bool returned=until(6000,[&]{return middle!=expected;});
    qInfo()<<"Followed after"<<away<<"ms, back after"<<clock.elapsed()<<"ms, keys"<<keys<<"clicks"<<clicks<<"pointer"<<pointer<<failure;
    check(followed && failure.isEmpty(),"capture did not follow");
    check(received,"input did not follow");
    check(qAbs(pointer.x()-screen.bounds.center().x())<3,"the pointer is elsewhere");
    check(returned,"capture did not come back");
    const int before=frames;
    inject(screen,{Action::Move,32000,32000});
    until(500,[]{return false;});
    qInfo()<<"Pictures after returning"<<frames-before;
}
// Opt-in. Sends real input to a small window in the corner of the first display
// and looks at what Windows hands to it. Puts the pointer back afterwards.
struct Target {
    struct Ink {UINT message;POINTER_PEN_INFO info;};
    static inline QList<Ink> ink;
    static inline QPoint raw;
    static inline int sides=0,wheel=0;
    static LRESULT CALLBACK receive(HWND window,UINT message,WPARAM w,LPARAM l) {
        if (message==WM_POINTERDOWN || message==WM_POINTERUPDATE || message==WM_POINTERUP) {
            Ink event{message,{}};
            if (GetPointerPenInfo(GET_POINTERID_WPARAM(w),&event.info)) {ink.append(event);return 0;}
        }
        if (message==WM_INPUT) {
            RAWINPUT input;UINT size=sizeof(input);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l),RID_INPUT,&input,&size,sizeof(RAWINPUTHEADER))!=UINT(-1) &&
                input.header.dwType==RIM_TYPEMOUSE && !(input.data.mouse.usFlags&MOUSE_MOVE_ABSOLUTE))
                raw+=QPoint(input.data.mouse.lLastX,input.data.mouse.lLastY);
        }
        if (message==WM_XBUTTONDOWN) sides|=GET_XBUTTON_WPARAM(w);
        if (message==WM_MOUSEWHEEL) wheel+=GET_WHEEL_DELTA_WPARAM(w);
        return DefWindowProcW(window,message,w,l);
    }
};
void realInput() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW type{};type.lpfnWndProc=&Target::receive;type.lpszClassName=L"FluxInputTest";type.hInstance=GetModuleHandleW(nullptr);
    type.hbrBackground=HBRUSH(COLOR_WINDOW+1);
    RegisterClassW(&type);
    const auto screen=displays().first();
    const QRect area(screen.bounds.right()-420,screen.bounds.bottom()-460,400,400);
    auto window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,type.lpszClassName,L"FluxDesk input test",
        WS_POPUP|WS_VISIBLE|WS_BORDER,area.x(),area.y(),area.width(),area.height(),nullptr,nullptr,type.hInstance,nullptr);
    POINT before{};GetCursorPos(&before);
    auto wait=[](int ms){until(ms,[]{return false;});};
    auto at=[&](QPoint p){
        const auto part=[](int v,int from,int size){return quint16(qRound((v-from)*65535.0/(size-1)));};
        return Input{Action::Pen,part(p.x(),screen.bounds.x(),screen.bounds.width()),part(p.y(),screen.bounds.y(),screen.bounds.height())};
    };
    auto pen=[&](QPoint p,int flags,int pressure=0){
        auto e=at(p);e.pen={quint8(flags),quint16(pressure),270,30,-12};
        inject(screen,e);wait(15);
    };
    const auto middle=area.center();
    constexpr int near_=PenState::Near,touch=near_|PenState::Touching;
    check(penSupported(),"this Windows has no pen injection");
    pen(middle,near_);
    for (int i=0;i<=10;++i) pen(middle+QPoint(i*5,i*3),touch,i*6553);
    QElapsedTimer rest;rest.start();
    // A hand at rest. keepPen is what the session calls.
    while (rest.elapsed()<1600) {keepPen();wait(12);}
    auto lifted=[]{return std::count_if(Target::ink.begin(),Target::ink.end(),[](const auto &e){return e.message==WM_POINTERUP;});};
    check(!lifted(),"Windows lifted a resting pen");
    pen(middle,touch|PenState::Barrel,65535);
    pen(middle,near_);
    check(lifted()==1,"the pen was not lifted");
    pen(middle,touch|PenState::Eraser,30000);
    releaseInput();wait(60);
    int strongest=0,downs=0,rubbed=0;bool tilted=false,barrel=false,placed=false;
    for (const auto &e:Target::ink) {
        strongest=qMax(strongest,int(e.info.pressure));
        downs+=e.message==WM_POINTERDOWN;
        tilted|=e.info.tiltX==30 && e.info.tiltY==-12 && e.info.rotation==270;
        barrel|=bool(e.info.penFlags&PEN_FLAG_BARREL);
        rubbed+=e.message==WM_POINTERDOWN && (e.info.penFlags&PEN_FLAG_ERASER);
        const auto &p=e.info.pointerInfo.ptPixelLocation;
        placed|=e.message==WM_POINTERDOWN && qAbs(p.x-middle.x())<=1 && qAbs(p.y-middle.y())<=1;
    }
    qInfo()<<"Pen events"<<Target::ink.size()<<"strongest"<<strongest<<"downs"<<downs<<"erased"<<rubbed<<"tilt"<<tilted<<"barrel"<<barrel<<"place"<<placed<<"lifted"<<lifted();
    check(strongest==1024 && downs==2 && rubbed==1 && tilted && barrel && placed && lifted()==2,"a program sees a different pen");
    // Relative motion as a game reads it, then clicks that stay in place.
    RAWINPUTDEVICE mouse{1,2,RIDEV_INPUTSINK,window};
    RegisterRawInputDevices(&mouse,1,sizeof(mouse));
    auto over=at(middle);over.action=Action::Move;inject(screen,over);wait(60);
    POINT from{};GetCursorPos(&from);
    Target::raw={};
    for (int i=0;i<10;++i) inject(screen,Input::moveBy({7,-3}));
    wait(80);
    const auto turned=Target::raw;
    inject(screen,over);wait(40);
    GetCursorPos(&from);
    for (int code:{4,5}) for (auto action:{Action::Down,Action::Up}) inject(screen,{action,0,0,code,true});
    inject(screen,{Action::Scroll,0,0,-240,true});
    wait(80);
    POINT after{};GetCursorPos(&after);
    mouse={1,2,RIDEV_REMOVE,nullptr};RegisterRawInputDevices(&mouse,1,sizeof(mouse));
    DestroyWindow(window);SetCursorPos(before.x,before.y);
    qInfo()<<"Relative motion"<<turned<<"side buttons"<<Target::sides<<"wheel"<<Target::wheel<<"pointer"<<from.x-after.x<<from.y-after.y;
    check(turned==QPoint(70,-30),"a game sees other distances");
    check(Target::sides==(XBUTTON1|XBUTTON2) && Target::wheel==-240 && from.x==after.x && from.y==after.y,"clicks in place");
    qInfo()<<"A real window received pressure, tilt, eraser, side button, a resting pen and exact relative motion";
}
#endif
}
// Darkening the host's displays, from the viewer's menu. What people there see
// when it ends depends on why it ended.
void privacy(bool quic) {
    struct Log {std::function<void(Cover::Event)> tell;int made=0,lifted=0,locked=0;QList<bool> pens;Cover::Style style=Cover::Dark;} log;
    struct Fake final : Cover {
        Log &log;
        explicit Fake(Log &l,std::function<void(Event)> t):log(l) {++log.made;log.tell=std::move(t);}
        ~Fake() override {++log.lifted;log.tell={};}
        void lock() override {++log.locked;}
        void pen(bool used) override {log.pens.append(used);}
    };
    const CoverFactory factory=[&](Cover::Style style,std::function<void(Cover::Event)> t){log.style=style;return std::make_unique<Fake>(log,std::move(t));};
    auto menuItem=[](Pair &pair){
        auto *menu=new QMenu;
        emit pair.session.windows().first()->sessionsRequested(menu);
        auto *item=menu->findChild<QAction *>("privacyMode");
        return std::pair{std::unique_ptr<QMenu>(menu),item};
    };
    Config cfg;cfg.privacy=true;
    {
        Pair pair;
        pair.connectAll(quic,cfg);
        auto wait=[&](auto condition,const char *why){check(until(quic?10000:4000,condition),why);};
        wait([&]{return pair.abilities&FreePointer;},"no abilities");
        check(!(pair.abilities&PrivacyMode) && !menuItem(pair).second,"privacy mode was offered before it can be used");
        pair.host.enablePrivacy(factory);
        wait([&]{return pair.abilities&PrivacyMode;},"privacy mode was not offered");
        {auto [menu,item]=menuItem(pair);check(item && item->isCheckable() && !item->isChecked(),"no menu item");item->trigger();}
        wait([&]{return log.made==1;},"the host did nothing");
        check(!pair.session.privacy,"said it is on too early");
        log.tell(Cover::Up);
        wait([&]{return pair.session.privacy;},"the viewer was not told");
        check(menuItem(pair).second->isChecked(),"the menu does not show it");
        pair.host.setPrivacy(false); // Only the viewer may ask.
        Input pen;pen.action=Action::Pen;pen.pen.flags=PenState::Near;
        pair.viewer.input(0,pen);pen.pen={};pair.viewer.input(0,pen);
        if (pair.abilities&PenInput) {wait([&]{return log.pens==QList<bool>{true,false};},"a pen near the viewer's screen is unknown");}
        {auto [menu,item]=menuItem(pair);item->trigger();}
        wait([&]{return log.lifted==1 && !pair.session.privacy;},"it did not end");
        check(!log.locked,"turning it off locked the computer");
        // It cannot start, or breaks.
        pair.session.setPrivacy(true);
        wait([&]{return log.made==2;},"no second try");
        log.tell(Cover::Failed);
        wait([&]{return log.lifted==2 && !pair.session.privacyWanted;},"a failure went unnoticed");
        pair.session.setPrivacy(true);
        wait([&]{return log.made==3;},"no third try");
        log.tell(Cover::Up);
        wait([&]{return pair.session.privacy;},"not on again");
        log.tell(Cover::Lost);
        wait([&]{return !pair.session.privacy && log.lifted==3;},"a broken cover went unnoticed");
        // Losing control ends it as well.
        pair.session.setPrivacy(true);
        wait([&]{return log.made==4;},"no fourth try");
        log.tell(Cover::Up);
        wait([&]{return pair.session.privacy;},"not on a fourth time");
        pair.host.revokeControl();
        wait([&]{return !pair.session.privacy && log.lifted==4 && !(pair.abilities&PrivacyMode);},"revocation kept the displays dark");
        check(!log.locked && !pair.ended,"revocation locked the computer");
    }
    for (const bool there:{false,true}) {
        log={};
        Pair pair;
        pair.session.privacyWanted=true; // As after a break.
        pair.host.enablePrivacy(factory);
        pair.connectAll(quic,cfg);
        check(until(10000,[&]{return log.made==1;}),"it did not come back after a break");
        log.tell(Cover::Up);
        check(until(10000,[&]{return pair.session.privacy;}),"not on after a break");
        QString reason;
        QObject::connect(&pair.host,&Link::finished,&pair.session,[&](QString why){reason=why;});
        if (there) log.tell(Cover::EndedHere);
        else pair.viewer.stop();
        check(until(10000,[&]{return log.lifted==1;}),"the cover outlived the session");
        check(log.locked==(there?0:1),"the computer was not locked before anyone could look");
        check(!there || (reason.contains("ended") && until(10000,[&]{return pair.ended;})),"someone there could not end the session");
    }
    {
        // An earlier viewer, and a host without permission.
        Pair old;
        log={};
        old.viewer.limitAbilities(~quint32(PrivacyMode));
        old.host.enablePrivacy(factory);
        old.connectAll(quic,cfg);
        check(until(10000,[&]{return old.abilities&FreePointer;}) && !(old.abilities&PrivacyMode),"an earlier viewer was offered it");
        old.viewer.setPrivacy(true);
        until(150,[]{return false;});
        check(!log.made && !old.ended,"used without an agreement");
    }
    qInfo()<<"Privacy mode on, off, refused, broken, ended by someone there, locked at the end and back after a break passed"<<(quic?"over QUIC":"");
}
// Only the keyboard and mouse there, with the displays as they are. Someone
// there can take them back, and the visit goes on.
void inputBlock(bool quic) {
    struct Log {std::function<void(Cover::Event)> tell;int made=0,lifted=0,locked=0;Cover::Style style=Cover::Dark;} log;
    struct Fake final : Cover {
        Log &log;
        explicit Fake(Log &l,std::function<void(Event)> t):log(l) {++log.made;log.tell=std::move(t);}
        ~Fake() override {++log.lifted;log.tell={};}
        void lock() override {++log.locked;}
        void pen(bool) override {}
    };
    const CoverFactory factory=[&](Cover::Style style,std::function<void(Cover::Event)> t){log.style=style;return std::make_unique<Fake>(log,std::move(t));};
    const auto menuItem=[](Pair &pair,const char *name){
        auto *menu=new QMenu;
        emit pair.session.windows().first()->sessionsRequested(menu);
        return std::pair{std::unique_ptr<QMenu>(menu),menu->findChild<QAction *>(name)};
    };
    Config cfg;cfg.privacy=true;
    Pair pair;
    pair.connectAll(quic,cfg);
    const auto wait=[&](auto condition,const char *why){check(until(quic?10000:4000,condition),why);};
    wait([&]{return pair.abilities&FreePointer;},"no abilities");
    check(!(pair.abilities&InputBlock) && !menuItem(pair,"blockInput").second,"blocking was offered before it can be used");
    // Some Linux desktops can block them, but not darken the displays.
    pair.host.enablePrivacy(factory,InputBlock);
    wait([&]{return pair.abilities&InputBlock;},"blocking was not offered");
    check(!(pair.abilities&PrivacyMode) && !menuItem(pair,"privacyMode").second,"privacy mode was offered where only blocking works");
    pair.viewer.setPrivacy(true);
    until(150,[]{return false;});
    check(!log.made && !pair.ended,"the host tried something that it does not offer");
    pair.host.enablePrivacy(factory);
    wait([&]{return pair.abilities&PrivacyMode;},"privacy mode was not offered");
    {auto [menu,item]=menuItem(pair,"blockInput");check(item && item->isCheckable() && !item->isChecked(),"no menu item");item->trigger();}
    wait([&]{return log.made==1;},"the host did nothing");
    check(log.style==Cover::Clear && !pair.session.blocked,"the displays go dark, or it said too early that it is on");
    log.tell(Cover::Up);
    wait([&]{return pair.session.blocked;},"the viewer was not told");
    check(!pair.session.privacy && menuItem(pair,"blockInput").second->isChecked() && !menuItem(pair,"privacyMode").second->isChecked(),"the menu shows something else");
    // Privacy mode takes its place, and then nothing is left of it.
    pair.session.setPrivacy(true);
    wait([&]{return log.made==2 && log.lifted==1 && log.style==Cover::Dark;},"privacy mode did not take its place");
    log.tell(Cover::Up);
    wait([&]{return pair.session.privacy && !pair.session.blocked;},"privacy mode is not on");
    {auto [menu,item]=menuItem(pair,"blockInput");check(item && item->isChecked() && !item->isEnabled(),"in privacy mode the menu does not show that they are blocked");}
    pair.session.setInputBlock(true);
    until(150,[]{return false;});
    check(log.made==2,"blocking replaced privacy mode");
    pair.session.setPrivacy(false);
    wait([&]{return !pair.session.privacy && log.lifted==2;},"privacy mode did not end");
    pair.session.setInputBlock(true);
    wait([&]{return log.made==3;},"it cannot start again");
    log.tell(Cover::Failed);
    wait([&]{return log.lifted==3 && !pair.session.blockWanted;},"a failure went unnoticed");
    pair.session.setInputBlock(true);
    wait([&]{return log.made==4;},"no further try");
    log.tell(Cover::Up);
    wait([&]{return pair.session.blocked;},"not on again");
    // Whoever is there holds Esc. The visit goes on, and nobody can block them again.
    log.tell(Cover::EndedHere);
    wait([&]{return !pair.session.blocked && log.lifted==4 && !(pair.abilities&InputBlock);},"someone there did not get their keyboard back");
    check((pair.abilities&PrivacyMode) && !pair.ended && !log.locked && !menuItem(pair,"blockInput").second,"the visit ended, or it can be blocked again");
    pair.viewer.setInputBlock(true);
    until(150,[]{return false;});
    check(log.made==4 && !pair.ended,"it was blocked again");
    pair.viewer.stop();
    until(300,[]{return false;});
    check(!log.locked,"the end of a visit that hid nothing locked the computer");
    qInfo()<<"Blocking the keyboard and mouse there: on, replaced, failed, taken back"<<(quic?"over QUIC":"");
}
// The viewer's own pointer in the shape of the host's, and the one it draws
// where something else moves that.
void hostPointerView() {
    Config cfg;cfg.control=cfg.liveControls=true;cfg.keyboardHost=KeyboardHost::Apple;
    cfg.screens.append({"test","test",{0,0,1280,720},{1280,720}});
    Viewer window(0,cfg);
    window.setAttribute(Qt::WA_DeleteOnClose,false);
    window.resize(640,360);window.show();window.activateWindow();
    auto *canvas=window.findChild<QWidget *>("desktop");
    auto *drawn=canvas->findChild<QWidget *>("hostPointer");
    auto *touch=dynamic_cast<TouchView *>(canvas);
    check(until(2000,[&]{return window.isActiveWindow();}) && drawn && touch,"no window");
    check(canvas->cursor().shape()==Qt::BlankCursor,"a second pointer over a Mac that draws its own");
    QImage arrow(56,80,QImage::Format_ARGB32);arrow.fill(Qt::red);
    window.setPointer(-1,arrow,{10,20});
    // As large as in the picture, whatever the size of the window and the pixels of its screen.
    for (const QSize room:{QSize(640,360),QSize(1280,720),QSize(400,225),QSize(2560,1440),QSize(640,360)}) {
        window.resize(room);QCoreApplication::processEvents();
        const double scale=qBound(.4,touch->picture().width()/1280,1.);
        const auto pointer=canvas->cursor();
        const auto size=pointer.pixmap().deviceIndependentSize();
        check(qAbs(size.width()-56*scale)<=1 && qAbs(size.height()-80*scale)<=1,"the pointer has another size than in the picture");
        check(pointer.pixmap().devicePixelRatio()==canvas->devicePixelRatioF(),"the pointer is not sharp");
        check((pointer.hotSpot()-QPoint(int(10*scale),int(20*scale))).manhattanLength()<=1,"the pointer clicks beside its tip");
    }
    // A Mac hides its pointer while someone types. Here it is back at once when
    // the mouse moves, and it is never missing beside the picture.
    const auto look=[&]{return canvas->cursor().shape();};
    const auto moveTo=[&](QPointF p){
        QMouseEvent move(QEvent::MouseMove,p,canvas->mapToGlobal(p),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&move);
    };
    window.setPointer(Qt::IBeamCursor,{},{});
    check(look()==Qt::IBeamCursor,"a shape was not taken over");
    window.setPointer(Qt::BlankCursor,{},{});
    check(look()==Qt::BlankCursor,"the pointer stays while someone types");
    moveTo({60,60});
    check(look()==Qt::IBeamCursor,"the pointer did not come back with the mouse");
    window.setPointer(Qt::BlankCursor,{},{});moveTo({61,60});
    check(look()==Qt::IBeamCursor,"the pointer vanished while the mouse moves");
    check(until(4000,[&]{return look()==Qt::BlankCursor;}),"the pointer stays in the way of a film");
    window.resize(640,560);QCoreApplication::processEvents();
    moveTo({60,8});
    check(look()==Qt::ArrowCursor,"no pointer beside the picture");
    moveTo({60,280});
    check(look()==Qt::IBeamCursor,"the shape did not come back over the picture");
    QImage nothing(32,32,QImage::Format_ARGB32);nothing.fill(Qt::transparent);
    window.setPointer(-1,nothing,{0,0});
    check(look()==Qt::ArrowCursor,"an empty shape hides the pointer");
    QImage speck(2,2,QImage::Format_ARGB32);speck.fill(Qt::red);
    window.setPointer(-1,speck,{1,1});
    check(look()==Qt::ArrowCursor,"a speck stands for the pointer");
    window.setPointer(-1,arrow,{10,20});
    window.resize(640,360);QCoreApplication::processEvents();
    until(1100,[]{return false;});  // From now on this mouse rests.
    const auto at=[&](QPoint p){return drawn->isVisible() && (drawn->pos()-p).manhattanLength()<=2;};
    // An earlier check may have left this mouse over the window.
    QCursor::setPos(canvas->mapToGlobal(QPoint(canvas->width()+80,canvas->height()+80)));
    QCoreApplication::processEvents();
    canvas->setAttribute(Qt::WA_UnderMouse,false);
    window.cursorAt({640,360});
    check(at({320,180}),"the pointer of someone else was not drawn");
    window.cursorAt({-1,-1});
    check(!drawn->isVisible(),"a hidden pointer was drawn");
    // Like on a trackpad, a finger moves the host's pointer. Its reports come later.
    touch->input(Action::Move,{100,100},0);touch->showPointer({100,100});
    check(at({100,100}),"no pointer while a finger moves it");
    window.cursorAt({120,140});
    check(at({100,100}),"a late report pulled the pointer back");
    window.cursorAt({400,300});
    check(until(1500,[&]{return at({200,150});}),"the pointer is not where the host has it");
    // This mouse again, which is the pointer.
    QMouseEvent move(QEvent::MouseMove,{50,50},canvas->mapToGlobal(QPointF(50,50)),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(canvas,&move);
    window.cursorAt({100,100});
    check(!drawn->isVisible(),"two pointers over the picture");
    window.revokeControl();
    check(at({50,50}) && canvas->cursor().shape()==Qt::ArrowCursor,"the host's pointer went away together with control");
}
// More shapes of the pointer than both sides remember.
void manyPointers(bool quic) {
    for (const bool later:{true,false}) {
        Pair pair;
        if (!later) pair.viewer.limitAbilities(~quint32(HostPointer));
        int system=-2,got=0;QImage image;QPoint hot;
        QObject::connect(&pair.viewer,&Link::pointerShape,&pair.session,[&](int s,QImage i,QPoint h){system=s;image=i;hot=h;++got;});
        pair.connectAll(quic,{});
        check(until(15000,[&]{return pair.abilities && pair.frames.value(0);}),"no session");
        const auto numbered=[](int n){
            PointerShape shape{quint64(n+1)};
            shape.system=-1;shape.image=QImage(16,16,QImage::Format_ARGB32);shape.image.fill(QColor(n,255-n,7));shape.hot={3,n%16};
            return shape;
        };
        const auto tell=[&](const PointerShape &shape){
            const int before=got;
            pair.host.tellShape(shape);
            check(until(5000,[&]{return got>before;}),"a shape of the pointer did not arrive");
        };
        const auto same=[&](int n){return system==-1 && image.pixel(8,8)==numbered(n).image.pixel(8,8) && hot==QPoint(3,n%16);};
        for (int n=0;n<150;++n) {
            tell(numbered(n));
            check(later || n<64 ? same(n) : system==Qt::ArrowCursor,"the pointer has another shape than there");
        }
        // Remembered or not, each comes back.
        if (later) for (const int n:{149,130,5,149,64,5}) {tell(numbered(n));check(same(n),"a shape did not come back");}
        PointerShape other{1};other.system=Qt::BlankCursor;
        tell(other);check(system==Qt::BlankCursor,"the pointer was not hidden");
        // Too many pixels, and too many bytes for one message.
        other.system=-1;other.image=QImage(200,200,QImage::Format_ARGB32);other.image.fill(Qt::red);
        tell(other);check(system==Qt::ArrowCursor,"no arrow in place of a large shape");
        other.system=Qt::BlankCursor;tell(other);
        other.system=-1;other.image=QImage(128,128,QImage::Format_ARGB32);
        std::mt19937 random{3};
        for (int y=0;y<128;++y) for (int x=0;x<128;++x) other.image.setPixel(x,y,random());
        tell(other);check(system==Qt::ArrowCursor,"no arrow in place of a shape that is too long");
        check(!pair.ended,"the session ended over a shape");
    }
}
// Recordings of a Mac keep its pointer, although its pictures leave it out.
void recordedPointer() {
    Link link;
    ViewingSession session{&link,"Local",nullptr};
    Collaboration *tools=nullptr;
    for (auto *w:QApplication::topLevelWidgets()) if (auto *t=qobject_cast<Collaboration *>(w)) tools=t;
    check(tools && tools->recordings(),"recordings cannot show the pointer");
    QImage shape(4,4,QImage::Format_ARGB32);shape.fill(qRgb(255,0,0));
    // Where the pointer of a recorded display goes, or nowhere.
    const auto corner=[&](int display) {
        const auto &p=tools->recordings()->pointerOf(display);
        return p.at.x()<0 || p.image.isNull()?QPoint(-1,-1):p.at-p.hot;
    };
    emit link.pointerShape(-1,shape,{1,1});emit link.cursor(0,{20,10});
    check(corner(0)==QPoint(-1,-1),"the pointer of an earlier host was drawn twice");
    emit link.abilitiesChanged(HostPointer);
    check(corner(0)==QPoint(19,9) && tools->recordings()->pointerOf(0).image.size()==QSize(4,4),"the recorded pointer is not where it points");
    check(corner(1)==QPoint(-1,-1),"the pointer was recorded on another display");
    emit link.cursor(0,{-1,-1});
    check(corner(0)==QPoint(-1,-1),"the pointer was recorded after it left");
    emit link.cursor(0,{20,10});emit link.pointerShape(Qt::BlankCursor,{},{});
    check(corner(0)==QPoint(-1,-1),"a hidden pointer was recorded");
    // Kinds of pointers that have no picture get one here.
    emit link.pointerShape(Qt::IBeamCursor,{},{});
    check(corner(0)!=QPoint(-1,-1) && tools->recordings()->pointerOf(0).image.width()>8,"a pointer without a picture was left out");
}
#ifdef __APPLE__
// The real pointer of this Mac: apart from the pictures for a viewer who can
// draw it, and in them for an earlier version. Moves the pointer a little.
void realPointer() {
    const auto first=pointerShape(0);
    check(first.key && (first.system>=0 || (!first.image.isNull() && first.image.rect().contains(first.hot))),"no shape of the pointer");
    check(first.image.width()<=128 && first.image.height()<=128,"the shape is too large for a message");
    const auto again=pointerShape(first.key);
    check(again.key!=first.key || again.image.isNull(),"an unchanged shape was read again");
    const auto screen=displays().first();
    const QPoint spots[]={{40,300},{40,700},{900,500},{1500,900},{1700,300}},away(1000,1060);
    const auto place=[&](QPoint p){
        const auto at=screen.bounds.topLeft()+p;
        CGWarpMouseCursorPosition(CGPointMake(at.x(),at.y()));
    };
    const auto home=cursorPosition();
    const auto back=qScopeGuard([&]{if (home.x()>-1000) CGWarpMouseCursorPosition(CGPointMake(home.x(),home.y()));});
    // A program in the background may hide it only with this leave.
    const auto self=reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT,"CGSMainConnectionID"));
    const auto leave=reinterpret_cast<int (*)(int,int,CFStringRef,CFTypeRef)>(dlsym(RTLD_DEFAULT,"CGSSetConnectionProperty"));
    check(self && leave,"cannot hide the pointer here");
    leave(self(),self(),CFSTR("SetsCursorInBackground"),kCFBooleanTrue);
    CGDisplayHideCursor(kCGNullDirectDisplay);
    const bool hidden=until(1000,[]{return pointerShape(0).system==Qt::BlankCursor && cursorPosition().x()<-1000;});
    CGDisplayShowCursor(kCGNullDirectDisplay);
    check(hidden,"a hidden pointer still counts as shown");
    check(until(1000,[]{return pointerShape(0).system<0 && cursorPosition().x()>-1000;}),"the pointer did not come back");
    for (const bool apart:{true,false}) {
        Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=60;cfg.screens.append(screen);
        Link host(&capture,{},[](const Display &,Input){}),viewer;
        if (!apart) viewer.limitAbilities(~quint32(HostPointer));
        QImage shown;int shapes=0,positions=0,astray=0;QPoint at;
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&viewer,&Link::frame,&viewer,[&](int id,Picture p){viewer.presented(id,p.sequence);shown=p.image().copy();});
        QObject::connect(&viewer,&Link::pointerShape,&viewer,[&](int,QImage,QPoint){++shapes;});
        QObject::connect(&viewer,&Link::cursor,&viewer,[&](int,QPoint p){at=p;if (p.x()>=0) ++positions;});
        place(away);
        host.host(cfg,QHostAddress::LocalHost,0);
        check(until(8000,[&]{return !shown.isNull() && (!apart || shapes);}),apart?"no picture or no shape":"no picture");
        until(700,[]{return false;});
        int same=0,different=0;
        for (const auto &spot:spots) {
            const QRect area(spot-QPoint(8,8),QSize(40,48));
            const auto before=shown.copy(area);
            place(spot);until(260,[]{return false;});
            const auto with=shown.copy(area);
            const QPoint there(spot.x()*shown.width()/screen.bounds.width(),spot.y()*shown.height()/screen.bounds.height());
            if (apart && (at-there).manhattanLength()>2) ++astray;
            place(away);until(260,[]{return false;});
            // Something else changed there meanwhile.
            if (shown.copy(area)!=before) continue;
            ++(with==before?same:different);
        }
        qInfo()<<(apart?"Pointer apart:":"Pointer in the pictures:")<<same<<"places unchanged by it,"<<different<<"changed,"<<shapes<<"shapes,"<<positions<<"positions";
        check(same+different>0,"nothing on this screen stands still");
        check(!astray,"the position sent is not where the pointer is");
        check(apart ? !different && positions>=5 : !same && !shapes && !positions,"the pointer is not where it belongs");
        viewer.stop();host.stop();
    }
}
#endif
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("AbilityTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    const bool quic=app.arguments().contains("--quic");
    try {
#ifdef __APPLE__
        if (app.arguments().contains("--real-pointer")) {realPointer();return 0;}
#endif
        // With QT_SCALE_FACTOR=2, on a screen with twice the pixels.
        if (app.arguments().contains("--pointer-view")) {hostPointerView();return 0;}
#ifdef Q_OS_WIN
        if (app.arguments().contains("--real-input")) {realInput();return 0;}
        if (app.arguments().contains("--real-pads")) {realPads();return 0;}
        if (app.arguments().contains("--real-desktop")) {realDesktop();return 0;}
#endif
        holdRule();pointerPictures();sharedPen();viewerInput();typeSecret();padReports();recordedPointer();hostPointerView();manyPointers(quic);wishedSize(quic);
        freePointer(quic);wholeText(quic);gamepads(quic);privacy(quic);inputBlock(quic);
        severalScreens(quic);
        if (quic) {groupInvitation();groupInvitationHeld();}
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
