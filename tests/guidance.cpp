// Camera marks that stay on objects: two camera panes back to back and real
// connections. The hello and earlier versions without it, marks placed by
// code and by mouse that follow a moving scene, lost and found again,
// removal, limits and broken or oversized messages. Frames come from a
// made-up scene, so no camera opens.
#include "camera.h"
#include "collaboration.h"
#include "link.h"
#include <QApplication>
#include <QBuffer>
#include <QElapsedTimer>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <cmath>
#include <random>
#include <stdexcept>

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
void pause(int ms) {until(ms,[]{return false;});}
quint16 get16(const QByteArray &b,int at) {return qFromBigEndian<quint16>(b.constData()+at);}
void put16(QByteArray &b,quint16 v) {char c[2];qToBigEndian(v,c);b.append(c,2);}
QByteArray bytes(std::initializer_list<int> list) {QByteArray b;for (int v:list) b.append(char(v));return b;}
// Many small shapes, so that every spot has corners. Wider than the video.
QImage scene() {
    QImage image(1400,900,QImage::Format_RGB32);image.fill(QColor(128,128,128));
    QPainter p(&image);
    std::mt19937 r(7);
    for (int i=0;i<3200;++i) {
        const int x=int(r()%1400),y=int(r()%900),w=5+int(r()%26),h=5+int(r()%26),g=20+int(r()%215);
        p.fillRect(x,y,w,h,QColor(g,(g*7+int(r()%60))%256,(g*3)%256));
    }
    return image;
}
// A camera that moves over the scene by 3 and 1 pixels per frame, and back
// after 250 frames. A cover can hide part of the scene.
struct Film {
    QImage world=scene();
    int calls=0;
    QPoint offset;
    QRect cover;
    QImage operator()() {
        ++calls;
        const int k=calls%500<250?calls%500:500-calls%500;
        offset={100+3*k,80+k};
        QImage frame=world.copy(QRect(offset,QSize(480,270)));
        if (!cover.isEmpty()) QPainter(&frame).fillRect(cover.translated(-offset),QColor(90,90,90));
        return frame;
    }
};
QByteArray mark(int id,quint16 frame,int shape,const QVector<QPointF> &points) {
    QByteArray b("N");b.append(char(id));put16(b,frame);b.append(char(shape));b.append(char(points.size()));
    for (auto p:points) {put16(b,quint16(std::lround(p.x()*8)));put16(b,quint16(std::lround(p.y()*8)));}
    return b;
}
// The owner shares its camera and the helper marks it. Messages travel queued,
// as through a connection. An earlier version knows nothing of marks that stay.
struct Pair {
    CameraPane owner,helper;
    Film film;
    QList<QByteArray> toHelper,toOwner;
    QHash<quint16,QPoint> offsets; // where the camera was for each numbered frame
    quint16 shown=0;               // the numbered frame the helper sees
    explicit Pair(bool earlier=false) {
        QObject::connect(&owner,&CameraPane::send,&owner,[this](QByteArray b){
            if (b.startsWith('K')) offsets[get16(b,1)]=film.offset;
        });
        QObject::connect(&owner,&CameraPane::send,&helper,[this,earlier](QByteArray b){
            if (earlier && QByteArrayView("ADKN").contains(b[0])) return;
            toHelper.append(b);helper.receive(b);
            if (b.startsWith('K')) shown=get16(b,1);
        },Qt::QueuedConnection);
        QObject::connect(&helper,&CameraPane::send,&owner,[this,earlier](QByteArray b){
            if (earlier && QByteArrayView("ADKN").contains(b[0])) return;
            toOwner.append(b);owner.receive(b);
        },Qt::QueuedConnection);
        owner.resize(960,420);helper.resize(960,420);
        owner.show();helper.show();
    }
    QPointF at(QPointF world,quint16 frame) const {return world-QPointF(offsets.value(frame));}
    // The scene point at this place of the frame the helper sees.
    QPointF world(QPointF place) const {return place+QPointF(offsets.value(shown));}
    Guide theirs(Guide::Shape shape) const {
        for (const auto &g:helper.marks(true)) if (g.shape==shape) return g;
        return {};
    }
    bool following(int count) const {
        const auto all=helper.marks(true);
        return all.size()==count && std::all_of(all.begin(),all.end(),[](const Guide &g){return g.state==Guide::Following;});
    }
    void clear() {
        helper.findChild<QPushButton *>("clearMarks")->click();
        check(until(2000,[&]{return helper.marks(true).isEmpty() && owner.marks(false).isEmpty();}),"marks were not cleared");
    }
};
double distance(QPointF a,QPointF b) {return QLineF(a,b).length();}
QString note(const CameraPane &pane) {return pane.findChild<QLabel *>("note")->text();}
// Every message fits the internet path: kind 17 and the camera lane carry at
// most 32 KiB, and the tool byte comes on top.
void sizes(const QList<QByteArray> &messages) {
    for (const auto &b:messages) {
        check(!b.isEmpty() && b.size()+1<=32768+16,"a camera message is too large for the internet path");
        const char kind=b[0];
        if (kind=='K') check(b.size()<=32768 && b.size()>=4+11*quint8(b[3])+2 && quint8(b[3])<=8,"a frame with marks is malformed or too large");
        if (kind=='N') check(b.size()<=6+4*33,"a mark message is too large");
        if (kind=='A') check(b.size()==3,"a hello has the wrong size");
        if (kind=='D') check(b.size()==2,"a removal has the wrong size");
    }
}

void panes() {
    Pair pair;
    check(until(3000,[&]{return pair.owner.guided() && pair.helper.guided();}),"no hello between current versions");
    check(pair.helper.findChild<QWidget *>("guideTools")->isVisible(),"mark tools are hidden");
    // Marks need video from the other side, and its camera.
    check(!pair.helper.place(Guide::Pointer,{{100,100}}),"a mark without video");
    pair.owner.receive(mark(9,0,Guide::Pointer,{{100,100}}));
    check(pair.owner.marks(false).isEmpty(),"a mark without a camera");
    pair.owner.startWith(std::ref(pair.film));
    check(until(3000,[&]{return pair.shown>0;}),"no video with marks");

    // A pointer stays on its object while the camera moves.
    const QPointF spot=pair.world({230,130});
    check(pair.helper.place(Guide::Pointer,{{230,130}}),"a pointer was refused");
    check(until(2000,[&]{return pair.following(1);}),"the camera side did not take the pointer");
    pause(1500);
    {
        const auto mine=pair.theirs(Guide::Pointer),there=pair.owner.marks(false).value(0);
        const double error=distance(mine.at,pair.at(spot,pair.shown)),local=distance(there.at,spot-QPointF(pair.film.offset));
        qInfo("Pointer after 12 frames of motion: %.2f px from its object on the helper's video, %.2f px on the camera's own",error,local);
        check(mine.state==Guide::Following && error<=2 && there.state==Guide::Following && local<=2,"the pointer left its object");
    }
    // An arrow, a circle and a stroke keep their shape on the object.
    const QPointF head=pair.world({300,150}),tail=pair.world({262,112}),middle=pair.world({380,190}),rim=pair.world({406,190});
    const quint16 f=pair.shown;
    check(pair.helper.place(Guide::Arrow,{pair.at(head,f),pair.at(tail,f)}),"an arrow was refused");
    check(pair.helper.place(Guide::Circle,{pair.at(middle,f),pair.at(rim,f)}),"a circle was refused");
    auto drawing=[&](int i){return pair.world({120+5.*i,215+20*std::sin(i*.6)});};
    const QPointF fifth=drawing(4);
    QVector<QPointF> stroke{pair.at(pair.world({148,215}),f)};
    for (int i=0;i<12;++i) stroke.append(pair.at(drawing(i),f));
    check(pair.helper.place(Guide::Stroke,stroke),"a stroke was refused");
    check(until(2000,[&]{return pair.following(4);}),"the camera side did not take every shape");
    pause(1200);
    {
        const auto arrow=pair.theirs(Guide::Arrow).now(),circle=pair.theirs(Guide::Circle).now(),line=pair.theirs(Guide::Stroke).now();
        const quint16 now=pair.shown;
        const double e1=distance(arrow.value(1),pair.at(tail,now)),e2=distance(circle.value(1),pair.at(rim,now)),
                     e3=distance(line.value(5),pair.at(fifth,now));
        qInfo("Shapes after 10 frames: arrow tail %.2f px, circle rim %.2f px, stroke point %.2f px from where they belong",e1,e2,e3);
        check(e1<=2.5 && e2<=2.5 && e3<=2.5,"a shape lost its form");
    }
    // By mouse: choose Arrow and drag from tail to tip. A right click removes it.
    auto *canvas=pair.helper.findChild<QWidget *>("otherCamera");
    auto toWidget=[&](QPointF frame){
        QRect box(QPoint(),QSize(480,270).scaled(canvas->size(),Qt::KeepAspectRatio));box.moveCenter(canvas->rect().center());
        return QPointF(box.topLeft())+QPointF(frame.x()*box.width()/480,frame.y()*box.height()/270);
    };
    auto mouse=[&](QEvent::Type type,QPointF frame,Qt::MouseButton button){
        const auto at=toWidget(frame);
        QMouseEvent e(type,at,canvas->mapToGlobal(at),button,type==QEvent::MouseButtonRelease?Qt::NoButton:button,Qt::NoModifier);
        QApplication::sendEvent(canvas,&e);
    };
    for (auto *b:pair.helper.findChildren<QPushButton *>()) if (b->text()=="Arrow") b->click();
    const auto before=pair.helper.marks(true).size();
    mouse(QEvent::MouseButtonPress,{100,200},Qt::LeftButton);
    mouse(QEvent::MouseMove,{120,190},Qt::LeftButton);
    mouse(QEvent::MouseMove,{140,180},Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease,{150,175},Qt::LeftButton);
    check(pair.helper.marks(true).size()==before+1,"a dragged arrow was not placed");
    Guide drawn;
    for (const auto &g:pair.helper.marks(true)) if (g.shape==Guide::Arrow && g.state==Guide::Pending) drawn=g;
    check(drawn.points.size()==2 && distance(drawn.points[0],{150,175})<=2 && distance(drawn.points[1],{100,200})<=2,"the arrow does not point where it was dragged");
    check(until(2000,[&]{return pair.following(5);}),"the dragged arrow was not taken");
    mouse(QEvent::MouseButtonPress,pair.helper.marks(true).value(0).at,Qt::RightButton);
    check(pair.helper.marks(true).size()==4,"a right click did not remove a mark");
    check(until(2000,[&]{return pair.owner.marks(false).size()==4;}),"the camera side kept a removed mark");
    pair.clear();

    // Covered, the mark hides and says so. Uncovered, it comes back.
    const QPointF hidden=pair.world({240,140});
    check(pair.helper.place(Guide::Pointer,{{240,140}}),"a pointer was refused");
    check(until(2000,[&]{return pair.following(1);}),"the pointer was not taken");
    pair.film.cover=QRect((hidden-QPointF(55,55)).toPoint(),QSize(110,110));
    check(until(2000,[&]{return pair.helper.marks(true).value(0).state==Guide::Lost;}),"a covered mark was not lost");
    check(note(pair.helper).contains("lost its object"),"the helper was not told");
    check(pair.owner.marks(false).value(0).state==Guide::Lost,"the camera side still shows a covered mark");
    pause(600);
    pair.film.cover={};
    check(until(2000,[&]{return pair.following(1);}),"an uncovered mark did not come back");
    pause(400);
    check(distance(pair.theirs(Guide::Pointer).at,pair.at(hidden,pair.shown))<=2,"an uncovered mark came back elsewhere");
    qInfo("Covered mark: hidden as lost, found again after the cover left");
    pair.clear();

    // Nothing to follow on a plain area: the helper hears why.
    const QPoint plain=pair.film.offset+QPoint(40,10);
    QPainter(&pair.film.world).fillRect(QRect(plain,QSize(400,250)),QColor(140,140,140));
    pause(300);
    check(pair.helper.place(Guide::Pointer,{pair.at(QPointF(plain)+QPointF(200,125),pair.shown)}),"a pointer was refused");
    check(until(2000,[&]{return pair.helper.marks(true).value(0).state==Guide::Bare;}),"a mark on a plain area was followed");
    check(note(pair.helper).contains("Too little detail"),"the helper was not told why");
    pair.film.world=scene();
    pair.clear();

    // Rate and number: six at once, then three a second, never more than eight.
    pause(2200);
    int taken=0;
    for (int i=0;i<7;++i) taken+=pair.helper.place(Guide::Pointer,{{40.+60*i,60}});
    check(taken==6,"placing was not limited");
    pause(1400);
    for (int i=0;i<4;++i) taken+=pair.helper.place(Guide::Circle,{{60.+100*i,200},{80.+100*i,200}});
    check(taken==10 && pair.helper.marks(true).size()==8,"more than eight marks");
    check(until(2000,[&]{return pair.owner.marks(false).size()==8;}),"the camera side does not hold eight marks");
    pair.clear();
    // A helper that sends too fast or too many is held back on the camera's side.
    pause(2200);
    for (int i=0;i<20;++i) pair.owner.receive(mark(100+i,pair.shown,Guide::Pointer,{{30.+20*i,100}}));
    check(pair.owner.marks(false).size()==6,"the camera side took marks too fast");
    pause(2200);
    for (int i=0;i<20;++i) pair.owner.receive(mark(150+i,pair.shown,Guide::Pointer,{{30.+20*i,160}}));
    check(pair.owner.marks(false).size()==8,"the camera side took more than eight marks");
    pair.owner.receive(bytes({'D',0}));
    check(pair.owner.marks(false).isEmpty(),"removing all marks");

    // Stopping the camera ends every mark on both sides.
    pause(2200);
    check(pair.helper.place(Guide::Pointer,{{240,135}}),"a pointer was refused");
    check(until(2000,[&]{return pair.following(1);}),"the pointer was not taken");
    pair.owner.stop();
    check(pair.owner.marks(false).isEmpty() && until(2000,[&]{return pair.helper.marks(true).isEmpty();}),"marks outlived the camera");
    // A helper who leaves the tab takes the marks along.
    pair.owner.startWith(std::ref(pair.film));
    check(until(3000,[&]{return pair.helper.place(Guide::Pointer,{{240,135}});}),"a pointer was refused");
    check(until(2000,[&]{return pair.owner.marks(false).size()==1;}),"the pointer was not taken");
    pair.helper.hide();
    check(until(2000,[&]{return pair.owner.marks(false).isEmpty();}),"marks outlived the helper's view");
    sizes(pair.toHelper);sizes(pair.toOwner);
    qInfo("Camera panes: %d messages to the helper and %d to the camera, all within the internet limits",
          int(pair.toHelper.size()),int(pair.toOwner.size()));
}
// An earlier version on the other side: video and short pointers as before.
void earlier() {
    Pair pair(true);
    pair.owner.startWith(std::ref(pair.film));
    check(until(3000,[&]{return pair.toHelper.size()>=3;}),"no video for an earlier version");
    check(!pair.owner.guided() && !pair.helper.guided() && !pair.helper.findChild<QWidget *>("guideTools")->isVisible(),"marks offered to an earlier version");
    check(std::all_of(pair.toHelper.begin(),pair.toHelper.end(),[](const QByteArray &b){return b.startsWith('J');}),"an earlier version got frames it cannot show");
    check(!pair.helper.place(Guide::Arrow,{{100,100},{140,140}}),"an arrow for an earlier version");
    check(pair.helper.place(Guide::Pointer,{{240,135}}),"no short pointer for an earlier version");
    check(until(2000,[&]{return !pair.toOwner.isEmpty() && pair.toOwner.last().size()==5 && pair.toOwner.last()[0]=='P';}),"the short pointer was not sent");
    check(pair.owner.marks(false).isEmpty(),"a short pointer became a mark");
}
// Broken, oversized and unexpected messages change nothing.
void hostile() {
    {
        // Before the hello, no marks are taken and no hello is half-understood.
        CameraPane pane;pane.show();
        for (const auto &b:{bytes({'A'}),bytes({'A',1}),bytes({'A',0,1}),bytes({'A',1,2}),bytes({'A',1,1,1})}) pane.receive(b);
        check(!pane.guided(),"a broken hello was understood");
        Film film;pane.startWith(std::ref(film));
        check(until(1000,[&]{return film.calls>0;}),"no frames");
        pane.receive(mark(1,0,Guide::Pointer,{{100,100}}));
        check(pane.marks(false).isEmpty(),"a mark without a hello");
    }
    Pair pair;
    check(until(3000,[&]{return pair.owner.guided() && pair.helper.guided();}),"no hello");
    pair.owner.startWith(std::ref(pair.film));
    check(until(3000,[&]{return pair.shown>0;}),"no video with marks");
    pause(2200);
    const quint16 f=pair.shown;
    const QByteArray broken[]={
        bytes({'N'}),mark(1,f,Guide::Pointer,{{10,10}}).left(9),mark(1,f,Guide::Pointer,{{10,10}})+"x",
        mark(0,f,Guide::Pointer,{{10,10}}),mark(1,f,0,{{10,10}}),mark(1,f,5,{{10,10}}),
        mark(1,f,Guide::Pointer,{{10,10},{20,20}}),mark(1,f,Guide::Arrow,{{10,10}}),
        mark(1,f,Guide::Arrow,{{5,5},{470,260}}),mark(1,f,Guide::Arrow,{{100,100},{101,101}}),
        mark(1,f,Guide::Circle,{{100,100},{101,100}}),mark(1,f,Guide::Circle,{{240,135},{240,6}}),
        mark(1,f,Guide::Stroke,{{240,135},{10,10}}),mark(1,f,Guide::Stroke,QVector<QPointF>(34,QPointF(100,100))),
        mark(1,f,Guide::Stroke,{{240,135},{10,10},{400,260}}),
        mark(1,f,Guide::Pointer,{{480,100}}),mark(1,f,Guide::Pointer,{{100,270}}),mark(1,f,Guide::Pointer,{{8191,8191}}),
        mark(1,f,Guide::Stroke,QVector<QPointF>(255,QPointF(100,100))),
        bytes({'D'}),bytes({'D',1,1}),
    };
    for (const auto &b:broken) pair.owner.receive(b);
    check(pair.owner.marks(false).isEmpty(),"a broken mark was taken");
    pair.owner.receive(mark(1,f,Guide::Pointer,{{240,135}}));
    check(pair.owner.marks(false).size()==1,"a valid mark was refused after broken ones");
    pair.owner.receive(bytes({'D',1}));
    // Frames with marks that are broken leave the helper's marks alone.
    check(pair.helper.place(Guide::Pointer,{{200,120}}) && until(2000,[&]{return pair.following(1);}),"no mark to compare");
    QImage gray(480,270,QImage::Format_RGB32);gray.fill(Qt::gray);
    const auto jpeg=CameraPane::encode(gray);
    quint8 id=0;
    for (const auto &k:pair.toOwner) if (k.startsWith('N')) id=quint8(k[1]);
    auto frame=[&](QList<std::array<int,7>> records,int count,const QByteArray &video){
        QByteArray b("K");put16(b,pair.shown);b.append(char(count));
        for (const auto &r:records) {
            b.append(char(r[0]));b.append(char(r[1]));b.append(char(r[2]));
            put16(b,quint16(r[3]));put16(b,quint16(r[4]));put16(b,quint16(r[5]));put16(b,quint16(r[6]));
        }
        return b+video;
    };
    const std::array<int,7> moved{id,1,255,8,8,4096,0};
    QImage large(640,360,QImage::Format_RGB32);large.fill(Qt::gray);
    QByteArray big;{QBuffer buffer(&big);buffer.open(QIODevice::WriteOnly);large.save(&buffer,"JPEG",80);}
    const QByteArray bad[]={
        bytes({'K'}),frame({moved},1,"bad"),frame({moved},1,QByteArray(40000,char(0xff))),frame({moved},1,big),
        frame({moved},2,jpeg),frame({moved,moved},2,jpeg),frame({{0,1,255,8,8,4096,0}},1,jpeg),
        frame({{id,0,255,8,8,4096,0}},1,jpeg),frame({{id,4,255,8,8,4096,0}},1,jpeg),
        frame({{id,1,255,8,8,100,0}},1,jpeg),frame({{id,1,255,8,8,40000,0}},1,jpeg),
        frame(QList<std::array<int,7>>(9,moved),9,jpeg),bytes({'K',0,1,0})+jpeg.left(1),
    };
    for (const auto &b:bad) {
        const auto before=pair.theirs(Guide::Pointer);
        pair.helper.receive(b);
        const auto after=pair.theirs(Guide::Pointer);
        check(after.state==before.state && after.at==before.at,"a broken frame moved a mark");
    }
    pair.helper.receive(frame({moved},1,jpeg));
    check(pair.theirs(Guide::Pointer).at==QPointF(1,1),"a valid frame did not move the mark");
    // Random messages of every kind: nothing breaks and limits hold.
    std::mt19937 r(99);
    for (int i=0;i<4000;++i) {
        QByteArray b(1,"ADKNPJX"[r()%7]);
        const int n=int(r()%(i%50?40:300));
        for (int k=0;k<n;++k) b.append(char(r()));
        (i%2?pair.owner:pair.helper).receive(b);
    }
    check(pair.owner.marks(false).size()<=8 && pair.helper.marks(true).size()<=8,"random messages broke the limits");
    // The budget of a frame with marks keeps the whole message within 32 KiB.
    QImage noise(480,270,QImage::Format_RGB32);
    for (int y=0;y<270;++y) for (int x=0;x<480;++x) noise.setPixel(x,y,qRgb(int(r()%256),int(r()%256),int(r()%256)));
    const auto squeezed=CameraPane::encode(noise,32768-92);
    check(squeezed.size()<=32768-92,"a frame exceeds its budget");
    qInfo("Broken, oversized and random messages were ignored");
}
struct Still final : Capture {
    QImage image{320,180,QImage::Format_RGB32};
    Still() {image.fill(Qt::darkGray);}
    bool acquire(int ms) override {QThread::msleep(std::min(ms,30));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> still(const flux::Display &,int,Sound) {return std::make_unique<Still>();}
// Over a real connection, on the local network or the internet path (QUIC,
// where most messages are limited to 128 bytes). Without AnchoredPointers on
// one side, or without the camera tool, the hello never passes and short
// pointers remain.
void connection(bool withAbility,int tools,bool quic=false) {
    Link host(&still,{},[](const flux::Display &,Input){}),viewer;
    if (!withAbility) viewer.limitAbilities(~quint32(AnchoredPointers));
    quint32 abilities=0;
    bool stated=false;
    QList<QByteArray> atHost,atViewer;
    QObject::connect(&viewer,&Link::abilitiesChanged,&viewer,[&](quint32 a){abilities=a;stated=true;});
    QObject::connect(&viewer,&Link::frame,&viewer,[&](int i,Picture p){viewer.presented(i,p.sequence);});
    QObject::connect(&host,&Link::toolReceived,&host,[&](QByteArray b){atHost.append(b);});
    QObject::connect(&viewer,&Link::toolReceived,&viewer,[&](QByteArray b){atViewer.append(b);});
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    Collaboration here(&host,true),there(&viewer,false);
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=10;cfg.options.tools=tools;
    cfg.screens.append({"still","Still",{0,0,320,180},{320,180}});
    if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
    else host.host(cfg,QHostAddress::LocalHost,0);
    check(until(20000,[&]{return stated;}),"the connection did not start");
    const bool expected=withAbility && (tools&Camera);
    check(bool(abilities&AnchoredPointers)==expected,"AnchoredPointers was negotiated wrongly");
    if (!(tools&Camera)) {
        pause(500);
        check(!here.findChild<CameraPane *>() && !there.findChild<CameraPane *>(),"a camera without the camera tool");
        return host.stop();
    }
    CameraPane *a=nullptr,*b=nullptr;
    check(until(10000,[&]{a=here.findChild<CameraPane *>();b=there.findChild<CameraPane *>();return a && b;}),"the camera tool did not open");
    for (auto [dialog,pane]:{std::pair{&here,a},std::pair{&there,b}}) {
        dialog->present();dialog->findChild<QTabWidget *>()->setCurrentWidget(pane);
    }
    Film film;
    check(until(3000,[&]{return a->isVisible() && b->isVisible();}),"camera panes hidden");
    if (expected) check(until(5000,[&]{return a->guided() && b->guided();}),"no hello over the connection");
    else pause(1500);
    a->startWith(std::ref(film));
    const QByteArray video(1,char(Camera));
    check(until(5000,[&]{return std::any_of(atViewer.begin(),atViewer.end(),[&](const QByteArray &m){return m.startsWith(video+(expected?"K":"J"));});}),
          "no video over the connection");
    if (expected) {
        check(until(3000,[&]{return b->place(Guide::Pointer,{{240,135}});}),"a pointer was refused");
        check(until(3000,[&]{auto m=b->marks(true);return m.size()==1 && m[0].state==Guide::Following;}),"a mark did not travel the connection");
        check(std::any_of(atHost.begin(),atHost.end(),[&](const QByteArray &m){return m.startsWith(video+"N");}),"the mark took another path");
        qInfo("Over a real %s connection: hello, video with marks and a placed mark",quic?"QUIC":"TLS");
    } else {
        check(!a->guided() && !b->guided(),"marks without AnchoredPointers");
        check(!b->place(Guide::Arrow,{{100,100},{140,140}}) && b->place(Guide::Pointer,{{240,135}}),"short pointer");
        check(until(3000,[&]{return std::any_of(atHost.begin(),atHost.end(),[&](const QByteArray &m){return m.startsWith(video+"P") && m.size()==6;});}),
              "the short pointer did not arrive");
        for (const auto &list:{atHost,atViewer}) for (const auto &m:list)
            check(!(m.startsWith(video) && QByteArrayView("ADKN").contains(m[1])),"a guidance message passed without AnchoredPointers");
        qInfo("Over a real connection without AnchoredPointers: short pointers as before");
    }
    sizes([&]{QList<QByteArray> all;for (const auto &m:atHost+atViewer) if (m.startsWith(video)) all.append(m.mid(1));return all;}());
    a->stop();
    host.stop();
}
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("GuidanceTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    try {
        panes();
        earlier();
        hostile();
        connection(true,Camera);
        connection(false,Camera);
        connection(true,Chat);
        connection(true,Camera,true);
    } catch (const std::exception &e) {
        qCritical()<<"Camera guidance failed:"<<e.what();
        return 1;
    }
    qInfo()<<"Camera guidance passed";
    return 0;
}
