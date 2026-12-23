// Administrator access on a Windows host: the records FluxDesk sends its input
// helper, the session messages, and the consent flow between real connections
// with a made-up helper. Nothing here runs anything as an administrator or
// injects input into this computer.
#include "elevation.h"
#include "viewingsession.h"
#include "../packaging/screeninput.h"
#include <QAction>
#include <QApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QMenu>
#include <QRandomGenerator>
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
#include <cstring>
#include <stdexcept>
#include <vector>

using namespace flux;
namespace S=screeninput;
namespace W=ElevationWire;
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

S::Record key(uint16_t vk,uint16_t scan,uint32_t flags) {S::Record r;r.code=vk;r.scan=scan;r.flags=flags;return r;}
S::Record text(uint16_t unit,bool up) {S::Record r;r.type=S::Type::Text;r.code=unit;r.flags=up?S::keyUp:0;return r;}
S::Record mouse(uint32_t flags,int32_t x=0,int32_t y=0,int32_t data=0) {
    S::Record r;r.type=S::Type::Mouse;r.flags=flags;r.x=x;r.y=y;r.data=data;return r;
}
S::Record pen(uint32_t flags,int32_t x,int32_t y,uint16_t pressure=0,uint16_t rotation=0,int8_t tx=0,int8_t ty=0,int32_t pens=0) {
    S::Record r;r.type=S::Type::Pen;r.flags=flags;r.x=x;r.y=y;r.code=pressure;r.scan=rotation;r.tiltX=tx;r.tiltY=ty;r.data=pens;return r;
}
bool same(const S::Record &a,const S::Record &b) {
    return a.type==b.type && a.flags==b.flags && a.code==b.code && a.scan==b.scan && a.x==b.x && a.y==b.y &&
           a.data==b.data && a.tiltX==b.tiltX && a.tiltY==b.tiltY;
}
// What a single record reads back as, through its bytes.
bool readable(const S::Record &r) {
    uint8_t bytes[S::recordBytes];
    S::write(r,bytes);
    S::Record back;
    return S::read(bytes,back) && same(r,back);
}
size_t packed(std::initializer_list<S::Record> records,uint8_t *out) {
    const std::vector<S::Record> list(records);
    return S::pack(list.data(),list.size(),out);
}

// The records of the pipe between FluxDesk and its helper, and what the helper refuses.
void records() {
    const QList<S::Record> good{
        key(0x41,0x1e,0),key(0x41,0x1e,S::keyUp),key(0x27,0x4d,S::extendedKey),key(0x27,0x4d,S::extendedKey|S::keyUp),
        key(1,0,0),key(254,0xffff,0),text(0x20,false),text(0xd83d,false),text(0xde00,true),text(0xffff,true),
        mouse(S::move|S::absolute|S::virtualDesk,0,65535),mouse(S::move|S::absolute,65535,0),
        mouse(S::move,-32768,32767),mouse(S::wheel,0,0,-2400),mouse(S::wheel,0,0,2400),mouse(S::xDown,0,0,1),mouse(S::xUp,0,0,2),
        mouse(S::leftDown),mouse(S::leftUp),mouse(S::rightDown),mouse(S::rightUp),mouse(S::middleDown),mouse(S::middleUp),
        pen(S::inRange|S::penUpdate,10,20),pen(S::inRange|S::inContact|S::penDown,-5,7,1024,359,90,-90,S::barrel|S::inverted|S::eraser),
        pen(S::inRange|S::inContact|S::penUpdate,S::maxPixels,-S::maxPixels,512,0,-90,90),pen(S::inRange|S::penUp,1,1),
        pen(S::penUpdate,1,1)};
    for (const auto &r:good) check(S::valid(r) && readable(r),"a record FluxDesk sends was refused");
    // Little-endian, and the unused byte stays zero.
    uint8_t bytes[S::recordBytes];
    S::write(pen(S::inRange|S::inContact|S::penDown,-2,0x01020304,1024,359,-90,90,S::eraser),bytes);
    const uint8_t expected[S::recordBytes]{4,0xa6,90,0, 0x06,0,1,0, 0,4, 0x67,1, 0xfe,0xff,0xff,0xff, 4,3,2,1, 4,0,0,0};
    check(!memcmp(bytes,expected,sizeof(bytes)),"the bytes of a record changed");
    const QList<std::pair<S::Record,const char *>> bad{
        {key(0,0,0),"virtual key 0"},{key(255,0,0),"virtual key 255"},{key(0x41,0,4),"a key with the Unicode flag"},
        {key(0x41,0,8),"a key with the scan code flag"},{key(0x41,0,0x10),"a key with an unknown flag"},
        {text(0x1f,false),"a control character"},{text(0x7f,false),"delete"},{text(0x9f,false),"a C1 control"},
        {text(0x0d,false),"a carriage return as text"},
        {mouse(0),"a mouse record without flags"},{mouse(S::absolute,1,1),"a position without a move"},
        {mouse(S::move|S::virtualDesk,1,1),"the whole desktop without a position"},
        {mouse(S::leftDown|S::rightDown),"two buttons at once"},{mouse(S::move|S::leftDown,1,1),"a move with a click"},
        {mouse(S::wheel,0,0,2401),"a large wheel turn"},{mouse(S::wheel,1,0,120),"a wheel turn with a position"},
        {mouse(S::xDown,0,0,0),"a side button without a number"},{mouse(S::xDown,0,0,3),"a third side button"},
        {mouse(S::leftDown,0,0,1),"a click with data"},{mouse(S::move|S::absolute,65536,0),"a position past the desktop"},
        {mouse(S::move|S::absolute,-1,0),"a negative position"},{mouse(S::move,32768,0),"a long relative move"},
        {mouse(S::move,0,0,5),"a move with data"},{mouse(0x1000,0,0,120),"a horizontal wheel"},{mouse(0x2000),"a no-coalesce flag"},
        {pen(S::inRange,1,1),"a pen without a phase"},{pen(S::inRange|S::penDown|S::penUpdate,1,1),"a pen in two phases"},
        {pen(S::inRange|S::penDown,1,1),"a pen down without contact"},{pen(S::inRange|S::inContact|S::penUp,1,1),"a pen up in contact"},
        {pen(S::inContact|S::penUpdate,1,1),"contact out of range"},{pen(S::inRange|S::penUpdate,1,1,1025),"too much pressure"},
        {pen(S::inRange|S::penUpdate,1,1,0,360),"a full turn"},{pen(S::inRange|S::penUpdate,1,1,0,0,91),"a tilt past upright"},
        {pen(S::inRange|S::penUpdate,1,1,0,0,0,-91),"a tilt past flat"},{pen(S::inRange|S::penUpdate,1,1,0,0,0,0,8),"an unknown pen flag"},
        {pen(S::inRange|S::penUpdate,S::maxPixels+1,1),"a pen far away"},{pen(0x1|S::penUpdate,1,1),"a new-pointer flag"},
    };
    for (const auto &[r,why]:bad) {
        if (S::valid(r)) qWarning()<<why;
        check(!S::valid(r),"a record FluxDesk never sends was accepted");
        S::Record back;
        S::write(r,bytes);
        check(!S::read(bytes,back),"a record FluxDesk never sends was read");
    }
    // Fields a type does not use stay zero.
    auto stray=key(0x41,0,0);stray.x=1;check(!S::valid(stray),"a key with a position was accepted");
    stray=text(0x41,false);stray.scan=1;check(!S::valid(stray),"text with a scan code was accepted");
    stray=mouse(S::leftDown);stray.code=1;check(!S::valid(stray),"a click with a key was accepted");
    stray=mouse(S::leftDown);stray.tiltX=1;check(!S::valid(stray),"a click with a tilt was accepted");
    S::write(key(0x41,0,0),bytes);bytes[3]=1;
    S::Record back;
    check(!S::read(bytes,back),"a record with a stray byte was read");
    for (const int type:{0,5,255}) {S::write(key(0x41,0,0),bytes);bytes[0]=uint8_t(type);check(!S::read(bytes,back),"an unknown type was read");}
    // Messages: one to four records, or one pen reading.
    uint8_t message[S::maxMessage*2]{};
    S::Record out[S::maxRecords];
    const auto four=packed({text(0xd83d,false),text(0xd83d,true),text(0xde00,false),text(0xde00,true)},message);
    check(four==S::maxMessage && S::unpack(message,four,out)==4 && same(out[3],text(0xde00,true)),"a character in four parts was lost");
    check(!packed({},message) && !packed({key(0x41,0,0),key(0x41,0,0),key(0x41,0,0),key(0x41,0,0),key(0x41,0,0)},message) &&
          !packed({pen(S::inRange|S::penUpdate,1,1),key(0x41,0,0)},message) && !packed({key(0x41,0,0),key(0,0,0)},message),
          "a malformed message was packed");
    const auto one=packed({key(0x41,0x1e,0)},message);
    check(one==S::recordBytes && S::unpack(message,one,out)==1,"one key did not unpack");
    check(!S::unpack(message,0,out) && !S::unpack(message,one-1,out) && !S::unpack(message,one+1,out) &&
          !S::unpack(message,S::maxMessage+S::recordBytes,out),"a message of the wrong size was unpacked");
    S::write(pen(S::inRange|S::penUpdate,1,1),message+S::recordBytes);
    check(!S::unpack(message,2*S::recordBytes,out),"a pen beside a key was unpacked");
    S::write(key(0x41,0,0),message+S::recordBytes);message[S::recordBytes+8]=0;
    check(!S::unpack(message,2*S::recordBytes,out),"a message with one bad record was unpacked");
    // Random bytes, and records FluxDesk sends with a byte changed, never crash
    // it, and whatever it accepts reads back the same.
    auto *random=QRandomGenerator::global();
    int accepted=0;
    for (int i=0;i<200000;++i) {
        size_t size=0;
        if (i%2) {
            size=size_t(random->bounded(int(S::maxMessage)+2));
            for (size_t b=0;b<size;++b) message[b]=uint8_t(random->bounded(256));
        } else {
            size=S::recordBytes*size_t(1+random->bounded(2));
            for (size_t at=0;at<size;at+=S::recordBytes) S::write(good[random->bounded(int(good.size()))],message+at);
            message[random->bounded(int(size))]=uint8_t(random->bounded(256));
        }
        const auto count=S::unpack(message,size,out);
        if (!count) continue;
        ++accepted;
        uint8_t again[S::maxMessage];
        check(S::pack(out,count,again)==size && !memcmp(again,message,size),"an accepted message does not read back the same");
    }
    check(accepted>1000,"hardly any changed record was accepted, so the deeper checks did not run");
    qInfo()<<"Random and changed messages:"<<accepted<<"of 200000 well formed";
    // What the helper lets go of when it ends.
    S::Pressed pressed;
    for (const auto &r:{key(0x10,0x2a,0),key(0x27,0x4d,S::extendedKey),key(0x41,0x1e,0),key(0x41,0x1e,S::keyUp),
                        mouse(S::leftDown),mouse(S::xDown,0,0,2),pen(S::inRange|S::inContact|S::penDown,30,40,700,10,5,6)})
        pressed.note(r);
    QList<S::Record> let;
    pressed.release([&](const S::Record &r){let.append(r);});
    check(let.size()==6,"the helper lets go of the wrong number of things");
    check(same(let[0],pen(S::inRange|S::penUp,30,40,0,10,5,6)) && same(let[1],pen(S::penUpdate,30,40,0,10,5,6)),"the pen was not lifted");
    check(same(let[2],key(0x10,0x2a,S::keyUp)) && same(let[3],key(0x27,0x4d,S::keyUp|S::extendedKey)),"a held key was not let go");
    check(same(let[4],mouse(S::leftUp)) && same(let[5],mouse(S::xUp,0,0,2)),"a held button was not let go");
    for (const auto &r:let) check(S::valid(r),"a release is not a valid record");
    for (const auto &r:let) pressed.note(r);
    let.clear();
    pressed.release([&](const S::Record &r){let.append(r);});
    check(let.isEmpty(),"the helper lets go of something twice");
    qInfo()<<"Input records: every kind FluxDesk sends, exact bytes, malformed fields, sizes, random bytes and releases passed";
}

void wire() {
    check(W::ask()=="FXEI\x01" && W::end()=="FXEI\x02" && W::state(W::On)==QByteArray("FXEI\x10\x03",6),"the messages changed");
    check(W::read(W::ask())->op==W::Ask && W::read(W::end())->op==W::End,"a request does not read back");
    for (int a=W::Off;a<=W::Lost;++a) {
        const auto m=W::read(W::state(W::Answer(a)));
        check(m && m->op==W::State && m->answer==a,"an answer does not read back");
        check(a==W::Off || !W::viewerText(W::Answer(a)).isEmpty(),"an answer has no text for the viewer");
    }
    for (const auto &b:{QByteArray(),QByteArray("FXEI"),QByteArray("FXEJ\x01"),QByteArray("FXEI\x03"),QByteArray("FXEI\x01\x00",6),
                        QByteArray("FXEI\x02\x00",6),QByteArray("FXEI\x10"),QByteArray("FXEI\x10\x0c",6),QByteArray("FXEI\x10\x03\x00",7),
                        QByteArray("FXEI\x00",5),QByteArray(128,'F')})
        check(!W::read(b),"a malformed message was read");
    check(W::state(W::Lost).size()<=128,"a message is over the 128 bytes of the control lane");
    qInfo()<<"Session messages: forms, answers and malformed ones passed";
}

struct Pattern final : Capture {
    QImage image;
    int n=0;
    explicit Pattern(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> pattern(const flux::Display &d,int,Sound) {return std::make_unique<Pattern>(d);}
// Stands in for the Windows helper. It counts how many are alive.
struct Helpers {
    int started=0,live=0;
    bool refuse=false;
    std::function<void(Elevation::Event)> tell;
    struct One final : Elevation {
        Helpers &all;
        explicit One(Helpers &h):all(h) {++all.live;}
        ~One() override {--all.live;}
    };
    ElevationFactory factory() {
        return [this](std::function<void(Elevation::Event)> t)->std::unique_ptr<Elevation> {
            ++started;
            if (refuse) return {};
            tell=std::move(t);
            return std::make_unique<One>(*this);
        };
    }
};
struct Pair {
    QList<Input> input;
    Link host{&pattern,{},[this](const flux::Display &,Input e){input.append(e);}};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QList<int> hostSaid,viewerHeard;
    int asked=0,settled=0,frames=0;
    quint32 abilities=0;
    bool ended=false,hostEnded=false;
    void connectAll(bool quic,bool control=true) {
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::finished,&session,[this]{hostEnded=true;});
        QObject::connect(&host,&Link::elevationRequested,&session,[this]{++asked;});
        QObject::connect(&host,&Link::elevationSettled,&session,[this]{++settled;});
        QObject::connect(&host,&Link::elevationChanged,&session,[this](int a){hostSaid.append(a);});
        QObject::connect(&viewer,&Link::elevationChanged,&session,[this](int a){viewerHeard.append(a);});
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this]{ended=true;});
        QObject::connect(&viewer,&Link::abilitiesChanged,&session,[this](quint32 a){abilities=a;});
        QObject::connect(&viewer,&Link::frame,&session,[this]{++frames;});
        Config cfg;
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.control=control;
        cfg.screens.append({"one","One",{0,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(quic?15000:6000,[&]{return frames>0;}),"no picture");
        // Every current host states this one, also without control.
        check(until(5000,[&]{return abilities&ColorProfiles;}),"no abilities");
    }
    int heard() const {return viewerHeard.isEmpty()?-1:viewerHeard.last();}
    // The viewer's menu item, or null.
    QAction *item(QMenu &menu) {
        menu.clear();
        emit session.windows().first()->sessionsRequested(&menu);
        return menu.findChild<QAction *>("administratorAccess");
    }
    ~Pair() {viewer.stop();host.stop();}
};
void consent(bool quic) {
    const int patience=quic?12000:6000;
    auto wait=[&](Pair &pair,const std::function<bool()> &condition,const char *why){
        if (!until(patience,condition)) qWarning()<<why<<"host said"<<pair.hostSaid<<"viewer heard"<<pair.viewerHeard<<pair.asked;
        check(condition(),why);
    };
    {
        Helpers helpers;
        Pair pair;
        pair.host.limitQuestions(400);
        pair.connectAll(quic);
        QMenu menu;
        pause(300);
        check(!(pair.abilities&ElevatedInput) && !pair.item(menu),"administrator access was offered without a helper");
        pair.host.enableElevation(helpers.factory());
        wait(pair,[&]{return pair.abilities&ElevatedInput;},"administrator access was not offered");
        auto *request=pair.item(menu);
        check(request && request->isEnabled() && request->text().startsWith("Request"),"the viewer has no way to ask");
        // No. The viewer cannot click while the person here is asked.
        request->trigger();
        wait(pair,[&]{return pair.asked==1 && pair.heard()==W::Asking;},"the host was not asked");
        check(!pair.item(menu)->isEnabled() && pair.item(menu)->text().startsWith("Waiting"),"the menu does not wait");
        auto inputs=pair.input.size();
        pair.viewer.input(0,{Action::Move,5,5});
        pause(200);
        for (auto i=inputs;i<pair.input.size();++i) check(pair.input[i].action==Action::Release,"the viewer could click the question");
        pair.host.answerElevation(false);
        wait(pair,[&]{return pair.heard()==W::Declined && pair.settled==1;},"the viewer did not hear no");
        check(!helpers.started,"a refused request started the helper");
        // Too soon after a no, then nobody answers.
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.heard()==W::Busy;},"a request right after a no was asked");
        check(pair.asked==1,"the person here was asked again right away");
        pause(3100);
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==2;},"the second question did not come");
        wait(pair,[&]{return pair.heard()==W::Declined && pair.settled==2;},"nobody answering was not a no");
        check(!helpers.started,"an unanswered request started the helper");
        // Yes, and then Windows' own prompt is cancelled, or the helper fails.
        pause(3100);
        for (const auto event:{Elevation::Cancelled,Elevation::Failed}) {
            const auto asked=pair.asked;
            pair.viewer.requestElevation();
            wait(pair,[&]{return pair.asked==asked+1;},"the question did not come");
            pair.host.answerElevation(true);
            wait(pair,[&]{return pair.heard()==W::Starting && helpers.live==1;},"the helper was not started");
            helpers.tell(event);
            const auto answer=event==Elevation::Cancelled?W::Cancelled:W::Failed;
            wait(pair,[&]{return pair.heard()==answer && pair.hostSaid.last()==answer && !helpers.live;},"a failed start was not told");
        }
        // Yes, and Windows too. Input reaches the host as before.
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==5;},"the fifth question did not come");
        pair.host.answerElevation(true);
        wait(pair,[&]{return helpers.live==1;},"the helper was not started");
        helpers.tell(Elevation::Up);
        wait(pair,[&]{return pair.heard()==W::On && pair.hostSaid.last()==W::On;},"administrator access did not start");
        check(pair.item(menu)->text().startsWith("End"),"the viewer cannot end it");
        inputs=pair.input.size();
        pair.viewer.input(0,{Action::Move,7,7});
        wait(pair,[&]{return pair.input.size()>inputs && pair.input.last().action==Action::Move;},"input stopped");
    }
    {
        // Each side ends it, the helper ends by itself, and an earlier helper's word does not count.
        Helpers helpers;
        Pair pair;
        pair.host.enableElevation(helpers.factory());
        pair.connectAll(quic);
        wait(pair,[&]{return pair.abilities&ElevatedInput;},"administrator access was not offered");
        auto on=[&]{
            const auto asked=pair.asked;
            pair.viewer.requestElevation();
            wait(pair,[&]{return pair.asked==asked+1;},"the question did not come");
            pair.host.answerElevation(true);
            wait(pair,[&]{return helpers.live==1;},"the helper was not started");
            helpers.tell(Elevation::Up);
            wait(pair,[&]{return pair.heard()==W::On;},"administrator access did not start");
        };
        on();
        const auto first=helpers.tell;
        // Asked again while on: it stays on, and nobody is asked.
        const auto heard=pair.viewerHeard.size();
        pair.viewer.requestElevation();
        pause(300);
        check(pair.asked==1 && helpers.live==1 && pair.viewerHeard.size()==heard,"a viewer with access asked again");
        QMenu menu;
        pair.item(menu)->trigger();
        wait(pair,[&]{return pair.heard()==W::Released && pair.hostSaid.last()==W::Released && !helpers.live;},"the viewer could not end it");
        on();
        pair.host.endElevation();
        wait(pair,[&]{return pair.heard()==W::Ended && !helpers.live;},"the host could not end it");
        on();
        auto inputs=pair.input.size();
        helpers.tell(Elevation::Lost);
        wait(pair,[&]{return pair.heard()==W::Lost && !helpers.live;},"a helper that stopped was not told");
        check(std::any_of(pair.input.begin()+inputs,pair.input.end(),[](const Input &e){return e.action==Action::Release;}),
              "keys were not let go after the helper stopped");
        on();
        first(Elevation::Lost);
        pause(300);
        check(pair.heard()==W::On && helpers.live==1,"an earlier helper ended this one");
        // Revoking control ends it, and the viewer can no longer ask.
        pair.host.revokeControl();
        wait(pair,[&]{return pair.heard()==W::Ended && !helpers.live && !(pair.abilities&ElevatedInput);},"revocation kept it");
        check(!pair.item(menu),"the menu outlived the revocation");
        const auto asked=pair.asked;
        pair.viewer.requestElevation();
        pause(300);
        check(pair.asked==asked && !pair.ended,"a request after revocation was asked");
    }
    for (const int ending:{0,1,2}) {
        // The session ends while it is on, while Windows asks, or while the person here is asked.
        Helpers helpers;
        Pair pair;
        pair.host.enableElevation(helpers.factory());
        pair.connectAll(quic);
        wait(pair,[&]{return pair.abilities&ElevatedInput;},"administrator access was not offered");
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==1;},"the question did not come");
        if (ending<2) {
            pair.host.answerElevation(true);
            wait(pair,[&]{return helpers.live==1;},"the helper was not started");
        }
        if (!ending) {helpers.tell(Elevation::Up);wait(pair,[&]{return pair.heard()==W::On;},"it did not start");}
        if (ending==1) pair.viewer.stop(); else pair.host.stop();
        wait(pair,[&]{return pair.hostEnded && !helpers.live;},"the session ended but the helper did not");
        check(ending<2 || pair.settled==1,"the question outlived the session");
    }
    for (const int when:{0,1,2}) {
        // A browser guest's input would go through the same helper. Its control ends access at once, whether it is on,
        // Windows asks or the person here is asked, and access is refused while it lasts.
        Helpers helpers;
        Pair pair;
        pair.host.enableElevation(helpers.factory());
        pair.connectAll(quic);
        wait(pair,[&]{return pair.abilities&ElevatedInput;},"administrator access was not offered");
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==1;},"the question did not come");
        if (when<2) {
            pair.host.answerElevation(true);
            wait(pair,[&]{return helpers.live==1;},"the helper was not started");
        }
        if (!when) {helpers.tell(Elevation::Up);wait(pair,[&]{return pair.heard()==W::On;},"it did not start");}
        // Windows' approval may already be on its way. It must not turn access on.
        if (when==1) helpers.tell(Elevation::Up);
        auto guest=std::make_unique<ElevationBar>();
        wait(pair,[&]{return pair.heard()==W::Ended && !helpers.live;},"a browser guest's control left it going");
        check(when<2 || pair.settled==1,"the question outlived a browser guest's control");
        check(!when || !pair.hostSaid.contains(W::On),"access came on under a browser guest's control");
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.heard()==W::Unavailable;},"a request under a browser guest's control was not refused");
        check(pair.asked==1 && !helpers.live,"a request under a browser guest's control was asked");
        pair.host.answerElevation(true);
        pause(300);
        check(!helpers.live,"an answer under a browser guest's control started the helper");
        guest.reset();
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==2;},"access stayed refused after the browser guest's control");
        pair.host.answerElevation(true);
        wait(pair,[&]{return helpers.live==1;},"the helper was not started after the browser guest's control");
    }
    {
        // The viewer takes back its question. A helper that cannot start is a failure.
        Helpers helpers;
        Pair pair;
        pair.host.enableElevation(helpers.factory());
        pair.connectAll(quic);
        wait(pair,[&]{return pair.abilities&ElevatedInput;},"administrator access was not offered");
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==1 && pair.heard()==W::Asking;},"the question did not come");
        pair.viewer.endElevation();
        wait(pair,[&]{return pair.settled==1 && pair.heard()==W::Released;},"the question stayed");
        pair.host.answerElevation(true);
        pause(300);
        check(!helpers.started,"a withdrawn question started the helper");
        helpers.refuse=true;
        pair.viewer.requestElevation();
        wait(pair,[&]{return pair.asked==2;},"the second question did not come");
        pair.host.answerElevation(true);
        wait(pair,[&]{return pair.heard()==W::Failed && helpers.started==1;},"a helper that cannot start was not a failure");
        // Taking the helper away ends the offer.
        pair.host.enableElevation({});
        wait(pair,[&]{return !(pair.abilities&ElevatedInput);},"the offer outlived the helper");
    }
    {
        // An earlier viewer never hears of it. A view-only share never offers it.
        Helpers helpers;
        Pair old;
        old.viewer.limitAbilities(~quint32(ElevatedInput));
        old.host.enableElevation(helpers.factory());
        old.connectAll(quic);
        pause(500);
        old.viewer.requestElevation();
        pause(300);
        check(!(old.abilities&ElevatedInput) && !old.asked && old.viewerHeard.isEmpty() && !old.ended,"an earlier viewer was offered it");
        Pair watching;
        watching.host.enableElevation(helpers.factory());
        watching.connectAll(quic,false);
        pause(500);
        watching.viewer.requestElevation();
        pause(300);
        check(!(watching.abilities&ElevatedInput) && !watching.asked,"a view-only share offered it");
    }
    qInfo()<<"Consent: refused, unanswered, cancelled by Windows, failed, on, ended by each side, lost, revoked, ended with"
           <<"the session, withdrawn, earlier viewers and view-only shares passed"<<(quic?"over QUIC":"");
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
    bool has(int kind,const QByteArray &body={}) const {
        return std::any_of(got.begin(),got.end(),[&](const auto &m){return m.first==kind && (body.isEmpty() || m.second==body);});
    }
};
constexpr int collaboration=17,able=25,ping=6,hello=1,waitingKind=10,offerKind=2;
QByteArray abilityPing(quint32 bits) {QByteArray b("FXA3");char v[4];qToBigEndian(bits,v);return b+QByteArray(v,4);}
// A raw viewer sends each of these to a real host that offers administrator access.
void hostileViewer() {
    struct Case {QByteArray body;bool fatal;quint32 bits=ElevatedInput|FreePointer;bool asks=false;};
    const QList<Case> cases{
        {W::ask()+'\0',true},{W::state(W::On),true},{QByteArray("FXEI\x63"),true},{QByteArray("FXEI"),true},
        {W::end()+W::end(),true},{W::ask(),true,FreePointer},
        {W::end(),false},{W::ask(),false,ElevatedInput|FreePointer,true},
    };
    for (const auto &item:cases) {
        Helpers helpers;
        Link host(&pattern,{},[](const flux::Display &,Input){});
        host.enableElevation(helpers.factory());
        QString ended,text;bool done=false;int asked=0;
        QObject::connect(&host,&Link::finished,&host,[&](QString why){done=true;ended=why;});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&host,[&](QString t){text=t;});
        QObject::connect(&host,&Link::elevationRequested,&host,[&]{++asked;});
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;cfg.control=true;
        cfg.screens.append({"one","One",{0,0,320,180},{320,180}});
        host.host(cfg,QHostAddress::LocalHost,0);
        check(until(3000,[&]{return !text.isEmpty();}),"no invitation");
        const auto invite=Invite::parse(text);
        QSslSocket socket;Raw raw;raw.attach(&socket);
        socket.setPeerVerifyMode(QSslSocket::VerifyNone);
        socket.connectToHostEncrypted(invite.address.toString(),invite.port);
        check(until(5000,[&]{return socket.isEncrypted();}),"no TLS");
        raw.send(hello,2,"FX02"+invite.key+char(0));
        check(until(5000,[&]{return raw.has(offerKind);}),"no offer");
        raw.send(ping,0,abilityPing(item.bits));
        check(until(5000,[&]{return raw.has(able);}),"no abilities");
        raw.send(collaboration,0,item.body);
        until(1000,[&]{return done;});
        check(done==item.fatal,item.fatal?"a malformed message was accepted":"a valid message ended the session");
        if (item.fatal) check(ended.contains("Invalid"),"a malformed message ended it for another reason");
        if (item.asks) check(asked==1 && raw.has(collaboration,W::state(W::Asking)),"a valid request was not asked");
        check(!helpers.started,"a raw viewer started the helper");
        host.stop();
    }
    qInfo()<<"A raw viewer's malformed requests, answers and requests without the ability end the session, valid ones do not";
}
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
// A raw host sends each of these to a real viewer.
void hostileHost() {
    const auto me=identity();
    struct Case {QByteArray body;bool fatal;bool old=false;};
    const QList<Case> cases{
        {QByteArray("FXEI\x10\x0c",6),true},{W::ask(),true},{W::end(),true},{W::state(W::On)+'\0',true},
        {W::state(W::On),true,true},{W::state(W::On),false},{W::state(W::Declined),false},
    };
    for (const auto &item:cases) {
        struct Server final : QTcpServer {
            qintptr fd=-1;
            void incomingConnection(qintptr handle) override {fd=handle;}
        } server;
        check(server.listen(QHostAddress::LocalHost,0),"no raw host");
        Link viewer;
        if (item.old) viewer.limitAbilities(~quint32(ElevatedInput));
        QString why;bool done=false,started=false;
        QList<int> heard;
        QObject::connect(&viewer,&Link::finished,&viewer,[&](QString text){done=true;why=text;});
        QObject::connect(&viewer,&Link::started,&viewer,[&]{started=true;});
        QObject::connect(&viewer,&Link::elevationChanged,&viewer,[&](int a){heard.append(a);});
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
        QByteArray offer;offer+=char(1);offer+=char(5);offer+=char(int(Mode::Weave));offer+=char(30);
        offer+=QByteArray("\x01\x40\x00\xb4",4); // 320 × 180
        raw.send(offerKind,0,offer);
        check(until(5000,[&]{return started;}),"the viewer did not start");
        QByteArray bits(4,0);qToBigEndian(quint32(ElevatedInput),bits.data());
        raw.send(able,0,bits);
        raw.send(collaboration,0,item.body);
        until(1000,[&]{return done;});
        check(done==item.fatal,item.fatal?"a viewer accepted a malformed message":"a viewer refused a valid message");
        if (!item.fatal) check(heard.size()==1 && heard.first()==W::read(item.body)->answer,"the viewer did not hear the answer");
        viewer.stop();
    }
    qInfo()<<"A raw host's malformed answers, requests and answers to an earlier viewer end the session, valid ones do not";
}
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("ElevationTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    const bool quic=app.arguments().contains("--quic");
    try {
        if (!quic) {records();wire();hostileViewer();hostileHost();}
        consent(quic);
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
