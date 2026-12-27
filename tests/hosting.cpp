// An Android phone as the host, without a phone. Built with -DFLUX_MOBILE=ON
// on a Mac and run with the offscreen platform, each part by itself:
//   --input   mouse, wheel and keys as strokes of a finger, text and buttons,
//             one after the other, and nothing of it once the owner is asked
//   --page    the page: what someone gets, the code, the digits, taking control
//             back, turning the phone, and stopping it from every side
//   --visits  devices that may come back, several at once, and their end
//   --shots <dir>  a picture of each state of the page
#include "collaboration.h"
#include "connect.h"
#include "hosting.h"
#include "hostingpage.h"
#include "hostinginput.h"
#include "link.h"
#include "media.h"
#include "phone.h"
#include "phonewidgets.h"
#include "relays.h"
#include "sheet.h"
#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QDir>
#include <QLabel>
#include <QMutex>
#include <QPainter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSettings>
#include <QSslSocket>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <stdexcept>

using namespace flux;
using namespace flux::hosting;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
template<class F> bool until(int ms,F done) {return QTest::qWaitFor(done,ms);}
double length(QPointF p) {return std::hypot(p.x(),p.y());}

// Plays the pieces as Android does, and checks that they fit together.
struct Player {
    Finger f;
    QSize size{1080,2400};
    qint64 now=1000,busy=-1;
    bool down=false,going=false;
    QPointF where;
    struct Stroke {QPointF from,to;qint64 at=0,lifted=0,movedAt=0;double way=0;int fingers=1;};
    QList<Stroke> strokes;
    std::function<bool()> well=[]{return true;};
    Player() {f.setScreen(size,2.625);}
    void step() {
        if (busy>=0 && now>=busy) {
            busy=-1;
            const bool ok=well();
            if (!ok) down=false; // Android lifts it.
            else if (!going) {down=false;strokes.last().lifted=now;}
            f.done(ok,now);
        }
        int wait=-1;
        if (busy>=0) return check(!f.next(now,wait),"a piece before the last one was done");
        if (const auto p=f.next(now,wait)) {
            check(!p->path.isEmpty() && p->ms>0 && p->ms<=200,"an impossible piece");
            check(p->begins!=down,"a finger came down twice, or moved without being there");
            for (const auto *path:{&p->path,&p->other}) for (const auto &at:*path)
                check(at.x()>=0 && at.y()>=0 && at.x()<=size.width()-1 && at.y()<=size.height()-1,"outside the screen");
            if (p->begins) strokes.append({p->path.first(),p->path.first(),now,0,now,0,p->other.isEmpty()?1:2});
            else check(p->path.first()==where,"a stroke does not go on where it was");
            // Android gives up on a stroke that goes on without getting to another pixel.
            check(p->begins || !p->goesOn || p->path.first().toPoint()!=p->path.last().toPoint(),"a stroke goes on and gets nowhere");
            auto &s=strokes.last();
            for (int i=1;i<p->path.size();++i) if (const double d=length(p->path[i]-p->path[i-1]);d>0) {s.way+=d;s.movedAt=now+p->ms;}
            where=s.to=p->path.last();down=true;going=p->goesOn;
            busy=now+p->ms+2;
        } else check(wait<0 || wait<=200,"waits for too long");
    }
    void run(qint64 ms) {for (const auto end=now+ms;now<end;++now) step();}
};
void sizes() {
    const QList<QSize> phones{{1080,2400},{1080,2340},{1440,3200},{1440,3120},{1344,2992},{1080,1920},{720,1600},{1600,2560},{1812,2176},{904,2316},{320,640},{2000,1200},{1080,2408},{480,854}};
    for (const auto &s:phones) {
        const auto p=pictureSize(s);
        check(p.width()%16==0 && p.height()%16==0 && p.width()>=64 && p.height()>=64,"a size that encoders dislike");
        check(qint64(p.width())*p.height()<=1300000 && p.width()<=s.width() && p.height()<=s.height()+15,"a picture is too large");
        check(pictureSize(s.transposed())==p.transposed(),"turning a phone gives another size");
        const double shape=double(p.width())/p.height()*s.height()/s.width();
        check(shape>.985 && shape<1.015,"a picture has another shape");
        check(qint64(p.width())*p.height()>=qMin(1300000ll,qint64(s.width())*s.height())*.72,"a picture is much smaller than it could be");
        // Every corner is where the viewer sees it.
        const auto at=placeIn(p,s);
        const auto spot=[&](QPointF there){return spotIn(quint16(qRound(there.x()*65535/(p.width()-1))),quint16(qRound(there.y()*65535/(p.height()-1))),p,s);};
        const double one=double(s.width())/at.width();
        check(length(spot(at.topLeft()))<=2*one && length(spot(at.bottomRight()-QPointF(1,1))-QPointF(s.width()-1,s.height()-1))<=2*one,"a corner is somewhere else");
        check(length(spot(at.center()-QPointF(.5,.5))-QPointF(s.width()/2.,s.height()/2.))<=one,"the middle is somewhere else");
        const auto first=spotIn(0,0,p,s),end=QPointF(s.width()-1,s.height()-1)-spotIn(65535,65535,p,s);
        check(first.x()>=0 && first.y()>=0 && end.x()>=0 && end.y()>=0 && qMax(length(first),length(end))<=1.5*one,"a black edge is not the nearest pixel");
    }
    check(pictureSize({}).isEmpty() && placeIn({},{10,10}).isEmpty() && spotIn(1,1,{},{}).isNull(),"nothing has a size");
}
void shape() {
    const QSize up(1080,2400),side(2400,1080);
    const qint64 ms=1000;
    Shape s;
    check(s.seen(5).isEmpty() && s.set(up,420,10) && !s.set(up,420,20) && s.held()==up && s.seen(20)==up && s.density()==2.625,"the first shape does not count at once");
    // Turned: a finger needs it now, and whoever looks gets it once it stays.
    check(s.set(side,420,5000*ms) && s.held()==side && s.seen(5000*ms)==up && s.seen(5149*ms)==up && s.seen(5150*ms)==side,"a turned phone");
    // And right back, which nobody who looks should notice.
    s.set(up,420,8000*ms);check(s.seen(8100*ms)==side,"too early");
    s.set(side,420,8140*ms);check(s.held()==side && s.seen(8200*ms)==side && s.seen(9000*ms)==side,"a phone that is turned and right back changed");
    // However often it is turned, each shape lasts long enough to follow it, and the last one always arrives.
    QRandomGenerator any(5);
    QSize was=s.seen(9000*ms);
    qint64 now=9000*ms,at=0;
    int changes=0;
    for (int i=0;i<4000;++i) {
        if (!any.bounded(8)) s.set(s.held()==up?side:up,420,now);
        now+=any.bounded(1,60)*ms;
        if (const auto next=s.seen(now);next!=was) {check(now-at>=Shape::lasts,"a shape goes before everyone could follow");was=next;at=now;++changes;}
    }
    check(changes>10 && s.seen(now+Shape::lasts)==s.held(),"it never changes, or not to the last one");
}
void finger() {
    const double dp=2.625;
    {
        // A click that arrives all at once is still a tap, and two of them are a double tap.
        Player p;
        for (int i=0;i<2;++i) {p.f.press({500,900},p.now);p.f.lift({500,900},p.now);}
        p.run(400);
        check(p.strokes.size()==2 && p.strokes[0].way==0 && p.strokes[0].from==QPointF(500,900) && p.f.resting() && !p.down,"two clicks are not two taps");
        const auto first=p.strokes[0].lifted-p.strokes[0].at,apart=p.strokes[1].at-p.strokes[0].lifted;
        check(first>=20 && first<200 && apart>=40 && apart<200,"Android would not see a double tap");
    }
    {
        // Held down as long as over there.
        Player p;
        p.f.press({300,300},p.now);p.run(900);
        check(p.down && p.strokes.size()==1,"a held button let go");
        p.f.lift({300,300},p.now);p.run(100);
        check(!p.down && p.strokes[0].lifted-p.strokes[0].at>=900 && p.strokes[0].way==0,"a long touch");
    }
    {
        // A drag follows, arrives, and is not far behind.
        Player p;
        p.f.press({100,2000},p.now);
        for (int i=1;i<=60;++i) {p.run(8);p.f.move({100.+10*i,2000.-20*i},p.now);check(i<8 || length(p.where-QPointF(100+10*i,2000-20*i))<250,"the finger is far behind the pointer");}
        p.f.lift({700,800},p.now);const auto let=p.now;p.run(200);
        check(p.strokes.size()==1 && p.strokes[0].to==QPointF(700,800) && !p.down && p.strokes[0].lifted-let<70,"a drag does not end where it should, or late");
        check(p.strokes[0].lifted-p.strokes[0].movedAt<40,"a swing lost its speed");
    }
    {
        // Someone holds it down, trembles, and goes very slowly. It stays one stroke, and arrives.
        Player p;
        p.f.press({300.4,300.4},p.now);p.run(60);
        for (int i=0;i<40;++i) {p.f.move({300.+i%2,300},p.now);p.f.move({300,300},p.now);p.run(7);}
        for (int i=1;i<=400;++i) {p.f.move({300+.1*i,300+.05*i},p.now);p.run(5);}
        check(p.down && p.strokes.size()==1 && length(p.where-QPointF(340,320))<2,"a slow drag is over before it began");
        p.f.lift({340,320},p.now);p.run(100);
        check(!p.down && p.strokes.size()==1 && p.strokes[0].to==QPointF(340,320),"a slow drag does not arrive");
    }
    {
        // Moving without a button moves nothing. Beside the screen is its edge.
        Player p;
        p.f.move({5,5},p.now);p.run(50);check(p.strokes.isEmpty(),"a pointer became a finger");
        p.f.press({-50,99999},p.now);p.f.move({99999,-3},p.now);p.f.lift({99999,-3},p.now);p.run(200);
        check(p.strokes.size()==1 && p.strokes[0].from==QPointF(0,2399) && p.strokes[0].to==QPointF(1079,0),"a stroke left the screen");
    }
    for (const int turn:{120,-120,30,-600,-2400}) {
        // The wheel drags the content along, from where the pointer is, and leaves it at rest.
        Player p;
        p.f.wheel({540,1200},turn,false,p.now);p.run(2500);
        double way=0;
        for (const auto &s:p.strokes) {
            const auto went=s.to-s.from;
            check(went.x()==0 && (went.y()>0)==(turn>0) && qAbs(qAbs(went.y())-s.way)<1,"the wheel goes the wrong way");
            check(s.lifted-s.movedAt>=40,"the content keeps sliding");
            way+=s.way-8*dp;
        }
        check(!p.strokes.isEmpty() && qAbs(way-qAbs(turn)/120.*64*dp)<3*p.strokes.size() && p.f.resting(),"the wheel went another distance");
        if (qAbs(turn)<=120) check(p.strokes.size()==1 && p.strokes[0].from==QPointF(540,1200),"one turn takes more than one stroke, or starts elsewhere");
    }
    {
        // Turning on goes on with the same stroke, and near an edge there is room.
        Player p;
        for (int i=0;i<4;++i) {p.f.wheel({540,2380},120,false,p.now);p.run(40);}
        p.run(600);
        double way=0;for (const auto &s:p.strokes) way+=s.way-8*dp;
        check(p.strokes.size()<=2 && qAbs(way-4*64*dp)<8,"several turns near the edge");
        for (const auto &s:p.strokes) check(s.from.y()>=40*dp && s.from.y()<=2400-40*dp,"starts where Android has gestures of its own");
        Player q;
        q.f.wheel({540,1200},-120,true,q.now);q.run(400);
        check(q.strokes.size()==1 && q.strokes[0].to.y()==1200 && q.strokes[0].to.x()<540,"sideways");
        // A drag wins over the wheel.
        q.f.press({200,200},q.now);q.run(20);q.f.wheel({540,1200},120,false,q.now);q.f.pinch({540,1200},120);q.run(300);
        check(q.strokes.size()==2 && q.down,"the wheel took the finger from a drag");
        q.f.lift({200,200},q.now);q.run(100);
        // Another place is another list.
        q.f.wheel({540,600},120,false,q.now);q.run(30);q.f.wheel({540,1900},120,false,q.now);q.run(600);
        check(q.strokes.size()==4 && qAbs(q.strokes[3].from.y()-1900)<250,"the wheel stayed at the first place");
    }
    for (const int turn:{120,-120,99999}) {
        Player p;
        p.f.pinch({30,2390},turn);
        int wait=0;const auto piece=p.f.next(p.now,wait);
        check(piece && piece->other.size()==2 && piece->begins && !piece->goesOn,"a pinch needs two fingers");
        const double before=length(piece->path[0]-piece->other[0]),after=length(piece->path[1]-piece->other[1]);
        check((after>before)==(turn>0) && qMin(before,after)>60*dp,"a pinch in the wrong direction, or too small for Android");
        for (const auto &at:piece->path+piece->other) check(at.y()>=0 && at.y()<=2399,"a pinch left the screen");
    }
    {
        // Whoever leaves takes the finger along.
        Player p;
        p.f.press({300,300},p.now);p.run(100);p.f.letGo();p.run(100);
        check(!p.down && p.f.resting(),"the finger stayed after its owner left");
        // The phone was turned under it.
        p.f.press({300,300},p.now);p.run(50);p.f.setScreen({2400,1080},dp);p.run(100);
        check(!p.down && p.f.resting(),"the finger stayed on a turned phone");
    }
    {
        // Someone at the phone touches it, which ends our stroke. The rest of the drag is nothing.
        Player p;
        p.f.press({300,300},p.now);p.run(30);
        p.well=[]{return false;};p.f.move({310,310},p.now);p.run(60);p.well=[]{return true;};
        const auto before=p.strokes.size();
        p.f.move({400,400},p.now);p.f.lift({400,400},p.now);p.run(100);
        check(p.strokes.size()==before && p.f.resting(),"half of a stroke went on");
        p.f.press({10,10},p.now);p.f.lift({10,10},p.now);p.run(200);
        check(p.strokes.size()==before+1,"the next tap is gone");
    }
    {
        // Far more than anyone does, in any order.
        Player p;
        for (int i=0;i<20000;++i) {p.f.press({double(i%1000),5},p.now);p.f.lift({3,double(i%2000)},p.now);p.f.wheel({9,9},120*(i%3-1),i%2,p.now);p.f.pinch({9,9},120);}
        p.run(8000);
        check(p.f.resting() && !p.down && p.strokes.size()<60,"a flood keeps the finger busy for ever");
        QRandomGenerator any(7);
        Player q;
        q.well=[&]{return any.bounded(40)!=0;};
        for (int i=0;i<40000;++i) {
            const QPointF at(any.bounded(1300)-100,any.bounded(2700)-100);
            switch (any.bounded(12)) {
            case 0: q.f.press(at,q.now);break;
            case 1: case 2: q.f.lift(at,q.now);break;
            case 3: q.f.wheel(at,any.bounded(-900,900),any.bounded(2),q.now);break;
            case 4: q.f.pinch(at,any.bounded(-300,300));break;
            case 5: if (!any.bounded(20)) q.f.letGo();break;
            default: q.f.move(at,q.now);
            }
            q.run(any.bounded(12));
        }
        q.f.letGo();q.run(3000);
        check(q.f.resting() && !q.down,"the finger never rests after all that");
    }
}
void keys() {
    using W=KeyAct::What;
    const auto down=[](int code){return Input{Action::KeyDown,0,0,code};};
    const auto up=[](int code){return Input{Action::KeyUp,0,0,code};};
    const auto write=[](const char *s){return QList<KeyAct>{KeyAct::write(QString::fromUtf8(s))};};
    Keyboard k;
    check(k.take({Action::Text,0,0,0x1f600})==write("\xf0\x9f\x98\x80") && k.take({Action::Text,0,0,0xd800}).isEmpty() && k.take({Action::Text,0,0,7}).isEmpty(),"text");
    // Letters and signs of earlier viewers, which send keys.
    check(k.take(down(Qt::Key_A))==write("a") && k.take(up(Qt::Key_A)).isEmpty(),"a letter");
    k.take(down(Qt::Key_Shift));
    check(k.take(down(Qt::Key_A))==write("A") && k.take(down(Qt::Key_1))==write("!") && k.take(down(Qt::Key_Slash))==write("?") && k.take(down(Qt::Key_Exclam))==write("!") &&
          k.take(down(Qt::Key_7|keypadFlag))==write("7"),"Shift");
    k.take(up(Qt::Key_Shift));k.take(down(Qt::Key_CapsLock));k.take(up(Qt::Key_CapsLock));
    check(k.take(down(Qt::Key_B))==write("B") && k.take(down(Qt::Key_1))==write("1"),"Caps Lock");
    k.take(down(Qt::Key_CapsLock));
    check(k.take(down(Qt::Key_Space))==write(" ") && k.take(down(Qt::Key_Return))==QList{KeyAct::press(66)} && k.take(down(Qt::Key_Enter|keypadFlag))==QList{KeyAct::press(66)} &&
          k.take(down(Qt::Key_Backspace))==QList{KeyAct::press(67)} && k.take(down(Qt::Key_Left))==QList{KeyAct::press(21)} && k.take(down(Qt::Key_F5))==QList{KeyAct::press(135)},"keys");
    // Shortcuts keep their modifiers, and nothing is typed.
    k.take(down(Qt::Key_Control));
    check(k.controlHeld() && k.take(down(Qt::Key_V))==QList{KeyAct::press(50,0x3000)} && k.take(down(Qt::Key_Comma)).isEmpty(),"Ctrl+V");
    k.take(down(Qt::Key_Shift));check(k.take(down(Qt::Key_Right))==QList{KeyAct::press(22,0x3041)},"Ctrl+Shift+Right");
    k.take({Action::Release});check(!k.controlHeld() && k.take(down(Qt::Key_V))==write("v"),"a modifier stayed after its owner left");
    // The phone's own buttons.
    const auto act=[](PhoneAct a){return QList{KeyAct::act(a)};};
    check(k.take(down(Qt::Key_Escape))==act(PhoneAct::Back) && k.take(up(Qt::Key_Escape)).isEmpty() && k.take(down(Qt::Key_VolumeUp))==act(PhoneAct::VolumeUp),"Escape is Back");
    check(k.take(down(Qt::Key_Meta)).isEmpty() && k.take(up(Qt::Key_Meta))==act(PhoneAct::Home),"the system key alone is Home");
    k.take(down(Qt::Key_Meta));check(k.take(down(Qt::Key_D)).isEmpty() && k.take(up(Qt::Key_Meta)).isEmpty(),"a shortcut of the other system");
    k.take(down(Qt::Key_Alt));check(k.take(down(Qt::Key_Tab))==act(PhoneAct::Recents),"Alt+Tab");k.take(up(Qt::Key_Alt));
    // Anything else is nothing, and nothing breaks.
    for (int code:{0,-1,int(0x80000000),0x7fffffff,int(Qt::Key_MediaPlay),int(Qt::Key_unknown)}) check(k.take(down(code)).isEmpty() && androidKey(code)<1200,"an unknown key did something");
    QSet<int> seen;
    for (int code=0x20;code<0x7f;++code) if (const int n=androidKey(code);n>=0) {check(!seen.contains(n),"two keys share a number");seen.insert(n);}

    // Text in a field, for Android 12 and earlier.
    const auto after=[](Field f,const KeyAct &a){edit(f,a);return f;};
    const auto at=[](const char *s,int from,int to,bool lines=false){return Field{QString::fromUtf8(s),from,to,lines};};
    check(after(at("ac",1,1),KeyAct::write("b"))==at("abc",2,2) && after(at("abc",0,3),KeyAct::write("x"))==at("x",1,1) && after(at("abc",3,1),KeyAct::write("-"))==at("a-",2,2),"typing");
    check(after(at("abc",2,2),KeyAct::press(67))==at("ac",1,1) && after(at("abc",0,0),KeyAct::press(67))==at("abc",0,0) && after(at("abc",1,3),KeyAct::press(67))==at("a",1,1),"Backspace");
    check(after(at("a\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7",9,9),KeyAct::press(67)).text=="a","half of a character is left");
    check(after(at("abc",1,1),KeyAct::press(112))==at("ac",1,1) && after(at("one two",7,7),KeyAct::press(67,0x3000)).text.trimmed()=="one","Delete, and a word");
    check(after(at("abc",2,2),KeyAct::press(21))==at("abc",1,1) && after(at("abc",0,2),KeyAct::press(22))==at("abc",2,2) && after(at("abc",1,1),KeyAct::press(22,0x41))==at("abc",1,2),"the arrows");
    check(after(at("ab\ncd",4,4),KeyAct::press(122))==at("ab\ncd",3,3) && after(at("ab\ncd",0,0),KeyAct::press(123))==at("ab\ncd",2,2) && after(at("ab",1,1),KeyAct::press(29,0x3000))==at("ab",0,2),"Home, End and all of it");
    Field one=at("ab",1,1),two=at("ab",1,1,true);
    check(!edit(one,KeyAct::press(66)) && one==at("ab",1,1) && edit(two,KeyAct::press(66)) && two.text=="a\nb","Enter");
    Field odd{"ab",-5,99};check(edit(odd,KeyAct::write("x")) && odd.text=="x","a selection outside the text");
    check(!edit(one,KeyAct::press(19)) && !edit(one,KeyAct::act(PhoneAct::Back)),"a key that changes nothing");
    Q_UNUSED(W::Text);
}
// The phone, made up.
std::atomic<int> across{1080},down{2400};
struct MadeUp final : HostPhone {
    std::atomic<bool> can{true};
    std::optional<No> deny;
    int begun=0,over=0,settings=0;
    bool hears=true,busy=false,asksSound=false;
    QString told,called;
    QMutex guard;
    QList<Piece> pieces;
    QList<KeyAct> acts;
    QStringList done;                       // Both, in order.
    int keyMs=0,open=0,most=0,halts=0,round=0;
    bool stuck=false;                       // It does not say that nothing moves any more.
    void begin(bool sound) override {++begun;asksSound=sound;QTimer::singleShot(0,this,[this]{if (deny) emit refused(*deny);else emit began();});}
    void end() override {++over;}
    void tell(const QString &text) override {told=text;}
    void call(const QString &title,const QString &) override {called=title;}
    QSize held() const override {return {across,down};}
    QVector<Display> displays() const override {
        const QSize s(across,down);
        return {{"phone","Screen",QRect(QPoint(),s),pictureSize(s)}};
    }
    double density() const override {return 2.625;}
    bool controllable() const override {return can;}
    struct Picture final : Capture {
        QImage image;int n=0;
        explicit Picture(QSize s):image(s,QImage::Format_RGB32) {
            image.fill(QColor(24,28,36));QPainter p(&image);p.fillRect(QRect(40,120,s.width()-80,160),QColor(70,120,220));
        }
        bool acquire(int) override {
            if (pictureSize({across,down})!=image.size()) throw std::runtime_error("The phone was turned.");
            QThread::msleep(5);image.setPixel(0,0,qRgb(++n%256,1,2));return true;
        }
        QImage pixels() override {return image;}
        void release() override {}
    };
    bool leaks() const override {return true;} // As before Android 12.
    CaptureFactory capture() const override {return +[](const Display &d,int,Sound){return std::unique_ptr<Capture>(std::make_unique<Picture>(d.pixels));};}
    bool hearable() const override {return hears;}
    struct Tone final : Audio {
        std::atomic<bool> on{true};std::thread t;
        bool start(Sound send) override {t=std::thread([this,send]{while (on) {send(QByteArray(1920,'\x11'));QThread::msleep(10);}});return true;}
        ~Tone() override {on=false;if (t.joinable()) t.join();}
    };
    std::unique_ptr<Audio> sound() override {return std::make_unique<Tone>();}
    int buttons() const override {return (1<<phoneActs)-1;}
    void openSettings() override {++settings;}
    void openAppInfo() override {}
    void openNotifications() override {}
    void occupied(bool on) override {busy=on;}
    // Its answers come from the thread of the windows, as they do in Android.
    QList<bool> pending;                    // What it works on: a piece, or a key.
    void answer(bool piece,bool well) {
        pending.removeOne(piece);
        {QMutexLocker lock(&guard);--open;}
        if (piece) emit played(well);else emit typed();
    }
    void work(bool piece,int ms) {
        QMetaObject::invokeMethod(this,[this,piece,ms]{
            pending.append(piece);
            QTimer::singleShot(ms,this,[this,piece,mine=round]{if (mine==round) answer(piece,true);});
        });
    }
    void play(const Piece &p) override {
        {QMutexLocker lock(&guard);pieces.append(p);most=qMax(most,++open);if (p.begins) done.append("tap");}
        work(true,p.ms);
    }
    void type(const KeyAct &a) override {
        {QMutexLocker lock(&guard);acts.append(a);most=qMax(most,++open);done.append(a.what==KeyAct::What::Text?a.text:a.what==KeyAct::What::Key?QString::number(a.key):"button");}
        work(false,keyMs);
    }
    void halt(int number) override {
        QMetaObject::invokeMethod(this,[this,number]{
            ++halts;++round;
            for (const bool piece:QList<bool>(pending)) answer(piece,false);
            halted=number;
            if (!stuck) emit still(number);
        });
    }
    int halted=0;
    void unstick() {stuck=false;emit still(halted);}
    QList<Piece> strokes() {QMutexLocker lock(&guard);return std::exchange(pieces,{});}
    QList<KeyAct> keys() {QMutexLocker lock(&guard);return std::exchange(acts,{});}
    QStringList all() {QMutexLocker lock(&guard);pieces.clear();acts.clear();return std::exchange(done,{});}
    // Which text arrived until now.
    QString text() {QMutexLocker lock(&guard);QString s;for (const auto &a:acts) s+=a.text;return s;}
    void turn() {const int w=across;across=int(down);down=w;emit turned();}
};
// What someone does, on its way to the phone.
void queue() {
    MadeUp phone;
    PhoneInput hand(&phone,400);
    const auto screen=phone.displays()[0];
    const auto send=[&](Action a,double x,double y,int code){hand.take(screen,{a,quint16(qRound(x*65535)),quint16(qRound(y*65535)),code});};
    const auto click=[&](double x,double y){send(Action::Down,x,y,1);send(Action::Up,x,y,1);};
    const auto type=[&](const char *text){for (const char *c=text;*c;++c) send(Action::Text,0,0,*c);};
    const auto rest=[](int ms){until(ms,[]{return false;});};
    check(until(3000,[&]{return phone.halts==1;}),"it does not begin with a phone at rest");
    rest(100);
    {
        // Text goes to where the tap before it led, however slow the phone is, and it never gets two things at a time.
        phone.keyMs=60;
        type("ab");click(.5,.5);type("cd");click(.2,.2);click(.2,.3);type("e");
        check(until(5000,[&]{QMutexLocker lock(&phone.guard);return phone.done.size()>=6;}),"not all of it arrived");
        rest(200);
        const auto done=phone.all();
        if (done!=QStringList{"ab","tap","cd","tap","tap","e"}) throw std::runtime_error(("text and taps changed places: "+done.join(' ')).toStdString());
        check(phone.most==1,"the phone got the next thing before the last one was done");
    }
    {
        // A flood ends with whoever sends it. What it cannot follow is left out.
        phone.keyMs=5;
        for (int i=0;i<4000;++i) {send(Action::KeyDown,0,0,Qt::Key_Down);if (i%40==0) click(.5,.5);if (i%200==0) rest(1);}
        rest(300);check(phone.most==1 && !phone.all().isEmpty(),"a flood reaches the phone all at once, or not at all");
        send(Action::Release,0,0,0);rest(200);phone.all();rest(200);
        check(phone.all().isEmpty(),"it goes on without anyone");
    }
    {
        // A key that is held down stops when it is let go, also where the phone is slow. Each press for itself counts.
        phone.keyMs=60;
        for (int i=0;i<200;++i) {send(Action::KeyDown,0,0,Qt::Key_Down);rest(4);}
        send(Action::KeyUp,0,0,Qt::Key_Down);
        check(phone.all().size()>3,"a key that is held down does not repeat");
        rest(400);check(phone.all().size()<=2,"it goes on long after the key was let go");
        for (int i=0;i<9;++i) {send(Action::KeyDown,0,0,Qt::Key_Backspace);send(Action::KeyUp,0,0,Qt::Key_Backspace);}
        QStringList got;
        check(until(4000,[&]{got+=phone.all();return got.size()>=9;}),"presses are missing");
        rest(150);got+=phone.all();check(got.size()==9 && got.count("67")==9,"another number of presses arrived");
    }
    bool said=false,well=false;
    QObject::connect(&hand,&PhoneInput::rests,&phone,[&](bool w){said=true;well=w;});
    for (const bool answers:{true,false}) {
        // A finger is down, one more tap and keys wait, and then its owner is to be asked something.
        phone.keyMs=60;said=false;phone.stuck=true;
        send(Action::Down,.5,.5,1);rest(100);send(Action::Move,.5,.6,0);send(Action::Up,.5,.6,1);click(.5,.9);type("yes");send(Action::KeyDown,0,0,Qt::Key_Return);
        const int before=phone.halts;
        hand.pause(true);
        click(.5,.9);hand.press(PhoneAct::Home);
        check(until(3000,[&]{return phone.halts==before+1;}),"the phone does not hear that it has to stop");
        phone.all();
        for (int i=0;i<20;++i) {click(.5,.9);type("yes");send(Action::KeyDown,0,0,Qt::Key_Return);hand.press(PhoneAct::Home);rest(8);}
        check(!said && phone.all().isEmpty(),"something reaches the phone after it had to stop");
        if (answers) {phone.unstick();check(until(300,[&]{return said;}) && well,"it does not hear that the phone rests");}
        else check(until(3000,[&]{return said;}) && !well,"it waits for ever for a phone that says nothing");
        rest(100);
        // Nothing of all that comes later, and someone new begins with a finger that is up and no key held.
        hand.pause(false);phone.stuck=false;rest(200);
        check(phone.all().isEmpty(),"what was sent before the question happens after it");
        send(Action::Move,.4,.4,0);send(Action::Up,.4,.4,1);click(.3,.3);type("on");
        check(until(3000,[&]{QMutexLocker lock(&phone.guard);return phone.done.size()>=2;}),"it stays off after the question");
        rest(150);check(phone.all()==QStringList{"tap","on"},"it does not begin anew after the question");
    }
    {
        // The question was gone before the phone rested. Input waits until it does.
        phone.stuck=true;said=false;hand.pause(true);hand.pause(false);
        check(until(3000,[&]{return phone.halted && phone.stuck;}),"no halt");
        rest(50);phone.all();click(.5,.5);rest(100);check(phone.all().isEmpty(),"input while the phone still has to stop");
        phone.unstick();rest(50);check(!said,"it reports a question that is gone");
        click(.5,.5);check(until(3000,[&]{return !phone.all().isEmpty();}),"it stays off");
    }
}
void input() {sizes();shape();finger();keys();queue();}
// Someone else's computer.
struct Silent final : Audio {
    std::atomic<int> &heard;
    explicit Silent(std::atomic<int> &n):heard(n) {}
    bool start(Sound) override {return true;}
    void play(const QByteArray &pcm) override {heard+=int(pcm.size());}
};
struct Friend {
    std::atomic<int> heard{0};
    Link link{&capture,[this]{return std::make_unique<Silent>(heard);}};
    QString digits,why;
    QSize shown;
    bool waiting=false,live=false,ended=false,revoked=false;
    int frames=0;
    QColor bar;                             // Where the made-up phone has a blue one.
    Config cfg;
    QByteArray saved;
    PhoneState phone;
    explicit Friend(char who='a') {
        QObject::connect(&link,&Link::verification,&link,[this](const QString &d){digits=d;});
        QObject::connect(&link,&Link::waiting,&link,[this]{waiting=true;});
        QObject::connect(&link,&Link::started,&link,[this](const Config &c,bool){live=true;cfg=c;});
        QObject::connect(&link,&Link::finished,&link,[this](const QString &reason){ended=true;why=reason;});
        QObject::connect(&link,&Link::controlRevoked,&link,[this]{revoked=true;});
        QObject::connect(&link,&Link::phoneOffered,&link,[this](PhoneState s){phone=s;});
        QObject::connect(&link,&Link::displayResized,&link,[this](int,Display d){cfg.screens[0]=d;});
        QObject::connect(&link,&Link::frame,&link,[this](int id,const flux::Picture &p){
            ++frames;shown=p.image().size();bar=p.image().pixelColor(shown.width()/2,shown.height()/12);link.presented(id,p.sequence);
        });
        QObject::connect(&link,&Link::hostSaved,&link,[this](const QByteArray &info){saved=info;});
        link.offerPairing([who](const QByteArray &host,const QByteArray &invitation){return Saved::viewerInfo(Saved::viewerSecret(QByteArray(32,who),host),invitation);});
    }
    void join(const QString &text) {link.joinWithOptions(text,RelayAccess::Disabled);}
    void comeBack(char who,bool local=true) {
        const auto host=Saved::publicKey(Saved::seed(Saved::hostRole(local)));
        link.openSaved(0,Saved::viewerSecret(QByteArray(32,who),host),host,RelayAccess::Disabled,{QHostAddress::LocalHost});
    }
    bool sees(int ms=15000) {const int before=frames;return until(ms,[&]{return ended || frames>before+2;}) && !ended;}
    void click(double x,double y) {
        const quint16 px=quint16(qRound(x*65535)),py=quint16(qRound(y*65535));
        link.input(0,{Action::Move,px,py});link.input(0,{Action::Down,px,py,1});link.input(0,{Action::Up,px,py,1});
    }
    ~Friend() {link.stop();}
};
struct Phone1 {
    Connect window;
    MadeUp *phone=new MadeUp;
    QStackedWidget *pages;
    SharePage *page;
    Hosting *host;
    Phone1() {
        across=1080;down=2400;
        check(!window.findChild<QPushButton *>("sharePhone"),"a device that cannot be shared offers it");
        window.allowSharing(std::unique_ptr<HostPhone>(phone));
        window.resize(412,860);window.show();
        pages=window.findChild<QStackedWidget *>();page=window.findChild<SharePage *>();host=window.shared();
        check(page && host,"there is no page to share this phone");
    }
    template<class T=QPushButton> T *part(const char *name) const {
        auto *w=page->findChild<T *>(name);
        if (!w) throw std::runtime_error(std::string("the page lacks ")+name);
        return w;
    }
    bool sees(const char *name) const {return part<QWidget>(name)->isVisible();}
    void open() {window.findChild<QPushButton *>("sharePhone")->click();check(page->isVisible(),"the page does not open");}
    void start() {part("shareStart")->click();}
    // It takes no touch in the first moment, which was meant for something else.
    void allow() {
        auto *yes=part("shareAllow");
        check(until(3000,[&]{return yes->isEnabled();}),"nobody can agree");
        yes->click();
    }
    // A code, and someone who comes with it and is let in.
    void letIn(Friend &f,bool forGood=false) {
        check(until(15000,[&]{return !host->link().isEmpty();}),"no invitation");
        f.join(host->link());
        check(until(15000,[&]{return host->stage()==Hosting::Stage::Asking || f.ended;}) && !f.ended,"nobody came to the door");
        check(until(5000,[&]{return f.waiting;}) && f.digits==host->digits() && f.digits.size()==6,"the digits differ");
        part<Toggle>("shareAgain")->setChecked(forGood);
        allow();
        check(until(15000,[&]{return f.live || f.ended;}) && f.sees(),"no picture after Allow");
        check(until(5000,[&]{return host->guests().size()>=1 && host->guests().last().live;}),"nobody is in the list");
    }
    // Those who are here, as the page lists them.
    QPushButton *guest(const char *says) {
        QPushButton *b=nullptr;
        check(until(3000,[&]{for (auto *w:page->findChildren<QPushButton *>("shareGuest")) if (!w->isHidden() && (w->accessibleName()+w->accessibleDescription()).contains(says)) b=w;return b!=nullptr;}),"someone is not in the list");
        return b;
    }
    QPushButton *inSheet(const char *name) {
        QPushButton *b=nullptr;
        check(until(3000,[&]{auto *s=Sheet::shown(&window);b=s?s->findChild<QPushButton *>(name):nullptr;return b!=nullptr;}),"a choice is not in the sheet");
        return b;
    }
};
void page() {
    Phone1 p;p.open();
    // Nothing is on before someone turns it on.
    for (const char *name:{"shareControl","shareSound","shareClipboardText","shareFiles"}) check(!p.part<Toggle>(name)->isChecked(),"something is on by itself");
    check(p.host->stage()==Hosting::Stage::Off && !p.phone->begun,"the phone is shared by itself");
    // Control needs Android's own switch first, and the page says how.
    p.phone->can=false;emit p.phone->controlChanged();
    p.part<Toggle>("shareControl")->click();
    p.inSheet("openControl")->click();
    check(p.phone->settings==1 && !p.part<Toggle>("shareControl")->isChecked() && !Hosting::Terms::chosen().control,"control went on without Android's switch");
    p.phone->can=true;emit p.phone->controlChanged();
    p.part<Toggle>("shareControl")->click();p.part<Toggle>("shareClipboardText")->click();p.part<Toggle>("shareSound")->click();
    check(Hosting::Terms::chosen().control && Hosting::Terms::chosen().clipboard && !Hosting::Terms::chosen().files,"the choices are not kept");
    // Android says no, or shows no notifications.
    p.phone->deny=HostPhone::No::Refused;p.start();
    check(until(3000,[&]{return p.host->stage()==Hosting::Stage::Off;}) && p.sees("shareStart") && p.part("shareStart")->isEnabled(),"stuck after Android said no");
    p.phone->deny=HostPhone::No::Silent;p.start();
    check(p.inSheet("openNotifications") && !p.host->on(),"shared without a notification");
    Sheet::shown(&p.window)->close();
    p.phone->deny.reset();p.start();
    check(until(3000,[&]{return p.host->stage()==Hosting::Stage::Inviting;}) && p.phone->asksSound,"no code");
    check(p.host->code().size()==12 && p.part<QLabel>("bigCode")->text()==Code::grouped(p.host->code()) && p.sees("shareCopy") && p.sees("shareLink"),"the code is not on the page");
    p.part("shareCopy")->click();check(QGuiApplication::clipboard()->text()==Code::grouped(p.host->code()),"the code was not copied");
    check(p.phone->told.contains("code") && !p.phone->busy,"the notification does not say what goes on");
    {
        // Declined: nothing was seen, and that is the end of it.
        Friend f;
        check(until(15000,[&]{return !p.host->link().isEmpty();}),"no invitation");
        f.join(p.host->link());
        check(until(15000,[&]{return p.host->stage()==Hosting::Stage::Asking;}) && p.sees("shareAllow") && !p.sees("bigCode") && p.host->code().isEmpty(),"nobody asks");
        check(!p.phone->called.isEmpty(),"its owner does not hear of it in another app");
        check(!until(700,[&]{return f.live || f.frames;}),"a picture before anyone said yes");
        p.part("shareDecline")->click();
        check(until(10000,[&]{return f.ended;}) && !f.live && !p.host->on() && p.phone->called.isEmpty() && p.phone->over>0,"someone who was declined got in, or the phone stays shared");
    }
    p.start();
    Friend f;p.letIn(f);
    check(f.cfg.control && f.cfg.audio && f.shown==pictureSize({1080,2400}) && p.phone->busy && p.host->stage()==Hosting::Stage::Open,"the visit is not what was chosen");
    check(until(5000,[&]{return f.phone.acts==(1<<phoneActs)-1;}) && !f.phone.locked,"the viewer does not know that this is a phone");
    check(until(5000,[&]{return f.heard>0;}),"no sound");
    // A click where the viewer sees it, the buttons, and typing that waits for the tap before it.
    p.phone->strokes();p.phone->keys();
    f.click(.5,.25);for (char c:QByteArray("hi")) f.link.input(0,{Action::Text,0,0,c});
    check(until(5000,[&]{return p.phone->text()=="hi";}),"typing does not arrive");
    const auto tap=p.phone->strokes();
    check(!tap.isEmpty() && length(tap.first().path.first()-QPointF(540,600))<4 && !tap.last().goesOn,"a click lands somewhere else");
    p.phone->keys();
    const quint16 mid=32768;
    f.link.input(0,{Action::Down,mid,mid,2});f.link.input(0,{Action::Up,mid,mid,2});f.link.input(0,{Action::Down,mid,mid,3});f.link.input(0,{Action::Up,mid,mid,3});
    f.link.requestPhone(PhoneAct::Recents);
    check(until(5000,[&]{QMutexLocker lock(&p.phone->guard);return p.phone->acts.size()>=3;}),"a button does not arrive");
    const auto acts=p.phone->keys();
    check(acts[0]==KeyAct::act(PhoneAct::Back) && acts[1]==KeyAct::act(PhoneAct::Home) && acts[2]==KeyAct::act(PhoneAct::Recents),"the wrong button");
    check(p.phone->strokes().isEmpty(),"the right button touched the screen");
    // A long text arrives whole, and a flood of keys does not keep the phone busy.
    QString story;for (int i=0;i<3000;++i) story+=QChar('a'+i%26);
    // As much at a time as the way there takes.
    const auto rest=[](int n){if (n%60==59) until(12,[]{return false;});};
    for (int i=0;i<story.size();++i) {f.link.input(0,{Action::Text,0,0,story[i].unicode()});rest(i);}
    const bool whole=until(8000,[&]{return p.phone->text().size()>=story.size();}) && p.phone->text()==story;
    if (!whole) throw std::runtime_error(("a long text has gaps: "+QString::number(p.phone->text().size())+(f.ended?" ended "+f.why:QString())).toStdString());
    p.phone->keys();
    QElapsedTimer flood;flood.start();
    for (int i=0;i<9000;++i) {f.link.input(0,{Action::KeyDown,0,0,Qt::Key_Left});rest(i);}
    until(300,[]{return false;});
    const auto got=p.phone->keys().size();
    check(got>10 && got<flood.elapsed()*0.3+64 && p.phone->most==1 && !f.ended,"a flood of keys");
    // Turned: the picture follows, and clicks land where they should.
    p.phone->turn();
    check(until(8000,[&]{return f.shown==pictureSize({2400,1080}) || f.ended;}) && !f.ended && f.sees(),"the picture did not turn with the phone");
    f.click(.25,.5);
    QList<Piece> after;
    check(until(5000,[&]{after+=p.phone->strokes();return !after.isEmpty();}) && length(after.first().path.first()-QPointF(600,540))<4,"a click after turning lands somewhere else");
    p.phone->turn();check(until(8000,[&]{return f.shown==pictureSize({1080,2400});}) && f.sees(),"it did not turn back");
    // Someone else asks. Whoever is here must not answer for its owner.
    p.phone->keys();p.phone->strokes();
    p.part("shareAnother")->click();
    {
        Friend g('g');
        check(until(15000,[&]{return !p.host->link().isEmpty();}),"no second invitation");
        // Android would show a copied code or a link to whoever watches, and needs a moment until this page is black for them.
        auto *big=p.part<QLabel>("bigCode");
        const auto shown=[&]{return big->text()==Code::grouped(p.host->code());};
        check(p.host->code().size()==12 && !p.sees("shareCopy") && !p.sees("shareLink"),"a code or a link can be seen while it is sent");
        check(until(3000,shown),"the code does not show");
        QWidget *whole=p.page;whole->hide();whole->show();
        check(!shown() && until(3000,shown),"a visitor can read the code before the page is black");
        // Someone taps where Allow will be and types for as long as they can. The question waits until nothing of that can answer it.
        QTimer flood;QObject::connect(&flood,&QTimer::timeout,[&]{f.click(.5,.9);f.link.input(0,{Action::KeyDown,0,0,Qt::Key_Return});f.link.input(0,{Action::KeyUp,0,0,Qt::Key_Return});});
        flood.start(5);
        p.phone->stuck=true;p.phone->keyMs=30;
        const int halts=p.phone->halts;
        g.join(p.host->link());
        check(until(15000,[&]{return p.phone->halts>halts;}) && g.waiting,"the phone does not hear that it has to stop");
        p.phone->all();
        check(!until(800,[&]{return p.host->stage()!=Hosting::Stage::Inviting || p.sees("shareAllow") || !p.phone->called.isEmpty();}),"the question shows while a visitor can still answer it");
        check(p.phone->all().isEmpty(),"a visitor goes on after the phone had to stop");
        QElapsedTimer quiet;quiet.start();p.phone->unstick();
        check(until(15000,[&]{return p.host->stage()==Hosting::Stage::Asking;}),"the second one does not ask");
        check(!p.part("shareAllow")->isEnabled(),"a touch that was on its way agrees");
        check(until(3000,[&]{return p.part("shareAllow")->isEnabled();}),"nobody can agree");
        emit qApp->applicationStateChanged(Qt::ApplicationActive);
        check(!p.part("shareAllow")->isEnabled(),"the tap on the notification agrees as well");
        check(quiet.elapsed()>=Hosting::arriveMs-20 && p.sees("shareAllow") && p.phone->called.contains("wants") && g.digits==p.host->digits(),"the question shows too early, or not as it should");
        check(!until(700,[&]{return !p.phone->all().isEmpty() || p.host->stage()!=Hosting::Stage::Asking;}),"a visitor touches the phone during the question");
        flood.stop();p.phone->keyMs=0;until(100,[]{return false;});
        f.click(.5,.9);f.link.requestPhone(PhoneAct::Home);f.link.input(0,{Action::Text,0,0,'x'});
        check(!until(700,[&]{return !p.phone->strokes().isEmpty() || !p.phone->text().isEmpty();}) && p.phone->keys().isEmpty(),"a visitor could answer the question");
        p.part("shareAllow")->click();
        check(until(15000,[&]{return g.live;}) && g.sees() && f.sees() && p.host->guests().size()==2,"two at once");
        check(p.phone->all().isEmpty(),"what came during the question happens after it");
        f.click(.5,.9);check(until(5000,[&]{return !p.phone->strokes().isEmpty();}),"input stays off after the question");
        // Control is taken back from one of them, who can go on watching.
        p.guest("Uses")->click();p.inSheet("shareTakeBack")->click();
        check(until(5000,[&]{return g.revoked;}) && !f.revoked && g.sees() && p.host->guests().size()==2,"control was not taken back, or from the wrong one");
        until(500,[]{return false;});p.phone->strokes();g.click(.3,.3);
        check(!until(700,[&]{return !p.phone->strokes().isEmpty();}),"someone without control taps");
        p.guest("Watches")->click();p.inSheet("shareEnd")->click();
        check(until(8000,[&]{return g.ended && p.host->guests().size()==1;}) && f.sees(),"one could not be sent away alone");
    }
    // Its owner turns the switch off in Android's settings.
    p.phone->can=false;emit p.phone->controlChanged();
    check(until(5000,[&]{return f.revoked;}) && f.sees() && until(3000,[&]{return f.phone.locked;}),"control stays without Android's switch");
    p.phone->can=true;emit p.phone->controlChanged();
    // The other side leaves. Nobody else may come, so nothing stays on.
    f.link.stop();
    check(until(10000,[&]{return !p.host->on();}) && !p.phone->busy && p.host->note().contains("left"),"the phone stays shared for nobody");
    // Stopped: here, in the notification, and by Android.
    for (int way=0;way<4;++way) {
        p.start();
        Friend v;p.letIn(v);
        const int before=p.phone->over,halts=p.phone->halts;
        // What someone sent last does not happen after the end.
        p.phone->keyMs=30;for (int i=0;i<40;++i) {v.click(.5,.5);v.link.input(0,{Action::KeyDown,0,0,Qt::Key_Down});}
        check(until(5000,[&]{return !p.phone->strokes().isEmpty();}),"no input before the end");
        if (way==0) p.part("shareStop")->click();
        else emit p.phone->ended(way==1?HostPhone::End::Stopped:way==2?HostPhone::End::System:HostPhone::End::Silent);
        check(until(5000,[&]{return p.phone->halts==halts+1;}),"the phone does not hear that it has to stop");
        p.phone->all();
        check(until(10000,[&]{return v.ended;}) && !p.host->on() && p.phone->over>before && p.sees("shareStart"),"it could not be stopped");
        check((way==2)==p.host->note().contains("Android") && (way==3)==p.host->note().contains("notification was turned off"),"why it ended is wrong");
        until(200,[]{return false;});check(p.phone->all().isEmpty() && p.phone->most==1,"input after the end, or more than the phone can do at a time");
        p.phone->keyMs=0;
        const int seen=v.frames;until(300,[]{return false;});check(v.frames==seen,"pictures after the end");
    }
    {
        // Version 1.0.1 knows nothing of phones. It sees the screen, follows it when it turns, and can tap.
        p.start();
        Friend old;old.link.limitAbilities(0xffffffffu);p.letIn(old);
        check(until(3000,[&]{return p.host->guests().size()==1;}) && old.cfg.control && !old.phone.acts,"an earlier version was told of a phone");
        p.phone->turn();
        check(until(8000,[&]{return old.shown==pictureSize({2400,1080}) || old.ended;}) && !old.ended && old.sees(),"an earlier version lost the picture when the phone was turned");
        p.phone->strokes();old.click(.25,.5);
        QList<Piece> got;
        check(until(5000,[&]{got+=p.phone->strokes();return !got.isEmpty();}) && length(got.first().path.first()-QPointF(600,540))<4,"an earlier version taps somewhere else");
        // It sends letters as keys, with Shift apart.
        p.phone->keys();
        for (const auto &[action,code]:{std::pair(Action::KeyDown,int(Qt::Key_Shift)),std::pair(Action::KeyDown,int(Qt::Key_H)),std::pair(Action::KeyUp,int(Qt::Key_H)),std::pair(Action::KeyUp,int(Qt::Key_Shift)),std::pair(Action::KeyDown,int(Qt::Key_I)),std::pair(Action::KeyUp,int(Qt::Key_I))}) old.link.input(0,{action,0,0,code});
        check(until(5000,[&]{return p.phone->text()=="Hi";}),"an earlier version cannot type");
        p.phone->turn();old.link.stop();
        check(until(10000,[&]{return !p.host->on();}),"it did not end");
    }
    {
        // Android's switch goes off while a code is out, and on again. Whoever comes with it gets what the page says then.
        p.start();
        check(until(15000,[&]{return !p.host->link().isEmpty();}) && p.part<QLabel>("bigCode")->isVisible() && p.host->offered().control,"no code that gives control");
        p.phone->can=false;emit p.phone->controlChanged();
        p.phone->can=true;emit p.phone->controlChanged();
        check(!p.host->offered().control && Hosting::Terms::chosen().control,"a code gives control after the switch was off, or the choice is gone");
        Friend w;p.letIn(w,true);
        check(!w.cfg.control && !(w.cfg.options.tools&Clipboard) && p.host->guests()[0].live && !p.host->guests()[0].control,"it can do more than its owner was told");
        const auto kept=Saved::devices(true);
        check(kept.size()==1 && !kept[0].control,"it would get more than its owner was told the next time");
        p.phone->all();w.click(.5,.5);check(!until(400,[&]{return !p.phone->all().isEmpty();}),"it taps without control");
        p.host->forget(kept[0]);w.link.stop();
        check(until(10000,[&]{return !p.host->on();}),"it did not end");
        // The next one gets control again.
        p.start();
        check(until(5000,[&]{return p.host->stage()==Hosting::Stage::Inviting;}) && p.host->offered().control,"the choice did not come back with the switch");
        p.part("shareCancel")->click();
    }
    {
        // Android never says that nothing moves any more. Then nobody is asked, and nobody gets in.
        p.phone->stuck=true;p.start();
        Friend v;
        check(until(15000,[&]{return !p.host->link().isEmpty();}),"no invitation");
        v.join(p.host->link());
        check(!until(9000,[&]{return p.host->stage()==Hosting::Stage::Asking || v.live;}),"its owner is asked while others could answer");
        check(until(10000,[&]{return v.ended;}) && !v.live && !p.host->on() && p.host->note().contains("turned away"),"someone waits for ever, or its owner does not hear of it");
        p.phone->stuck=false;
    }
    // Cancelled before anyone came.
    p.start();check(until(5000,[&]{return p.host->stage()==Hosting::Stage::Inviting;}),"no code");
    p.part("shareCancel")->click();check(!p.host->on(),"a cancelled code keeps the phone shared");
}
void visits() {
    Phone1 p;p.open();
    Hosting::Terms{true,false,true,true}.keep();
    p.start();
    {
        Friend a('a');p.letIn(a,true);
        check(until(5000,[&]{return !a.saved.isEmpty();}) && !Saved::fromHost(a.saved).key.isEmpty(),"the device was not told that it may come back");
        check(Saved::devices(true).size()==1 && Saved::devices(true)[0].everyDisplay && Saved::devices(true)[0].control && Saved::devices(true)[0].files,"what it may do was not kept");
        check(p.sees("shareDevices") && p.page->findChildren<QPushButton *>("shareDevice").size()>=1,"it is not in the list");
        // Another code is for someone else, so whoever is in sees nothing until it is gone.
        check(until(3000,[&]{return a.bar.blue()>150;}),"it does not see the screen");
        p.host->invite();
        check(until(15000,[&]{return !p.host->link().isEmpty();}) && until(5000,[&]{return a.bar.blue()<40;}),"it sees a code for someone else");
        check(!until(1000,[&]{return a.bar.blue()>=40;}),"it sees the code after a while");
        p.host->withdraw();
        check(until(5000,[&]{return a.bar.blue()>150;}) && a.sees(),"the screen stays black once the code is gone");
        a.link.stop();check(until(8000,[&]{return p.host->guests().isEmpty();}),"it did not leave");
    }
    check(p.host->on() && p.host->stage()==Hosting::Stage::Open && p.phone->told.contains("Ready") && !p.phone->busy,"the phone is not ready for it");
    // Turned meanwhile, and it comes without a question.
    p.phone->turn();
    const bool local=Saved::devices(true)[0].local;
    {
        // Android's switch goes off. Whoever is in only watches from then on, and so does whoever comes now, also once
        // it is on again. What was allowed for later stays.
        const auto visit=[&](Friend &f) {
            f.comeBack('a',local);
            check(until(20000,[&]{return f.live || f.ended;}) && f.sees() && until(3000,[&]{return p.host->guests().size()==1 && p.host->guests()[0].live;}),"it could not come back");
        };
        const auto leave=[&](Friend &f){f.link.stop();check(until(8000,[&]{return p.host->guests().isEmpty();}) && p.host->on(),"it did not leave, or the phone is not ready for it any more");};
        const auto turn=[&](bool on){p.phone->can=on;emit p.phone->controlChanged();};
        const auto taps=[&](Friend &f){p.phone->all();f.click(.5,.5);return until(600,[&]{return !p.phone->all().isEmpty();});};
        Friend first('a');visit(first);check(first.cfg.control && taps(first),"it lost control before the switch went off");
        turn(false);
        check(until(5000,[&]{return first.revoked;}) && first.sees() && !p.host->guests()[0].control,"control stays without the switch");
        check(Saved::devices(true).size()==1 && Saved::devices(true)[0].control,"the switch takes away what was allowed for later");
        leave(first);
        Friend second('a');visit(second);check(!second.cfg.control,"control without the switch");
        turn(true);
        check(!taps(second) && !p.host->guests()[0].control,"a visit that began without the switch got control later");
        leave(second);
        Friend third('a');visit(third);check(third.cfg.control && taps(third),"control did not come back with the switch");
        leave(third);
    }
    {
        Friend a('a');a.comeBack('a',local);
        check(until(20000,[&]{return a.live || a.ended;}) && a.sees() && a.cfg.control && a.shown==pictureSize({2400,1080}) && p.host->stage()==Hosting::Stage::Open,"it could not come back");
        check(p.phone->busy && p.host->guests().size()==1 && p.host->guests()[0].saved,"it is not in the list of those who are here");
        check(!a.cfg.hostMic && !a.cfg.viewerMic && !a.cfg.audio && a.cfg.toolsOffered,"it gets something that nobody chose, or lacks its files");
        check(!p.host->note().contains("left"),"the page still says that it left");
        // Two others: one that may only watch, and one that nobody allowed.
        auto watcher=Saved::devices(true)[0];
        const auto host=Saved::publicKey(Saved::seed(Saved::hostRole(local)));
        watcher.key=Saved::publicKey(Saved::viewerSecret(QByteArray(32,'b'),host));watcher.name="Tablet";watcher.control=false;
        check(Saved::save(watcher,true),"could not allow another");
        emit p.phone->controlChanged();p.host->forget({}); // Reads the list again.
        until(500,[]{return false;});
        Friend b('b');b.comeBack('b',local);
        check(until(20000,[&]{return b.live || b.ended;}) && b.sees() && !b.cfg.control && a.sees() && p.host->guests().size()==2,"a second device");
        Friend c('c');c.comeBack('c',local);
        check(!until(4000,[&]{return c.live;}) && p.host->guests().size()==2,"a stranger got in");
        // Its access is taken away, which ends its visit and no other.
        const auto all=Saved::devices(true);
        for (const auto &d:all) if (d.name=="Tablet") p.host->forget(d);
        check(until(8000,[&]{return b.ended;}) && a.sees() && Saved::devices(true).size()==1,"access was not taken away");
        // Control is taken back: it stays, and has to ask the next time.
        p.host->takeBack(p.host->guests()[0].link);
        check(until(5000,[&]{return a.revoked;}) && a.sees() && Saved::devices(true).isEmpty(),"it would have control again at once");
        a.link.stop();
    }
    check(until(10000,[&]{return !p.host->on();}),"the phone stays shared though nobody may come");
    // It cannot come back while the phone is not shared.
    Friend late('a');late.comeBack('a',local);
    check(!until(3000,[&]{return late.live;}),"someone got in while nothing was shared");
}
// The connection breaks, as phones do all the time. What was taken back meanwhile stays taken back.
void returns() {
    Phone1 p;p.open();
    Hosting::Terms{true,false,true,true}.keep();
    p.start();
    Resume ticket;
    const auto cut=[&](Friend &f) {
        until(600,[]{return false;}); // The key and the secret cross once.
        f.link.leave();
        check(until(10000,[&]{return p.host->guests().size()==1 && p.host->guests()[0].returning;}),"the phone does not wait for one that was cut off");
        ticket=f.link.resumption();
        check(ticket.valid(),"there is no way back");
    };
    const auto back=[&](Friend &f) {
        f.link.resume(ticket);
        check(until(20000,[&]{return f.live || f.ended;}) && f.sees() && until(3000,[&]{return p.host->guests().size()==1 && p.host->guests()[0].live;}),"it does not come back");
    };
    const auto taps=[&](Friend &f){p.phone->all();f.click(.5,.5);return until(600,[&]{return !p.phone->all().isEmpty();});};
    Friend a('a');p.letIn(a);
    check(a.cfg.control && taps(a),"no control");
    cut(a);
    Friend b('a');back(b);
    check(b.cfg.control && taps(b) && p.host->guests()[0].control,"it lost control with the connection");
    cut(b);
    p.guest("lost")->click();p.inSheet("shareTakeBack")->click();
    Friend c('a');back(c);
    check(!c.cfg.control && !taps(c) && !p.host->guests()[0].control,"it got back what was taken from it");
    c.link.stop();check(until(8000,[&]{return p.host->guests().isEmpty();}),"it did not leave");
    // What someone had asked for a moment ago does not happen any more, either.
    if (!p.host->on()) p.start();else p.host->invite();
    Friend d('d');p.letIn(d);
    p.phone->keyMs=250;
    for (int i=0;i<30;++i) d.link.input(0,{Action::Text,0,0,'a'+i%2});
    check(until(3000,[&]{return !p.phone->text().isEmpty();}),"nothing is typed");
    p.host->takeBack(p.host->guests().last().link);
    check(until(5000,[&]{return d.revoked;}),"control stays");
    until(400,[]{return false;});p.phone->all();
    check(!until(1200,[&]{return !p.phone->all().isEmpty();}),"it goes on typing without control");
}
void shots(const QString &folder) {
    QDir().mkpath(folder);
    for (const bool dark:{false,true}) {
        ui::setDarkMode(dark);
        Phone1 p;const QString end=dark?"-dark.png":".png";
        const auto keep=[&](const QString &name){until(500,[]{return false;});check(p.window.grab().save(folder+"/"+name+end),"no picture saved");};
        Hosting::Terms{true,true,false,true}.keep();
        keep("1-tile");p.open();
        for (const char *name:{"shareControl","shareClipboardText"}) if (!p.part<Toggle>(name)->isChecked()) p.part<Toggle>(name)->click();
        keep("2-share");
        p.phone->can=false;emit p.phone->controlChanged();p.part<Toggle>("shareControl")->click();keep("3-control");
        Sheet::shown(&p.window)->close();p.phone->can=true;emit p.phone->controlChanged();p.part<Toggle>("shareControl")->click();
        p.start();until(3000,[&]{return !p.host->link().isEmpty();});keep("4-code");
        Friend f;f.join(p.host->link());until(15000,[&]{return p.host->stage()==Hosting::Stage::Asking;});keep("5-ask");
        p.part<Toggle>("shareAgain")->setChecked(true);until(1500,[&]{return p.part("shareAllow")->isEnabled();});p.part("shareAllow")->click();until(8000,[&]{return f.live;});keep("6-shared");
        p.guest("Uses")->click();keep("7-guest");
        Sheet::shown(&p.window)->close();p.window.resize(860,412);keep("8-sideways");
        for (const auto &d:Saved::devices(true)) Saved::remove(d,true);
    }
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    // Keys of the devices go beside those of other tests, so each part has a name of its own.
    const auto args=app.arguments();
    app.setOrganizationName("FluxDesk");app.setApplicationName("HostingTest"+args.value(1));
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    QSettings().setValue("publicRelays",false); // No question, and nothing leaves this computer.
    Phone::setDownloads(temp.path()+"/downloads");
    styleApp();
    try {
        if (args.contains("--input")) input();
        else if (args.contains("--page")) page();
        else if (args.contains("--visits")) {visits();returns();}
        else if (args.contains("--shots")) shots(args.value(args.indexOf("--shots")+1));
        else return 2;
        qInfo()<<"This phone as the host:"<<args.value(1);
    } catch (const std::exception &e) {qCritical()<<"FAILED:"<<e.what();return 1;}
    return 0;
}
