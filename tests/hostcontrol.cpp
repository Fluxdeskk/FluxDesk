// What a viewer may ask of the host computer: another display mode, a restart
// or a shutdown, and coming back to a visit after a lost connection. Real
// connections, viewer windows and menus. The displays, their modes and the
// power switch are made up, so this never changes this computer's resolution
// and never restarts it.
#include "collaboration.h"
#include "hostcontrol.h"
#include "sessionrecorder.h"
#include "viewingsession.h"
#include <QAction>
#include <QApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSslKey>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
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
void pause(int ms) {until(ms,[]{return false;});}
DisplayMode mode(int w,int h,int hz=60,bool scaled=false) {return {{w,h},hz*100,scaled};}
struct Pattern final : Capture {
    QImage image;
    int n=0;
    explicit Pattern(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> pattern(const flux::Display &d,int,Sound) {return std::make_unique<Pattern>(d);}
// Displays that change size when asked, and remember whether the original
// mode was written down before the first change.
struct FakeModes final : Resolutions {
    struct Screen {flux::Display display;QVector<DisplayMode> modes;int current=0;};
    QList<Screen> screens;
    QStringList calls;
    bool failing=false,writtenFirst=true;
    QVector<DisplayMode> modes(const flux::Display &d,int &current) override {
        for (const auto &s:screens) if (s.display.id==d.id) {current=s.current;return s.modes;}
        current=-1;
        return {};
    }
    bool set(const flux::Display &d,const DisplayMode &m) override {
        for (auto &s:screens) if (s.display.id==d.id) {
            calls.append(d.id+" "+describe(m));
            const auto entries=ModeRecord::entries();
            if (std::none_of(entries.begin(),entries.end(),[&](const ModeRecord::Entry &e){return e.display==d.id;})) writtenFirst=false;
            const auto i=s.modes.indexOf(m);
            if (failing || i<0) return false;
            s.current=int(i);s.display.pixels=m.pixels;s.display.bounds.setSize(m.scaled?m.pixels/2:m.pixels);
            return true;
        }
        return false;
    }
    QVector<flux::Display> displays() override {
        QVector<flux::Display> result;
        for (const auto &s:screens) result.append(s.display);
        return result;
    }
    DisplayMode now(int i) const {return screens[i].modes[screens[i].current];}
};
std::shared_ptr<FakeModes> fakeModes() {
    auto modes=std::make_shared<FakeModes>();
    modes->screens.append({{"one","One",{0,0,800,450},{800,450}},
        {mode(800,450),mode(640,360),mode(1024,576),mode(1024,576,30),mode(1280,720,60,true)},0});
    modes->screens.append({{"two","Two",{800,0,320,180},{320,180}},{},-1});
    return modes;
}
struct FakePower final : Power {
    int offered=Restart|ShutDown;
    QList<int> acted;
    QString error;
    int actions() override {return offered;}
    void act(PowerAction action,std::function<void(QString)> done) override {acted.append(action);done(error);}
};
// A connected pair on this computer, with the viewer's windows.
struct Pair {
    QList<std::pair<QString,Input>> input;
    Link host{&pattern,{},[this](const flux::Display &d,Input e){input.append({d.id,e});}};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QMap<int,QSize> sizes;
    QMap<int,int> frames;
    QStringList warnings,asked;
    quint32 abilities=0;
    int offered=-1,going=0,resized=0,changes=0;
    QVector<DisplayMode> listed;
    int current=-1;
    bool ended=false,hostEnded=false,listChanged=false,viewOnly=false;
    QString why,hostWhy;
    void connectAll(bool quic,Config cfg={},std::shared_ptr<FakeModes> modes={}) {
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::finished,&session,[this](QString text){hostEnded=true;hostWhy=text;});
        QObject::connect(&host,&Link::displayModeRequested,&session,[this](int id,DisplayMode m){asked.append(QString("%1 ").arg(id)+describe(m));});
        QObject::connect(&host,&Link::powerRequested,&session,[this](int action){asked.append(powerName(action));});
        QObject::connect(&host,&Link::displayModesChanged,&session,[this]{++changes;});
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this](QString text){ended=true;why=text;});
        QObject::connect(&viewer,&Link::warning,&session,[this](QString text){warnings.append(text);});
        QObject::connect(&viewer,&Link::abilitiesChanged,&session,[this](quint32 a){abilities=a;});
        QObject::connect(&viewer,&Link::powerOffered,&session,[this](int a){offered=a;});
        QObject::connect(&viewer,&Link::hostGoing,&session,[this](int a){going=a;});
        QObject::connect(&viewer,&Link::displayResized,&session,[this]{++resized;});
        QObject::connect(&viewer,&Link::displayModes,&session,[this](int id,QVector<DisplayMode> list,int now,bool changed){
            if (id) return;
            listed=list;current=now;listChanged=changed;
        });
        QObject::connect(&viewer,&Link::frame,&session,[this](int i,Picture p){sizes[i]=p.image().size();++frames[i];});
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.control=!viewOnly;
        if (modes) for (const auto &s:modes->screens) cfg.screens.append(s.display);
        else if (cfg.screens.isEmpty()) cfg.screens.append({"one","One",{0,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(quic?15000:6000,[&]{return frames.value(0)>0;}),"no picture of the first display");
    }
    QString last() const {return warnings.isEmpty()?QString():warnings.last();}
    // A warning that arrived after the first `from`.
    bool heard(qsizetype from,const QString &text) const {
        for (auto i=from;i<warnings.size();++i) if (warnings[i].contains(text)) return true;
        return false;
    }
    ~Pair() {viewer.stop();host.stop();}
};
QMenu *menuOf(Pair &pair,const char *name) {
    auto *menu=new QMenu;
    emit pair.session.windows().first()->sessionsRequested(menu);
    if (!menu->findChild<QMenu *>(name)) {delete menu;return nullptr;}
    return menu;
}

void wire() {
    // Every message fits the 128 bytes of the control lane, also the longest.
    QVector<DisplayMode> many;
    for (int i=0;i<100;++i) many.append(mode(640+i*16,360+i*9,60+(i%3)));
    for (const int count:{0,1,16,17,18,34,64,100}) {
        const auto list=W::modeList(3,many.mid(0,count),count?count-1:-1,count?0:-1);
        int seen=0;
        for (int i=0;i<list.size();++i) {
            check(list[i].size()<=128,"a list part is over 128 bytes");
            const auto part=W::readPart(list[i]);
            check(part && part->display==3 && part->part==i && part->parts==list.size(),"a list part does not read back");
            seen+=int(part->modes.size());
        }
        check(seen==qMin(count,W::maxModes) && list.size()<=W::maxParts,"a list lost or kept too many modes");
    }
    const QByteArray routes(24,'\1');
    const auto longest=W::ticket(3600,QByteArray(32,'s'),QByteArray(32,'h'),routes);
    check(longest.size()==91 && longest.size()<=128,"the ticket is over 128 bytes");
    check(1+1+1+W::modeBytes<=128 && 1+32<=128,"a request is over 128 bytes");
    int seconds=0;
    QByteArray secret,host,read;
    check(W::readTicket(longest,seconds,secret,host,read) && seconds==3600 && read==routes,"the ticket does not read back");
    check(!W::readTicket(longest.chopped(1),seconds,secret,host,read),"a cut ticket was read");
    check(!W::readTicket(W::ticket(5,secret,host,{}),seconds,secret,host,read),"a ticket of five seconds was read");
    auto noPort=W::ticket(60,secret,host,QByteArray(6,'\0'));noPort[67]=10;
    check(!W::readTicket(noPort,seconds,secret,host,read),"a route without a port was read");
    // Malformed modes and parts.
    const auto one=W::mode(mode(1920,1080),W::Current);
    quint8 flags=0;
    check(W::readMode(one,0,&flags)==mode(1920,1080) && flags==W::Current,"a mode does not read back");
    check(!W::readMode(W::mode(mode(10,10)),0) && !W::readMode(W::mode(mode(9000,100)),0) &&
          !W::readMode(one.left(6),0),"an impossible mode was read");
    auto badFlags=one;badFlags[6]=char(0x80);
    check(!W::readMode(badFlags,0),"unknown flags were read");
    auto header=[](int display,int part,int parts){return QByteArray(1,char(W::Modes))+char(display)+char(part)+char(parts);};
    check(W::readPart(header(0,0,1)) && W::readPart(header(0,0,1))->modes.isEmpty(),"an empty list is not read");
    check(!W::readPart(header(0,0,0)) && !W::readPart(header(0,1,1)) && !W::readPart(header(0,0,5)) &&
          !W::readPart(header(31,0,1)) && !W::readPart(header(0,0,1)+one.left(5)),"a malformed part was read");
    check(!W::readPart(header(0,0,2)+one),"a short part before the last was read");
    check(!W::readPart(header(0,0,1)+one+one),"a repeated mode was read");
    check(!W::readPart(header(0,0,1)+one+W::mode(mode(800,600),W::Current)),"two current modes were read");
    check(!W::readPart(QByteArray(1,char(W::ModeResult))+header(0,0,1).mid(1)),"another message read as a list");
    // Matching a window.
    const QVector<DisplayMode> offered{mode(3840,2160),mode(2560,1440),mode(1920,1080),mode(1920,1080,30),mode(1280,720),
                                       mode(2880,1800,60,true),mode(1440,900,60,true)};
    check(closestMode(offered,{2000,1200},mode(2560,1440))==2,"the window was not matched");
    check(closestMode(offered,{2000,1200},mode(2560,1440,30))==3,"the refresh rate was not kept");
    check(closestMode(offered,{900,500},mode(2560,1440))==4,"a small window did not get the smallest mode");
    check(closestMode(offered,{2900,1850},mode(2880,1800,60,true))==5,"HiDPI was not kept");
    check(closestMode({},{100,100},{})==-1 && closestMode(offered,{},{})==-1,"nothing matched something");
    int now=2;
    auto kept=W::usable(QVector<DisplayMode>{mode(10,10)}+many,now);
    // The current one stays even when the list is cut, and the largest come first.
    check(kept.size()==W::maxModes && now>=0 && kept[now]==many[1] && !kept.contains(mode(10,10)) &&
          kept.first().pixels.width()>kept.last().pixels.width(),"the usable list is wrong");
    check(describe(mode(1920,1080))=="1920 × 1080  ·  60 Hz" && describe({{2880,1800},5994,true})=="1440 × 900 HiDPI  ·  59.94 Hz",
          "modes are described differently");
    const auto key=publicKeyOf(QByteArray(32,'k'));
    check(key.size()==32 && key==publicKeyOf(QByteArray(32,'k')) && publicKeyOf("short").isEmpty() &&
          resumePort(key)>=49152,"key derivation");
    qInfo()<<"Mode lists in parts, tickets, sizes under 128 bytes, malformed fields and window matching passed";
}
// Written down before a change, put back at the next start, gone when done.
void record() {
    auto modes=fakeModes();
    const auto display=modes->screens[0].display;
    ModeRecord::remember(display,mode(800,450));
    ModeRecord::remember(display,mode(640,360)); // The first one counts.
    flux::Display gone{"gone","Gone",{0,0,100,100},{100,100}};
    ModeRecord::remember(gone,mode(640,360));
    check(ModeRecord::entries().size()==2 && ModeRecord::entries().first().mode==mode(800,450),"the record is wrong");
    int current=-1;
    modes->set(display,mode(1024,576));
    check(ModeRecord::restore(*modes,modes->displays())==1 && modes->now(0)==mode(800,450),"a left mode was not put back");
    check(ModeRecord::entries().isEmpty(),"the record outlived the restore");
    ModeRecord::remember(display,mode(640,360));
    modes->failing=true;
    check(!ModeRecord::restore(*modes,modes->displays()) && ModeRecord::entries().size()==1,"a failed restore was forgotten");
    modes->failing=false;
    check(ModeRecord::restore(*modes,modes->displays())==1 && modes->modes(display,current)[current]==mode(640,360),"the second try failed");
    ModeRecord::forget(display.id);
    qInfo()<<"Crash record: written once, restored at start, kept after a failure, removed after success passed";
}
void displayModes(bool quic) {
    auto modes=fakeModes();
    Pair pair;
    pair.host.limitQuestions(400);
    pair.host.enableDisplayModes(modes,false);
    pair.connectAll(quic,{},modes);
    const int patience=quic?12000:6000;
    auto wait=[&](auto condition,const char *why){
        if (!until(patience,condition)) qWarning()<<why<<pair.warnings<<pair.asked<<modes->calls<<pair.why;
        check(condition(),why);
    };
    wait([&]{return pair.abilities&DisplayModes;},"display modes were not agreed");
    wait([&]{return pair.listed.size()==5 && pair.current>=0 && pair.listed[pair.current]==mode(800,450);},"the viewer has no list");
    auto *window=pair.session.windows().first();
    auto *list=window->findChild<QMenu *>("resolutionMenu");
    check(list && list->findChild<QAction *>("matchWindow") && !list->findChild<QAction *>("restoreMode"),"the viewer has no menu");
    auto pick=[&](const DisplayMode &m){
        for (auto *item:window->findChild<QMenu *>("resolutionMenu")->actions()) if (item->text()==describe(m)) return item;
        throw std::runtime_error("a mode is not in the menu");
    };
    // No.
    pick(mode(1024,576))->trigger();
    wait([&]{return pair.asked.size()==1;},"the host was not asked");
    check(pair.asked.first()=="0 "+describe(mode(1024,576)),"the question names another mode");
    auto from=pair.warnings.size();
    pair.host.answerRequest(false);
    wait([&]{return pair.heard(from,"did not allow");},"the viewer did not hear no");
    check(modes->calls.isEmpty(),"a refused mode was applied");
    // Too soon after a no, then nobody answers.
    from=pair.warnings.size();
    pair.viewer.requestDisplayMode(0,mode(1024,576));
    wait([&]{return pair.heard(from,"another request");},"a request right after a no was asked");
    pause(3100);
    from=pair.warnings.size();
    pair.viewer.requestDisplayMode(0,mode(1024,576));
    wait([&]{return pair.asked.size()==2;},"the second question did not come");
    wait([&]{return pair.heard(from,"did not allow");},"nobody answering was not a no");
    check(modes->calls.isEmpty(),"an unanswered request was applied");
    // Two in a row not allowed: the next one waits twice as long.
    pause(3100);
    from=pair.warnings.size();
    pair.viewer.requestDisplayMode(0,mode(640,360));
    wait([&]{return pair.heard(from,"another request");},"the wait after two refusals did not double");
    check(pair.asked.size()==2,"a question came too soon after two refusals");
    pause(3300);
    // Input waits while the person here is asked.
    pair.viewer.requestDisplayMode(0,mode(640,360));
    wait([&]{return pair.asked.size()==3;},"the third question did not come");
    const auto inputs=pair.input.size();
    pair.viewer.input(0,{Action::Move,5,5});
    pause(200);
    check(pair.input.size()==inputs || pair.input.last().second.action==Action::Release,"the viewer could click the question");
    // Yes. The picture and the window follow the new size.
    pair.host.answerRequest(true);
    wait([&]{return pair.sizes.value(0)==QSize(640,360) && pair.resized==1;},"the stream did not follow the new size");
    check(modes->writtenFirst && ModeRecord::entries().size()==1,"the original was not written down first");
    check(window->windowTitle().contains("640 × 360"),"the window title has the old size");
    wait([&]{return pair.listChanged && pair.current>=0 && pair.listed[pair.current]==mode(640,360) && pair.changes>=1;},
         "the list does not show the change");
    pair.viewer.input(0,{Action::Move,65535,65535});
    wait([&]{return !pair.input.isEmpty() && pair.input.last().second.x==65535;},"input stopped after the change");
    const int frames=pair.frames.value(1);
    wait([&]{return pair.frames.value(1)>frames+2;},"the other display froze");
    // The viewer puts it back.
    check(window->findChild<QMenu *>("resolutionMenu")->findChild<QAction *>("restoreMode"),"no way back in the menu");
    window->findChild<QMenu *>("resolutionMenu")->findChild<QAction *>("restoreMode")->trigger();
    wait([&]{return pair.sizes.value(0)==QSize(800,450) && modes->now(0)==mode(800,450) && ModeRecord::entries().isEmpty();},
         "the viewer could not restore it");
    // Matching the window asks for the largest offered mode that fits it.
    window->showNormal();window->resize(700,420);
    pause(100);
    window->findChild<QMenu *>("resolutionMenu")->findChild<QAction *>("matchWindow")->trigger();
    wait([&]{return pair.asked.size()==4;},"matching the window asked nothing");
    pair.host.answerRequest(true);
    wait([&]{return modes->calls.size()==3 && modes->now(0)==mode(640,360);},"the matched mode was not applied");
    // The host puts it back.
    pair.host.restoreDisplayModes();
    wait([&]{return modes->now(0)==mode(800,450) && pair.sizes.value(0)==QSize(800,450) && ModeRecord::entries().isEmpty();},
         "the host could not restore it");
    // A display without modes, one that is not offered, and a failure.
    from=pair.warnings.size();
    pair.viewer.requestDisplayMode(1,mode(640,360));
    wait([&]{return pair.heard(from,"does not offer");},"a display without modes was changed");
    from=pair.warnings.size();
    pair.viewer.requestDisplayMode(0,mode(1600,900));
    wait([&]{return pair.heard(from,"does not offer") && pair.asked.size()==4;},"an unknown mode was asked for");
    modes->failing=true;
    pair.viewer.requestDisplayMode(0,mode(1024,576,30));
    wait([&]{return pair.asked.size()==5;},"the failing question did not come");
    from=pair.warnings.size();
    pair.host.answerRequest(true);
    wait([&]{return pair.heard(from,"could not change");},"a failure was not reported");
    check(ModeRecord::entries().isEmpty() && modes->now(0)==mode(800,450),"a failed change left a record");
    modes->failing=false;
    // Revoking control takes this away and puts the display back.
    pause(3100);
    pair.viewer.requestDisplayMode(0,mode(1280,720,60,true));
    wait([&]{return pair.asked.size()==6;},"the last question did not come");
    pair.host.answerRequest(true);
    wait([&]{return pair.sizes.value(0)==QSize(1280,720);},"the HiDPI mode was not applied");
    pair.host.revokeControl();
    wait([&]{return modes->now(0)==mode(800,450) && pair.sizes.value(0)==QSize(800,450) && !(pair.abilities&DisplayModes);},
         "revocation kept the mode");
    wait([&]{return !window->findChild<QMenu *>("resolutionMenu");},"the menu outlived the revocation");
    pair.viewer.requestDisplayMode(0,mode(640,360));
    pause(300);
    check(pair.asked.size()==6 && !pair.ended,"a request after revocation was asked");
    qInfo()<<"Display modes: refused, unanswered, applied with the stream following, restored by both sides and revoked passed"<<(quic?"over QUIC":"");
}
// The session ends while a display shows another mode, and a device allowed in advance.
void modesAtEnd(bool quic) {
    for (const bool viewerEnds:{false,true}) {
        auto modes=fakeModes();
        Pair pair;
        pair.host.enableDisplayModes(modes,true);
        pair.connectAll(quic,{},modes);
        check(until(10000,[&]{return pair.listed.size()==5;}),"no list");
        pair.viewer.requestDisplayMode(0,mode(1024,576));
        check(until(10000,[&]{return pair.sizes.value(0)==QSize(1024,576);}),"a device allowed in advance was asked");
        check(pair.asked.isEmpty(),"the person here was asked anyway");
        if (viewerEnds) pair.viewer.stop();
        else pair.host.stop();
        check(until(5000,[&]{return modes->now(0)==mode(800,450) && ModeRecord::entries().isEmpty();}),"the end kept the mode");
    }
    // An earlier viewer is never offered modes.
    auto modes=fakeModes();
    Pair old;
    old.viewer.limitAbilities(~quint32(DisplayModes|PowerControl|ResumeVisit));
    old.host.enableDisplayModes(modes,true);
    old.connectAll(quic,{},modes);
    pause(500);
    check(old.listed.isEmpty() && !old.ended,"an earlier viewer got a list");
    qInfo()<<"Modes come back when either side ends, and earlier viewers see nothing passed"<<(quic?"over QUIC":"");
}
void power(bool quic) {
    auto fake=std::make_shared<FakePower>();
    {
        Pair pair;
        pair.host.limitQuestions(400);
        pair.host.enablePower(fake,false);
        pair.connectAll(quic);
        check(until(10000,[&]{return pair.offered==(Restart|ShutDown);}),"power was not offered");
        std::unique_ptr<QMenu> menu(menuOf(pair,"powerMenu"));
        check(menu && menu->findChild<QAction *>("power1") && menu->findChild<QAction *>("power2") &&
              !menu->findChild<QAction *>("power4"),"the power menu is wrong");
        // The viewer confirms first.
        menu->findChild<QAction *>("power1")->trigger();
        auto *box=pair.session.windows().first()->findChild<QMessageBox *>("confirmPower");
        check(box,"the viewer was not asked first");
        box->button(QMessageBox::Yes)->click();
        check(until(5000,[&]{return pair.asked.size()==1;}),"the host was not asked");
        auto from=pair.warnings.size();
        pair.host.answerRequest(false);
        check(until(5000,[&]{return pair.heard(from,"The host did not allow it.");}) && fake->acted.isEmpty(),"no was not respected");
        pause(3100);
        from=pair.warnings.size();
        pair.viewer.requestPower(Restart);
        check(until(5000,[&]{return pair.asked.size()==2;}) && until(5000,[&]{return pair.heard(from,"The host did not allow it.");}),
              "nobody answering was not a no");
        // It cannot start. Two refusals in a row: the wait doubled.
        pause(6400);
        fake->error="Not now.";
        pair.viewer.requestPower(ShutDown);
        check(until(5000,[&]{return pair.asked.size()==3;}),"the shutdown question did not come");
        from=pair.warnings.size();
        pair.host.answerRequest(true);
        check(until(5000,[&]{return pair.heard(from,"could not shut down");}) && fake->acted==QList<int>{ShutDown},
              "a failure was not reported");
        check(!pair.ended && !pair.going,"a failed shutdown ended the session");
        fake->error.clear();
        // Safe mode is not offered here, and an unknown action ends nothing.
        pair.viewer.requestPower(SafeMode);
        pause(300);
        check(pair.asked.size()==3 && fake->acted.size()==1,"safe mode was asked for without an offer");
        // Yes: the viewer hears that the host restarts and may come back.
        pause(3100);
        pair.viewer.requestPower(Restart);
        check(until(5000,[&]{return pair.asked.size()==4;}),"the restart question did not come");
        pair.host.answerRequest(true);
        check(until(8000,[&]{return pair.ended && pair.hostEnded;}),"the session did not end for the restart");
        if (fake->acted.last()!=Restart || pair.going!=Restart || pair.why!="The host is restarting.")
            qWarning()<<fake->acted<<pair.going<<pair.why<<pair.hostWhy<<int(pair.host.parting());
        check(fake->acted.last()==Restart && pair.going==Restart && pair.why=="The host is restarting." &&
              pair.hostWhy.contains("restarts") && pair.host.parting()==Link::Parting::Here,"the restart was not told");
        check(quic ? pair.viewer.parting()==Link::Parting::Returning : true,"the viewer does not expect the host back");
        check(!pair.viewer.resumption().valid(),"a restart left a way to resume");
    }
    {
        // Allowed in advance: nobody is asked. A shutdown does not come back.
        fake->acted.clear();fake->offered=Restart|ShutDown|SafeMode;
        Pair pair;
        pair.host.enablePower(fake,true);
        pair.connectAll(quic);
        check(until(10000,[&]{return pair.offered==7;}),"safe mode was not offered");
        std::unique_ptr<QMenu> menu(menuOf(pair,"powerMenu"));
        check(menu && menu->findChild<QAction *>("power4"),"safe mode is not in the menu");
        pair.viewer.requestPower(ShutDown);
        check(until(8000,[&]{return pair.ended;}) && pair.asked.isEmpty() && fake->acted==QList<int>{ShutDown},"the shutdown was asked");
        check(pair.why=="The host is shutting down." && pair.viewer.parting()!=Link::Parting::Returning,"a shutdown said it comes back");
    }
    {
        Pair old;
        old.viewer.limitAbilities(~quint32(PowerControl));
        old.host.enablePower(fake,true);
        old.connectAll(quic);
        pause(500);
        fake->acted.clear();
        old.viewer.requestPower(Restart);
        pause(300);
        check(old.offered<0 && fake->acted.isEmpty() && !old.ended,"an earlier viewer could restart");
    }
    qInfo()<<"Power: confirmed here, refused, unanswered, failed, restarted, shut down, allowed in advance and old viewers passed"<<(quic?"over QUIC":"");
}

// Speaks the protocol itself, to send what a current version never would.
struct Raw {
    QSslSocket *socket=nullptr;
    QByteArray buffer;
    QList<std::pair<int,QByteArray>> got;
    void attach(QSslSocket *s) {
        socket=s;
        QObject::connect(s,&QSslSocket::readyRead,s,[this]{
            buffer+=socket->readAll();
            while (buffer.size()>=6) {
                const auto size=qFromBigEndian<quint32>(buffer.constData()+2);
                if (buffer.size()<6+qsizetype(size)) break;
                got.append({quint8(buffer[0]),buffer.mid(6,size)});
                buffer.remove(0,6+size);
            }
        });
    }
    void send(int kind,int id,const QByteArray &body) {
        QByteArray head(2,0);head[0]=char(kind);head[1]=char(id);
        char size[4];qToBigEndian(quint32(body.size()),size);
        socket->write(head+QByteArray(size,4)+body);
    }
    bool has(int kind,int op=-1) const {
        return std::any_of(got.begin(),got.end(),[&](const auto &m){return m.first==kind && (op<0 || (!m.second.isEmpty() && quint8(m.second[0])==op));});
    }
};
constexpr int machine=31,video=3,able=25,ping=6,hello=1,waitingKind=10,offerKind=2,collaboration=17,profileKind=30,pointerKind=8;
QByteArray abilityPing(quint32 bits) {QByteArray b("FXA3");char v[4];qToBigEndian(bits,v);return b+QByteArray(v,4);}
// A network card, as computers tell of them to be woken later. See wake.h.
const QByteArray card=QByteArray::fromHex("001122334455c0a8011418");
// A raw viewer sends each of these to a real host. Malformed ones end the session.
void hostileViewer() {
    const QList<std::pair<QByteArray,bool>> cases{
        {QByteArray(1,char(W::AskMode))+char(0)+W::mode(mode(640,360)).left(6),true},
        {QByteArray(1,char(W::AskMode))+char(31)+W::mode(mode(640,360)),true},
        {QByteArray(1,char(W::AskMode))+char(0)+W::mode(mode(10,10)),true},
        {QByteArray(1,char(W::RestoreMode))+char(0)+char(0),true},
        {QByteArray(1,char(W::AskPower))+char(3),true},
        {QByteArray(1,char(W::AskPower))+char(0),true},
        {QByteArray(1,char(W::ResumeKey))+QByteArray(31,'k'),true},
        {QByteArray(1,char(W::Proof))+QByteArray(32,'p'),true},
        {QByteArray(1,char(99)),true},
        {QByteArray(),true},
        {QByteArray(1,char(W::AskMode))+QByteArray(128,'x'),true},
        // Well formed, but about a display that is not shared: ignored.
        {QByteArray(1,char(W::AskMode))+char(5)+W::mode(mode(640,360)),false},
        {QByteArray(1,char(W::RestoreMode))+char(4),false},
        // Which computer is there: a question gets an answer. Half of one, or an answer that is too long, is none.
        {QByteArray(1,char(W::ViewerComputer))+QByteArray(16,'q'),false},
        {QByteArray(1,char(W::ViewerComputer))+QByteArray(32,'a'),false},
        {QByteArray(1,char(W::ViewerComputer))+QByteArray(15,'q'),true},
        {QByteArray(1,char(W::ViewerComputer))+QByteArray(33,'q'),true},
        {QByteArray(1,char(W::ViewerComputer)),true},
        {QByteArray(1,char(W::Computer))+QByteArray(16,'q'),true},
        {QByteArray(1,char(W::FollowPointer))+char(1),false},
        {QByteArray(1,char(W::FollowPointer))+char(3),true},
        {QByteArray(1,char(W::FollowPointer)),true},
        // The keyboard and mouse here: on or off, and ignored without permission.
        {QByteArray(1,char(W::AskInputBlock))+char(1),false},
        {QByteArray(1,char(W::AskInputBlock))+char(2),true},
        {QByteArray(1,char(W::AskInputBlock)),true},
        {QByteArray(1,char(W::AskInputBlock))+QByteArray(2,char(0)),true},
        // Who is signed in, and whose screen to see: ignored without permission.
        {QByteArray(1,char(W::AskSession)),false},
        {QByteArray(1,char(W::AskSession))+QByteArray("\0\0\0\2",4),false},
        {QByteArray(1,char(W::AskSession))+QByteArray(4,'\0'),true},
        {QByteArray(1,char(W::AskSession))+QByteArray(3,'\1'),true},
        {QByteArray(1,char(W::AskSession))+QByteArray(5,'\1'),true},
        {QByteArray(1,char(W::Sessions))+QByteArray("\0\0\1",3),true},
        // Another computer to wake: whole network cards, and ignored without permission.
        {QByteArray(1,char(W::WakeOther))+card,false},
        {QByteArray(1,char(W::WakeOther))+card.chopped(1),true},
        {QByteArray(1,char(W::WakeOther))+card.repeated(5),true},
        {QByteArray(1,char(W::WakeOther)),true},
        // Switching sides: an offer, and an invitation in whole parts. Nobody said yes, so it leads nowhere.
        {QByteArray(1,char(W::AskSides))+char(1)+char(1),false},
        {QByteArray(1,char(W::AskSides))+char(1)+char(2),true},
        {QByteArray(1,char(W::AskSides))+char(1),true},
        {QByteArray(1,char(W::AskSides))+char(2)+char(0)+char(1)+"flux://x",false},
        {QByteArray(1,char(W::AskSides))+char(2)+char(1)+char(1)+"flux://x",true},
        {QByteArray(1,char(W::AskSides))+char(2)+char(0)+char(2)+"flux://x",true},
        {QByteArray(1,char(W::AskSides))+char(2)+char(0)+char(9)+QByteArray(120,'x'),true},
        {QByteArray(1,char(W::AskSides))+char(3)+char(0)+char(1)+"x",true},
        // Another device of the same person: a whole key and a short name, and ignored without permission.
        {QByteArray(1,char(W::BringDevice))+QByteArray(32,'k')+"Phone",false},
        {QByteArray(1,char(W::BringDevice))+QByteArray(32,'k'),true},
        {QByteArray(1,char(W::BringDevice))+QByteArray(97,'k'),true},
        {QByteArray(1,char(W::BringDevice))+QByteArray(32,'k')+"\xff\xfe",true},
    };
    for (const auto &[body,fatal]:cases) {
        auto modes=fakeModes();
        Link host(&pattern,{},[](const flux::Display &,Input){});
        host.enableDisplayModes(modes,false);
        host.enablePower(std::make_shared<FakePower>(),false);
        QString ended;bool done=false;
        QObject::connect(&host,&Link::finished,&host,[&](QString why){done=true;ended=why;});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QString text;
        QObject::connect(&host,&Link::invitation,&host,[&](QString t){text=t;});
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;
        for (const auto &s:modes->screens) cfg.screens.append(s.display);
        host.host(cfg,QHostAddress::LocalHost,0);
        check(until(3000,[&]{return !text.isEmpty();}),"no invitation");
        const auto invite=Invite::parse(text);
        QSslSocket socket;Raw raw;raw.attach(&socket);
        socket.setPeerVerifyMode(QSslSocket::VerifyNone);
        socket.connectToHostEncrypted(invite.address.toString(),invite.port);
        check(until(5000,[&]{return socket.isEncrypted();}),"no TLS");
        raw.send(hello,2,"FX02"+invite.key+char(0));
        check(until(5000,[&]{return raw.has(offerKind);}),"no offer");
        raw.send(ping,0,abilityPing(DisplayModes|PowerControl|ResumeVisit));
        check(until(5000,[&]{return raw.has(able) && raw.has(machine,W::Modes) && raw.has(machine,W::PowerOffer);}),"nothing offered");
        raw.send(machine,0,body);
        until(1000,[&]{return done;});
        if (done!=fatal) qWarning()<<"The request was"<<body.left(48).toHex(' ');
        check(done==fatal,fatal?"a malformed request was accepted":"a harmless request ended the session");
        if (fatal) check(ended.contains("Invalid"),"a malformed request ended it for another reason");
        host.stop();
    }
    qInfo()<<"A raw viewer's malformed and oversized requests end the session, harmless ones do not";
}
// A raw host sends each of these to a real viewer.
struct Identity {QSslCertificate cert;QSslKey key;};
Identity identity() {
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(EVP_PKEY_Q_keygen(nullptr,nullptr,"EC","prime256v1"),EVP_PKEY_free);
    std::unique_ptr<X509,decltype(&X509_free)> x(X509_new(),X509_free);
    std::unique_ptr<X509_NAME,decltype(&X509_NAME_free)> name(X509_NAME_new(),X509_NAME_free);
    std::unique_ptr<BIO,decltype(&BIO_free)> c(BIO_new(BIO_s_mem()),BIO_free),k(BIO_new(BIO_s_mem()),BIO_free);
    check(key && x && name && c && k,"no OpenSSL");
    X509_set_version(x.get(),2);ASN1_INTEGER_set(X509_get_serialNumber(x.get()),1);
    X509_gmtime_adj(X509_getm_notBefore(x.get()),-300);X509_gmtime_adj(X509_getm_notAfter(x.get()),3600);
    X509_set_pubkey(x.get(),key.get());
    X509_NAME_add_entry_by_txt(name.get(),"CN",MBSTRING_ASC,reinterpret_cast<const unsigned char *>("Raw"),-1,-1,0);
    X509_set_subject_name(x.get(),name.get());X509_set_issuer_name(x.get(),name.get());
    check(X509_sign(x.get(),key.get(),EVP_sha256()) && PEM_write_bio_X509(c.get(),x.get()) &&
          PEM_write_bio_PrivateKey(k.get(),key.get(),nullptr,nullptr,0,nullptr,nullptr),"no certificate");
    auto pem=[](BIO *bio){char *data=nullptr;const auto n=BIO_get_mem_data(bio,&data);return QByteArray(data,n);};
    return {QSslCertificate(pem(c.get())),QSslKey(pem(k.get()),QSsl::Ec)};
}
void hostileHost() {
    const auto me=identity();
    const auto list=[](int part,int parts,QVector<DisplayMode> m){
        QByteArray b(1,char(W::Modes));b+=char(0);b+=char(part);b+=char(parts);
        for (const auto &x:m) b+=W::mode(x);
        return b;
    };
    QVector<DisplayMode> full;
    for (int i=0;i<18;++i) full.append(mode(640+i*16,360+i*9));
    // `asked`: the viewer never asked for profiles, asks, or asked and stopped.
    struct Case {QList<std::pair<int,QByteArray>> messages;bool fatal;int listed;Abilities bits=DisplayModes|PowerControl|ResumeVisit;int asked=0;};
    const auto shell=[](int key,const QByteArray &name={}){return QByteArray(1,char(W::OwnShell))+QByteArray(key,'k')+name;};
    const auto profile=[](int display){QByteArray b("FXCP");b+=char(display);return b+QByteArray(8,0);};
    const auto place=[](qint32 x,qint32 y){QByteArray b(8,0);qToBigEndian(x,b.data());qToBigEndian(y,b.data()+4);return b;};
    QList<std::pair<int,QByteArray>> flood;
    for (int i=0;i<1100;++i) flood.append({collaboration,profile(i%2)});
    QList<std::pair<int,QByteArray>> questions;
    for (int i=0;i<20;++i) questions.append({machine,QByteArray(1,char(W::Computer))+QByteArray(16,char(i))});
    const auto people=[](int part,int parts,const QList<int> &ids){
        QByteArray b(1,char(W::Sessions));b+=char(0);b+=char(part);b+=char(parts);
        for (const int id:ids) b+=QByteArray(3,char(0))+char(id)+char(2)+char(3)+"ben";
        return b;
    };
    QByteArray size("FXSIZE");size+=QByteArray("\x01\x00\x00\xb4",4); // 256 × 180
    QByteArray tiny("FXSIZE");tiny+=QByteArray("\x00\x0a\x00\x0a",4);
    const QList<Case> cases{
        {{{machine,list(0,2,full.mid(0,17))},{machine,list(1,2,full.mid(17))}},false,18},
        {{{machine,list(1,2,full.mid(0,1))}},true,0},
        {{{machine,list(0,0,{})}},true,0},
        {{{machine,list(0,2,full.mid(0,3))}},true,0},
        {{{machine,list(0,2,full.mid(0,17))},{machine,list(1,2,full.mid(16,1))}},true,0},
        {{{machine,QByteArray(1,char(W::ModeResult))+char(0)+char(9)}},true,0},
        {{{machine,QByteArray(1,char(W::PowerOffer))+char(8)}},true,0},
        {{{machine,QByteArray(1,char(W::PowerResult))+char(3)+char(0)}},true,0},
        {{{machine,QByteArray(1,char(W::Ticket))+QByteArray(66,'t')}},true,0},
        {{{machine,QByteArray(1,char(W::AskMode))+char(0)+W::mode(mode(640,360))}},true,0},
        {{{video,tiny}},true,0},
        // A new size only once the host has offered display modes.
        {{{video,size}},true,0,PowerControl},
        {{{video,size}},false,0},
        // Or at any time from a host that says which computer it is, as those know that.
        {{{video,size}},false,0,Introduces},
        {{{machine,QByteArray(1,char(W::Computer))+QByteArray(16,'q')}},false,0,Introduces},
        {{{machine,QByteArray(1,char(W::Computer))+QByteArray(32,'a')}},false,0,Introduces},
        {{{machine,QByteArray(1,char(W::Computer))+QByteArray(17,'q')}},true,0,Introduces},
        {{{machine,QByteArray(1,char(W::ViewerComputer))+QByteArray(16,'q')}},true,0,Introduces},
        {questions,true,0,Introduces},
        // What became of the question that a Wayland desktop asks there. A display can go meanwhile.
        {{{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\0\1",2)},{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\0\2",2)}},false,0,Introduces},
        {{{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\3\1",2)}},false,0,Introduces},
        {{{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\0\1",2)}},true},
        {{{machine,QByteArray(1,char(W::DesktopAsks))+char(200)+char(1)}},true,0,Introduces},
        {{{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\0\0",2)}},true,0,Introduces},
        {{{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\0\6",2)}},true,0,Introduces},
        {{{machine,QByteArray(1,char(W::DesktopAsks))+QByteArray("\0",1)}},true,0,Introduces},
        {{{machine,QByteArray(1,char(W::Reached))+char(1)},{machine,QByteArray(1,char(W::Reached))+char(2)}},false,0,OutOfReach},
        {{{machine,QByteArray(1,char(W::Reached))+char(0)}},true,0,OutOfReach},
        {{{machine,QByteArray(1,char(W::Reached))+char(3)}},true,0,OutOfReach},
        {{{machine,QByteArray(1,char(W::Reached))}},true,0,OutOfReach},
        {{{machine,QByteArray(1,char(W::PointerOn))+char(1)+char(0)}},false,0,PointerPlace},
        {{{machine,QByteArray(1,char(W::PointerOn))+char(200)+char(0)}},true,0,PointerPlace},
        {{{machine,QByteArray(1,char(W::PointerOn))+char(1)}},true,0,PointerPlace},
        {{{machine,QByteArray(1,char(W::InputBlocked))+char(1)+char(0)}},false,0,InputBlock},
        {{{machine,QByteArray(1,char(W::InputBlocked))+char(2)+char(0)}},true,0,InputBlock},
        {{{machine,QByteArray(1,char(W::InputBlocked))+char(0)+char(4)}},true,0,InputBlock},
        {{{machine,QByteArray(1,char(W::InputBlocked))+char(0)}},true,0,InputBlock},
        // Who is signed in there: only from a host that offers it, one part after the other, and every number once.
        {{{machine,people(0,1,{2,3})}},false,0,OtherSessions},
        {{{machine,people(0,1,{2,3})}},true},
        {{{machine,people(0,2,{2,3})},{machine,people(1,2,{4})}},false,0,OtherSessions},
        {{{machine,people(1,2,{4})}},true,0,OtherSessions},
        {{{machine,people(0,3,{2,3})},{machine,people(2,3,{4})}},true,0,OtherSessions},
        {{{machine,people(0,2,{2,3})},{machine,people(1,2,{3})}},true,0,OtherSessions},
        {{{machine,people(0,1,{2,2})}},true,0,OtherSessions},
        {{{machine,people(0,1,{0})}},true,0,OtherSessions},
        {{{machine,people(0,1,{2}).chopped(1)}},true,0,OtherSessions},
        {{{machine,QByteArray(1,char(W::Sessions))+QByteArray("\1\0",2)}},false,0,OtherSessions},
        {{{machine,QByteArray(1,char(W::Sessions))+QByteArray("\1\6",2)}},true,0,OtherSessions},
        {{{machine,QByteArray(1,char(W::Sessions))+QByteArray("\2\0",2)}},true,0,OtherSessions},
        {{{machine,QByteArray(1,char(W::AskSession))}},true,0,OtherSessions},
        {{{machine,QByteArray(1,char(W::Sides))+char(4)}},false,0,SideSwitch},
        {{{machine,QByteArray(1,char(W::Sides))+char(4)}},true},
        {{{machine,QByteArray(1,char(W::Sides))+char(5)}},true,0,SideSwitch},
        {{{machine,QByteArray(1,char(W::Sides))}},true,0,SideSwitch},
        {{{machine,QByteArray(1,char(W::MayBring))+char(1)}},false,0,Brings},
        {{{machine,QByteArray(1,char(W::MayBring))+char(1)}},true},
        {{{machine,QByteArray(1,char(W::MayBring))+char(2)}},true,0,Brings},
        {{{machine,QByteArray(1,char(W::MayBring))}},true,0,Brings},
        {{{machine,QByteArray(1,char(W::Brought))+QByteArray(32,'k')+char(1)}},false,0,Brings},
        {{{machine,QByteArray(1,char(W::Brought))+QByteArray(32,'k')}},true,0,Brings},
        {{{machine,QByteArray(1,char(W::Brought))+QByteArray(32,'k')+char(3)}},true,0,Brings},
        {{{machine,QByteArray(1,char(W::Cards))+card}},false,0,Wakes},
        {{{machine,QByteArray(1,char(W::Cards))+card}},true},
        {{{machine,QByteArray(1,char(W::Cards))+card.chopped(1)}},true,0,Wakes},
        {{{machine,QByteArray(1,char(W::Cards))}},true,0,Wakes},
        {{{machine,QByteArray(1,char(W::Cards))+card.repeated(5)}},true,0,Wakes},
        {{{machine,list(0,1,full.mid(0,1))},{video,size}},false,1},
        // A pointer in the picture, in none, or after a change of its size. Far outside of everything it is damaged.
        {{{pointerKind,place(-1,-1)},{pointerKind,place(319,179)},{pointerKind,place(8191,8191)}},false},
        {{{pointerKind,place(0x7fffffff,5)}},true},
        {{{pointerKind,place(5,-0x7fffffff)}},true},
        // Display profiles only after the viewer asked, and not without end.
        {{{collaboration,profile(0)}},true,0,ColorProfiles},
        {{{collaboration,profile(0)}},false,0,ColorProfiles,1},
        {{{collaboration,profile(0)}},false,0,ColorProfiles,2},
        {flood,true,0,ColorProfiles,1},
        // A terminal, files and ports: a whole key, a short name, or nothing.
        {{{machine,shell(32,"anna")},{machine,shell(32,QByteArray(64,'n'))},{machine,shell(0)}},false,0,OwnShell},
        {{{machine,shell(31)}},true,0,OwnShell},
        {{{machine,shell(32,QByteArray(65,'n'))}},true,0,OwnShell},
        {{{machine,shell(32,"an\nna")}},true,0,OwnShell},
    };
    for (const auto &item:cases) {
        struct Server final : QTcpServer {
            qintptr fd=-1;
            void incomingConnection(qintptr handle) override {fd=handle;}
        } server;
        check(server.listen(QHostAddress::LocalHost,0),"no raw host");
        Link viewer;
        QString why;bool done=false,started=false;
        int listed=0;
        QObject::connect(&viewer,&Link::finished,&viewer,[&](QString text){done=true;why=text;});
        QObject::connect(&viewer,&Link::started,&viewer,[&]{started=true;});
        QObject::connect(&viewer,&Link::displayModes,&viewer,[&](int,QVector<DisplayMode> m){listed=int(m.size());});
        const auto pin=me.cert.digest(QCryptographicHash::Sha256).left(16);
        const QByteArray secret(16,'q');
        viewer.join(QString("flux://127.0.0.1:%1/%2").arg(server.serverPort())
                    .arg(QString::fromLatin1((pin+secret).toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals))));
        check(until(5000,[&]{return server.fd>=0;}),"the viewer did not come");
        QSslSocket socket;Raw raw;raw.attach(&socket);
        socket.setSocketDescriptor(server.fd);
        socket.setLocalCertificate(me.cert);socket.setPrivateKey(me.key);
        socket.startServerEncryption();
        check(until(5000,[&]{return raw.has(hello);}),"no hello");
        raw.send(waitingKind,0,{});
        QByteArray offer;offer+=char(1);offer+=char(4);offer+=char(int(Mode::Weave));offer+=char(30);
        offer+=QByteArray("\x01\x40\x00\xb4",4); // 320 × 180
        raw.send(offerKind,0,offer);
        check(until(5000,[&]{return started;}),"the viewer did not start");
        QByteArray bits(8,0);qToBigEndian(quint32(item.bits),bits.data());qToBigEndian(quint32(item.bits>>32),bits.data()+4);
        raw.send(able,0,bits);
        const auto asks=[&]{return std::count_if(raw.got.begin(),raw.got.end(),[](const auto &m){return m.first==profileKind;});};
        if (item.asked) {viewer.setColorMatching(true);check(until(5000,[&]{return asks()==1;}),"the viewer did not ask");}
        if (item.asked==2) {viewer.setColorMatching(false);check(until(5000,[&]{return asks()==2;}),"the viewer did not stop");}
        for (const auto &[kind,body]:item.messages) raw.send(kind,0,body);
        until(1000,[&]{return done;});
        check(done==item.fatal,item.fatal?"a viewer accepted a malformed message":"a viewer refused a valid message");
        if (!item.fatal) check(listed==item.listed,"a list in parts was assembled wrongly");
        viewer.stop();
    }
    qInfo()<<"A raw host's malformed lists, answers, tickets and size changes end the session, valid ones do not";
}

// A viewer that only views can ask too. The host takes that back, and a
// question that waits goes with it. Control stays where only requests end.
void withdraw() {
    for (const bool viewOnly:{true,false}) {
        auto modes=fakeModes();
        Pair pair;
        pair.viewOnly=viewOnly;
        pair.host.enableDisplayModes(modes,false);
        int settled=0;
        QObject::connect(&pair.host,&Link::requestSettled,&pair.session,[&]{++settled;});
        pair.connectAll(false,{},modes);
        check(until(6000,[&]{return pair.listed.size()==5;}),"no list");
        pair.viewer.requestDisplayMode(0,mode(1024,576));
        check(until(5000,[&]{return pair.asked.size()==1;}),"the host was not asked");
        const auto from=pair.warnings.size();
        if (viewOnly) pair.host.revokeControl();
        else pair.host.withdrawRequests();
        check(until(5000,[&]{return settled==1 && pair.heard(from,"did not allow") && !(pair.abilities&DisplayModes);}),
              "the host could not take the question back");
        pause(3200);
        pair.viewer.requestDisplayMode(0,mode(640,360));
        pause(400);
        check(pair.asked.size()==1 && modes->calls.isEmpty() && !pair.ended,"asked again after it was taken back");
        if (viewOnly) continue;
        pair.viewer.input(0,{Action::Move,9,9});
        check(until(3000,[&]{return !pair.input.isEmpty() && pair.input.last().second.x==9;}),"control ended with the requests");
    }
    qInfo()<<"The host takes requests back from a viewer that only views, and from one that keeps control";
}
// A saved device that may control hears of the terminal, files and ports the
// host offers it, and that this is over, while the visit goes on.
void ownShell() {
    const QByteArray key(32,'k');
    for (const bool viewOnly:{false,true}) {
        Pair pair;
        pair.viewOnly=viewOnly;
        QList<QByteArray> keys;QString account;
        QObject::connect(&pair.viewer,&Link::ownShellOffered,&pair.session,[&](QByteArray k,QString name,int){keys.append(k);account=name;});
        pair.connectAll(false);
        check(!(pair.abilities&OwnShell),"offered by itself");
        pair.host.offerOwnShell(key,"anna");
        if (viewOnly) {
            pause(500);
            check(keys.isEmpty() && !(pair.abilities&OwnShell),"offered to a viewer that only views");
            continue;
        }
        check(until(5000,[&]{return keys==QList<QByteArray>{key} && account=="anna" && (pair.abilities&OwnShell);}),"no offer");
        pair.host.offerOwnShell(key,"anna");
        pair.host.offerOwnShell({},"anna");
        check(until(5000,[&]{return keys==QList<QByteArray>{key,{}} && !(pair.abilities&OwnShell);}),"it was not taken back, or told twice");
        pair.host.offerOwnShell(key,"anna");
        check(until(5000,[&]{return keys.size()==3 && keys.last()==key;}),"not offered again");
        check(!pair.ended,"the visit ended with it");
    }
    qInfo()<<"A terminal, files and ports are offered to those who may control, and taken back";
}
// A raw viewer states its abilities again and again and reads nothing. Only
// news gets an answer, so what waits for it at the host stays small, and news
// without end ends the session.
void abilityFlood() {
    auto modes=fakeModes();
    Link host(&pattern,{},[](const flux::Display &,Input){});
    host.enableDisplayModes(modes,false);
    host.enablePower(std::make_shared<FakePower>(),false);
    QString ended,text;bool done=false;
    QObject::connect(&host,&Link::finished,&host,[&](QString why){done=true;ended=why;});
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&host,[&](QString t){text=t;});
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;
    for (const auto &s:modes->screens) cfg.screens.append(s.display);
    host.host(cfg,QHostAddress::LocalHost,0);
    check(until(3000,[&]{return !text.isEmpty();}),"no invitation");
    const auto invite=Invite::parse(text);
    QSslSocket socket;Raw raw;raw.attach(&socket);
    socket.setPeerVerifyMode(QSslSocket::VerifyNone);
    socket.connectToHostEncrypted(invite.address.toString(),invite.port);
    check(until(5000,[&]{return socket.isEncrypted();}),"no TLS");
    raw.send(hello,2,"FX02"+invite.key+char(0));
    check(until(5000,[&]{return raw.has(offerKind);}),"no offer");
    const quint32 bits=DisplayModes|PowerControl;
    raw.send(ping,0,abilityPing(bits));
    check(until(5000,[&]{return raw.has(able) && raw.has(machine,W::PowerOffer);}),"nothing offered");
    // From here on it reads nothing.
    QObject::disconnect(&socket,&QSslSocket::readyRead,nullptr,nullptr);
    socket.setReadBufferSize(4096);
    // The host lets its connection go once the session ends.
    QPointer<QSslSocket> tls=host.findChild<QSslSocket *>();
    check(tls,"no host connection");
    qint64 most=0;
    const auto measure=[&]{
        QCoreApplication::processEvents();
        if (tls) most=qMax(most,tls->bytesToWrite()+tls->encryptedBytesToWrite());
    };
    const auto frame=[](quint32 value){QByteArray m("\x06\x00\x00\x00\x00\x08",6);return m+abilityPing(value);};
    QByteArray same;
    for (int i=0;i<1000;++i) same+=frame(bits);
    for (int n=0;n<200 && !done;++n) {socket.write(same);measure();}
    for (int i=0;i<100;++i) {measure();QThread::msleep(10);}
    check(!done && tls && tls->state()==QAbstractSocket::ConnectedState,"repeated abilities ended the session");
    if (most>=65536) qWarning()<<"queued at the host"<<most;
    check(most<65536,"the host answered abilities that did not change");
    // Abilities that change each time.
    for (int i=0;i<60 && !done;++i) {socket.write(frame(i%2?bits:quint32(DisplayModes)));measure();}
    check(until(5000,[&]{measure();return done;}) && ended.contains("Invalid"),"endless changes were answered");
    check(most<65536,"changes filled the host's queue");
    qInfo()<<"Abilities stated 200000 times by a viewer that reads nothing left at most"<<most<<"bytes waiting at the host";
}
// A lost visit comes back once with its secret, and never after an end.
void resume() {
    struct Visit {
        Pair pair;
        void open(int seconds,Config cfg={}) {
            pair.host.allowResume(seconds);
            pair.connectAll(true,cfg);
            if (seconds) check(until(10000,[&]{return pair.abilities&ResumeVisit;}),"coming back was not agreed");
            else check(until(10000,[&]{return pair.abilities&FreePointer;}) && !(pair.abilities&ResumeVisit),"coming back was offered");
            pause(400); // The key and the secret cross once.
        }
    };
    auto drop=[](Pair &pair){
        pair.viewer.leave(); // Lost, as far as both sides can tell.
        check(until(8000,[&]{return pair.hostEnded;}),"the host did not notice");
    };
    auto back=[](const Resume &host,const Resume &viewer,bool expected){
        Link h(&pattern,{},[](const flux::Display &,Input){}),v;
        bool asked=false,resumed=false,hostDone=false,started=false;
        int frames=0;
        QObject::connect(&h,&Link::pending,&h,[&]{asked=true;});
        QObject::connect(&h,&Link::returning,&h,[&]{asked=true;});
        QObject::connect(&h,&Link::resumed,&h,[&]{resumed=true;});
        QObject::connect(&h,&Link::finished,&h,[&]{hostDone=true;});
        QObject::connect(&v,&Link::started,&v,[&]{started=true;});
        QObject::connect(&v,&Link::frame,&v,[&](int,Picture){++frames;});
        h.awaitResume(host);
        v.resume(viewer);
        const bool ok=until(expected?15000:6000,[&]{return frames>0 || hostDone;});
        check(!asked,"coming back asked the person here");
        if (expected) check(ok && frames>0 && resumed && started,"the visit did not come back");
        else check(!started && frames==0 && !resumed && until(20000,[&]{return hostDone;}),"a visit came back without the right secret");
        std::pair<Resume,Resume> next;
        if (expected) {
            pause(600);
            v.leave();
            check(until(8000,[&]{return hostDone;}),"the second loss went unnoticed");
            next={h.resumption(),v.resumption()};
        }
        v.stop();h.stop();
        return next;
    };
    Resume hostTicket,viewerTicket;
    {
        Visit visit;visit.open(120);
        drop(visit.pair);
        hostTicket=visit.pair.host.resumption();viewerTicket=visit.pair.viewer.resumption();
        check(hostTicket.valid() && viewerTicket.valid() && hostTicket.secret==viewerTicket.secret && hostTicket.seconds==120 &&
              !viewerTicket.routes.isEmpty() && hostTicket.cfg.screens.size()==1,"no way back after a lost connection");
    }
    // A wrong secret, then the right one. The first try used the listener up.
    auto wrong=viewerTicket;wrong.secret=QByteArray(32,'w');
    back(hostTicket,wrong,false);
    const auto [hostNext,viewerNext]=back(hostTicket,viewerTicket,true);
    check(hostNext.valid() && viewerNext.valid() && hostNext.secret!=hostTicket.secret,"no new secret after coming back");
    // Replay of the used secret on the next way back.
    auto replay=viewerNext;replay.secret=viewerTicket.secret;
    back(hostNext,replay,false);
    // Expired.
    auto late=hostNext;late.until=micros()-1;
    {
        Link h;bool done=false;QString why;
        QObject::connect(&h,&Link::finished,&h,[&](QString text){done=true;why=text;});
        h.awaitResume(late);
        check(done && why.contains("no longer"),"an expired way back was opened");
    }
    auto soon=hostNext;soon.until=micros()+1500000;
    {
        Link h(&pattern,{},[](const flux::Display &,Input){});bool done=false;
        QObject::connect(&h,&Link::finished,&h,[&]{done=true;});
        h.awaitResume(soon);
        check(until(5000,[&]{return done;}),"the way back stayed open after its time");
    }
    // Recording that ended in the visit stays ended when it continues, also as the viewer sees it.
    {
        Visit visit;
        Config cfg;cfg.options.tools=Chat|Recording;
        visit.open(120,cfg);
        SessionRecorder *viewing=nullptr;
        for (auto *w:QApplication::topLevelWidgets()) if (auto *t=qobject_cast<Collaboration *>(w);t && t->recordings()) viewing=t->recordings();
        check(viewing && until(5000,[&]{return viewing->allowed();}),"the viewer may not record");
        visit.pair.host.withdrawRecording();
        check(until(5000,[&]{return !viewing->allowed();}) && !visit.pair.ended,"recording did not end, or everything did");
        drop(visit.pair);
        const auto h=visit.pair.host.resumption(),v=visit.pair.viewer.resumption();
        check(h.valid() && h.cfg.options.tools==Chat,"the visit continues with recording");
        back(h,v,true);
    }
    // Ended on either side, or permission taken back: no way back.
    for (int how=0;how<4;++how) {
        Visit visit;visit.open(120);
        auto &pair=visit.pair;
        if (how==0) pair.host.stop();
        else if (how==1) pair.viewer.stop();
        else {
            if (how==2) pair.host.revokeControl();
            else pair.host.revokeMicrophones();
            pause(400);
            pair.viewer.leave();
        }
        check(until(8000,[&]{return pair.hostEnded && pair.ended;}),"the visit did not end");
        check(!pair.host.resumption().valid() && !pair.viewer.resumption().valid(),"an ended or revoked visit can come back");
    }
    // Coming back ends when the visit would have, by its time limit or by
    // the time nobody used it, and its way back ends then too.
    for (const bool idle:{false,true}) {
        Config limited;
        (idle?limited.options.idleSeconds:limited.options.durationSeconds)=8;
        Visit visit;
        qint64 liveAt=0;
        QObject::connect(&visit.pair.host,&Link::started,&visit.pair.session,[&]{liveAt=micros();});
        visit.open(120,limited);
        pause(1500);
        drop(visit.pair);
        const auto h=visit.pair.host.resumption(),v=visit.pair.viewer.resumption();
        check(liveAt && h.valid() && v.valid() && h.until<=liveAt+8100000,"the way back outlasts the visit");
        Link host(&pattern,{},[](const flux::Display &,Input){}),viewer;
        bool hostDone=false;QString why;qint64 endedAt=0;int frames=0;
        QObject::connect(&host,&Link::finished,&host,[&](QString text){hostDone=true;why=text;endedAt=micros();});
        QObject::connect(&viewer,&Link::frame,&viewer,[&](int,Picture){++frames;});
        host.awaitResume(h);
        viewer.resume(v);
        check(until(15000,[&]{return frames>0 || hostDone;}) && frames>0,"the visit did not come back");
        check(until(15000,[&]{return hostDone;}),"the visit did not end");
        if (endedAt>liveAt+9600000) qWarning()<<"ended"<<(endedAt-liveAt)/1000<<"ms after it began:"<<why;
        check(why.contains(idle?"inactivity":"duration") && endedAt<=liveAt+9600000,"coming back extended the visit");
        check(!host.resumption().valid(),"a visit that ended by its limit can come back");
        viewer.stop();host.stop();
    }
    {
        // Off on the host, and an earlier viewer.
        Visit off;off.open(0);
        drop(off.pair);
        check(!off.pair.host.resumption().valid() && !off.pair.viewer.resumption().valid(),"coming back was on");
        Pair old;
        old.viewer.limitAbilities(~quint32(ResumeVisit));
        old.host.allowResume(120);
        old.connectAll(true);
        pause(800);
        drop(old);
        check(!old.host.resumption().valid(),"an earlier viewer got a way back");
    }
    qInfo()<<"Coming back: once with the secret, a new one each time, not with a wrong or used one, not late, not after an end or revocation";
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("HostControlTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    const bool quic=app.arguments().contains("--quic");
    try {
        if (!quic) {wire();record();hostileViewer();hostileHost();withdraw();ownShell();abilityFlood();}
        displayModes(quic);modesAtEnd(quic);power(quic);
        if (quic) resume();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
