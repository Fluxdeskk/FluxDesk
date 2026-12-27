// How long a change on one computer takes to appear on the other. Two real
// endpoints talk over an emulated link (see net/src/emulate.rs). Each action
// has a probe: the pixels it changed. The clock stops when the viewer holds
// exactly those pixels, or for photographs, a close likeness of them.
#include "desk.h"
#include "link.h"
#ifdef JOURNEY_VIEWER
#include "places.h"
#include "saveddevices.h"
#include "viewingsession.h"
#include <QEventLoop>
#include <QKeyEvent>
#include <QPlainTextEdit>
#endif
#include <QApplication>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
using namespace flux;
namespace {
struct Stage {
    std::mutex mutex;
    std::condition_variable changed;
    Desk *desk=nullptr;
    QImage picture;             // Shown instead of the desk when not null.
    std::vector<weave::Box> areas;
    bool all=true;
    void act(const std::function<void(Desk &)> &action) {
        std::lock_guard lock(mutex);
        action(*desk);
        for (auto r:desk->takeDamage()) areas.push_back(r);
        changed.notify_all();
    }
} stages[2];
Stage &stage=stages[0];     // The second one is another display, see SIDE.
class StageCapture final : public Capture {
    Stage &stage;
    std::unique_lock<std::mutex> lock{stage.mutex,std::defer_lock};
    std::vector<weave::Box> areas;
public:
    explicit StageCapture(Stage &shown=stages[0]):stage(shown) {}
    bool acquire(int timeout) override {
        lock.lock();
        if (!stage.changed.wait_for(lock,std::chrono::milliseconds(timeout),[this]{return stage.all || !stage.areas.empty();})) {
            lock.unlock();return false;
        }
        areas=stage.all?std::vector<weave::Box>{}:stage.areas;
        stage.all=false;stage.areas.clear();
        return true;
    }
    QImage pixels() override {return stage.picture.isNull()?stage.desk->frame():stage.picture;}
    bool nativeDamage() const override {return true;}
    std::span<const weave::Box> damage() const override {return areas;}
    void release() override {if (lock.owns_lock()) lock.unlock();}
};
struct Probe {
    qint64 at;
    QRect area;
    QImage pixels;
    bool likeness=false;
    qint64 seen=0,exact=0;
};
bool equal(const QImage &a,const Probe &p) {
    for (int y=0;y<p.area.height();++y)
        if (memcmp(a.constScanLine(p.area.y()+y)+4*p.area.x(),p.pixels.constScanLine(y),size_t(p.area.width())*4)) return false;
    return true;
}
bool alike(const QImage &a,const Probe &p) {
    double error=0;int n=0;
    for (int y=0;y<p.area.height();y+=3) {
        auto *s=reinterpret_cast<const QRgb *>(a.constScanLine(p.area.y()+y))+p.area.x();
        auto *t=reinterpret_cast<const QRgb *>(p.pixels.constScanLine(y));
        for (int x=0;x<p.area.width();x+=3,++n) {
            const int r=qRed(s[x])-qRed(t[x]),g=qGreen(s[x])-qGreen(t[x]),b=qBlue(s[x])-qBlue(t[x]);
            error+=r*r+g*g+b*b;
        }
    }
    return error/(3*n)<65;  // 30 dB
}
}
#ifdef JOURNEY_VIEWER
// Real key events in a real viewer window, answered by a real text field on
// the other side. Counts the letters that were on view before the event that
// caused them had even returned.
int typeThrough(QApplication &app,const QString &label) {
    const QString text="the quick brown fox jumps over the lazy dog and the dog does not mind because it "
                       "is used to the fox jumping over it all day long";
    QPlainTextEdit page;page.resize(1280,320);page.setFrameStyle(0);
    QFont font("Segoe UI");font.setPixelSize(16);page.setFont(font);
    page.setPlainText("Notes\n\n");page.moveCursor(QTextCursor::End);page.ensurePolished();
    auto draw=[&]{
        // The page never has the focus here. In life it is on another
        // computer. So its caret is drawn by hand.
        QImage image(page.size(),QImage::Format_RGB32);page.render(&image);
        QPainter(&image).fillRect(QRect(page.cursorRect().topLeft(),QSize(2,page.cursorRect().height())),Qt::black);
        std::lock_guard lock(stage.mutex);
        stage.picture=image;stage.areas.push_back({0,0,image.width(),image.height()});stage.changed.notify_all();
    };
    draw();
    QThread hostThread,viewerThread;
    auto *host=new Link([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<StageCapture>();},{},
        [&](const flux::Display &,Input e){
            if (e.action==Action::KeyDown) QMetaObject::invokeMethod(&page,[&,code=e.code]{
                const QString c=code==Qt::Key_Space?" ":QString(QChar(code)).toLower();
                QKeyEvent down(QEvent::KeyPress,code,Qt::NoModifier,c);
                QApplication::sendEvent(&page,&down);draw();
            });
        });
    auto *viewer=new Link;
    host->moveToThread(&hostThread);viewer->moveToThread(&viewerThread);
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.control=true;cfg.relays=RelayAccess::Disabled;cfg.automaticNetwork=true;
    cfg.screens.append({"page","Page",{0,0,1280,320},{1280,320}});
    ViewingSession session(viewer,"Test",&app);
    QObject::connect(&session,&ViewingSession::input,&app,[&](int id,Input e){session.deliver(id,e);});
    bool open=false;
    double trip=0;
    QObject::connect(host,&Link::invitation,viewer,[viewer](QString t){viewer->joinWithOptions(t,RelayAccess::Disabled);});
    QObject::connect(host,&Link::pending,host,&Link::approve);
    QObject::connect(viewer,&Link::started,&app,[&](Config c,bool){session.start(c,1);});
    QObject::connect(viewer,&Link::frame,&app,[&](int,Picture){open=true;});
    QObject::connect(viewer,&Link::ping,&app,[&](double ms){trip=ms;});
    hostThread.start(QThread::HighestPriority);viewerThread.start(QThread::HighestPriority);
    QMetaObject::invokeMethod(host,[host,cfg]{host->hostInternet(cfg);});
    auto wait=[&](int ms,const std::function<bool()> &done){
        const auto until=micros()+ms*1000LL;
        while (!done() && micros()<until) {QApplication::processEvents(QEventLoop::AllEvents,5);QThread::msleep(1);}
        return done();
    };
    if (!wait(15000,[&]{return open && trip>0;})) {fprintf(stderr,"No connection\n");return 2;}
    wait(1200,[]{return false;});
    auto *window=session.windows().first();
    window->resize(1280,320);
    QWidget *canvas=window->findChild<QWidget *>("desktop");
    int instant=0,keys=0;
    for (const QChar c:text) {
        const int code=c==' '?int(Qt::Key_Space):int(c.toUpper().unicode());
        const auto before=canvas->grab().toImage();
        QKeyEvent down(QEvent::KeyPress,code,Qt::NoModifier,QString(c)),up(QEvent::KeyRelease,code,Qt::NoModifier,QString(c));
        QApplication::sendEvent(window,&down);
        // Nothing from the network is handled between these two pictures.
        instant+=canvas->grab().toImage()!=before;
        ++keys;
        wait(40,[]{return false;});
        QApplication::sendEvent(window,&up);
        wait(90,[]{return false;});
    }
    const bool complete=wait(8000,[&]{return page.toPlainText()=="Notes\n\n"+text;});
    wait(1500,[]{return false;});
    // Once everything has settled the window shows the host's own pixels.
    const auto last=canvas->grab().toImage().convertToFormat(QImage::Format_RGB32);
    const bool faithful=last==stage.picture;
    printf("%-10s keys through the viewer   round trip %.0f ms | %d of %d letters (%.0f%%) on view at once | all arrived: %s | final picture exact: %s\n",
           qPrintable(label),trip,instant,keys,100.0*instant/keys,complete?"yes":"NO",faithful?"yes":"NO");
    QMetaObject::invokeMethod(viewer,[viewer]{viewer->stop();},Qt::BlockingQueuedConnection);
    QMetaObject::invokeMethod(host,[host]{host->stop();},Qt::BlockingQueuedConnection);
    hostThread.quit();viewerThread.quit();hostThread.wait();viewerThread.wait();
    return complete && faithful?0:1;
}
// From a click on a saved computer to its first picture: from nothing, and
// after the list of computers has asked whether it is there.
int openings(const QString &label) {
    const QByteArray host(32,'h'),viewer(32,'v');
    const auto id=Saved::publicKey(host);
    Desk desk({1920,1080},".");stage.desk=&desk;desk.takeDamage();
    QThread there;
    auto *hall=new Link;hall->moveToThread(&there);
    QObject::connect(hall,&Link::visitorArrived,hall,[](quint64 who,const QByteArray &key){
        // Each visit begins with the whole picture.
        auto *l=new Link([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{
            {std::lock_guard lock(stage.mutex);stage.all=true;}
            return std::make_unique<StageCapture>();
        },{},[](const flux::Display &,Input){});
        QObject::connect(l,&Link::returning,l,[l]{
            Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.relays=RelayAccess::Disabled;
            cfg.screens.append({"desk","Desk",{0,0,1920,1080},{1920,1080}});
            l->acceptSaved(cfg);
        });
        QObject::connect(l,&Link::finished,l,&QObject::deleteLater);
        l->adoptSaved(who,key);
    });
    there.start(QThread::HighestPriority);
    QMetaObject::invokeMethod(hall,[&]{hall->openSaved(quint16(Saved::port(id)),host,Saved::publicKey(viewer),RelayAccess::Disabled,{},true);},Qt::BlockingQueuedConnection);
    const auto wait=[](int ms,const std::function<bool()> &over) {
        for (const auto end=micros()+qint64(ms)*1000;!over() && micros()<end;) QCoreApplication::processEvents(QEventLoop::AllEvents|QEventLoop::WaitForMoreEvents,2);
        return over();
    };
    QHostAddress at(QHostAddress::LocalHost);
    for (const auto &a:Places::adapters()) if (a.ip.isPrivateUse()) {at=a.ip;break;}
    const auto ask=[&]{const std::atomic<quint8> go{0};return Link::askSaved(viewer,id,RelayAccess::Disabled,go,at.toString())==Link::Answer::Ready;};
    bool answers=false;
    for (int i=0;i<4 && !answers;++i) answers=ask();
    if (!answers) {fprintf(stderr,"the computer does not answer at %s\n",qPrintable(at.toString()));return 2;}
    int missing=0;
    for (const bool asked:{false,true}) {
        std::vector<double> reached,started,seen;
        for (int round=0;round<7;++round) {
            // Whatever the check before kept is gone after its time.
            if (asked && !ask()) ++missing;
            wait(asked?250:round?0:26000,[]{return false;});
            Link l;
            qint64 when[3]{};
            QObject::connect(&l,&Link::verification,&l,[&]{when[0]=micros();});
            QObject::connect(&l,&Link::started,&l,[&]{when[1]=micros();});
            QObject::connect(&l,&Link::frame,&l,[&]{if (!when[2]) when[2]=micros();});
            const auto click=micros();
            l.openSaved(0,viewer,id,RelayAccess::Disabled,{at});
            if (!wait(6000,[&]{return when[2];})) {++missing;continue;}
            reached.push_back((when[0]-click)/1000.0);started.push_back((when[1]-click)/1000.0);seen.push_back((when[2]-click)/1000.0);
            l.stop();wait(120,[]{return false;});
        }
        const auto middle=[](std::vector<double> &all){if (all.empty()) return -1.0;std::sort(all.begin(),all.end());return all[all.size()/2];};
        printf("%-10s %-20s connected %6.1f ms | session %6.1f ms | first picture %6.1f ms after the click%s\n",qPrintable(label),
               asked?"after a check":"from nothing",middle(reached),middle(started),middle(seen),missing?qPrintable(QString(" (%1 missing)").arg(missing)):"");
    }
    QMetaObject::invokeMethod(hall,[hall]{hall->stop();delete hall;},Qt::BlockingQueuedConnection);
    there.quit();there.wait();
    return missing?1:0;
}
#endif
int main(int argc,char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR") && QFile::exists("C:/Windows/Fonts")) qputenv("QT_QPA_FONTDIR","C:/Windows/Fonts");
    QApplication app(argc,argv);
    const QString scene=argc>1?argv[1]:"typing",label=argc>2?argv[2]:"";
    const double factor=qEnvironmentVariable("PACE","1").toDouble();
    QSslSocket::setActiveBackend("openssl");
#ifdef JOURNEY_VIEWER
    if (scene=="keys") return typeThrough(app,label);
    if (scene=="open") return openings(label);
#endif
    // On a busy computer the observer must not queue behind the load, or it
    // would time itself.
    QThread::currentThread()->setPriority(QThread::HighestPriority);
    Desk desk({1920,1080},argc>3?QString::fromLocal8Bit(argv[3]):".",qEnvironmentVariableIsSet("PHOTOS"));
    stage.desk=&desk;
    if (scene=="typing" || scene=="busy") desk.startTyping();
    if (scene=="page") desk.show(Desk::Browser);
    desk.takeDamage();
    QThread hostThread,viewerThread;
    auto *host=new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<StageCapture>(stages[d.id=="side"]);},{},
        [](const flux::Display &,Input){});
    auto *viewer=new Link;
    host->moveToThread(&hostThread);viewer->moveToThread(&viewerThread);
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.relays=RelayAccess::Disabled;cfg.automaticNetwork=true;
    cfg.screens.append({"desk","Desk",{0,0,1920,1080},{1920,1080}});
    // A second display, as after "Add virtual screen": `still` rests, `video`
    // plays, and `photos` opens another page of photographs again and again.
    const QString side=qEnvironmentVariable("SIDE");
    std::unique_ptr<Desk> other;
    if (!side.isEmpty()) {
        other=std::make_unique<Desk>(QSize(1920,1080),argc>3?QString::fromLocal8Bit(argv[3]):".");
        if (side!="still") other->show(Desk::Photos);
        other->takeDamage();
        stages[1].desk=other.get();
        cfg.screens.append({"side","Side",{1920,0,1920,1080},{1920,1080}});
    }
    cfg.control=other!=nullptr;
    qint64 sideBytes=0;
    std::deque<Probe> probes;
    std::vector<double> delays,settled;
    QImage now;
    qint64 bytes=0,started=0,opened=0;
    int frames=0;
    bool ready=false,ended=false;
    auto look=[&]{
        if (now.isNull()) return;
        const auto t=micros();
        if (!opened && now==desk.frame()) {opened=t;ready=true;}
        // Seeing a later state of a place also settles the earlier ones.
        for (int i=int(probes.size())-1;i>=0;--i) {
            auto &p=probes[size_t(i)];
            if (p.seen && (!p.likeness || p.exact)) continue;
            const bool same=equal(now,p);
            if (p.likeness) {
                if (!p.seen && (same || alike(now,p))) p.seen=t;
                if (same) p.exact=t;
            } else if (same) for (int k=i;k>=0;--k) if (!probes[size_t(k)].seen && probes[size_t(k)].area==p.area) probes[size_t(k)].seen=t;
        }
    };
    QObject::connect(viewer,&Link::frame,&app,[&](int id,Picture p){
        if (id) {
            sideBytes+=p.bytes;
            QMetaObject::invokeMethod(viewer,[viewer,id,seq=p.sequence]{viewer->presented(id,seq);});
            return;
        }
        ++frames;bytes+=p.bytes;
        now=p.image();
        look();
        QMetaObject::invokeMethod(viewer,[viewer,seq=p.sequence]{viewer->presented(0,seq);});
    });
    QObject::connect(host,&Link::invitation,viewer,[viewer](QString text){viewer->joinWithOptions(text,RelayAccess::Disabled);});
    QObject::connect(host,&Link::pending,host,&Link::approve);
    QObject::connect(viewer,&Link::started,&app,[&]{started=micros();});
    for (auto *l:{host,viewer}) QObject::connect(l,&Link::finished,&app,[&](QString why){
        if (!ended && !why.isEmpty()) {fprintf(stderr,"ended: %s\n",qPrintable(why));ended=true;app.exit(2);}
    });
    if (qEnvironmentVariableIsSet("JOURNEY_LOG")) {
        for (auto *l:{host,viewer}) QObject::connect(l,&Link::warning,&app,[&,l](QString text){
            fprintf(stderr,"%8.3f %s: %s\n",(micros()-started)/1e6,l==host?"host":"viewer",qPrintable(text));
        });
        QObject::connect(host,&Link::ping,&app,[&](double ms){fprintf(stderr,"%8.3f host ping %.0f ms, frames %d, waiting for %d\n",(micros()-started)/1e6,ms,frames,
            int(std::count_if(probes.begin(),probes.end(),[](auto &p){return !p.seen;})));});
    }
    auto act=[&](QRect area,bool likeness,const std::function<void(Desk &)> &action){
        stage.act(action);
        // The wait for the screen to change is not the connection's doing.
        Probe p{micros(),area,desk.frame().copy(area),likeness};
        probes.push_back(std::move(p));
        // The host learns from input which display is worked on.
        if (cfg.control) QMetaObject::invokeMethod(viewer,[viewer]{viewer->input(0,{Action::KeyDown,0,0,Qt::Key_A});});
    };
    hostThread.start(QThread::HighestPriority);viewerThread.start(QThread::HighestPriority);
    QMetaObject::invokeMethod(host,[host,cfg]{host->hostInternet(cfg);});
    // Begin once the opening picture is complete.
    QTimer script;script.setTimerType(Qt::PreciseTimer);
    int step=0,steps=0;
    qint64 base=0;
    const QString words="the quick brown fox jumps over the lazy dog while 42 remote pixels follow along quickly";
    const QRect movie(1300,600,560,315);
    auto tick=[&]{
        if (!ready) return;
        if (!steps) {script.stop();base=bytes;}
        const int i=steps++;
        if (scene=="typing" || scene=="busy") {
            if (i>=70) {script.stop();return;}
            // Only the letter. The caret beside it has moved on by the time
            // the next one arrives.
            const QRect cell(desk.caret(),QSize(desk.advance()-1,19));
            act(cell,false,[&](Desk &d){d.type(words[i%words.size()]);});
            script.start(int(120*factor));
        } else if (scene=="scroll" || scene=="page") {
            if (i>=180) {script.stop();return;}
            const int by=scene=="page"?QList<int>{22,20,16,13,10,8,6,4,1}[i%9]:(i/90%2?-19:19);
            act(QRect(scene=="page"?500:300,400,700,300),false,[&](Desk &d){d.scroll(by);});
            script.start(16);
        } else if (scene=="switch") {
            if (i>=9) {script.stop();return;}
            act(QRect(0,0,1920,1032),false,[&](Desk &d){d.show(QList<Desk::Window>{Desk::Browser,Desk::Sheet,Desk::Editor}[i%3]);});
            script.start(int(qMax(2500.0,2500*factor)));
        } else if (scene=="photos") {
            if (i>=1) {script.stop();return;}
            act(QRect(20,102,1880,900),true,[&](Desk &d){d.show(Desk::Photos);});
        }
    };
    QObject::connect(&script,&QTimer::timeout,&app,tick);
    script.start(200);
    // Half of a laptop screen of video at 30 fps next to the text.
    QTimer film;film.setTimerType(Qt::PreciseTimer);
    int shot=0;
    if (scene=="busy") {
        QObject::connect(&film,&QTimer::timeout,&app,[&]{if (ready) stage.act([&](Desk &d){d.video(2*shot++,movie);});});
        film.start(33);
    }
    QTimer beside;beside.setTimerType(Qt::PreciseTimer);
    int turn=0;
    QObject::connect(&beside,&QTimer::timeout,&app,[&]{
        if (ready) stages[1].act([&](Desk &d){
            if (side=="video") d.video(2*turn++,QRect(240,120,1440,810));
            else d.show(turn++%2?Desk::Photos:Desk::Browser);
        });
    });
    if (side=="video") beside.start(33);
    else if (side=="photos") beside.start(2000);
    const int limit=scene=="photos"?int(120000*factor):int(60000*factor);
    const auto begun=micros();
    QTimer check;
    QObject::connect(&check,&QTimer::timeout,&app,[&]{
        if (steps && !script.isActive()) film.stop();
        const bool all=steps && !script.isActive() && std::all_of(probes.begin(),probes.end(),[](auto &p){return p.seen && (!p.likeness || p.exact);});
        if (all || micros()-begun>qint64(limit)*1000) app.quit();
    });
    check.start(50);
    const int code=app.exec();
    ended=true;
    const auto done=micros();
    QMetaObject::invokeMethod(viewer,[viewer]{viewer->stop();},Qt::BlockingQueuedConnection);
    QMetaObject::invokeMethod(host,[host]{host->stop();},Qt::BlockingQueuedConnection);
    hostThread.quit();viewerThread.quit();hostThread.wait();viewerThread.wait();
    if (code) return code;
    int missing=0;
    for (auto &p:probes) {
        if (p.seen) delays.push_back((p.seen-p.at)/1000.0);
        else {++missing;delays.push_back((done-p.at)/1000.0);}
        if (p.likeness && p.exact) settled.push_back((p.exact-p.at)/1000.0);
    }
    if (qEnvironmentVariableIsSet("JOURNEY_DELAYS")) {for (double d:delays) printf("%.0f ",d);printf("\n");}
    std::sort(delays.begin(),delays.end());
    auto at=[&](double q){return delays.empty()?0:delays[std::min(delays.size()-1,size_t(q*delays.size()))];};
    printf("%-10s %-22s open %7.0f ms | seen median %7.1f  p95 %7.1f  worst %7.1f ms%s | %7.1f kB in %d updates",
           qPrintable(label),qPrintable(scene),opened?(opened-started)/1000.0:-1.0,at(0.5),at(0.95),delays.empty()?0:delays.back(),
           missing?qPrintable(QString(" (%1 never)").arg(missing)):"",(bytes-base)/1000.0,frames);
    if (other) printf(" | beside %s, %.0f kB",qPrintable(side),sideBytes/1000.0);
    if (!settled.empty()) printf(" | exact after %.0f ms",settled.back());
    printf("\n");
    delete host;delete viewer;
    return 0;
}
