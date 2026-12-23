// A session must never look frozen without saying so and offering a way out:
// what a viewer shows while nothing arrives, how it gets out of that, and that
// a question in one window leaves the others alone. With --slow, which needs
// the emulated link of FLUX_EMULATE, a large copy must not stop the picture.
#include "design.h"
#include "link.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
// Every picture differs, so that each one has to travel.
struct Moving final : Capture {
    QImage image{640,360,QImage::Format_RGB32};
    int n=0;
    Moving() {image.fill(qRgb(40,90,140));}
    bool acquire(int) override {
        ++n;
        for (int y=0;y<40;++y) for (int x=0;x<160;++x) image.setPixel((n*8+x)%640,y,qRgb(n*7%256,x,y*5));
        return true;
    }
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> moving(const flux::Display &,int,Sound) {return std::make_unique<Moving>();}
Config desk() {
    Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
    flux::Display d{"one","one",{0,0,640,360},{640,360}};
    cfg.screens.append(d);
    return cfg;
}
void stall(const QString &pictures) {
    int keys=0;
    Link host{&moving,{},[&](const flux::Display &,Input e){if (e.action==Action::KeyDown) ++keys;}},viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    bool returns=false;session.returns=[&](bool){return returns;};
    int frames=0;bool ended=false;QString why;
    QObject::connect(&session,&ViewingSession::input,&session,[&](int id,Input e){session.deliver(id,e);});
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&viewer,&Link::started,&session,[&](Config c){session.start(c,1);});
    QObject::connect(&viewer,&Link::finished,&session,[&](QString text){ended=true;why=text;});
    QObject::connect(&viewer,&Link::frame,&session,[&]{++frames;});
    host.host(desk(),QHostAddress::LocalHost,0);
    check(until(8000,[&]{return frames>3 && !session.windows().isEmpty();}),"no picture");
    auto *w=session.windows().first();
    const auto notice=[&]{return w->findChild<QFrame *>("stallNotice");};
    check(!w->isStalled() && !notice(),"a live session says that it is not");
    // The other side hears and says nothing, although the connection stands.
    const auto deaf=[&](bool on){
        for (auto *end:{&host,&viewer}) if (auto *socket=end->findChild<QSslSocket *>()) {
            socket->blockSignals(on);
            if (!on) emit socket->readyRead();
        }
    };
    QElapsedTimer clock;clock.start();
    deaf(true);
    check(until(6000,[&]{return w->isStalled();}) && notice() && notice()->isVisible(),"a frozen picture is not explained");
    qInfo()<<"A stall shows after"<<clock.elapsed()<<"ms";
    check(notice()->geometry().left()>=0 && w->rect().contains(notice()->geometry()),"the notice does not fit");
    if (!pictures.isEmpty()) w->grab().save(pictures+"/stall.png");
    w->resize(w->minimumSize());QCoreApplication::processEvents();
    if (!pictures.isEmpty()) w->grab().save(pictures+"/stall-small.png");
    check(w->rect().contains(notice()->geometry()),"the notice does not fit a small window");
    // Nothing is offered that would only end a session which may still recover.
    const auto button=[&](const QString &text){
        for (auto *b:notice()->findChildren<QPushButton *>()) if (b->text()==text) return b;
        return static_cast<QPushButton *>(nullptr);
    };
    check(button("Disconnect") && button("Disconnect")->isVisible() && button("Connect again") && button("Connect again")->isHidden(),"the ways out");
    // Full screen is no trap: Escape leaves it.
    w->showFullScreen();check(until(1000,[&]{return w->isFullScreen();}),"full screen");
    QTest::keyClick(w,Qt::Key_Escape);
    check(until(1000,[&]{return !w->isFullScreen();}),"Escape does not leave full screen during a stall");
    const auto before=frames;
    deaf(false);
    check(until(5000,[&]{return !w->isStalled() && frames>before+3;}) && notice()->isHidden(),"the notice stayed although the session goes on");
    QTest::keyClick(w,Qt::Key_A);
    check(until(3000,[&]{return keys>0;}),"keys do not arrive after a stall");
    // Not waiting for it.
    returns=true;deaf(true);
    check(until(6000,[&]{return w->isStalled();}),"a second stall");
    auto *again=button("Connect again");
    check(again && again->isVisible(),"no way to connect again");
    clock.restart();again->click();
    check(until(2000,[&]{return ended;}) && viewer.parting()==Link::Parting::Lost,"connecting again has to wait: "+why);
    qInfo()<<"Connecting again began after"<<clock.elapsed()<<"ms";
    host.stop();
}
void questions() {
    QWidget one,other;QPushButton there("There",&other),here("Here",&one);
    one.resize(200,120);other.resize(200,120);one.move(0,0);other.move(300,0);
    one.show();other.show();QCoreApplication::processEvents();
    int elsewhere=0,behind=0;bool found=false;
    QObject::connect(&there,&QPushButton::clicked,&other,[&]{++elsewhere;});
    QObject::connect(&here,&QPushButton::clicked,&one,[&]{++behind;});
    QTimer::singleShot(200,&one,[&]{
        auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        found=box;
        // Through the windows, as real clicks come in. A modal one stops them there.
        QTest::mouseClick(other.windowHandle(),Qt::LeftButton,{},there.geometry().center());
        QTest::mouseClick(one.windowHandle(),Qt::LeftButton,{},here.geometry().center());
        if (box) box->button(QMessageBox::Yes)->click();
    });
    const auto answer=QMessageBox::question(&one,"Question","Go on?",QMessageBox::Yes|QMessageBox::No);
    check(found && answer==QMessageBox::Yes,"no question");
    check(elsewhere==1,"a question froze another window");
    check(behind==0,"a question left its own window open to clicks");
    // Two at once: the second comes first, or its answer would wait for the other's.
    QStringList order;bool blocked=false;
    QTimer::singleShot(100,&one,[&]{
        QPointer<QWidget> first=QApplication::activeModalWidget();
        QTimer::singleShot(100,&one,[&,first]{
            auto *second=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!second || second==first) return;
            if (auto *box=qobject_cast<QMessageBox *>(first.data())) QTest::mouseClick(box->windowHandle(),Qt::LeftButton,{},box->button(QMessageBox::Yes)->geometry().center());
            blocked=order.isEmpty() && first && first->isVisible();
            second->button(QMessageBox::Yes)->click();
        });
        QMessageBox::question(&other,"Second","Go on?",QMessageBox::Yes|QMessageBox::No);order<<"second";
        if (auto *box=qobject_cast<QMessageBox *>(first.data())) box->button(QMessageBox::Yes)->click();
    });
    QMessageBox::question(&one,"First","Go on?",QMessageBox::Yes|QMessageBox::No);order<<"first";
    check(blocked && order==QStringList{"second","first"},"two questions got in each other's way: "+order.join(','));
}
// 512 KiB on the way all the time, as a copied picture has.
void bulk() {
    constexpr int piece=32*1024,window=16;
    Link host{&moving,{},[](const flux::Display &,Input){}},viewer;
    auto cfg=desk();cfg.options.tools=quint32(Files|Clipboard);cfg.relays=RelayAccess::Disabled;
    int frames=0,got=0,ready=0;bool ended=false;
    qint64 last=0,worst=0;bool counting=false;
    QElapsedTimer clock;clock.start();
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&host,&Link::toolsChanged,&host,[&](int mask){if (mask) ++ready;});
    QObject::connect(&viewer,&Link::finished,&viewer,[&](QString text){ended=true;qWarning()<<text;});
    QObject::connect(&viewer,&Link::frame,&viewer,[&](int id,Picture p){
        viewer.presented(id,p.sequence);++frames;
        const auto now=clock.elapsed();
        if (counting) worst=qMax(worst,now-last);
        last=now;
    });
    const auto send=[&]{QByteArray data(piece,'x');data[0]=char(Files);data[1]='D';for (int i=2;i<piece;++i) data[i]=char((i*2654435761u+got)>>13);host.sendTool(data);};
    QObject::connect(&viewer,&Link::toolReceived,&host,[&](QByteArray){viewer.toolConsumed();++got;if (counting) send();});
    host.hostInternet(cfg);
    check(until(20000,[&]{return frames>30 && ready;}),"no picture");
    until(3000,[]{return false;});
    const auto calm=frames;last=clock.elapsed();
    until(3000,[]{return false;});
    const auto usual=frames-calm;
    counting=true;last=clock.elapsed();const auto start=frames;
    for (int i=0;i<window;++i) send();
    until(6000,[&]{return ended;});
    counting=false;worst=qMax(worst,clock.elapsed()-last); // None at all is the longest wait.
    qInfo()<<"Pictures in 3 s without a copy"<<usual<<", in 6 s during one"<<frames-start<<", longest wait"<<worst<<"ms, copied"<<got*piece/1024<<"KiB";
    check(!ended && got>window,"the copy did not run");
    check(worst<1000,"a copy froze the picture");
    viewer.stop();host.stop();
}
}
int main(int argc,char **argv) {
    QCoreApplication::setOrganizationName("FluxDeskCheck");QCoreApplication::setApplicationName("Freeze check");
    QApplication app(argc,argv);
    QTemporaryDir home;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home.path());
    QSslSocket::setActiveBackend("openssl");
    styleApp();
    try {
        if (app.arguments().contains("--slow")) bulk();
        else {questions();qInfo("A question holds up only its own window");stall(app.arguments().value(int(app.arguments().indexOf("--pictures"))+1 ? int(app.arguments().indexOf("--pictures"))+1 : 999));qInfo("A stall is shown and has a way out");}
    } catch (const std::exception &e) {qCritical()<<"FAILED:"<<e.what();return 1;}
    return 0;
}
