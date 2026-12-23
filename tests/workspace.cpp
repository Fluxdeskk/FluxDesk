// Exercise real TLS connections and the Qt session menus using only generated
// pictures and recording input sinks. No desktop capture or OS input injection.
#include "home.h"
#include "viewingsession.h"
#include <QApplication>
#include <QDebug>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QSemaphore>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <stdexcept>

using namespace flux;

namespace {
void check(bool ok,const char *what) {
    if (!ok) throw std::runtime_error(what);
}
template<class Predicate> bool until(Predicate ready,int ms=4000) {
    QElapsedTimer t;t.start();
    while (!ready() && t.elapsed()<ms) {
        QApplication::processEvents(QEventLoop::AllEvents,10);
        QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(1);
    }
    return ready();
}
void drain(int ms=100) {
    QEventLoop loop;QTimer::singleShot(ms,Qt::PreciseTimer,&loop,&QEventLoop::quit);loop.exec();
}
struct Pattern final : Capture {
    QImage image{320,180,QImage::Format_RGB32};
    int n=0;
    Pattern() {image.fill(qRgb(26,52,78));}
    bool acquire(int) override {image.setPixel(10,10,qRgb(++n%256,50,90));return true;}
    void release() override {}
    QImage pixels() override {return image;}
};
std::unique_ptr<Capture> source(const flux::Display &,int,Sound) {return std::make_unique<Pattern>();}

struct Machine {
    int presses=0,ups=0,releases=0,clicks=0;
    QString screen;
    Input click;
    QList<int> path;
    Link link{source,{},[this](const flux::Display &d,Input e){
        if (e.y==1234 && (e.action==Action::Move || e.action==Action::Scroll)) path.append(e.x);
        if (e.action==Action::KeyDown && e.code==Qt::Key_A) ++presses;
        if (e.action==Action::KeyUp) ++ups;
        if (e.action==Action::Release) ++releases;
        if (e.action==Action::Down) {++clicks;screen=d.id;click=e;}
    }};
    QPointer<ViewingSession> client;
    QVector<int> frames;
    QVector<int> ack;
    void join(Home &home,int count,bool control) {
        int before=home.findChildren<ViewingSession *>().size();
        home.show();home.showPage(0);
        auto *page=home.findChild<QStackedWidget *>()->currentWidget();
        Config cfg;cfg.control=control;cfg.mode=Mode::Weave;cfg.fps=60;
        for (int i=0;i<count;++i) cfg.screens.append({QString::number(i),"",{},QSize(320,180)});
        QObject::connect(&link,&Link::invitation,&home,[page](const QString &invitation){
            page->findChild<QLineEdit *>()->setText(invitation);
            page->findChild<QPushButton *>("primary")->click();
        });
        QObject::connect(&link,&Link::pending,&link,&Link::approve);
        link.host(cfg,QHostAddress::LocalHost,0);
        check(until([&]{
            auto sessions=home.findChildren<ViewingSession *>();
            if (sessions.size()!=before+1) return false;
            client=sessions.last();
            return client->windows().size()==count;
        }),"Join failed");
        frames.fill(0,count);ack.fill(0,count);
        QObject::connect(client->transport,&Link::timing,client,[this](int i,int,int p95,int){ack[i]=p95;});
        for (auto *v:client->windows()) {
            QObject::connect(v,&Viewer::displayed,client,[this,i=v->displayIndex()](quint32){++frames[i];});
        }
        check(until([&]{return *std::min_element(frames.begin(),frames.end())>2;}),"A display never started");
    }
};

QAction *command(Viewer *v,QString menu,QString id) {
    auto *button=v->findChild<QPushButton *>(menu);
    check(button,"Missing menu");
    button->click();
    auto *popup=button->findChild<QMenu *>(menu+"Menu");
    auto *action=popup->findChild<QAction *>(id);
    check(action && action->isEnabled(),"Missing session action");
    popup->close();
    return action;
}
void key(Viewer *v) {
    QKeyEvent down(QEvent::KeyPress,Qt::Key_A,Qt::NoModifier);
    QKeyEvent up(QEvent::KeyRelease,Qt::Key_A,Qt::NoModifier);
    QApplication::sendEvent(v,&down);QApplication::sendEvent(v,&up);
}
void click(Viewer *v) {
    auto *canvas=v->findChild<QWidget *>("desktop");
    QPoint p=canvas->rect().center();
    for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
        QMouseEvent event(type,p,canvas->mapToGlobal(p),Qt::LeftButton,
            type==QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&event);
    }
}
void run() {
    Machine a,b,c;
    Home home;
    auto *destination=home.findChild<QComboBox *>("destination");
    check(destination && destination->count()==QApplication::screens().size()+1,"Local monitor detection");
    const bool virtualScreens=qApp->arguments().contains("--virtual");
    if (virtualScreens) check(destination->count()==3,"Expected two virtual monitors");
    destination->setCurrentIndex(1);
    check(QSettings().value("openSessionsOn").toString()==QApplication::screens().first()->name(),"Monitor choice not remembered");
    a.join(home,2,true);b.join(home,5,true);c.join(home,1,false);
    check(a.client->transport->thread()!=b.client->transport->thread(),"Shared transport loop");
    auto *a2=a.client->windows()[1],*b5=b.client->windows()[4],*c1=c.client->windows()[0];
    check(b5->screen()==QApplication::screens().first(),"Initial monitor choice");
    if (destination->count()>2) {
        command(b5,"displays","monitor2")->trigger();
        check(until([&]{return b5->screen()==QApplication::screens()[1];}) &&
              b5->screen()->availableGeometry().contains(b5->geometry().center()) &&
              a2->screen()==QApplication::screens()[0],"Independent placement on second monitor");
    }
    command(b5,"displays","monitor1")->trigger();
    command(b5,"displays","showDisplay3")->trigger();
    check(b.client->windows()[2]->isHidden() && b5->isVisible() && c1->isVisible(),"Individual hide");
    // Rate requests cross two event loops. Allow in-flight pictures to drain,
    // then require a continuous quiet interval while the other session advances.
    auto paused=b.frames[2],progress=a.frames[1];
    const auto initial=paused;
    QElapsedTimer quiet;quiet.start();
    const bool isolated=until([&]{
        if (paused!=b.frames[2]) {paused=b.frames[2];progress=a.frames[1];quiet.restart();}
        return quiet.elapsed()>=200 && a.frames[1]>=progress+3;
    });
    qInfo()<<"Pause drain"<<paused-initial<<"frames, quiet"<<quiet.elapsed()<<"ms, active updates"<<a.frames[1]-progress;
    check(isolated,"Pause isolation");
    command(b5,"displays","showDisplay3")->trigger();
    check(until([&]{return b.frames[2]>paused;}),"Individual display resume");
    b.client->windows()[0]->close();drain();
    check(b.client && b.client->windows().size()==5 && b.client->windows()[0]->isHidden(),"Close one display");
    command(b5,"displays","showDisplay1")->trigger();
    command(a2,"sessions","tileSessions")->trigger();
    auto windows=a.client->windows()+b.client->windows()+c.client->windows();
    check(windows.size()==8,"Missing session windows");
    for (auto *w:windows) check(w->isVisible() && w->screen()==a2->screen(),"Cross-session tile");
    command(a2,"sessions","spreadSessions")->trigger();
    drain();
    if (virtualScreens) {
        for (int i=0;i<windows.size();++i) {
            check(windows[i]->screen()==QApplication::screens()[i%2],"Spread used wrong monitor");
            for (int j=0;j<i;++j)
                check(!windows[i]->geometry().intersects(windows[j]->geometry()),"Overlapping tiles");
        }
    }
    key(a2);
    check(until([&]{return a.ups==1;}) && !b.presses && !c.presses,"Focused keyboard routing");
    command(a2,"sessions","mirrorInput")->trigger();
    auto *badge=a2->findChild<QPushButton *>("mirrorBadge");
    check(badge->isVisible() && !c1->findChild<QPushButton *>("mirrorBadge")->isVisible(),"Mirroring indicator");
    // Hold just one event loop so queued moves must coalesce without crossing
    // the scroll event. The other link keeps processing its own input.
    auto gate=std::make_shared<QSemaphore>();
    QMetaObject::invokeMethod(a.client->transport,[gate]{gate->tryAcquire(1,2000);});
    for (quint16 i=1;i<=500;++i) a2->input({Action::Move,i,1234});
    a2->input({Action::Scroll,501,1234,120});
    for (quint16 i=502;i<=1000;++i) a2->input({Action::Move,i,1234});
    bool independent=until([&]{return b.path.contains(1000);},1000) && a.path.isEmpty();
    gate->release();
    check(independent && until([&]{return a.path.size()>=3;}) && a.path==QList<int>{500,501,1000},
          "Move backlog crossed scroll or delayed another session");
    key(a2);click(a2);
    check(until([&]{return a.clicks==1 && b.clicks==1 && b.ups==1;}),"Input fan-out");
    check(a.presses==2 && b.presses==1 && !c.presses && !c.clicks && a.screen=="1" && b.screen=="1" &&
          a.click.x==b.click.x && a.click.y==b.click.y,"Duplicate or misdirected input");
    click(b5);
    check(until([&]{return a.clicks==2 && b.clicks==2;}) && b.screen=="4" && a.screen.toInt()<2,
          "Mismatched screen count");
    badge->click();key(a2);
    check(until([&]{return a.ups==3;}) && b.presses==1,"Stop mirroring");
    command(a2,"sessions","mirrorInput")->trigger();
    drain();auto releases=a.releases;
    b.link.revokeControl();
    check(until([&]{return !badge->isVisible() && a.releases>releases;}),"Revoke did not release the group");
    key(b5);key(a2);
    check(until([&]{return a.ups==4;}) && b.presses==1 && b5->windowTitle().contains("View only"),"Revocation");
    // Wait through two timing reports after layouts settle. Log measurements
    // without enforcing a machine-specific latency threshold.
    drain(1000);auto baseline=a.frames+b.frames+c.frames;
    QElapsedTimer sample;sample.start();drain(1500);
    auto counts=a.frames+b.frames+c.frames;
    for (int i=0;i<counts.size();++i) {
        counts[i]-=baseline[i];check(counts[i]>8,"Stalled display under load");
    }
    qInfo()<<"Three sessions in"<<sample.elapsed()<<"ms, updates"<<counts<<"ACK p95 (us)"<<a.ack+b.ack+c.ack;
    progress=a.frames[1];
    b5->findChild<QPushButton *>("disconnect")->click();
    check(until([&]{return !b.client && a.frames[1]>progress+2;}) && c1->isVisible(),"Session close isolation");
    a.client->end();c.client->end();
    check(until([&]{return !a.client && !c.client && home.isVisible();}),"Launcher recovery");
    check(until([&]{return home.findChildren<QThread *>().isEmpty();}),"Orphaned transport thread");
    if (virtualScreens) {
        // Automatic: a new session starts on the monitor that the open one
        // leaves free, and the open window stays where it is.
        destination->setCurrentIndex(0);
        check(!QSettings().contains("openSessionsOn"),"Automatic kept a monitor");
        Machine d,e;
        d.join(home,1,false);
        auto *d1=d.client->windows()[0];
        auto *before=d1->screen();const auto where=d1->geometry();
        e.join(home,2,false);
        auto *other=before==QApplication::screens()[0]?QApplication::screens()[1]:QApplication::screens()[0];
        check(e.client->windows()[0]->screen()==other && e.client->windows()[1]->screen()==before,"New session ignored free monitor");
        check(d1->screen()==before && d1->geometry()==where,"New session moved an open window");
        check(Viewer::freeMonitors().first()==other && Viewer::windowsOn(before)==2,"Monitor use");
        d.client->end();e.client->end();
        check(until([&]{return !d.client && !e.client;}),"Second launcher recovery");
    }
    qInfo()<<"Monitor selection, independent pause, input routing, consent and shutdown passed";
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxWorkspaceCheck");
    QTemporaryDir scratch;if (!scratch.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,scratch.path());
    QSslSocket::setActiveBackend("openssl");styleApp();
    try {run();}
    catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
