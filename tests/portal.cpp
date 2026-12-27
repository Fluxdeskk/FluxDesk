// Hosting on a Wayland desktop, against a portal of its own on a private bus:
// what the desktop is asked, what its answers mean, one question for several
// visitors, its promise not to ask again, and input with everything let go at
// the end. No desktop, no PipeWire and no real screen are involved.
//
// By hand, on a desktop with Wayland: FluxPortalCheck --real [watch] [calls] [FILE.png]
// Someone has to answer the desktop's question. A window of the test covers the
// screen and compares what is pressed with what arrives. FluxPortalCheck --visit
// [stop] does it with a whole session, "stop" until the sharing is ended.
#include "keymapper.h"
#include "link.h"
#include "portal.h"
#include "portaldesk.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusUnixFileDescriptor>
#include <QDBusVirtualObject>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <linux/input-event-codes.h>
#include <cstring>
#include <stdexcept>
#include <unistd.h>
using namespace flux;
static void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
template<class F> static bool until(int ms,F done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {if (clock.elapsed()>ms) return false;QCoreApplication::processEvents(QEventLoop::AllEvents,5);QThread::msleep(2);}
    return true;
}
struct Pair {int a=0,b=0;};
Q_DECLARE_METATYPE(Pair)
struct Stream {uint node=0;QVariantMap about;};
Q_DECLARE_METATYPE(Stream)
static QDBusArgument &operator<<(QDBusArgument &a,const Pair &p) {a.beginStructure();a<<p.a<<p.b;a.endStructure();return a;}
static const QDBusArgument &operator>>(const QDBusArgument &a,Pair &p) {a.beginStructure();a>>p.a>>p.b;a.endStructure();return a;}
static QDBusArgument &operator<<(QDBusArgument &a,const Stream &s) {a.beginStructure();a<<s.node<<s.about;a.endStructure();return a;}
static const QDBusArgument &operator>>(const QDBusArgument &a,Stream &s) {a.beginStructure();a>>s.node>>s.about;a.endStructure();return a;}

const QString desktop="/org/freedesktop/portal/desktop",name="org.freedesktop.portal.Desktop";
struct Call {QString interface,method;QVariantMap options;QVariantList arguments;QString sender;};
// The desktop. It lives on a thread of its own, as real ones do.
class FakePortal final : public QDBusVirtualObject {
public:
    enum Answer { Allow,Deny,Fail,Never };
    enum Fault { None,OtherRequest,NoSession,ForeignSession,NoStreams,EmptyStreams,WrongStreams,NoFile,WrongSize,Refuse };
    QString introspect(const QString &) const override {return {};}
    bool handleMessage(const QDBusMessage &m,const QDBusConnection &c) override {
        std::lock_guard lock(mutex);
        auto bus=c;
        Call call{m.interface(),m.member(),{},m.arguments(),m.service()};
        const auto last=[&](int back){return call.arguments.value(call.arguments.size()-back);};
        if (call.interface=="org.freedesktop.DBus.Properties") {
            const auto of=call.arguments.value(0).toString();
            ++asked;
            if (of.endsWith("ScreenCast")) return bus.send(m.createReply(QVariantMap{{"AvailableSourceTypes",sources},{"AvailableCursorModes",cursors},{"version",5u}}));
            if (of.endsWith("RemoteDesktop") && devices) return bus.send(m.createReply(QVariantMap{{"AvailableDeviceTypes",devices},{"version",2u}}));
            return bus.send(m.createErrorReply(QDBusError::UnknownInterface,"no such interface"));
        }
        if (call.method=="Register") {registered=call.arguments.value(0).toString();calls<<call;return bus.send(m.createReply());}
        if (call.method.startsWith("Notify")) {
            call.options=qdbus_cast<QVariantMap>(call.arguments.value(1));
            call.arguments=call.arguments.mid(2);
            // Real portals handle calls on several threads, so one that comes
            // before the last was answered can pass it.
            if (++open>1) crossed=true;
            QMetaObject::invokeMethod(this,[this,call,m,bus,wait=slow]{QTimer::singleShot(wait,this,[this,call,m,bus]{
                std::lock_guard later(mutex);
                calls<<call;--open;
                bus.send(m.createReply());
            });},Qt::QueuedConnection);
            return true;
        }
        if (call.method=="Close") {closes<<m.path();calls<<call;return bus.send(m.createReply());}
        call.options=qdbus_cast<QVariantMap>(last(1));
        if (call.method=="OpenPipeWireRemote" || call.method=="ConnectToEIS") {
            calls<<call;
            if (fault==NoFile || (call.method=="ConnectToEIS" && !channel)) return bus.send(m.createErrorReply(QDBusError::Failed,"no"));
            int ends[2];
            if (::pipe(ends)) return false;
            const QDBusUnixFileDescriptor file(ends[0]);
            ::close(ends[0]);::close(ends[1]);
            return bus.send(m.createReply(QVariant::fromValue(file)));
        }
        calls<<call;
        if (fault==Refuse && call.method=="CreateSession") return bus.send(m.createErrorReply(QDBusError::AccessDenied,"Session creation inhibited"));
        const auto me=m.service().mid(1).replace('.','_');
        const auto request=desktop+"/request/"+me+"/"+call.options.value("handle_token").toString();
        bus.send(m.createReply(QVariant::fromValue(QDBusObjectPath(fault==OtherRequest?request+"x":request))));
        QVariantMap result;
        uint code=0;
        if (call.method=="CreateSession") {
            session=desktop+"/session/"+me+"/"+call.options.value("session_handle_token").toString();
            if (fault==ForeignSession) result.insert("session_handle","/somewhere/else");
            else if (fault!=NoSession) result.insert("session_handle",session);
        }
        if (call.method=="Start") {
            if (answer==Never) return true;
            code=answer==Deny?1:answer==Fail?2:0;
            if (remote()) result.insert("devices",granted);
            QVariantMap about{{"source_type",added?4u:1u},{"position",QVariant::fromValue(Pair{100,50})},{"size",QVariant::fromValue(size)}};
            about.insert("mapping_id","the screen");
            if (fault==WrongSize) about["size"]="large";
            if (fault==WrongStreams) result.insert("streams","none");
            else if (fault==EmptyStreams) result.insert("streams",QVariant::fromValue(QList<Stream>{}));
            else if (fault!=NoStreams) result.insert("streams",QVariant::fromValue(QList<Stream>{{node,about}}));
            if (!promise.isEmpty()) result.insert("restore_token",promise);
        }
        auto response=QDBusMessage::createSignal(request,"org.freedesktop.portal.Request","Response");
        response<<code<<result;
        return bus.send(response);
    }
    bool remote() const {return std::any_of(calls.begin(),calls.end(),[](const Call &c){return c.method=="SelectDevices";});}
    QStringList methods() {
        std::lock_guard lock(mutex);
        QStringList list;
        for (const auto &c:calls) list<<c.method;
        return list;
    }
    QList<Call> notes() {
        std::lock_guard lock(mutex);
        QList<Call> list;
        for (const auto &c:calls) if (c.method.startsWith("Notify")) list<<c;
        return list;
    }
    Call first(const QString &method) {
        std::lock_guard lock(mutex);
        for (const auto &c:calls) if (c.method==method) return c;
        return {};
    }
    int count(const QString &method) {return int(methods().count(method));}
    void fresh() {
        std::lock_guard lock(mutex);
        calls.clear();closes.clear();fault=None;answer=Allow;granted=3;promise.clear();added=false;devices=7;cursors=7;sources=7;size={1000,500};open=slow=0;crossed=channel=false;
    }
    std::mutex mutex;
    QList<Call> calls;
    QStringList closes;
    QString session,registered,promise;
    uint sources=7,cursors=7,devices=7,granted=3,node=42;
    int asked=0,open=0,slow=0; // Milliseconds for each input.
    bool added=false,crossed=false,channel=false;
    Pair size{1000,500};
    Fault fault=None;
    Answer answer=Allow;
};
static FakePortal *portal=nullptr;
static QString address;
// Pictures of a size that the test chooses.
struct FakePictures final : PortalPictures {
    static inline QSize next{1000,500};
    static inline PortalDesk::Granted last;
    static inline Events events;
    static inline QObject *thread=nullptr; // On the thread of the desk, where the events come from.
    static inline std::atomic<int> alive{0};
    FakePictures(const PortalDesk::Granted &g,Events e) {
        last=g;events=e;++alive;thread=&timer;
        ::close(g.remote);
        QTimer::singleShot(0,&timer,[e]{e.arrived();});
    }
    ~FakePictures() override {--alive;}
    static void tell(std::function<void()> what) {QMetaObject::invokeMethod(thread,what,Qt::QueuedConnection);}
    QSize size() const override {return next;}
    QImage take(QSize canvas) override {QImage image(canvas,QImage::Format_RGB32);image.fill(Qt::red);return image;}
    QObject timer;
};
// The desktop's own devices, which write down what they are told.
struct FakeDevices final : PortalDevices {
    static inline std::mutex lock;
    static inline QStringList said;
    static inline std::atomic<bool> gone{false};
    static inline PortalBoard keyboard;
    const int remote;
    explicit FakeDevices(int fd):remote(fd) {gone=false;}
    ~FakeDevices() override {lift();::close(remote);say("closed");}
    static void say(const QString &line) {std::lock_guard l(lock);said<<line;}
    static QStringList take() {std::lock_guard l(lock);return std::exchange(said,{});}
    bool ready() const override {return true;}
    int descriptor() const override {return remote;}
    bool heed() override {return !gone;}
    void aim(const QString &mapping,const QRectF &s) override {say(QString("aim %1 %2x%3").arg(mapping).arg(s.width()).arg(s.height()));}
    PortalBoard board() const override {return keyboard;}
    int locks() override {return keyboard.locks;}
    void key(int code,bool down) override {say(QString("key %1 %2").arg(code).arg(down));}
    void button(int code,bool down,bool) override {say(QString("button %1 %2").arg(code).arg(down));}
    void go(const QPointF &p) override {say(QString("to %1,%2").arg(qRound(p.x())).arg(qRound(p.y())));}
    void by(QPoint d) override {say(QString("by %1,%2").arg(d.x()).arg(d.y()));}
    void turn(bool side,int amount,bool) override {say(QString("turn %1 %2").arg(side).arg(amount));}
};
static QHash<QString,QByteArray> store;
static std::mutex storeLock;
static void prepare() {
    portal->fresh();
    auto &parts=PortalDesk::parts();
    parts={};
    parts.bus=address;
    parts.pictures=[](const PortalDesk::Granted &g,PortalPictures::Events e){return std::make_unique<FakePictures>(g,std::move(e));};
    parts.kept=[](const QString &n){std::lock_guard lock(storeLock);return store.value(n);};
    parts.keep=[](const QString &n,const QByteArray &d){std::lock_guard lock(storeLock);if (d.isEmpty()) store.remove(n);else store.insert(n,d);return true;};
    parts.patience=20000;
    FakePictures::next={1000,500};
    std::lock_guard lock(storeLock);
    store.clear();
}
static PortalDesk::Wish wish(bool use,const QString &id="portal",bool added=false) {return {id,{},{1920,1080},use,added};}
static bool shared(const std::shared_ptr<PortalDesk> &desk) {return until(15000,[&]{return desk->stage()!=PortalDesk::Stage::Asking;}) && desk->stage()==PortalDesk::Stage::Shared;}
static bool ended(const std::shared_ptr<PortalDesk> &desk,PortalDesk::End how) {return until(15000,[&]{return desk->over();}) && desk->end()==how;}
static flux::Display screen(const QString &id="portal") {
    flux::Display d{id,"",{0,0,1920,1080},{1920,1080},true};
    return d;
}

// ------------------------------------------------------------- rules only
static void places() {
    check(portalArea({1920,1080},{1920,1080})==QRect(0,0,1920,1080),"a screen of the same size is not the whole canvas");
    check(portalArea({1000,1000},{1920,1080})==QRect(420,0,1080,1080),"a square screen is not in the middle");
    const auto at=[](double x,double y,QSize picture,QSizeF size){return portalSpot(quint16(x*65535),quint16(y*65535),{1920,1080},picture,size);};
    const auto near_=[](QPointF a,QPointF b){return std::abs(a.x()-b.x())<=1 && std::abs(a.y()-b.y())<=1;};
    check(near_(at(.5,.5,{1920,1080},{1920,1080}),{960,540}),"the middle");
    // A 4K screen at twice the size counts half as many units.
    check(near_(at(.25,.75,{3840,2160},{1920,1080}),{480,810}),"a scaled screen");
    check(near_(at(.5,.5,{1000,1000},{500,500}),{250,250}),"the middle of a square screen");
    // Beside the picture is its edge, and never beyond it.
    for (const auto &p:{at(0,0,{1000,1000},{500,500}),at(1,1,{1000,1000},{500,500}),at(0,1,{1920,1080},{1920,1080}),at(1,0,{1920,1080},{1920,1080})})
        check(p.x()>=0 && p.y()>=0 && p.x()<1920 && p.y()<1080,"outside of the screen");
    check(at(1,.5,{1000,1000},{500,500}).x()<500 && at(1,.5,{1000,1000},{500,500}).x()>498,"the right edge");
    check(portalSpot(0,0,{1920,1080},{},{}).isNull(),"no screen yet");
    // Every pixel of a screen that is shown one to one can be hit.
    for (int x=0;x<1920;x+=7) check(int(portalSpot(quint16(qRound(x*65535./1919)),0,{1920,1080},{1920,1080},{1920,1080}).x())==x,"a pixel was missed");
}
static void aiming() {
    const auto way=[](PortalAim &aim,QPointF to,qint64 now){
        QStringList list;
        for (const auto &s:aim.go(to,now)) list<<QString("%1%2,%3").arg(s.by?"by ":"to ").arg(s.at.x()).arg(s.at.y());
        return list.join(" ");
    };
    using C=PortalAim::Counts;
    PortalAim plain;
    plain.begin({1920,1080},{1920,1080},C::Pixels);
    check(plain.counts()==C::Units && way(plain,{1900,1000},1)=="to 1900,1000","a screen that is not scaled");
    // A desktop that counts in units, as the portal says.
    PortalAim units;
    units.begin({1920,1080},{3840,2160},C::Units);
    check(way(units,{1000,500},1)=="to 1000,500","units");
    units.told({2000,1000},20000);
    check(units.counts()==C::Units && way(units,{1900,1000},30000)=="to 1900,1000","units that proved right");
    // One that counts pixels, and nobody knew.
    PortalAim late;
    late.begin({1920,1080},{3840,2160},C::Units);
    way(late,{1000,500},1);late.told({1000,500},20000);
    check(late.counts()==C::Pixels && way(late,{400,300},30000)=="to 800,600","pixels were not noticed");
    // From there on, the far half comes by steps.
    check(way(late,{1400,300},40000)=="by 1000,0" && way(late,{1400,900},50000)=="by 0,600" && way(late,{100,100},60000)=="to 200,200","the way to the far half");
    // What it tells right after a step may be from before that.
    way(late,{1500,900},70000);late.told({2800,1800},80000);
    check(way(late,{1510,900},90000)=="by 10,0","an old place counted");
    // Someone here moves the mouse later.
    late.told({3200,1800},900000);
    check(way(late,{1510,900},910000)=="by -90,0","the mouse of the person here was forgotten");
    late.moved({30,-10});
    check(way(late,{1510,900},920000)=="by -30,10","a step of another kind");
    // GNOME from the start, without a first place.
    PortalAim gnome;
    gnome.begin({1920,1080},{3840,2160},C::Pixels);
    check(way(gnome,{1500,100},1)=="to 1919,200 by 540.5,0","the first place in the far half");
    gnome.begin({1920,1080},{3840,2160},C::Pixels);
    check(way(gnome,{1500,120},2)=="by 0,20","it started over without a change");
    // A later version of it counts in units.
    PortalAim fixed;
    fixed.begin({1920,1080},{3840,2160},C::Pixels);
    check(way(fixed,{300,200},1)=="to 600,400","pixels");
    fixed.told({1200,800},20000);
    check(fixed.counts()==C::Units && way(fixed,{1500,1000},30000)=="to 1500,1000","units were not noticed");
}
static PortalBoard boards(std::initializer_list<const char *> rows) {
    // Only the keys that the test needs: "key:plain,shift,altgr".
    PortalBoard board;
    for (const auto *row:rows) {
        Keyboard::Keys keys;
        for (const auto &part:QString::fromUtf8(row).split(' ')) {
            const auto letters=part.section(':',1).split(',');
            for (int level=0;level<letters.size();++level) if (!letters[level].isEmpty())
                keys.put(part.section(':',0,0).toInt(),level,letters[level].toUcs4()[0]);
        }
        board.layouts.append(keys);
    }
    return board;
}
static void keyboards() {
    const auto is=[](const std::optional<PortalKey> &k,bool symbol,int code){return k && k->symbol==symbol && k->code==code;};
    const PortalBoard unknown;
    check(is(portalKey(unknown,Qt::Key_Control),false,KEY_LEFTCTRL) && is(portalKey(unknown,Qt::Key_F5),false,KEY_F5) &&
          is(portalKey(unknown,keypadFlag|Qt::Key_5),false,KEY_KP5),"keys by what they do");
    check(is(portalKey(unknown,Qt::Key_A),true,'a') && is(portalKey(unknown,'!'),true,'!') && is(portalKey(unknown,0xd6),true,0xf6),"characters of an unknown layout");
    check(!portalKey(unknown,Qt::Key_MediaPlay) && !portalKey(unknown,-5) && !portalKey(unknown,0x7f),"keys that are not there");
    check(portalMakes(unknown,Qt::Key_A,false)==U'a' && portalMakes(unknown,Qt::Key_A,true)==U'A' && !portalMakes(unknown,'!',true) &&
          portalMakes(unknown,Qt::Key_Left,false)==char32_t(0) && portalMakes(unknown,Qt::Key_Space,false)==U' ',"what keys make in an unknown layout");
    // z and y change places, and the at sign needs AltGr.
    const auto german=boards({"44:y,Y 21:z,Z 16:q,Q,@ 3:2,\""}),both=boards({"44:y,Y 21:z,Z 16:q,Q,@ 3:2,\"","44:z,Z 21:y,Y 3:2,@ 16:q,Q"});
    check(is(portalKey(german,Qt::Key_Z),true,'z') && portalMakes(german,Qt::Key_Z,true)==U'Z' && portalMakes(german,'"',true)==U'"',"the German keyboard");
    check(portalMakes(german,'@',true)!=U'@',"Shift and AltGr are not the same");
    check(is(portalKey(both,Qt::Key_Z),true,'z') && portalMakes(both,Qt::Key_Z,false)==U'z',"two layouts with the same letters at other places");
    check(portalMakes(both,'2',true)==char32_t(0),"a key that depends on the layout in use");
    // Where one layout has no Latin letters, a shortcut means the place of the key.
    const auto russian=boards({"46:c,C 44:z,Z","46:с,С 44:я,Я"});
    check(is(portalKey(russian,Qt::Key_C),false,KEY_C) && is(portalKey(russian,Qt::Key_Q),false,KEY_Q),"shortcuts with another script");
    auto caps=german;
    caps.locks=CapsLock;
    check(portalMakes(caps,Qt::Key_Z,false)==U'z',"a lock that nobody can see");
    caps.known=CapsLock;
    check(portalMakes(caps,Qt::Key_Z,false)==U'Z' && portalMakes(caps,Qt::Key_Z,true)==U'z' && portalMakes(caps,'2',false)==U'2',"Caps Lock");
    check(portalButton(1)==BTN_LEFT && portalButton(2)==BTN_RIGHT && portalButton(5)==BTN_EXTRA && !portalButton(0) && !portalButton(6) && !portalButton(-1),"buttons");
}
static void hands() {
    QStringList said;
    PortalHands h([&](const QString &method,const QVariantMap &options,const QVariantList &arguments){
        auto line=method.mid(6);
        for (const auto &a:arguments) line+=" "+a.toString();
        if (options.contains("finish")) line+=" finish";
        said<<line;
    });
    const PortalBoard board;
    const auto took=[&](std::initializer_list<const char *> lines){
        QStringList want;
        for (const auto *l:lines) want<<l;
        const bool ok=said==want;
        if (!ok) qWarning()<<said<<"instead of"<<want;
        said.clear();
        return ok;
    };
    const auto act=[&](Input e,std::optional<QPointF> at=QPointF(10,20)){h.act(e,board,7,at?QList<PortalStep>{{false,*at}}:QList<PortalStep>{});};
    act({Action::Down,0,0,1});act({Action::KeyDown,0,0,Qt::Key_A});act({Action::Text,0,0,'x'});
    check(took({}),"input went out before it was allowed");
    h.devices=PortalOffer::Pointer;
    act({Action::KeyDown,0,0,Qt::Key_A});act({Action::Text,0,0,'x'});
    check(took({}),"keys without a keyboard");
    act({Action::Move});act({Action::Down,0,0,1});act({Action::Down,0,0,1});act({Action::Up,0,0,1});act({Action::Up,0,0,1});act({Action::Up,0,0,2});
    check(took({"PointerMotionAbsolute 7 10 20","PointerMotionAbsolute 7 10 20","PointerButton 272 1","PointerMotionAbsolute 7 10 20","PointerMotionAbsolute 7 10 20",
                "PointerButton 272 0","PointerMotionAbsolute 7 10 20","PointerMotionAbsolute 7 10 20"}),"the pointer");
    act({Action::Move},{});act({Action::Down,0,0,1},{});
    check(took({}) && h.idle(),"a click at an unknown place");
    act(Input::moveBy({-3,4}));act({Action::Down,0,0,3,true});act({Action::Up,0,0,3,true});act({Action::Down,0,0,9,true});
    check(took({"PointerMotion -3 4","PointerButton 274 1","PointerButton 274 0"}),"a pointer that a program holds");
    act({Action::Scroll,0,0,240,true});act({Action::Pan,0,0,-120,true});
    check(took({"PointerAxisDiscrete 0 -2","PointerAxisDiscrete 1 1"}),"whole notches");
    act({Action::Scroll,0,0,-30,true});act({Action::Scroll,0,0,-120,true});
    check(h.turning(),"a smooth turn does not go on");
    h.settle();h.settle();act({Action::Scroll,0,0,0,true});act({Action::Scroll,0,0,1000000,true});
    check(took({"PointerAxis 0 15","PointerAxis 0 60","PointerAxis 0 0 finish","PointerAxisDiscrete 0 -20"}),"small turns of the wheel");
    // A desktop that takes a step for a pixel.
    h.pixels=10;
    act({Action::Scroll,0,0,120,true});act({Action::Pan,0,0,-240,true});for (int i=0;i<4;++i) act({Action::Scroll,0,0,-5,true});
    check(took({"PointerAxisDiscrete 0 -10","PointerAxisDiscrete 1 20","PointerAxisDiscrete 0 1"}) && !h.turning(),"steps of a pixel");
    h.pixels=0;
    h.devices=PortalOffer::Keyboard|PortalOffer::Pointer;
    act({Action::KeyDown,0,0,Qt::Key_Shift});act({Action::KeyDown,0,0,Qt::Key_A});act({Action::KeyDown,0,0,Qt::Key_A});act({Action::KeyUp,0,0,Qt::Key_A});act({Action::KeyUp,0,0,Qt::Key_B});
    check(took({"KeyboardKeycode 42 1","KeyboardKeysym 97 1","KeyboardKeysym 97 0"}),"keys, and one that stays down");
    // The desktop adds the Shift that a letter needs, so ours is up meanwhile.
    act({Action::Text,0,0,0x20ac});act({Action::Text,0,0,'\n'});act({Action::Text,0,0,0xd800});
    check(took({"KeyboardKeycode 42 0","KeyboardKeysym 16785580 1","KeyboardKeysym 16785580 0","KeyboardKeycode 42 1"}),"typed characters");
    act({Action::Down,0,0,2,true});act({Action::Scroll,0,0,15,true});said.clear();
    h.lift();
    check(took({"PointerAxis 0 0 finish","KeyboardKeycode 42 0","PointerButton 273 0"}) && h.idle(),"something stays pressed");
    h.lift();act({Action::Pen});act({Action::WindowsSecurity});
    check(took({}),"nothing was held");
    // Accents that wait for their letter, and Caps Lock.
    auto french=boards({"16:a,A 18:e,E"});
    french.layouts[0].put(26,0,0x302,true);
    h.act({Action::Text,0,0,0xea},french,7,{});
    check(took({"KeyboardKeysym 65106 1","KeyboardKeysym 65106 0","KeyboardKeysym 101 1","KeyboardKeysym 101 0"}),"an accent and its letter");
    french.locks=french.known=CapsLock;
    h.act({Action::Text,0,0,'a'},french,7,{});
    check(took({"KeyboardKeysym 65 1","KeyboardKeysym 65 0"}),"a letter with Caps Lock on");
    h.act({Action::Locks,0,0,CapsLock<<8|CapsLock},french,7,{});h.act({Action::Locks,0,0,(CapsLock|NumLock)<<8},french,7,{});
    check(took({"KeyboardKeycode 58 1","KeyboardKeycode 58 0"}),"locks that differ, and one that nobody can see");
}
// --------------------------------------------------------- with the portal
static void working() {
    prepare();
    check(PortalDesk::canUse() && PortalDesk::offer().uses(),"the portal offers no control");
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk),"no screen");
        check(portal->methods()==QStringList({"Register","CreateSession","SelectDevices","SelectSources","Start","OpenPipeWireRemote"}),"the questions");
        check(!portal->registered.isEmpty(),"the portal does not know who asks");
        const auto devices=portal->first("SelectDevices"),sources=portal->first("SelectSources"),create=portal->first("CreateSession");
        check(create.interface.endsWith("RemoteDesktop") && devices.options["types"].toUInt()==3 && devices.options["persist_mode"].toUInt()==2 &&
              !devices.options.contains("restore_token"),"what the devices are asked for");
        check(sources.options["types"].toUInt()==1 && !sources.options["multiple"].toBool() && sources.options["cursor_mode"].toUInt()==4 &&
              !sources.options.contains("persist_mode"),"what the screen is asked for");
        check(FakePictures::last.node==42 && FakePictures::last.cursor==4 && desk->devices()==3,"what came of it");
        quint64 seen=0;
        check(desk->wait(seen,1000) && !desk->wait(seen,1) && desk->picture({1920,1080}).size()==QSize(1920,1080),"no picture");
        // The picture fills the width of the canvas, with bars above and below.
        PortalDesk::inject(screen(),{Action::Down,32768,32768,1});
        PortalDesk::inject(screen(),{Action::KeyDown,0,0,Qt::Key_Control});
        PortalDesk::inject(screen("another"),{Action::KeyDown,0,0,Qt::Key_B});
        check(until(5000,[]{return portal->notes().size()>=3;}),"input did not arrive");
        const auto notes=portal->notes();
        check(notes[0].method=="NotifyPointerMotionAbsolute" && notes[0].arguments[0].toUInt()==42 && std::abs(notes[0].arguments[1].toDouble()-500)<1 &&
              std::abs(notes[0].arguments[2].toDouble()-250)<1,"the place of a click");
        check(notes[1].method=="NotifyPointerButton" && notes[1].arguments[0].toInt()==BTN_LEFT && notes[2].method=="NotifyKeyboardKeycode","what was pressed");
        // The shape and the place of the pointer, in the middle of the canvas.
        PortalPictures::Pointer p;
        p.shown=true;p.at={500,250};p.shape.key=9;p.shape.image=QImage(8,8,QImage::Format_ARGB32);
        FakePictures::tell([p]{FakePictures::events.pointer(p);});
        check(until(5000,[]{return PortalDesk::pointer().shape.key==9;}) && PortalDesk::pointer().at==QPoint(960,540),"the pointer");
        p.shown=false;p.shape={};
        FakePictures::tell([p]{FakePictures::events.pointer(p);});
        check(until(5000,[]{return PortalDesk::pointer().at.x()<0;}) && PortalDesk::pointer().shape.key==9,"a pointer that left");
    }
    // Everything goes up before the session closes.
    check(until(5000,[]{return !portal->closes.isEmpty();}),"the session stays open");
    const auto methods=portal->methods();
    check(methods.last()=="Close" && methods.mid(methods.size()-3,2)==QStringList({"NotifyKeyboardKeycode","NotifyPointerButton"}),"keys stay pressed");
    check(portal->notes().last().arguments[1].toUInt()==0 && !FakePictures::alive,"a button stays pressed, or pictures stay open");
    check(!PortalDesk::find("portal",true) && PortalDesk::pointer().at.x()<0,"it is still there");
}
// One after the other, however slow the desktop is, and only the last of many positions.
static void order() {
    prepare();
    const auto desk=PortalDesk::enter(wish(true));
    check(shared(desk),"no screen");
    {std::lock_guard lock(portal->mutex);portal->slow=3;}
    const QString text="The quick brown fox jumps over the lazy dog";
    for (const auto c:text) PortalDesk::inject(screen(),{Action::Text,0,0,c.unicode()});
    for (int i=0;i<500;++i) PortalDesk::inject(screen(),{Action::Move,quint16(i*100),32768});
    PortalDesk::inject(screen(),{Action::Down,65535,32768,1});
    for (int i=0;i<200;++i) PortalDesk::inject(screen(),Input::moveBy({1,-2}));
    PortalDesk::inject(screen(),{Action::Up,0,0,1,true});
    check(until(20000,[]{const auto all=portal->notes();return !all.isEmpty() && all.last().method=="NotifyPointerButton" && all.last().arguments[1].toUInt()==0;}),"input is missing");
    check(!portal->crossed,"two inputs were on their way at once");
    const auto notes=portal->notes();
    QString typed;
    double x=0,y=0;
    int moves=0;
    for (const auto &n:notes) {
        if (n.method=="NotifyKeyboardKeysym" && n.arguments[1].toUInt()) typed+=QChar(n.arguments[0].toInt());
        if (n.method=="NotifyPointerMotionAbsolute") ++moves;
        if (n.method=="NotifyPointerMotion") {x+=n.arguments[0].toDouble();y+=n.arguments[1].toDouble();}
    }
    check(typed==text && moves<100 && x==200 && y==-400,"input came in another order, or some of it is gone");
}
static void watching() {
    prepare();
    const auto desk=PortalDesk::enter(wish(false));
    check(shared(desk),"no screen");
    check(!portal->methods().contains("SelectDevices") && portal->first("CreateSession").interface.endsWith("ScreenCast"),"control was asked for");
    const auto sources=portal->first("SelectSources");
    check(sources.options["cursor_mode"].toUInt()==2 && sources.options["persist_mode"].toUInt()==2,"what the screen is asked for");
    check(!desk->devices(),"control was given");
    PortalDesk::inject(screen(),{Action::Down,32768,32768,1});
    PortalDesk::inject(screen(),{Action::KeyDown,0,0,Qt::Key_A});
    until(150,[]{return false;});
    check(portal->notes().isEmpty(),"someone who only watches pressed a key");
}
static void company() {
    prepare();
    auto first=PortalDesk::enter(wish(false));
    const auto second=PortalDesk::enter(wish(false));
    check(first==second && shared(first) && portal->count("Start")==1,"a second viewer brought a second question");
    // Someone who may work here takes a question of its own.
    auto worker=PortalDesk::enter(wish(true));
    check(worker!=first && shared(worker) && portal->count("Start")==2 && worker->devices()==3,"control came with the permission to watch");
    // From then on everyone can share that one.
    check(PortalDesk::enter(wish(false))==worker && PortalDesk::enter(wish(true))==worker && portal->count("Start")==2,"a third question");
    check(PortalDesk::find("portal",true)==worker,"the wrong one takes the input");
    // Another screen is another question. A key goes up where it went down.
    portal->added=true;
    auto more=PortalDesk::enter(wish(true,"virtual-portal-1",true));
    check(shared(more) && more!=worker && portal->count("Start")==3 && FakePictures::last.wanted==QSize(1920,1080),"a virtual monitor");
    {
        std::lock_guard lock(portal->mutex);
        portal->calls.clear();
    }
    PortalDesk::inject(screen(),{Action::KeyDown,0,0,Qt::Key_A});
    PortalDesk::inject(screen("virtual-portal-1"),{Action::KeyUp,0,0,Qt::Key_A});
    PortalDesk::inject(screen("virtual-portal-1"),{Action::Down,0,0,1});
    PortalDesk::inject(screen(),{Action::Up,0,0,1});
    check(until(5000,[]{return portal->notes().size()>=5;}),"input did not arrive");
    // Each screen has a conversation of its own.
    QHash<QString,QStringList> told;
    for (const auto &n:portal->notes()) told[n.sender]<<n.method.mid(6)+(n.method.endsWith("Absolute")?QString():" "+n.arguments[1].toString());
    check(told.size()==2 && told.values().contains(QStringList({"KeyboardKeysym 1","KeyboardKeysym 0"})) &&
          told.values().contains(QStringList({"PointerMotionAbsolute","PointerButton 1","PointerButton 0"})),"a key or button stays pressed on another screen");
    PortalDesk::inject(screen(),{Action::KeyDown,0,0,Qt::Key_B});
    PortalDesk::inject({},{Action::Release});
    check(until(5000,[]{return portal->notes().size()>=7;}) && portal->notes().last().arguments[1].toUInt()==0,"a release did not reach every screen");
}
static void promises() {
    prepare();
    portal->promise="token-1";
    check(!PortalDesk::promised(true),"a promise from nowhere");
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk),"no screen");}
    check(PortalDesk::promised(true) && !PortalDesk::promised(false) && store.value("portal/use")=="token-1","the promise was not kept");
    // It counts once, and the next one comes with the answer.
    portal->fresh();portal->promise="token-2";
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk),"no screen");}
    check(portal->first("SelectDevices").options["restore_token"].toString()=="token-1" && store.value("portal/use")=="token-2","the promise was not used");
    // Watching has a promise of its own.
    portal->fresh();
    {const auto desk=PortalDesk::enter(wish(false));check(shared(desk),"no screen");}
    check(!portal->first("SelectSources").options.contains("restore_token") && store.value("portal/use")=="token-2","another promise was used");
    // The person takes it back: the desktop asks again and gives none.
    portal->fresh();
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk),"no screen");}
    check(!PortalDesk::promised(true),"a promise that no longer holds is still there");
    store.insert("portal/view","x");store.insert("portal/added-use","y");
    PortalDesk::forget();
    check(store.isEmpty(),"forgetting left something");
    // The portal does not take long ones, and neither do we.
    portal->fresh();portal->promise=QString(5000,'x');
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk),"no screen");}
    check(store.isEmpty(),"an endless promise was kept");
}
static void refusals() {
    prepare();
    const auto throws=[](const std::shared_ptr<PortalDesk> &desk){
        quint64 seen=0;
        try {desk->wait(seen,10);} catch (const std::exception &e) {return qstrlen(e.what())>20;}
        return false;
    };
    portal->answer=FakePortal::Deny;
    {const auto desk=PortalDesk::enter(wish(true));check(ended(desk,PortalDesk::End::TurnedDown) && throws(desk) && !desk->devices(),"turned down");
     // The next visitor asks again.
     portal->answer=FakePortal::Allow;
     const auto again=PortalDesk::enter(wish(true));check(again!=desk && shared(again),"one answer counted for ever");}
    portal->fresh();portal->answer=FakePortal::Never;PortalDesk::parts().patience=700;
    {const auto desk=PortalDesk::enter(wish(true));
     check(until(5000,[&]{return desk->askingSince()>0;}),"nobody can tell that the desktop asks");
     check(ended(desk,PortalDesk::End::Unanswered) && throws(desk) && !desk->askingSince(),"nobody answered");}
    check(until(3000,[]{std::lock_guard lock(portal->mutex);return std::any_of(portal->closes.begin(),portal->closes.end(),[](const QString &p){return p.contains("/request/");});}),
          "the question stays on the screen");
    PortalDesk::parts().patience=20000;
    // Leaving while the desktop asks takes the question away as well.
    portal->fresh();portal->answer=FakePortal::Never;
    {const auto desk=PortalDesk::enter(wish(true));check(until(5000,[&]{return desk->askingSince()>0;}),"no question");}
    check(until(3000,[]{std::lock_guard lock(portal->mutex);return portal->closes.size()>=2;}),"the question stays after everyone left");
    // The screen, but not the mouse and keyboard.
    portal->fresh();portal->granted=0;
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk) && !desk->devices(),"control that the person did not give");
     PortalDesk::inject(screen(),{Action::Down,0,0,1});until(120,[]{return false;});check(portal->notes().isEmpty(),"input without permission");}
    // More than was asked for is not taken.
    portal->fresh();portal->granted=0xffffffff;
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk) && desk->devices()==3,"devices that nobody asked for");}
    // Someone ends it on the desktop, or the screen locks.
    portal->fresh();
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk),"no screen");
        PortalDesk::inject(screen(),{Action::KeyDown,0,0,Qt::Key_A});
        QString session;
        {std::lock_guard lock(portal->mutex);session=portal->session;}
        auto closed=QDBusMessage::createSignal(session,"org.freedesktop.portal.Session","Closed");
        closed<<QVariantMap{};
        QDBusConnection("fake").send(closed);
        check(ended(desk,PortalDesk::End::Stopped) && throws(desk) && !FakePictures::alive,"the desktop ended it");
        PortalDesk::inject(screen(),{Action::KeyDown,0,0,Qt::Key_B});
        const int before=int(portal->notes().size());
        until(120,[]{return false;});
        check(int(portal->notes().size())==before,"input after the end");
    }
    // The pictures stop.
    portal->fresh();
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk),"no screen");
     FakePictures::tell([]{FakePictures::events.ended("The pictures are gone.");});
     check(ended(desk,PortalDesk::End::Broken) && throws(desk),"broken pictures");}
}
static void malformed() {
    prepare();
    for (const auto fault:{FakePortal::OtherRequest,FakePortal::NoSession,FakePortal::ForeignSession,FakePortal::NoStreams,FakePortal::EmptyStreams,
                           FakePortal::WrongStreams,FakePortal::NoFile,FakePortal::Refuse}) {
        portal->fresh();portal->fault=fault;
        const auto desk=PortalDesk::enter(wish(true));
        check(ended(desk,PortalDesk::End::Broken) && !FakePictures::alive,qPrintable(QString("a wrong answer was taken: %1").arg(int(fault))));
    }
    // Without a size of its own, the picture tells.
    portal->fresh();portal->fault=FakePortal::WrongSize;
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk),"a screen without a size");
        PortalDesk::inject(screen(),{Action::Move,32768,32768});
        check(until(5000,[]{return !portal->notes().isEmpty();}) && std::abs(portal->notes()[0].arguments[1].toDouble()-500)<1,"its middle");
    }
    // A monitor where a virtual one was asked for.
    portal->fresh();
    {const auto desk=PortalDesk::enter(wish(false,"virtual-portal-2",true));check(ended(desk,PortalDesk::End::Broken),"another screen than the one that was asked for");}
    portal->fresh();portal->answer=FakePortal::Fail;
    {const auto desk=PortalDesk::enter(wish(true));check(ended(desk,PortalDesk::End::Broken),"a failure of the portal");}
}
// A desktop with an input channel of its own beside the calls of its portal.
static void direct() {
    prepare();
    FakeDevices::take();
    FakeDevices::keyboard=boards({"44:y,Y 21:z,Z 16:q,Q,@ 3:2,\""});
    FakeDevices::keyboard.placed=true;FakeDevices::keyboard.known=CapsLock|NumLock;
    auto &parts=PortalDesk::parts();
    parts.devices=[](int fd){return std::make_unique<FakeDevices>(fd);};
    // Where it does not open, the calls do.
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk) && until(5000,[]{return portal->count("ConnectToEIS")==1;}),"nobody asked for the channel");
        until(5000,[&]{PortalDesk::inject(screen(),{Action::Move,1,1});return !portal->notes().isEmpty();});
        check(!portal->notes().isEmpty() && FakeDevices::take().isEmpty(),"no way in without the channel");
    }
    portal->fresh();portal->channel=true;
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk) && until(5000,[]{std::lock_guard l(FakeDevices::lock);return !FakeDevices::said.isEmpty();}),"the channel does not open");
        check(FakeDevices::take()==QStringList("aim the screen 1000x500"),"which screen the places are on");
        for (const auto &e:std::initializer_list<Input>{{Action::Move,32768,32768},{Action::Down,32768,32768,1},{Action::Up,32768,32768,1},Input::moveBy({5,-6}),
                 {Action::Scroll,0,0,-30,true},{Action::Pan,0,0,120,true},{Action::KeyDown,0,0,Qt::Key_Z},{Action::KeyDown,0,0,Qt::Key_Z},{Action::KeyUp,0,0,Qt::Key_Z},
                 {Action::KeyDown,0,0,Qt::Key_Shift},{Action::Text,0,0,'@'},{Action::Locks,0,0,CapsLock<<8|CapsLock}}) PortalDesk::inject(screen(),e);
        const auto said=FakeDevices::take();
        const QStringList want{"to 500,250","to 500,250","button 272 1","to 500,250","button 272 0","by 5,-6","turn 0 -30","turn 1 -120","key 21 1","key 21 0",
                               "key 42 1","key 42 0","key 100 1","key 16 1","key 16 0","key 42 1","key 100 0","key 58 1","key 58 0"};
        if (said!=want) qWarning()<<said;
        check(said==want,"what went through the channel");
        // The layout in use is known, so every character has its key.
        check(PortalDesk::keyId(Qt::Key_Z)==KEY_Y && portalMakes(PortalDesk::board(),'2',true)==U'"' && portalMakes(PortalDesk::board(),'"',false)==U'2',"the layout in use");
        check(portal->notes().isEmpty(),"the portal passed something on as well");
    }
    check(FakeDevices::take()==QStringList({"key 42 0","closed"}) && until(5000,[]{return portal->methods().contains("Close");}),"the end of the channel");
    // The desktop takes it back.
    portal->fresh();portal->channel=true;
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk) && until(5000,[]{std::lock_guard l(FakeDevices::lock);return !FakeDevices::said.isEmpty();}),"the channel does not open");
        FakeDevices::gone=true;
        check(ended(desk,PortalDesk::End::Stopped),"it goes on without its channel");
    }
    FakeDevices::take();
}
// Desktops whose portal has no way to let others work there.
static void without() {
    prepare();
    portal->devices=0;
    // The answer is remembered for a bus, so this one goes by another name.
    PortalDesk::parts().bus=address+";"+address;
    check(!PortalDesk::canUse() && !PortalDesk::offer().uses(),"control out of nowhere");
    {const auto desk=PortalDesk::enter(wish(true));check(shared(desk) && !desk->devices() && !portal->methods().contains("SelectDevices"),"no control there");}
    portal->fresh();portal->devices=0;
    static QList<std::pair<Input,QPointF>> did;static QRectF where;static int lifts=0;static std::mutex lock;
    auto &parts=PortalDesk::parts();
    parts.handsPossible=[]{return true;};
    parts.hands=[](const Input &e,const PortalBoard &,const QRectF &screen,const QPointF &at){std::lock_guard l(lock);did.append({e,at});where=screen;};
    parts.handsLift=[]{std::lock_guard l(lock);++lifts;};
    check(PortalDesk::canUse(),"the devices of the kernel do not count");
    {
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk) && desk->devices()==3,"no control through the kernel");
        PortalDesk::inject(screen(),{Action::Down,32768,32768,1});
        std::lock_guard l(lock);
        check(did.size()==1 && where==QRectF(100,50,1000,500) && std::abs(did[0].second.x()-500)<1 && portal->notes().isEmpty(),"where the kernel's pointer goes");
    }
    std::lock_guard l(lock);
    check(lifts==1,"the kernel's keys stay pressed");
}
// ------------------------------------------------------- on a real desktop
struct Paper final : QWidget {
    QLineEdit line{this};
    QPointF at{-1,-1};
    QStringList heard;
    static constexpr QRgb colors[]{0xffc02020,0xff20a040,0xff2040c0,0xffd0c020};
    Paper() {
        setMouseTracking(true);setFocusPolicy(Qt::StrongFocus);
        line.setGeometry(300,20,400,40);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const int w=width()/2,h=height()/2;
        for (int i=0;i<4;++i) p.fillRect(i%2*w,i/2*h,w+1,h+1,QColor(colors[i]));
    }
    void mouseMoveEvent(QMouseEvent *e) override {at=e->position();}
    void mousePressEvent(QMouseEvent *e) override {at=e->position();heard<<QString("press %1").arg(int(e->button()));}
    void mouseReleaseEvent(QMouseEvent *e) override {heard<<QString("release %1").arg(int(e->button()));}
    void wheelEvent(QWheelEvent *e) override {heard<<QString("wheel %1 %2").arg(e->angleDelta().x()).arg(e->angleDelta().y());}
    void keyPressEvent(QKeyEvent *e) override {if (!e->isAutoRepeat()) heard<<QString("key %1 %2").arg(e->key()).arg(e->text());}
    void keyReleaseEvent(QKeyEvent *e) override {if (!e->isAutoRepeat()) heard<<QString("up %1").arg(e->key());}
};
static int real(const QStringList &words) {
    const bool use=!words.contains("watch");
    if (words.contains("calls")) { // Only the portal's own calls, as without libei.
        usePortal();PortalDesk::parts().devices={};
        if (words.contains("pixels")) PortalDesk::parts().pixels=10; // See steps() in portal.cpp.
    }
    int failed=0;
    const auto place=[](const QString &n){return QDir::temp().filePath("FluxPortalCheck-"+QString(n).replace('/','-'));};
    PortalDesk::parts().kept=[place](const QString &n){QFile file(place(n));return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();};
    PortalDesk::parts().keep=[place](const QString &n,const QByteArray &data){
        QFile file(place(n));
        return data.isEmpty()?file.remove():file.open(QIODevice::WriteOnly) && file.write(data)==data.size();
    };
    const auto test=[&](bool ok,const QString &what){(ok?qInfo():qWarning()).noquote()<<(ok?"ok    ":"FAILED")<<what;failed+=!ok;return ok;};
    auto list=displays();
    if (list.size()!=1 || !list[0].portal) {qWarning()<<"This is no desktop with a portal.";return 2;}
    auto d=list[0];
    d.control=use;
    QString why;
    const bool can=requestPermissions(true,why);
    qInfo().noquote()<<"This desktop lets others work here:"<<can<<why;
    QElapsedTimer clock;clock.start();
    auto shot=capture(d,60,{});
    QImage picture;
    const auto next=[&](int ms){return until(ms,[&]{if (!shot->acquire(5)) return false;picture=shot->pixels();shot->release();return true;});};
    const auto desk=PortalDesk::find(d.id,use);
    if (!desk) {qWarning()<<"Nothing asks the desktop.";return 1;}
    try {if (!test(next(90000),"a picture came")) return 1;}
    catch (const std::exception &e) {qWarning().noquote()<<"The end:"<<e.what();return 1;}
    qInfo()<<"After"<<clock.elapsed()<<"ms, the screen is"<<desk->size()<<"on"<<d.pixels<<"with input devices"<<desk->devices()<<"promised"<<PortalDesk::promised(use);
    Paper window;
    window.showFullScreen();
    until(1500,[]{return false;});
    while (next(200)) {} // The last picture of the window.
    for (const auto &word:words) if (word.endsWith(".png")) picture.save(word);
    const auto area=portalArea(desk->size(),d.pixels);
    for (int i=0;i<4;++i) {
        const QPoint at(area.x()+area.width()*(1+2*(i%2))/4,area.y()+area.height()*(1+2*(i/2))/4);
        const QColor seen(picture.pixel(at)),want(Paper::colors[i]);
        test(std::abs(seen.red()-want.red())<4 && std::abs(seen.green()-want.green())<4 && std::abs(seen.blue()-want.blue())<4,
             QString("quarter %1 of the window at %2,%3 is %4").arg(i).arg(at.x()).arg(at.y()).arg(seen.name()));
    }
    if (!use) {shot.reset();return failed;}
    const auto spot=[&](QPointF p,Input e){
        const double x=area.x()+(p.x()+.5)/window.width()*area.width()-.5,y=area.y()+(p.y()+.5)/window.height()*area.height()-.5;
        e.x=quint16(qBound(0,qRound(x*65535/(d.pixels.width()-1)),65535));e.y=quint16(qBound(0,qRound(y*65535/(d.pixels.height()-1)),65535));
        inject(d,e);
    };
    spot({5,5},{Action::Move});
    until(400,[]{return false;}); // The desktop makes its pointer now.
    for (const auto &p:{QPointF(200,150),QPointF(window.width()-3,window.height()-3),QPointF(window.width()/2.,window.height()/2.),QPointF(1,1)}) {
        spot(p,{Action::Move});
        until(1000,[&]{return (window.at-p).manhattanLength()<3;});
        test((window.at-p).manhattanLength()<3,QString("the pointer at %1,%2 went to %3,%4").arg(p.x()).arg(p.y()).arg(window.at.x()).arg(window.at.y()));
    }
    next(300);
    const auto pointer=PortalDesk::pointer();
    test(pointer.shape.key,QString("the shape of the pointer, %1x%2 or %3").arg(pointer.shape.image.width()).arg(pointer.shape.image.height()).arg(pointer.shape.system));
    test((pointer.at-area.topLeft()-QPoint(1,1)).manhattanLength()<6,QString("the pointer is told at %1,%2").arg(pointer.at.x()).arg(pointer.at.y()));
    const auto hears=[&](const QString &what,std::initializer_list<Input> events,const QStringList &want){
        window.heard.clear();
        for (const auto &e:events) if (e.action==Action::Down || e.action==Action::Up || e.action==Action::Scroll || e.action==Action::Pan) spot({400,400},e);else inject(d,e);
        until(1200,[&]{return window.heard.size()>=want.size();});
        until(120,[]{return false;});
        test(window.heard==want,what+": "+window.heard.join(", ")+(window.heard==want?"":" instead of "+want.join(", ")));
    };
    for (const auto &[code,button]:{std::pair{1,1},{2,2},{3,4},{4,8},{5,16}})
        hears(QString("button %1").arg(code),{{Action::Down,0,0,code},{Action::Up,0,0,code}},{QString("press %1").arg(button),QString("release %1").arg(button)});
    {
        // One visitor presses with a mouse that has no place of its own, and another one moves the pointer by its place meanwhile.
        window.heard.clear();
        Input down{Action::Down,0,0,1};down.free=true;inject(d,down);
        until(150,[]{return false;});
        spot({600,500},{Action::Move});spot({620,510},{Action::Move});
        until(150,[]{return false;});
        Input up{Action::Up,0,0,1};inject(d,up);
        test(until(1200,[&]{return window.heard.contains("release 1");}),"a button goes up although another pointer moved: "+window.heard.join(", "));
    }
    window.setFocus();
    inject(d,{Action::KeyDown,0,0,Qt::Key_Control});inject(d,{Action::KeyUp,0,0,Qt::Key_Control}); // The desktop makes its keyboard now.
    until(1500,[]{return !PortalDesk::board().layouts.isEmpty();});
    until(700,[]{return false;});
    // However many events it takes, the wheel turns as far as at the viewer.
    const auto turns=[&](const QString &what,std::initializer_list<Input> events,QPoint want,int slack){
        window.heard.clear();
        for (const auto &e:events) spot({400,400},e);
        until(700,[]{return false;});
        QPoint sum;
        for (const auto &h:window.heard) sum+=QPoint(h.section(' ',1,1).toInt(),h.section(' ',2,2).toInt());
        test(std::abs(sum.x()-want.x())<=slack && std::abs(sum.y()-want.y())<=slack,
             QString("%1 by %2,%3 instead of %4,%5: %6").arg(what).arg(sum.x()).arg(sum.y()).arg(want.x()).arg(want.y()).arg(window.heard.join(", ")));
    };
    turns("the wheel up",{{Action::Scroll,0,0,120}},{0,120},0);
    turns("the wheel down",{{Action::Scroll,0,0,-240}},{0,-240},0);
    turns("the wheel to the left",{{Action::Pan,0,0,120}},{120,0},0);
    turns("small turns down",{{Action::Scroll,0,0,-30},{Action::Scroll,0,0,-30},{Action::Scroll,0,0,-30},{Action::Scroll,0,0,-30}},{0,-120},PortalDesk::board().placed && qgetenv("XDG_CURRENT_DESKTOP")=="KDE"?0:1000);
    hears("a key",{{Action::KeyDown,0,0,Qt::Key_A},{Action::KeyUp,0,0,Qt::Key_A}},{"key 65 a","up 65"});
    hears("with Shift",{{Action::KeyDown,0,0,Qt::Key_Shift},{Action::KeyDown,0,0,Qt::Key_A},{Action::KeyUp,0,0,Qt::Key_A},{Action::KeyUp,0,0,Qt::Key_Shift}},
          {"key 16777248 ","key 65 A","up 65","up 16777248"});
    hears("with Control",{{Action::KeyDown,0,0,Qt::Key_Control},{Action::KeyDown,0,0,Qt::Key_C},{Action::KeyUp,0,0,Qt::Key_C},{Action::KeyUp,0,0,Qt::Key_Control}},
          {"key 16777249 ",QString("key 67 %1").arg(QChar(3)),"up 67","up 16777249"});
    hears("arrows and function keys",{{Action::KeyDown,0,0,Qt::Key_Left},{Action::KeyUp,0,0,Qt::Key_Left},{Action::KeyDown,0,0,Qt::Key_F5},{Action::KeyUp,0,0,Qt::Key_F5}},
          {"key 16777234 ","up 16777234","key 16777268 ","up 16777268"});
    hears("everything let go",{{Action::KeyDown,0,0,Qt::Key_B},{Action::Release}},{"key 66 b","up 66"});
    window.line.setFocus();window.line.clear();
    const QString text="Hello, World! 12:30 (a+b)*c_d";
    for (const auto c:text.toUcs4()) inject(d,{Action::Text,0,0,qint32(c)});
    until(2500,[&]{return window.line.text()==text;});
    test(window.line.text()==text,"typed: "+window.line.text());
    window.line.clear();
    // As the keys of an American keyboard come, with what each one makes there.
    auto around=KeyMapper::Surroundings::here();
    KeyMapper mapper(&around);
    QSet<int> held;
    const auto press=[&](Input e){
        for (const auto &out:mapper.translate(e,[&](int m){return held.contains(m);})) {
            if (out.action==Action::KeyDown) held.insert(out.code);
            if (out.action==Action::KeyUp) held.remove(out.code);
            inject(d,out);
        }
    };
    const QString sentence="Zebra & yak @ {home}~#1/2";
    for (const auto c:sentence) {
        const char32_t u=c.unicode();
        const bool shift=c.isUpper() || QString("~!@#$%^&*()_+{}|:\"<>?").contains(c);
        const int code=c.isLetter()?c.toUpper().unicode():int(u);
        if (shift) press(Input::key(Action::KeyDown,Qt::Key_Shift,0,KeyboardKind::PC));
        press(Input::key(Action::KeyDown,code,u,KeyboardKind::PC));press(Input::key(Action::KeyUp,code,u,KeyboardKind::PC));
        if (shift) press(Input::key(Action::KeyUp,Qt::Key_Shift,0,KeyboardKind::PC));
    }
    until(2500,[&]{return window.line.text()==sentence;});
    test(window.line.text()==sentence,"from an American keyboard: "+window.line.text());
    // Nothing stays pressed after the end.
    window.setFocus();window.heard.clear();
    inject(d,{Action::KeyDown,0,0,Qt::Key_W});spot({400,400},{Action::Down,0,0,1});
    until(1000,[&]{return window.heard.size()>=2;});
    shot.reset();
    const_cast<std::shared_ptr<PortalDesk> &>(desk).reset();
    until(1500,[&]{return window.heard.size()>=4;});
    test(window.heard.contains("up 87") && window.heard.contains("release 1"),"after the end: "+window.heard.join(", "));
    clock.restart();
    if (PortalDesk::promised(true)) {
        shot=capture(d,60,{});
        test(next(8000),QString("the promise of the desktop: a picture without a question after %1 ms").arg(clock.elapsed()));
        shot.reset();
    } else qInfo()<<"The desktop promised nothing, so it asks each time.";
    qInfo()<<(failed?"Some of it does not work.":"All of it works on this desktop.");
    return failed;
}
// A whole session between two ends of this process: what the viewer sees, does and is told.
// "stop" waits until someone or something ends the sharing.
static int visit(const QStringList &words) {
    int failed=0;
    const auto test=[&](bool ok,const QString &what){(ok?qInfo():qWarning()).noquote()<<(ok?"ok    ":"FAILED")<<what;failed+=!ok;return ok;};
    const auto place=[](const QString &n){return QDir::temp().filePath("FluxPortalCheck-"+QString(n).replace('/','-'));};
    PortalDesk::parts().kept=[place](const QString &n){QFile file(place(n));return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();};
    PortalDesk::parts().keep=[place](const QString &n,const QByteArray &data){
        QFile file(place(n));
        return data.isEmpty()?file.remove():file.open(QIODevice::WriteOnly) && file.write(data)==data.size();
    };
    Config cfg;
    cfg.mode=Mode::Weave;cfg.fps=30;cfg.control=true;cfg.screens=displays();
    if (cfg.screens.size()!=1 || !cfg.screens[0].portal) {qWarning()<<"This is no desktop with a portal.";return 2;}
    QString why;
    qInfo().noquote()<<"This desktop lets others work here:"<<requestPermissions(true,why)<<why;
    for (int round=0;round<2;++round) {
        Link host,viewer;
        QElapsedTimer clock;clock.start();
        QStringList news;
        QString end,hostEnd;
        QImage picture;
        QSize size;
        int pictures=0;
        bool over=false,hostOver=false,lost=false;
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::controlRevoked,&host,[&]{lost=true;});
        QObject::connect(&viewer,&Link::desktopNews,&viewer,[&](int,Link::DesktopNews n){
            const char *names[]={"","asks","shared","unanswered","turned down","stopped","no control"};
            news<<names[int(n)];qInfo().noquote()<<QString("%1 ms: the viewer hears \"%2\"").arg(clock.elapsed()).arg(names[int(n)]);
        });
        QObject::connect(&viewer,&Link::displayResized,&viewer,[&](int,flux::Display d){size=d.pixels;qInfo()<<clock.elapsed()<<"ms: a size of"<<size;});
        QObject::connect(&viewer,&Link::frame,&viewer,[&](int i,Picture p){picture=p.image();++pictures;viewer.presented(i,p.sequence);});
        QObject::connect(&viewer,&Link::finished,&viewer,[&](QString t){over=true;end=t;});
        QObject::connect(&host,&Link::finished,&host,[&](QString t){hostOver=true;hostEnd=t;});
        host.host(cfg,QHostAddress::LocalHost,0);
        if (!test(until(95000,[&]{return pictures || over || hostOver;}) && pictures,"a picture came after "+QString::number(clock.elapsed())+" ms")) {
            until(1500,[&]{return over && hostOver;});
            qInfo().noquote()<<"The viewer is told:"<<end<<"\nThe host is told:"<<hostEnd;
            return failed;
        }
        if (round) {test(clock.elapsed()<4000 && !news.contains("asks"),"the second visit asks nobody");}
        const auto shared=[]{const auto desk=PortalDesk::find("portal",true);return desk?desk->size():QSize();}();
        test(!shared.isEmpty() && until(3000,[&]{return picture.size()==shared;}),QString("the picture has the size of the shared screen: %1x%2").arg(picture.width()).arg(picture.height()));
        Paper window;
        window.showFullScreen();
        until(1800,[]{return false;});
        const auto seen=[&](int i){const QColor c(picture.pixel(picture.width()*(1+2*(i%2))/4,picture.height()*(1+2*(i/2))/4)),w(Paper::colors[i]);
            return std::abs(c.red()-w.red())<4 && std::abs(c.green()-w.green())<4 && std::abs(c.blue()-w.blue())<4;};
        test(seen(0) && seen(1) && seen(2) && seen(3),"the viewer sees the window");
        const auto spot=[&](QPointF p,Input e){
            e.x=quint16(qRound((p.x()+.5)/window.width()*65535));e.y=quint16(qRound((p.y()+.5)/window.height()*65535));
            viewer.input(0,e);
        };
        spot({5,5},{Action::Move});until(500,[]{return false;});
        const QPointF p(window.width()*.7,window.height()*.6);
        spot(p,{Action::Move});
        test(until(1500,[&]{return (window.at-p).manhattanLength()<4;}),QString("the pointer at %1,%2 went to %3,%4").arg(p.x()).arg(p.y()).arg(window.at.x()).arg(window.at.y()));
        spot(p,{Action::Down,0,0,1});spot(p,{Action::Up,0,0,1});
        test(until(1500,[&]{return window.heard.contains("press 1") && window.heard.contains("release 1");}),"a click");
        for (const auto a:{Action::KeyDown,Action::KeyUp}) {Input e{a};e.code=Qt::Key_G;viewer.input(0,e);}
        test(until(1500,[&]{return window.heard.contains("up 71");}),"a key: "+window.heard.join(", "));
        test(!lost && !over && !hostOver,"the session goes on");
        if (round==0 && words.contains("stop")) {
            QFile ready("/tmp/visit.ready");(void)ready.open(QIODevice::WriteOnly);ready.close();
            test(until(20000,[&]{return over && hostOver;}),"the end of the sharing ends the session");
            qInfo().noquote()<<"The viewer is told:"<<end<<"\nThe host is told:"<<hostEnd;
            test(news.last()=="stopped" && !end.isEmpty() && end!=hostEnd,"both hear why");
            window.hide();until(800,[]{return false;});
            continue;
        }
        viewer.stop();host.stop();window.hide();until(800,[]{return false;});
        test(!PortalDesk::find("portal",true),"nothing is shared after the visit");
    }
    qInfo()<<(failed?"Something does not work.":"A whole visit works on this desktop.");
    return failed;
}
int main(int argc,char **argv) {
    if (argc>1 && !std::strcmp(argv[1],"--visit")) {
        QApplication app(argc,argv);
        QCoreApplication::setOrganizationName("FluxDesk");QCoreApplication::setApplicationName("FluxPortalCheck");
        qRegisterMetaType<Config>();
        return visit(app.arguments().mid(2));
    }
    if (argc>1 && !std::strcmp(argv[1],"--real")) {
        QApplication app(argc,argv);
        QCoreApplication::setOrganizationName("FluxDesk");QCoreApplication::setApplicationName("FluxPortalCheck");
        return real(app.arguments().mid(2));
    }
    QCoreApplication app(argc,argv);
    QThread server;
    QProcess daemon;
    int result=0;
    try {
        places();aiming();keyboards();hands();
        qInfo()<<"Places, keys and what a viewer does, in the words of the portal: passed";
        const auto program=QStandardPaths::findExecutable("dbus-daemon");
        if (program.isEmpty()) {qInfo()<<"Skipped the portal itself: this system has no dbus-daemon.";return 77;}
        qDBusRegisterMetaType<Pair>();qDBusRegisterMetaType<Stream>();qDBusRegisterMetaType<QList<Stream>>();
        QTemporaryDir dir;
        QFile config(dir.filePath("bus.conf"));
        check(dir.isValid() && config.open(QIODevice::WriteOnly),"no place for the bus");
        config.write("<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\" \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">"
                     "<busconfig><type>session</type><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth><policy context=\"default\">"
                     "<allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>");
        config.close();
        daemon.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        daemon.start(program,{"--config-file="+config.fileName(),"--nofork","--print-address=1"});
        check(daemon.waitForReadyRead(10000),"the bus does not start");
        address=QString::fromUtf8(daemon.readLine()).trimmed();
        portal=new FakePortal;
        portal->moveToThread(&server);server.start();
        auto bus=QDBusConnection::connectToBus(address,"fake");
        if (!bus.isConnected()) qWarning().noquote()<<address<<bus.lastError().message();
        check(bus.isConnected() && bus.registerVirtualObject(desktop,portal,QDBusConnection::SubPath) && bus.registerService(name),"the portal does not start");
        for (const auto &[what,part]:std::initializer_list<std::pair<const char *,void(*)()>>{{"Using a screen",&working},{"One after the other",&order},{"Only watching",&watching},{"Several visitors",&company},
                 {"Promises of the desktop",&promises},{"No, nobody, and the end",&refusals},{"Wrong answers",&malformed},{"The desktop's own channel",&direct},{"A portal without control",&without}}) {
            QElapsedTimer clock;clock.start();
            part();
            qInfo()<<what<<"passed in"<<clock.elapsed()<<"ms";
        }
        // The desktop goes away with everything on it.
        prepare();
        const auto desk=PortalDesk::enter(wish(true));
        check(shared(desk),"no screen");
        bus.unregisterService(name);
        check(ended(desk,PortalDesk::End::Broken),"it goes on without the portal");
        qInfo()<<"All portal checks passed";
    } catch (const std::exception &e) {qCritical()<<"FAILED:"<<e.what();result=1;}
    server.quit();server.wait();
    QDBusConnection::disconnectFromBus("fake");
    daemon.kill();daemon.waitForFinished(3000);
    return result;
}
