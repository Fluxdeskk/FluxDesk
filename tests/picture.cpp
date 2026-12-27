// The viewer chooses the picture during a session: mode, size and speed,
// never more than the host set, remembered for the computer, taken back at
// any time, and unknown to earlier versions. Real connections with made-up
// displays.
#include "hostcontrol.h"
#include "viewingsession.h"
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QMenu>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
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
struct Pattern final : Capture {
    QImage image;
    int n=0;
    explicit Pattern(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> pattern(const flux::Display &d,int,Sound) {return std::make_unique<Pattern>(d);}
struct Pair {
    Link host{&pattern,{},[](const flux::Display &,Input){}};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QMap<int,QSize> sizes;
    PictureOffer offer;
    int offers=0,changes=0;
    bool ended=false,quic;
    QString why;
    Config cfg;
    explicit Pair(bool quic):quic(quic) {
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.mbps=40;cfg.control=true;
        cfg.screens={{"one","One",{0,0,1280,720},{1280,720}},{"two","Two",{1280,0,800,600},{800,600}}};
    }
    void start(QByteArray computer={}) {
        session.computer=std::move(computer);
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::pictureChanged,&session,[this]{++changes;});
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this](QString text){ended=true;why=text;});
        QObject::connect(&viewer,&Link::pictureOffered,&session,[this](PictureOffer o){offer=o;++offers;});
        QObject::connect(&viewer,&Link::frame,&session,[this](int i,Picture p){sizes[i]=p.image().size();});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(quic?15000:8000,[&]{return sizes.size()==2;}),"no picture");
    }
    bool shows(QSize first,QSize second) {return until(8000,[&]{return ended || (sizes.value(0)==first && sizes.value(1)==second);}) && !ended;}
    ~Pair() {viewer.stop();host.stop();}
};
void wire() {
    const PictureOffer good{1<<int(Mode::Weave)|1<<int(Mode::Motion),1080,80,{Mode::Weave,720,20}};
    const auto b=W::pictureOffer(good);
    const auto back=W::readPictureOffer(b);
    check(b.size()==11 && back && back->modes==good.modes && back->height==1080 && back->mbps==80 && back->now==good.now,"an offer does not read back");
    check(W::pictureOffer({}).size()==1 && W::readPictureOffer(W::pictureOffer({}))->modes==0,"the end of an offer");
    const auto wish=W::pictureWish({Mode::Motion,540,5});
    check(wish.size()==6 && W::readPictureWish(wish)==PictureChoiceNow{Mode::Motion,540,5},"a wish does not read back");
    const auto broken=[&](const QByteArray &from,int at,char value){auto x=from;x[at]=value;return x;};
    for (const auto &bad:{b.chopped(1),b+'x',QByteArray(),broken(b,1,0),broken(b,1,16),broken(b,1,4),broken(b,6,4),broken(b,3,7),broken(b,4,127),broken(b,8,9),broken(b,9,90)})
        check(!W::readPictureOffer(bad),"a malformed offer was read");
    for (const auto &bad:{wish.chopped(1),wish+'x',QByteArray(1,'\x17'),broken(wish,1,4),broken(wish,1,char(255)),broken(wish,2,99),broken(wish,4,127),W::pictureWish({Mode::Weave,0,0})})
        check(!W::readPictureWish(bad),"a malformed wish was read");
    // Never more than the host set.
    check(good.within({Mode::Exact,0,1000})==PictureChoiceNow{Mode::Weave,1080,80},"a wish went over the limits");
    check(good.within({Mode::Motion,540,0})==PictureChoiceNow{Mode::Motion,540,1},"a wish below the limits");
}
QMenu *menu(Pair &p) {
    auto *m=p.session.windows().first()->findChild<QMenu *>("pictureMenu");
    check(m,"there is no menu for the picture");
    p.session.windows().first()->fillPicture();
    return m;
}
void choose(Pair &p,const char *name) {
    auto *a=menu(p)->findChild<QAction *>(name);
    check(a && a->isEnabled(),"a choice is not in the menu");
    a->trigger();
}
void live(bool quic) {
    const QByteArray computer(32,'c');
    QSettings().remove("pictures");
    {
        Pair p(quic);p.start(computer);
        check(until(5000,[&]{return p.offer.modes;}),"the host offers nothing");
        check(p.offer.offers(Mode::Weave) && !p.offer.offers(Mode::Exact) && p.offer.height==0 && p.offer.mbps==40 && p.offer.now==PictureChoiceNow{Mode::Weave,0,40},"the offer is not what the host set");
        check(!menu(p)->parentWidget()->isHidden() && !menu(p)->findChild<QAction *>("mode2") && !menu(p)->findChild<QAction *>("mbps50"),"the menu offers more than the host");
        choose(p,"height540");
        check(p.shows({960,540},{720,540}),"a smaller picture does not arrive");
        check(until(3000,[&]{return p.offer.now.height==540;}) && p.changes==1,"the host does not say what it sends now");
        choose(p,"mbps5");
        check(until(5000,[&]{return p.offer.now==PictureChoiceNow{Mode::Weave,540,5};}) && p.shows({960,540},{720,540}),"a lower speed limit");
        // Someone who asks for more than is allowed gets the most that is.
        p.viewer.requestPicture({Mode::Exact,0,1000});
        check(until(5000,[&]{return p.offer.now==PictureChoiceNow{Mode::Weave,0,40};}) && p.shows({1280,720},{800,600}),"a wish over the limits");
        // Many in a row end in the last one, and not in as many restarts.
        const int before=p.changes;
        for (int i=0;i<200;++i) p.viewer.requestPicture({Mode::Weave,i%2?540:720,10+i%20});
        p.viewer.requestPicture({Mode::Weave,540,7});
        check(until(8000,[&]{return p.offer.now==PictureChoiceNow{Mode::Weave,540,7};}) && p.changes-before<6 && !p.ended,"a flood of wishes");
        choose(p,"height540");
        check(QSettings().value("pictures/"+QString::fromLatin1(computer.toHex().left(32))).toString()=="3,540,7","the choice is not remembered");
        // The host takes it back.
        p.host.allowPictureChoice(false);
        check(until(5000,[&]{return !p.offer.modes;}) && p.shows({1280,720},{800,600}) && menu(p)->parentWidget()->isHidden(),"the host could not take it back");
        const int after=p.changes;
        p.viewer.requestPicture({Mode::Weave,540,7});
        check(!until(1500,[&]{return p.changes!=after || p.ended;}),"it still works after the host took it back");
        p.host.allowPictureChoice(true);
        check(until(5000,[&]{return p.offer.modes && !menu(p)->parentWidget()->isHidden();}),"the host could not allow it again");
    }
    {
        Pair p(quic);p.start(computer);
        check(until(8000,[&]{return p.offer.now==PictureChoiceNow{Mode::Weave,540,7};}) && p.shows({960,540},{720,540}),"the next session does not start as the last one was");
    }
    {
        // The limits of the host count also for what was remembered, and one visit remembers nothing.
        Pair p(quic);p.cfg.resolution=720;p.cfg.mbps=20;p.start();
        check(until(5000,[&]{return p.offer.modes;}) && p.offer.height==720 && p.offer.mbps==20 && !menu(p)->findChild<QAction *>("height0") && !menu(p)->findChild<QAction *>("height1080"),"a limit of the size");
        const auto keys=QSettings().allKeys();
        choose(p,"height540");
        check(p.shows({960,540},{720,540}) && QSettings().allKeys()==keys,"one visit was remembered");
    }
    for (const int old:{0,1,2}) {
        Pair p(quic);
        if (old==0) p.viewer.limitAbilities(~Abilities(PictureChoice));
        else if (old==1) p.host.limitAbilities(~Abilities(PictureChoice));
        else p.cfg.pictureChoice=false;
        p.start(computer);
        check(!until(1500,[&]{return p.offers || p.changes || p.ended;}) && menu(p)->parentWidget()->isHidden(),"an earlier version or a host that does not want it got messages about the picture");
        p.viewer.requestPicture({Mode::Weave,540,7});
        check(p.shows({1280,720},{800,600}),"the picture changed anyway");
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
    app.setOrganizationName("FluxDesk");app.setApplicationName("PictureTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    try {
        wire();live(app.arguments().contains("--quic"));
        qInfo()<<"The viewer's choice of the picture: limits, floods, memory, taking it back and earlier versions";
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
