// The viewer's camera for programs on the host: sender and receiver over a
// made-up connection with a delay and a limit, and real sessions over the local
// network and the internet path. Stand-ins take the place of both cameras, so
// nothing here opens or adds a device.
#include "link.h"
#include "viewingsession.h"
#include "webcamshare.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <cmath>
#include <deque>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        QThread::msleep(1);
    }
    return true;
}
void pause(int ms) {until(ms,[]{return false;});}
// Somebody who moves in front of a soft wall, with the noise of a real camera.
// The corner says which picture it is.
QImage person(int number,QSize size) {
    QImage image(size,QImage::Format_RGB32);
    QPainter p(&image);
    const double w=size.width(),h=size.height(),x=w*(.5+.05*std::sin(number*.1));
    QLinearGradient wall(0,0,w,h);wall.setColorAt(0,QColor(200,190,170));wall.setColorAt(1,QColor(110,120,140));
    p.fillRect(image.rect(),wall);
    p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);
    p.setBrush(QColor(40,60,110));p.drawEllipse(QPointF(x,h*1.05),w*.25,h*.4);
    p.setBrush(QColor(220,170,140));p.drawEllipse(QPointF(x,h*.42),h*.16,h*.21);
    p.setBrush(QColor(30,20,20));p.drawEllipse(QPointF(x-h*.06,h*.38),h*.018,h*.018);p.drawEllipse(QPointF(x+h*.06,h*.38),h*.018,h*.018);
    p.end();
    quint32 seed=quint32(number)*2654435761u+1;
    for (int y=0;y<image.height();++y) {
        auto *row=reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int i=0;i<image.width();++i) {
            seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;
            const int n=int(seed%7)-3;
            row[i]=qRgb(qBound(0,qRed(row[i])+n,255),qBound(0,qGreen(row[i])+n,255),qBound(0,qBlue(row[i])+n,255));
        }
    }
    return image;
}
double likeness(const QImage &a,const QImage &b) {
    double error=0;
    for (int y=0;y<a.height();y+=2) for (int x=0;x<a.width();x+=2) {
        const auto p=a.pixel(x,y),q=b.pixel(x,y);
        for (int d:{qRed(p)-qRed(q),qGreen(p)-qGreen(q),qBlue(p)-qBlue(q)}) error+=d*d;
    }
    error/=3.0*(a.width()/2)*(a.height()/2);
    return error?10*std::log10(65025/error):99;
}
// The virtual camera of a host, without a device.
struct Shelf {
    std::mutex guard;
    std::atomic_bool used{false},gone{false};
    std::atomic<int> opened{0},setUps{0},pictures{0};
    std::atomic<int> setup{int(VirtualCamera::Setup::Done)};
    std::atomic_bool agrees{true};
    QImage last;
    QImage newest() {std::lock_guard lock(guard);return last;}
} shelf;
struct ShelfCamera final : VirtualCamera {
    ShelfCamera() {++shelf.opened;}
    ~ShelfCamera() override {--shelf.opened;}
    bool inUse() override {return shelf.used;}
    bool broken() const override {return shelf.gone;}
    void show(const QImage &picture) override {
        check(picture.size()==QSize(width,height) && picture.format()==QImage::Format_RGB32,"a picture of another kind");
        std::lock_guard lock(shelf.guard);
        shelf.last=picture.copy();++shelf.pictures;
    }
};
void useShelf() {
    VirtualCamera::setStand({[]{return VirtualCamera::Setup(shelf.setup.load());},
        []{++shelf.setUps;if (shelf.agrees) shelf.setup=int(VirtualCamera::Setup::Done);return shelf.agrees.load();},
        []{return std::make_unique<ShelfCamera>();}});
}
void clearShelf() {
    shelf.used=shelf.gone=false;shelf.setUps=0;shelf.pictures=0;shelf.setup=int(VirtualCamera::Setup::Done);shelf.agrees=true;
    std::lock_guard lock(shelf.guard);shelf.last={};
}
void sizes() {
    const QSize box(1280,720);
    check(webcam::fit({1920,1080},box)==box && webcam::fit({640,480},box)==QSize(640,480),"a small picture is not made larger");
    check(webcam::fit({1080,1920},box)==QSize(404,720) || webcam::fit({1080,1920},box)==QSize(406,720),"upright pictures keep their shape");
    check(webcam::fit({},box).isEmpty() && webcam::fit({4000,30},box).height()>=64,"odd sizes");
    // Known colors in studio range: white, black and red.
    QImage image(4,2,QImage::Format_RGB32);
    image.fill(Qt::white);
    std::array<uchar,16> out{};
    camerapixels::nv12(image,out.data());
    check(out[0]==235 && out[7]==235 && out[8]==128 && out[9]==128,"white as NV12");
    image.fill(Qt::black);camerapixels::yuyv(image,out.data());
    check(out[0]==16 && out[1]==128 && out[2]==16 && out[3]==128,"black as YUYV");
    image.fill(qRgb(255,0,0));camerapixels::yuyv(image,out.data());
    check(std::abs(out[0]-82)<=1 && std::abs(out[1]-90)<=1 && std::abs(out[3]-240)<=1,"red as YUYV");
}
// Sender and receiver with a connection in between that takes `kbit` and `delay` ms.
struct Road {
    WebcamSender sender;
    WebcamReceiver receiver;
    struct Load {qint64 at;QByteArray data;};
    std::deque<Load> there,back;
    qint64 busyUntil=0,sentBytes=0;
    int kbit,delay,lose=0,messages=0,largest=0;
    QList<webcam::Status> states;
    Road(int rate,int ms):kbit(rate),delay(ms) {
        QObject::connect(&sender,&WebcamSender::packet,&sender,[this](const QByteArray &m){
            ++messages;largest=qMax(largest,int(m.size()));
            if (lose>0) {--lose;sender.lost();return;}
            const auto now=micros();
            busyUntil=qMax(busyUntil,now)+m.size()*8000LL/kbit;
            sentBytes+=m.size();
            there.push_back({busyUntil+delay*500,m});
        },Qt::QueuedConnection);
        QObject::connect(&receiver,&WebcamReceiver::acknowledge,&sender,[this](quint16 stream,quint32 number){
            QByteArray b(6,0);qToBigEndian(stream,b.data());qToBigEndian(number,b.data()+2);
            back.push_back({micros()+delay*500,b});
        },Qt::QueuedConnection);
        QObject::connect(&receiver,&WebcamReceiver::status,&sender,[this](webcam::Status s){states.append(s);},Qt::QueuedConnection);
    }
    void run() {
        const auto now=micros();
        while (!there.empty() && there.front().at<=now) {check(receiver.receive(there.front().data),"an honest picture was refused");there.pop_front();}
        while (!back.empty() && back.front().at<=now) {
            sender.acknowledge(qFromBigEndian<quint16>(back.front().data.constData()),qFromBigEndian<quint32>(back.front().data.constData()+2));
            back.pop_front();
        }
    }
    // Films for this long and returns the last picture that went in.
    QImage film(int ms,QSize size,int &number) {
        QElapsedTimer clock;clock.start();
        QImage image;
        for (qint64 next=0;clock.elapsed()<ms;) {
            if (clock.elapsed()>=next) {image=person(number++,size);sender.offer([image]{return image;});next+=33;}
            QCoreApplication::processEvents(QEventLoop::AllEvents,2);
            run();QThread::msleep(1);
        }
        return image;
    }
    void rest(int ms) {QElapsedTimer clock;clock.start();while (clock.elapsed()<ms) {QCoreApplication::processEvents(QEventLoop::AllEvents,2);run();QThread::msleep(1);}}
};
void good() {
    clearShelf();
    Road road(20000,20);
    road.receiver.share(true);
    check(until(3000,[]{return shelf.opened==1;}),"the camera was not made");
    pause(300);
    check(shelf.pictures>0 && road.states==QList{webcam::Status::Ready},"nobody uses it, so it should only be ready");
    shelf.used=true;
    check(until(1500,[&]{return road.states.contains(webcam::Status::InUse);}),"use went unnoticed");
    int number=0;
    const auto last=road.film(3000,{1280,720},number);
    road.rest(150);
    auto like=likeness(shelf.newest(),last);
    // A computer that is too busy to film 30 pictures a second gets more time for the last one, too.
    const bool busy=number<80;
    for (int i=0;busy && like<=29 && i<40;++i) {road.rest(50);like=likeness(shelf.newest(),last);}
    qInfo("20 Mbit/s: %d pictures, %d messages, largest %d bytes, %lld kbit/s, aims for %d kbit/s, PSNR %.1f",number,road.messages,road.largest,
          road.sentBytes*8/3000,road.sender.rate()*8/1000,like);
    check(road.messages>(busy?number/2:50),"too few pictures");
    check(road.largest<=webcam::most,"a message is too large for its lane");
    check(like>29,"the picture is not good enough");
    // Upright, as from a phone: in the middle, with black beside it.
    const auto upright=road.film(1500,{720,1280},number);
    road.rest(150);
    const auto shown=shelf.newest();
    check(qGray(shown.pixel(100,360))<8 && qGray(shown.pixel(1180,360))<8 && qGray(shown.pixel(640,20))>60,"an upright picture is in the wrong place");
    // Nobody uses it any more.
    shelf.used=false;
    check(until(5000,[&]{return road.states.last()==webcam::Status::Ready;}),"the end of use went unnoticed");
    pause(100);
    check(qGray(shelf.newest().pixel(20,20))<40,"the last picture stayed");
    road.receiver.share(false);
    check(until(1500,[]{return shelf.opened==0;}),"the camera stayed after sharing ended");
}
void slow() {
    clearShelf();
    Road road(600,60);
    road.receiver.share(true);shelf.used=true;
    check(until(3000,[&]{return road.states.contains(webcam::Status::InUse);}),"not in use");
    int number=0;
    road.film(6000,{1280,720},number);
    // How long the last picture still takes is how far behind it is.
    const auto behind=qMax<qint64>(0,road.busyUntil-micros())/1000;
    qInfo("600 kbit/s: aims for %d kbit/s after 6 s, %lld ms behind, %d messages",road.sender.rate()*8/1000,behind,road.messages);
    check(road.sender.rate()*8/1000<900,"it doesn't slow down");
    check(behind<500,"pictures queue up on a slow connection");
    check(road.messages>40,"too few pictures on a slow connection");
}
void loss() {
    clearShelf();
    Road road(10000,10);
    road.receiver.share(true);shelf.used=true;
    check(until(3000,[&]{return road.states.contains(webcam::Status::InUse);}),"not in use");
    int number=0;
    road.film(1000,{640,480},number);
    road.lose=2;
    road.film(500,{640,480},number);
    const auto last=road.film(1500,{640,480},number);
    road.rest(150);
    const auto small=shelf.newest().copy(160,0,960,720).scaled(640,480,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
    const auto like=likeness(small,last);
    qInfo("After lost pictures: PSNR %.1f",like);
    check(like>25,"it did not recover from a lost picture");
}
void setup() {
    clearShelf();
    shelf.setup=int(VirtualCamera::Setup::Needed);
    {
        Road road(10000,10);
        road.receiver.share(true);
        check(until(4000,[&]{return road.states.contains(webcam::Status::Ready);}),"not ready after it was set up");
        check(road.states.first()==webcam::Status::Asking && shelf.setUps==1,"the viewer was not told to wait");
    }
    shelf.setup=int(VirtualCamera::Setup::Needed);shelf.agrees=false;
    {
        Road road(10000,10);
        road.receiver.share(true);
        check(until(4000,[&]{return road.states.contains(webcam::Status::Declined);}),"a refusal was not told");
        pause(500);
        check(shelf.setUps==2,"a person who said no was asked again");
        // Turning it on once more asks once more.
        road.receiver.share(false);pause(100);shelf.agrees=true;road.receiver.share(true);
        check(until(4000,[&]{return road.states.contains(webcam::Status::Ready);}),"no second chance");
    }
    clearShelf();
    {
        Road road(10000,10);
        road.receiver.share(true);
        check(until(3000,[&]{return road.states.contains(webcam::Status::Ready);}),"not ready");
        shelf.gone=true;
        check(until(3000,[&]{return road.states.contains(webcam::Status::Failed);}),"a camera that went away was not told");
    }
}
void hostile() {
    clearShelf();
    WebcamReceiver receiver;
    receiver.share(true);shelf.used=true;
    pause(300);
    const auto message=[](int w,int h,int flags,QByteArray body){
        QByteArray b(webcam::head,0);
        qToBigEndian(quint16(1),b.data());qToBigEndian(quint16(w),b.data()+2);qToBigEndian(quint16(h),b.data()+4);b[10]=char(flags);
        return b+body;
    };
    check(!receiver.receive({}) && !receiver.receive(message(1280,720,1,{})),"an empty picture passed");
    check(!receiver.receive(message(8192,8192,1,"x")) && !receiver.receive(message(2,2,1,"x")) && !receiver.receive(message(641,480,1,"x")),"an impossible size passed");
    check(!receiver.receive(message(640,480,1,QByteArray(webcam::most,'x'))),"an oversized picture passed");
    // Nonsense of a possible size may not do any harm.
    quint32 seed=7;
    for (int i=0;i<300;++i) {
        QByteArray body(1+int(seed%900),0);
        for (auto &c:body) {seed=seed*1664525+1013904223;c=char(seed>>24);}
        receiver.receive(message(640,480,i%3==0,body));
        if (i%20==0) pause(5);
    }
    pause(300);
    // And a flood ends in a refusal, not in memory that keeps growing.
    bool refused=false;
    for (int i=0;i<200 && !refused;++i) refused=!receiver.receive(message(640,480,1,QByteArray(30000,'x')));
    check(refused,"a flood of pictures was kept");
}
struct Still final : Capture {
    QImage image{320,180,QImage::Format_RGB32};
    Still() {image.fill(Qt::darkGray);}
    bool acquire(int ms) override {QThread::msleep(std::min(ms,30));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
struct Pair {
    Link host{[](const flux::Display &,int,Sound)->std::unique_ptr<Capture> {return std::make_unique<Still>();},{},[](const flux::Display &,Input){}},viewer;
    std::unique_ptr<ViewingSession> session;
    QList<int> hostStates;
    QString warning,why;
    bool ended=false;
    Pair(bool quic,bool allowed,quint32 abilities=~0u,QByteArray computer="a saved computer, 32 bytes long..") {
        viewer.limitAbilities(abilities);
        session=std::make_unique<ViewingSession>(&viewer,"Local",nullptr);
        session->computer=computer;
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::webcamChanged,&host,[this](int s){hostStates.append(s);});
        QObject::connect(&viewer,&Link::started,session.get(),[this](Config c){session->start(c,1);});
        QObject::connect(&viewer,&Link::finished,session.get(),[this](QString text){ended=true;why=text;});
        QObject::connect(&viewer,&Link::frame,session.get(),[this](int i,Picture p){viewer.presented(i,p.sequence);});
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=10;cfg.control=true;cfg.viewerCam=allowed;
        cfg.screens.append({"still","Still",{0,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(20000,[&]{return !session->findChildren<WebcamShare *>().isEmpty();}),"the connection did not start");
    }
    ~Pair() {viewer.stop();host.stop();}
    WebcamShare *share() {return session->findChild<WebcamShare *>();}
};
QPushButton *part(const char *name) {
    for (auto *w:QApplication::allWidgets()) if (auto *b=qobject_cast<QPushButton *>(w);b && b->objectName()==QLatin1String(name)) return b;
    return nullptr;
}
void session(bool quic) {
    clearShelf();QSettings().remove("webcamComputers");
    std::atomic<int> taken{0};
    WebcamSource::setStand([&taken]{return person(taken++,{1280,720});});
    {
        Pair pair(quic,true);
        auto *share=pair.share();
        check(until(5000,[&]{return share->offered();}),"the host's permission did not arrive");
        auto *badge=part("camBadge");
        check(badge && badge->isHidden() && !share->on(),"a camera is on by itself");
        QMenu menu;share->fill(&menu);
        auto *use=menu.findChild<QAction *>("useCamera");
        check(use && !use->isChecked(),"the menu has no switch");
        use->trigger();
        check(until(5000,[&]{return pair.hostStates.contains(int(webcam::Status::Ready));}),"the host has no camera");
        pause(500);
        check(!taken && !share->live(),"the camera is on although no program uses it");
        shelf.used=true;
        check(until(5000,[&]{return share->live() && taken>5;}),"the camera did not turn on for a program");
        check(!badge->isHidden(),"nothing shows that the camera is on");
        check(until(6000,[&]{return !shelf.newest().isNull() && qGray(shelf.newest().pixel(30,30))>120;}),"no picture arrived on the host");
        pause(1500);
        const auto like=likeness(shelf.newest(),person(qMax(0,taken-2),{1280,720}));
        qInfo("%s session: %d pictures taken, PSNR about %.1f",quic?"QUIC":"TLS",taken.load(),like);
        check(like>24,"the picture on the host is not the one taken");
        check(!pair.ended,"the session ended");
        shelf.used=false;
        check(until(6000,[&]{return !share->live();}),"the camera stays on although no program uses it any more");
        const int then=taken;pause(400);
        check(taken-then<=1 && badge->isHidden(),"pictures are still taken");
        // Someone at the host takes it back.
        shelf.used=true;
        check(until(5000,[&]{return share->live();}),"it did not turn on again");
        pair.host.revokeWebcam();
        check(until(5000,[&]{return !share->live() && !share->offered();}),"the camera stays on after the host took it back");
        check(until(2000,[]{return shelf.opened==0;}) && !pair.ended,"the virtual camera stayed");
    }
    // The host takes the permission back, but the choice for this computer stays.
    clearShelf();
    {
        Pair pair(quic,true);
        check(until(6000,[&]{return pair.hostStates.contains(int(webcam::Status::Ready));}) && pair.share()->on(),"the choice for this computer was forgotten");
        pair.share()->choose(false);
        check(until(3000,[]{return shelf.opened==0;}),"the host keeps the camera after it was turned off");
    }
    {
        Pair pair(quic,true);
        check(until(5000,[&]{return pair.share()->offered();}) && !pair.share()->on(),"it is on again although it was turned off");
    }
    WebcamSource::setStand({});
}
void withheld() {
    clearShelf();
    WebcamShare::remember("webcamComputers","a saved computer, 32 bytes long..",true);
    for (const auto &[allowed,abilities]:{std::pair{false,~0u},std::pair{true,~quint32(Webcams)}}) {
        Pair pair(false,allowed,abilities);
        pause(1200);
        check(!pair.share()->offered() && !shelf.opened && !pair.ended,"a camera without permission or with an earlier version");
        pair.share()->choose(true);pause(200);
        check(!shelf.opened && !pair.ended,"a request without permission did something");
    }
    // By invitation, nothing is remembered.
    Pair visit(false,true,~0u,{});
    check(until(5000,[&]{return visit.share()->offered();}) && !visit.share()->on(),"a visit turned the camera on");
    visit.share()->choose(true);
    check(!WebcamShare::remembered("webcamComputers",{}),"a visit was remembered");
}
void lend() {
    Config cfg;
    lending::allow(cfg,true);
    check(!cfg.viewerCam && !cfg.viewerMic,"someone who only watches lends a camera");
    cfg.control=true;lending::allow(cfg,false);
    check(!cfg.viewerCam && !cfg.viewerMic,"lending although it is turned off");
    lending::allow(cfg,true);
    check(cfg.viewerCam && cfg.viewerMic && !cfg.hostMic && !cfg.audio && cfg.viewerMicOutput==VirtualMicrophone::id,"the wrong things are lent");
    check(!cfg.watching().viewerCam,"watching includes the camera");
    check(lending::wanted(),"it should be on by itself");
    lending::setWanted(false);check(!lending::wanted(),"it cannot be turned off");lending::setWanted(true);
    check(VirtualMicrophone::cableInput("Speakers (Steam Streaming Microphone)")==QString("Microphone (Steam Streaming Microphone)") &&
          VirtualMicrophone::cableInput("Line 1 (Virtual Audio Cable)")==QString("Line 1 (Virtual Audio Cable)") &&
          !VirtualMicrophone::cableInput("Speakers (Realtek Audio)"),"virtual cables");
}
// By hand, not in CTest: the real camera of this system for half a minute, so
// that another program can be tried with it. The corner counts the pictures.
//   FluxWebcamCheck -platform offscreen --real [--set-up | --tear-down]
int real(bool set,bool remove) {
    QString why;
    if (remove) {const bool ok=VirtualCamera::tearDown(&why);qInfo("removed: %d %s",ok,qPrintable(why));return !ok;}
    if (set && !VirtualCamera::setUp(&why)) {qInfo("not set up: %s",qPrintable(why));return 1;}
    qInfo("setup %d, for every program %d",int(VirtualCamera::setup(&why)),VirtualCamera::complete());
    auto camera=VirtualCamera::open(&why);
    if (!camera) {qInfo("not opened: %s",qPrintable(why));return 1;}
    bool used=false;
    int shown=0;
    for (int i=0;i<30*30 && !camera->broken();++i) {
        if (const bool now=camera->inUse();now!=used) {used=now;qInfo("%s after %d pictures",used?"in use":"not in use",i);}
        QImage image=person(i,{VirtualCamera::width,VirtualCamera::height});
        // White on the left third while it counts even seconds, for whoever looks at the values.
        QPainter(&image).fillRect(0,0,100,100,(i/30)%2?Qt::white:Qt::black);
        camera->show(image);++shown;
        QThread::msleep(25);
    }
    qInfo("showed %d pictures%s",shown,camera->broken()?", then it broke":"");
    return 0;
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("WebcamTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    qRegisterMetaType<webcam::Status>();
    if (app.arguments().contains("--real")) return real(app.arguments().contains("--set-up"),app.arguments().contains("--tear-down"));
    useShelf();
    const std::pair<const char *,std::function<void()>> parts[]{{"sizes",sizes},{"lend",lend},{"good",good},{"slow",slow},{"loss",loss},{"setup",setup},
        {"hostile",hostile},{"tls",[]{session(false);}},{"quic",[]{session(true);}},{"withheld",withheld}};
    const auto wanted=app.arguments().mid(1);
    try {
        for (const auto &[name,run]:parts) if (wanted.isEmpty() || wanted.contains(QLatin1String(name))) {
            QElapsedTimer clock;clock.start();
            run();
            qInfo("%s: ok, %lld ms",name,clock.elapsed());
        }
    } catch (const std::exception &e) {
        qCritical("%s",e.what());return 1;
    }
    return 0;
}
