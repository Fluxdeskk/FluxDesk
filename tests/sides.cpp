// Switching sides: whoever watches shows their own computer instead. A real
// main window plays each of the two computers in turn, against a bare
// connection, with made-up displays and nothing that touches the pointer.
#include "guide.h"
#include "home.h"
#include "participants.h"
#include "relays.h"
#include "saveddevices.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QThread>
#include <stdexcept>
using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(2);
    }
    return true;
}
struct Still final : Capture {
    QImage image;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
const flux::Display screen{"one","One",{0,0,640,360},{640,360}};
std::unique_ptr<Capture> still(const flux::Display &d,int,Sound) {return std::make_unique<Still>(d);}
Config shared(bool control) {
    Config cfg;cfg.screens.append(screen);cfg.control=control;cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;
    return cfg;
}
}
namespace flux { struct SidesTest {
    static void prepare() {
        Home::eyes=[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture> {return std::make_unique<Still>(d);};
        Home::seen=[]{return QVector<flux::Display>{screen};};
        Home::permitted=[](bool,QString &){return true;};
        AccessGuide::skip=true;
        QSettings().setValue("relays/source","public");
    }
    // The window looks at another computer, and shows this one there instead.
    static void watching(bool control,bool wanted) {
        const auto far=QByteArray(32,'z'),farId=Saved::publicKey(far);
        const auto me=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),farId);
        Link other(&still,{},[](const flux::Display &,Input){});
        int offers=0;bool full=false;QString invitation;
        QObject::connect(&other,&Link::returning,&other,[&]{other.acceptSaved(shared(true));other.allowSides(true);});
        QObject::connect(&other,&Link::sidesOffered,&other,[&](bool c){++offers;full=c;});
        QObject::connect(&other,&Link::sidesInvited,&other,[&](const QString &text){invitation=text;});
        other.openSaved(Saved::port(farId),far,Saved::publicKey(me),RelayAccess::Disabled);
        Home home;home.internetAccess->setChecked(false);home.show();
        Saved::Device there;there.name="Other computer";there.key=farId;there.local=true;there.place="127.0.0.1";
        home.reconnect(there);
        check(until(20000,[&]{return home.sessions.size()==1 && !home.link;}),"could not view the other computer");
        auto *client=home.sessions[0];
        // The menu of the session has it, once both can.
        check(until(5000,[&]{return bool(client->abilities&SideSwitch);}),"the other computer does not say that it can");
        // Whoever sees this screen would see the other sessions that are open here.
        home.sessions.append(client);
        home.offerSides(client);home.askSides(client,control);
        check(!home.sidesDialog && !home.turning && !until(500,[&]{return offers>0;}),"another open session is shown as well");
        home.sessions.removeLast();
        const auto button=[&](QDialogButtonBox::StandardButton which){return home.sidesDialog->findChild<QDialogButtonBox *>()->button(which);};
        if (wanted) {
            // The other computer picks the moment, so a click that was on its way does not count, and a no gives some rest.
            other.wantSides();
            check(until(5000,[&]{return !home.sidesDialog.isNull();}) && !button(QDialogButtonBox::Save)->isEnabled(),"the button takes a click at once");
            button(QDialogButtonBox::Cancel)->click();
            check(until(3000,[&]{return home.sidesDialog.isNull();}),"the question stays");
            for (int i=0;i<3;++i) other.wantSides();
            check(!until(1500,[&]{return !home.sidesDialog.isNull();}),"it asks again and again");
            client->sides.quiet=QDeadlineTimer();other.wantSides();
        } else home.offerSides(client);
        check(until(5000,[&]{return !home.sidesDialog.isNull();}),"nobody is asked here first");
        auto *sheet=home.sidesDialog.data();
        auto *yes=button(QDialogButtonBox::Save);
        check(until(2000,[&]{return yes->isEnabled();}),"nobody can agree");
        check(!yes->isDefault(),"someone who types agrees by accident");
        const auto levels=sheet->findChildren<QPushButton *>("segment");
        check(levels.size()==2 && levels[0]->isChecked(),"it does not begin with only watching");
        if (control) levels[1]->click();
        yes->click();
        if (!wanted) {
            check(until(5000,[&]{return offers==1;}) && full==control,"the other computer hears nothing, or something else");
            check(!home.link && !home.sharing && invitation.isEmpty(),"it shares before anyone agreed");
            // A no changes nothing, and the next question has to wait a moment.
            other.answerRequest(false);
            check(until(5000,[&]{return !home.turning;}) && home.sessions.size()==1 && !home.link,"a no was not heard");
            home.askSides(client,control);
            check(until(5000,[&]{return !home.turning;}) && offers==1,"it asks again at once");
            check(!until(3200,[&]{return client->ending();}),"the session ended");
            // A yes that comes much later must not show this screen.
            Home::sidesWithin=600;home.askSides(client,control);
            check(until(5000,[&]{return offers==2;}),"it can never ask again");
            check(until(3000,[&]{return !home.turning;}),"an offer lasts for ever");
            other.answerRequest(true);
            check(!until(1500,[&]{return home.link || !invitation.isEmpty();}) && home.sessions.size()==1,"a late yes counts");
            Home::sidesWithin=40000;home.askSides(client,control);
            check(until(5000,[&]{return offers==3;}),"it cannot ask after a late yes");
            other.answerRequest(true);
        } else check(!until(500,[&]{return offers>0;}),"the person who asked for it is asked again");
        check(until(20000,[&]{return !invitation.isEmpty();}),"no invitation comes");
        check(until(8000,[&]{return home.sessions.isEmpty();}) && home.link && !home.sharing,"the view stays, or nobody can come");
        // The other one comes. Nobody here is asked once more.
        Link viewer;int frames=0;bool live=false,may=false;
        QObject::connect(&viewer,&Link::started,&viewer,[&](const Config &c,bool){live=true;may=c.control;});
        QObject::connect(&viewer,&Link::frame,&viewer,[&](int id,const Picture &p){++frames;viewer.presented(id,p.sequence);});
        viewer.join(invitation);
        check(until(20000,[&]{return live && frames>2;}) && home.sharing && home.sessions.isEmpty(),"the other computer does not see this one");
        check(may==control,"it may do more or less than was chosen");
        viewer.stop();
        check(until(10000,[&]{return !home.busy();}),"not back to waiting");
    }
    // The window is the computer that was watched. Its person agrees and then watches.
    static void watched() {
        Home home;home.internetAccess->setChecked(false);home.show();
        Saved::Device laptop;laptop.key=Saved::publicKey(QByteArray(32,'a'));laptop.name="Laptop";laptop.local=true;laptop.control=true;laptop.everyDisplay=true;laptop.files=true;
        const auto host=Saved::publicKey(Saved::seed(Saved::hostRole(true),true));
        check(Saved::save(laptop,true),"could not allow the device");home.refreshDevices();home.listenForSaved();
        Home::sidesLeave=400;
        Link visit;QList<int> answers;bool may=false,over=false;
        QObject::connect(&visit,&Link::abilitiesChanged,&visit,[&](Abilities a){may=a&SideSwitch;});
        QObject::connect(&visit,&Link::sidesAnswered,&visit,[&](int a){answers.append(a);});
        QObject::connect(&visit,&Link::finished,&visit,[&]{over=true;});
        visit.openSaved(0,QByteArray(32,'a'),host,RelayAccess::Disabled,{QHostAddress::LocalHost});
        check(until(20000,[&]{return may && home.sharing;}),"the visit does not offer to switch");
        check(until(3000,[&]{return !home.askSwitch->isHidden();}),"the person here has no way to ask for it");
        home.askSwitch->click();
        check(until(5000,[&]{return answers.contains(HostWire::SidesWanted);}),"the other side does not hear the wish");
        // That was the answer to the next offer, and to one only.
        answers.clear();visit.offerSides(true);
        check(until(5000,[&]{return answers==QList<int>{HostWire::SidesAgreed};}) && !home.findChild<QMessageBox *>("hostRequest"),"the person who asked for it is asked again");
        answers.clear();visit.offerSides(true);
        QMessageBox *box=nullptr;
        check(until(5000,[&]{box=home.findChild<QMessageBox *>("hostRequest");return box!=nullptr;}) && box->text().contains("Laptop"),"the person here is not asked");
        // The other computer, which waits for this one.
        Link other(&still,{},[](const flux::Display &,Input){});QString invitation;
        QObject::connect(&other,&Link::invitation,&other,[&](const QString &text){invitation=text;});
        QObject::connect(&other,&Link::pending,&other,&Link::approve);
        other.hostInternet(shared(false));
        check(until(15000,[&]{return !invitation.isEmpty();}),"no invitation");
        // What comes without a yes leads nowhere.
        visit.giveSides(invitation);
        check(!until(1500,[&]{return !home.switchTo.isEmpty() || over;}),"it goes there although nobody agreed");
        box->button(QMessageBox::Yes)->click();
        check(until(5000,[&]{return answers.contains(HostWire::SidesAgreed);}),"the yes was not heard");
        visit.giveSides(invitation);
        check(until(5000,[&]{return answers.contains(HostWire::SidesTaken);}) && home.switchTo==invitation,"the invitation got lost");
        // The other side should leave now. If it does not, this one does.
        check(until(8000,[&]{return over;}),"the visit never ends");
        check(until(25000,[&]{return home.sessions.size()==1 && !home.sharing;}),"it does not go to the other computer");
        home.sessions[0]->end();
        check(until(10000,[&]{return home.sessions.isEmpty() && !home.busy();}),"not back to waiting");
        Saved::remove(laptop,true);
    }
};}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("FluxDeskTest");app.setApplicationName(QString("Sides-%1").arg(app.applicationPid()));
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    const auto clean=qScopeGuard([]{QSettings().clear();QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();});
    SidesTest::prepare();
    int result=0;
    try {
        styleApp();
        if (app.arguments().contains("--watched")) SidesTest::watched();
        else {SidesTest::watching(false,false);SidesTest::watching(true,true);}
        qInfo()<<"Whoever watches shows their own computer instead";
    } catch (const std::exception &e) {qCritical().noquote()<<"Failed:"<<e.what();result=1;}
    return result;
}
