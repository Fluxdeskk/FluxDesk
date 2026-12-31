// Where the host's displays are: following them, arranging them from the
// viewer, and dragging from one to the next. Real connections, viewer windows,
// menus and dialogs. The desktop is made up, so no display ever moves here.
#include "arrangedialog.h"
#include "viewingsession.h"
#include "screenmap.h"
#include "workload.h"
#include "shrink.h"
#include "viewer.h"
#include <QCursor>
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <mutex>
#include <random>
#include <stdexcept>

using namespace flux;
namespace W=HostWire;
using Arrange::Spot;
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
flux::Display screen(QString id,QRect bounds,bool extra=false) {
    flux::Display d{id,id,bounds,bounds.size()};
    d.hardwareId="hw-"+id;d.virtualScreen=extra;
    return d;
}
// The desktop of the host, as its system would show it.
struct Desk final : Arranger {
    std::mutex mutex;
    QVector<flux::Display> list;
    std::atomic_int placed=0;
    std::atomic_bool refuse=false;
    QVector<flux::Display> displays() override {std::lock_guard lock(mutex);return list;}
    bool place(const QVector<flux::Display> &wanted) override {
        if (refuse) return false;
        ++placed;
        for (const auto &d:wanted) move(d.id,d.bounds.topLeft());
        return true;
    }
    void move(const QString &id,QPoint to) {
        std::lock_guard lock(mutex);
        for (auto &d:list) if (d.id==id) d.bounds.moveTopLeft(to);
    }
    QPoint at(const QString &id) {
        for (const auto &d:displays()) if (d.id==id) return d.bounds.topLeft();
        return {-1,-1};
    }
};
std::shared_ptr<Desk> strict; // Its captures end when their display changes, as the system's do.
struct Still final : Capture {
    QImage image;
    const QString id;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32),id(d.id) {image.fill(qRgb(40,90,140));}
    bool acquire(int) override {
        if (const auto desk=strict) {
            const auto now=desk->displays();
            if (std::none_of(now.begin(),now.end(),[this](const flux::Display &d){return d.id==id && d.pixels==image.size();}))
                throw std::runtime_error("Display configuration changed. Create a new invitation.");
        }
        image.setPixel(0,0,qRgb(++n%256,1,2));return true;
    }
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> still(const flux::Display &d,int,Sound) {return std::make_unique<Still>(d);}
struct Pair {
    struct Hit {QString id;QPoint at;Input event;};
    QList<Hit> hits;
    std::shared_ptr<Desk> desk=std::make_shared<Desk>();
    // As inject() finds the point on the desktop.
    Link host{&still,{},[this](const flux::Display &d,Input e){
        hits.append({d.id,{d.bounds.x()+qRound((d.bounds.width()-1)*e.x/65535.),d.bounds.y()+qRound((d.bounds.height()-1)*e.y/65535.)},e});
    }};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QVector<Spot> spots;
    int serial=0,layouts=0,answer=-1,frames=0,moved=0;
    bool ended=false,ready=false,follows=false;
    QString why;
    void connectAll(Config cfg,bool quic=false) {
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::displayMoved,&session,[this]{++moved;});
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this](QString text){ended=true;why=text;});
        QObject::connect(&viewer,&Link::frame,&session,[this]{++frames;});
        QObject::connect(&viewer,&Link::abilitiesChanged,&session,[this](Abilities a){follows=a&PointerPlace;});
        QObject::connect(&viewer,&Link::virtualScreenAction,&session,[this](QString,bool on){ready=on;});
        QObject::connect(&viewer,&Link::displayLayout,&session,[this](int n,QVector<Spot> s){serial=n;spots=s;++layouts;});
        QObject::connect(&viewer,&Link::arrangementAnswered,&session,[this](int a){answer=a;});
        cfg.mode=Mode::Weave;cfg.fps=20;
        host.setDisplaySource([desk=desk]{return desk->displays();});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until(quic?15000:6000,[&]{return frames>0;}),"no picture");
    }
    void wait(const std::function<bool()> &ok,const char *what) {
        if (until(8000,ok)) return;
        for (const auto &s:std::as_const(spots)) qWarning()<<s.display<<s.area;
        for (const auto &h:hits.last(qMin<qsizetype>(hits.size(),6))) qWarning()<<h.id<<h.at<<int(h.event.action);
        qWarning()<<what<<answer<<layouts<<desk->placed.load()<<why;
        throw std::runtime_error(what);
    }
    Viewer *window(int id) {
        for (auto *w:session.windows()) if (w->displayIndex()==id) return w;
        return nullptr;
    }
    QPoint spot(int id) const {
        for (const auto &s:spots) if (s.display==id) return s.area.topLeft();
        return {-9999,-9999};
    }
    // Where a click in the middle of a display's window lands on the desktop.
    QPoint click(int id) {
        const auto before=hits.size();
        viewer.input(id,{Action::Move,32768,32768});
        wait([&]{return hits.size()>before;},"a click did not arrive");
        return hits.last().at;
    }
    ~Pair() {viewer.stop();host.stop();}
};
Config sharing(const QVector<flux::Display> &screens) {
    Config cfg;
    cfg.screens=screens;cfg.control=true;
    return cfg;
}

void geometry() {
    const QRect a(0,0,1920,1080),b(1920,0,1920,1080),c(3840,0,1280,720);
    check(Arrange::fits({a,b,c}) && Arrange::fits({a}) && !Arrange::fits({}) && !Arrange::fits({a,c}) &&
          !Arrange::fits({a,b.translated(-1,0)}) && Arrange::fits({a,QRect(1920,1080,100,100)}),"what fits is wrong");
    check(Arrange::settle({a,b,c})==QVector<QRect>({a,b,c}),"a good arrangement was changed");
    // The one in between goes. The next closes the gap, and only that.
    check(Arrange::settle({a,c})==QVector<QRect>({a,c.translated(-1920,0)}),"the gap stayed");
    // Dropped above the first, nearly level: level. The third follows.
    auto up=Arrange::settle({a,b.translated(-1900,-1000),c},1);
    check(up[0]==a && up[1]==QRect(0,-1080,1920,1080) && up[2]==c.translated(-1920,0),"a display did not snap above another");
    // Dropped on top of another one: beside it.
    up=Arrange::settle({a,QRect(1500,100,1920,1080)},1);
    check(up[0]==a && up[1].x()==1920,"an overlap was kept");
    check(Arrange::around({a,b},1)==QVector<QRect>({a.translated(-1920,0),a}),"another main display");
    std::mt19937 random(5);
    const auto pick=[&](int from,int to){return from+int(random()%quint32(to-from));};
    for (int round=0;round<4000;++round) {
        QVector<QRect> areas;
        for (int i=0,n=pick(2,7);i<n;++i) areas.append({pick(-9000,9000),pick(-9000,9000),pick(320,5120),pick(240,2880)});
        const auto done=Arrange::settle(areas,round%2 ? pick(0,int(areas.size())) : -1);
        check(Arrange::fits(done),"displays overlap or stand apart");
        for (int i=0;i<areas.size();++i) check(done[i].size()==areas[i].size(),"a display changed its size");
        check(Arrange::settle(done)==done,"a settled arrangement moved again");
    }
    check(Arrange::beside({screen("a",a),screen("b",a.translated(0,-1080))})==QPoint(1920,0) &&
          Arrange::beside({screen("a",a),screen("b",b.translated(0,300))})==QPoint(3840,300) && Arrange::beside({}).isNull(),
          "a new display would stand apart");
    const QVector<Spot> spots{{0,a},{1,b},{2,a.translated(0,-1080)},{-1,a.translated(-1920,0)}};
    check(Arrange::land(spots,0,{2000,500},{1}).display==1 && Arrange::land(spots,0,{2000,500},{1}).at==QPoint(2000,500),"a drag stopped");
    auto held=Arrange::land(spots,0,{2000,500},{});
    check(held.display==0 && held.at==QPoint(1919,500),"a drag entered a display it may not");
    held=Arrange::land(spots,0,{-50,500},{1,2});
    check(held.display==0 && held.at==QPoint(0,500),"a drag entered a display that is not shared");
    check(Arrange::land(spots,0,{9000,500},{1}).at==QPoint(3839,500),"a drag left the desktop");
    qInfo()<<"Geometry passed";
}
void memory() {
    auto one=screen("one",{0,0,1920,1080}),two=screen("two",{-1920,0,1920,1080});
    Arrange::remember({one,two});
    check(Arrange::recall({one,two}).isEmpty(),"an arrangement in place was applied again");
    auto fresh=two;fresh.id="later number";fresh.bounds.moveTopLeft({1920,0});
    const auto back=Arrange::recall({one,fresh});
    check(back.size()==2 && back[1].id=="later number" && back[1].bounds.topLeft()==QPoint(-1920,0),"the arrangement was forgotten");
    auto other=fresh;other.hardwareId="hw-other";
    check(Arrange::recall({one,other}).isEmpty(),"another display took its place");
    auto small=fresh;small.bounds.setSize({1280,720});
    check(Arrange::recall({one,small}).isEmpty(),"a display of another size took its place");
    auto twin=one;twin.id="twin";twin.bounds.moveTopLeft({1920,0});
    Arrange::remember({one,twin});
    check(Arrange::recall({one,twin}).isEmpty(),"two that look the same were told apart");
    // Position does not decide whether a display is still there. Its size does.
    auto away=one;away.bounds.moveTopLeft({5,6});
    check(displaysPresent({one},{away,two}) && !displaysIntact({one},{away}) && !displaysPresent({one},{two}) &&
          !displaysPresent({one},{small}) && !displaysPresent({},{one}),"a display that moved counts as gone");
    qInfo()<<"Remembered arrangements passed";
}
void wire() {
    QVector<Spot> spots;
    for (int i=0;i<31;++i) spots.append({i%5?i:-1,{-32768+i,32767-i,100+i,65535}});
    const auto parts=W::layout(200,spots);
    QVector<Spot> back;
    for (const auto &b:parts) {
        const auto p=W::readLayout(b);
        check(b.size()<=128 && p && p->serial==200 && p->parts==3,"a part is wrong");
        back+=p->spots;
        for (int n=0;n<b.size();++n) if ((n-4)%9) check(!W::readLayout(b.left(n)),"half a part was read");
    }
    check(back==spots,"the layout changed on the way");
    QVector<QPoint> at,read;
    for (int i=0;i<31;++i) at.append({-32768+i,32767-i});
    quint8 serial=0;
    const auto b=W::places(7,at);
    check(b.size()<=128 && W::readPlaces(b,serial,read) && serial==7 && read==at,"positions changed on the way");
    for (int n=0;n<b.size();++n) check(!W::readPlaces(b.left(n),serial,read),"half a request was read");
    auto bad=parts[0];bad[4]=char(maxDisplays);
    check(!W::readLayout(bad),"a display that cannot exist was read");
    qInfo()<<"Messages passed";
}
// What was reported: the virtual screen becomes the main display and the first
// one moves to its left. Clicks on both have to follow.
void follow(bool quic) {
    Pair pair;
    pair.desk->list={screen("a",{0,0,320,180}),screen("b",{320,0,320,180},true)};
    pair.host.enableArranging(pair.desk);
    pair.connectAll(sharing(pair.desk->list),quic);
    pair.wait([&]{return pair.spots.size()==2;},"the viewer does not know the layout");
    check(pair.click(0)==QPoint(160,90) && pair.click(1)==QPoint(480,90),"clicks were wrong from the start");
    pair.desk->move("a",{-320,0});pair.desk->move("b",{0,0});
    pair.wait([&]{return pair.moved==2 && pair.spot(0)==QPoint(-320,0);},"the host did not follow the displays");
    check(pair.click(0)==QPoint(-160,90) && pair.click(1)==QPoint(160,90),"clicks went to another display");
    pair.desk->move("b",{-320,-180});pair.desk->move("a",{0,0});
    pair.wait([&]{return pair.spot(1)==QPoint(-320,-180);},"the second arrangement was not followed");
    check(pair.click(0)==QPoint(160,90) && pair.click(1)==QPoint(-160,-90) && !pair.ended,"clicks were wrong after the second");
    // A display that the system does not list for a moment stays as it was.
    {std::lock_guard lock(pair.desk->mutex);pair.desk->list.clear();}
    until(700,[]{return false;});
    check(pair.click(0)==QPoint(160,90) && !pair.ended,"an empty answer was taken for an arrangement");
    qInfo()<<"Clicks followed every arrangement"<<(quic?"over QUIC":"");
}
ArrangeDialog *openDialog(Pair &pair) {
    auto *action=pair.window(0)->findChild<QAction *>("arrangeDisplays");
    check(action,"the menu does not offer to arrange displays");
    action->trigger();
    auto *dialog=pair.window(0)->findChild<ArrangeDialog *>();
    check(dialog && dialog->isVisible(),"the dialog did not open");
    return dialog;
}
void mouse(QWidget *w,QEvent::Type type,QPointF at,Qt::MouseButton button,Qt::MouseButtons held) {
    QMouseEvent e(type,at,w->mapToGlobal(at),button,held,Qt::NoModifier);
    QApplication::sendEvent(w,&e);
}
void pull(QWidget *w,QPoint from,QPoint to) {
    mouse(w,QEvent::MouseButtonPress,from,Qt::LeftButton,Qt::LeftButton);
    for (int i=1;i<=4;++i) mouse(w,QEvent::MouseMove,from+(to-from)*i/4,Qt::NoButton,Qt::LeftButton);
    mouse(w,QEvent::MouseButtonRelease,to,Qt::LeftButton,Qt::NoButton);
}
void dialogs(bool quic) {
    Pair pair;
    // A third display of the host is not shared. It still takes up room.
    pair.desk->list={screen("a",{0,0,320,180}),screen("b",{320,0,320,180}),screen("private",{-200,0,200,150})};
    pair.host.enableArranging(pair.desk);
    pair.connectAll(sharing(pair.desk->list.first(2)),quic);
    pair.wait([&]{return pair.spots.size()==3;},"the viewer does not know the layout");
    check(pair.spots[2].display==-1,"a display that is not shared was named");
    auto *dialog=openDialog(pair);
    auto *board=dialog->findChild<ArrangeBoard *>();
    auto *save=dialog->findChild<QPushButton *>("primary"),*main=dialog->findChild<QPushButton *>("mainDisplay");
    check(!save->isEnabled() && board->main()==0,"nothing changed, but it can be applied");
    // Drag the second display above the first.
    pull(board,board->tileRect(1).center(),board->tileRect(0).center()-QPoint(0,board->tileRect(0).height()));
    check(board->places().value(1)==QPoint(0,-180) && board->places().value(0).isNull() && save->isEnabled(),"the tile did not snap above");
    save->click();
    check(!save->isEnabled(),"it can be applied twice");
    pair.wait([&]{return pair.answer==W::Done && pair.desk->at("b")==QPoint(0,-180);},"the displays did not move");
    pair.wait([&]{return !pair.window(0)->findChild<ArrangeDialog *>();},"the dialog stayed open");
    check(pair.click(1)==QPoint(160,-90) && pair.desk->at("private")==QPoint(-200,0),"clicks did not follow, or another display moved");
    // Another main display, with the keyboard for the rest.
    dialog=openDialog(pair);board=dialog->findChild<ArrangeBoard *>();
    save=dialog->findChild<QPushButton *>("primary");main=dialog->findChild<QPushButton *>("mainDisplay");
    board->setFocus();
    QKeyEvent tab(QEvent::KeyPress,Qt::Key_Tab,Qt::NoModifier);
    if (board->selected()!=1) QApplication::sendEvent(board,&tab);
    check(board->selected()==1 && main->isEnabled(),"the keyboard did not reach the second display");
    main->click();
    check(!main->isEnabled() && board->places().value(1).isNull(),"it is not the main display");
    QKeyEvent right(QEvent::KeyPress,Qt::Key_Right,Qt::NoModifier);
    QApplication::sendEvent(board,&right);
    check(board->places().value(0)==QPoint(-320,0),"the arrow key did not move it to the right");
    // The host refuses, then it works.
    pair.desk->refuse=true;pair.answer=-1;
    save->click();
    pair.wait([&]{return pair.answer==W::Failed;},"a refusal was not told");
    // A later request must not end with the wait for this one.
    check(!dialog->findChild<QTimer *>(QString(),Qt::FindDirectChildrenOnly)->isActive(),"it still waits for an answer");
    check(dialog->isVisible() && save->isEnabled() && dialog->findChild<QLabel *>("arrangeNote")->text().contains("could not"),"the dialog does not say why");
    pair.desk->refuse=false;pair.answer=-1;
    save->click();
    pair.wait([&]{return pair.answer==W::Done && pair.desk->at("a")==QPoint(-320,0) && pair.desk->at("b").isNull();},"the main display did not change");
    // Requests that no dialog makes: old, overlapping, apart, without a main display, of another length.
    pair.wait([&]{return pair.spot(0)==QPoint(-320,0);},"the layout is old");
    const auto ask=[&](int serial,QVector<QPoint> places,int expected,const char *why){
        pair.answer=-1;
        const int placed=pair.desk->placed;
        pair.viewer.requestArrangement(serial,places);
        pair.wait([&]{return pair.answer>=0;},"no answer");
        check(pair.answer==expected && pair.desk->placed==placed && !pair.ended,why);
    };
    QVector<QPoint> same;
    for (const auto &s:std::as_const(pair.spots)) same.append(s.area.topLeft());
    ask(pair.serial-1,same,W::Unavailable,"an old request moved displays");
    ask(pair.serial,same.first(2),W::Unavailable,"a request for fewer displays was taken");
    ask(pair.serial,QVector<QPoint>(3,QPoint()),W::Failed,"displays may overlap");
    auto apart=same;apart[2]={5000,5000};
    ask(pair.serial,apart,W::Failed,"displays may stand apart");
    auto adrift=same;for (auto &p:adrift) p+=QPoint(7,7);
    ask(pair.serial,adrift,W::Failed,"there may be no main display");
    ask(pair.serial,same,W::Done,"no change was refused");
    // Without control there is nothing to arrange.
    openDialog(pair);
    pair.host.revokeControl();
    pair.wait([&]{return pair.spots.isEmpty() && !pair.window(0)->findChild<QAction *>("arrangeDisplays") &&
                         !pair.window(0)->findChild<ArrangeDialog *>();},"it is still offered without control");
    check(!pair.ended,"the session ended");
    qInfo()<<"Arranging from the session menu passed"<<(quic?"over QUIC":"");
}
void earlier() {
    for (const bool host:{true,false}) {
        Pair pair;
        pair.desk->list={screen("a",{0,0,320,180}),screen("b",{320,0,320,180})};
        (host?pair.host:pair.viewer).limitAbilities(ArrangeDisplays-1);
        pair.host.enableArranging(pair.desk);
        pair.connectAll(sharing(pair.desk->list));
        pair.desk->move("a",{-320,0});pair.desk->move("b",{0,0});
        pair.wait([&]{return pair.moved==2;},"the host did not follow the displays");
        check(pair.click(0)==QPoint(-160,90) && !pair.layouts && !pair.ended &&
              !pair.window(0)->findChild<QAction *>("arrangeDisplays"),"an earlier version received something it does not know");
    }
    qInfo()<<"Earlier versions on either side passed";
}
// The virtual screen goes and comes back. It returns to where it was put.
void returning() {
    QSettings().clear();
    Pair pair;
    pair.desk->list={screen("a",{0,0,320,180})};
    int made=0;
    pair.host.enableVirtualScreen([&](const CancelScreen &) {
        auto d=screen(QString("v%1").arg(++made),{320,0,320,180},true);
        d.hardwareId="hw-virtual";
        {std::lock_guard lock(pair.desk->mutex);pair.desk->list.append(d);}
        if (made==3) {
            // The system moves it once more at the end, after it was seen.
            QThread::msleep(800);
            d.bounds.moveTop(20);
            pair.desk->move(d.id,d.bounds.topLeft());
        }
        return VirtualScreen{d,std::shared_ptr<void>(new int(0),[desk=pair.desk,id=d.id](void *p){
            delete static_cast<int *>(p);
            std::lock_guard lock(desk->mutex);
            desk->list.removeIf([&](const flux::Display &x){return x.id==id;});
            for (auto &x:desk->list) if (x.id=="a") x.bounds.moveTopLeft({});
        }),{}};
    });
    QObject::connect(&pair.host,&Link::virtualScreenRequested,&pair.session,[&]{pair.host.answerVirtualScreen(true);});
    pair.host.enableArranging(pair.desk);
    pair.connectAll(sharing(pair.desk->list));
    const auto add=[&]{
        pair.wait([&]{return pair.ready;},"a virtual screen was not offered");
        pair.window(0)->findChild<QAction *>("virtualScreen")->trigger();
        pair.wait([&]{return pair.window(1) && pair.spots.size()==2;},"the virtual screen did not come");
    };
    add();
    until(900,[]{return false;});
    check(pair.desk->placed==0,"a first virtual screen was moved");
    // Someone arranges it in the settings of the host.
    pair.desk->move("a",{-320,0});pair.desk->move("v1",{0,0});
    pair.wait([&]{return pair.spot(1).isNull();},"the arrangement was not seen");
    pair.viewer.removeVirtualScreen(1);
    pair.wait([&]{return !pair.window(1) && pair.spots.size()==1;},"the virtual screen stayed");
    check(!pair.window(0)->findChild<QAction *>("arrangeDisplays"),"one display can be arranged");
    add();
    pair.wait([&]{return pair.desk->at("v2").isNull() && pair.spot(0)==QPoint(-320,0);},"the arrangement did not come back");
    check(pair.click(0)==QPoint(-160,90) && pair.click(1)==QPoint(160,90) && pair.desk->placed==1 && !pair.ended,"clicks were wrong after that");
    // Where the system puts it meanwhile is not taken for an arrangement.
    pair.viewer.removeVirtualScreen(1);
    pair.wait([&]{return !pair.window(1) && pair.spots.size()==1;},"the second virtual screen stayed");
    add();
    pair.wait([&]{return pair.desk->at("v3").isNull() && pair.spot(0)==QPoint(-320,0);},"the system's own place replaced the arrangement");
    check(!pair.ended,"the session ended");
    qInfo()<<"A virtual screen came back to its place";
}
void drags() {
    Pair pair;
    pair.desk->list={screen("a",{0,0,400,300}),screen("b",{400,0,400,300})};
    pair.host.enableArranging(pair.desk);
    pair.connectAll(sharing(pair.desk->list));
    pair.wait([&]{return pair.spots.size()==2;},"the viewer does not know the layout");
    auto *a=pair.window(0),*b=pair.window(1);
    a->showNormal();b->showNormal();
    a->setGeometry(20,40,340,255);b->setGeometry(400,40,340,255);
    until(100,[]{return false;});
    auto *canvas=a->findChild<QWidget *>("desktop");
    const auto last=[&]{return pair.hits.isEmpty()?Pair::Hit{}:pair.hits.last();};
    const auto press=[&](QPoint at){
        mouse(canvas,QEvent::MouseButtonPress,at,Qt::LeftButton,Qt::LeftButton);
        pair.wait([&]{return last().event.action==Action::Down && last().id=="a";},"the button did not go down");
    };
    const auto moveTo=[&](QPoint at){mouse(canvas,QEvent::MouseMove,at,Qt::NoButton,Qt::LeftButton);};
    const auto release=[&](QPoint at){mouse(canvas,QEvent::MouseButtonRelease,at,Qt::LeftButton,Qt::NoButton);};
    // The button came up there. A tooltip can take the focus right after it.
    const auto dropped=[&](const QString &id){
        for (auto it=pair.hits.crbegin();it!=pair.hits.crend();++it) if (it->event.action!=Action::Release && it->event.action!=Action::Move)
            return it->event.action==Action::Up && it->id==id;
        return false;
    };
    // Over the other window: that display, at the place under the pointer.
    press({100,100});
    const auto over=canvas->mapFromGlobal(b->mapToGlobal(b->rect().center()));
    moveTo(over);
    pair.wait([&]{return last().id=="b" && last().event.action==Action::Move;},"a drag did not reach the other window");
    check((last().at-QPoint(600,150)).manhattanLength()<8,"the drag is elsewhere in the other window");
    // Between the windows it waits at the edge of the first.
    moveTo({canvas->width()+20,120});
    pair.wait([&]{return last().id=="a";},"a drag beside the windows went on");
    check(last().at.x()==399,"a drag beside the window did not stop at the edge");
    release(over);
    pair.wait([&]{return dropped("b");},"the drop did not reach the other window");
    // The other window is hidden. The drag goes on beyond the edge.
    b->hide();
    press({100,100});
    moveTo({canvas->width()+34,120});
    pair.wait([&]{return last().id=="b";},"a drag did not enter a hidden display");
    check(qAbs(last().at.x()-440)<6,"a drag entered a hidden display at another place");
    moveTo({canvas->width()/2,120});
    pair.wait([&]{return last().id=="a" && qAbs(last().at.x()-200)<6;},"a drag did not come back");
    moveTo({canvas->width()+34,120});
    release({canvas->width()+34,120});
    pair.wait([&]{return dropped("b");},"the drop missed the hidden display");
    // Nothing is held any more, so moving beside the picture says nothing.
    until(50,[]{return false;});
    const auto quiet=pair.hits.size();
    mouse(canvas,QEvent::MouseMove,QPointF(canvas->width()+50,120),Qt::NoButton,Qt::NoButton);
    until(150,[]{return false;});
    check(pair.hits.size()==quiet,"the pointer moved without a button");
    // Full screen: held against the edge of the monitor.
    // These events do not count as held buttons for the menu at the edge, so
    // the system's pointer stays away from it.
    QCursor::setPos(a->screen()->geometry().center()-QPoint(60,60));
    a->showFullScreen();
    pair.wait([&]{return a->isFullScreen() && canvas->width()==a->screen()->geometry().width();},"no full screen");
    press({canvas->width()/2,canvas->height()/2});
    const QPoint edge(canvas->width()-1,canvas->height()/2);
    moveTo(edge);
    pair.wait([&]{return last().event.action==Action::Move && last().id=="a";},"the edge was not reached");
    pair.wait([&]{return last().id=="b";},"pushing against the edge did nothing");
    check(last().at.x()>450 && last().at.x()<550,"pushing went too far or not far enough");
    release(edge);
    pair.wait([&]{return dropped("b");},"the drop after pushing missed");
    // Another button goes down and up while the drag is on the other display.
    const auto found=[&](Action action,const QString &id,int button){
        return std::any_of(pair.hits.cbegin(),pair.hits.cend(),[&](const Pair::Hit &h){return h.event.action==action && h.id==id && h.event.code==button;});
    };
    press({canvas->width()/2,canvas->height()/2});
    moveTo(edge);
    pair.wait([&]{return last().id=="b";},"pushing again did nothing");
    pair.hits.clear();
    mouse(canvas,QEvent::MouseButtonPress,edge,Qt::RightButton,Qt::LeftButton|Qt::RightButton);
    mouse(canvas,QEvent::MouseButtonRelease,edge,Qt::RightButton,Qt::LeftButton);
    pair.wait([&]{return found(Action::Up,"b",2);},"the second button missed the display of the drag");
    check(found(Action::Down,"b",2),"the second button went down elsewhere");
    moveTo(edge-QPoint(2,0));
    pair.wait([&]{return last().event.action==Action::Move;},"the drag stopped after the second button");
    check(last().id=="b","the second button ended the drag");
    // The release is lost. The next drag starts on its own display.
    mouse(canvas,QEvent::MouseMove,QPointF(canvas->width()/2,canvas->height()/2),Qt::NoButton,Qt::NoButton);
    pair.wait([&]{return last().id=="a" && last().event.action==Action::Move;},"the pointer stayed on the other display");
    press({canvas->width()-30,canvas->height()/2});
    moveTo({canvas->width()-20,canvas->height()/2});
    pair.wait([&]{return last().event.action==Action::Move;},"the next drag did not move");
    check(last().id=="a","the next drag went on where the lost one was");
    release({canvas->width()-20,canvas->height()/2});
    pair.wait([&]{return dropped("a");},"the next drag was not dropped");
    // Nothing is beyond the left edge.
    press({canvas->width()/2,canvas->height()/2});
    moveTo({0,canvas->height()/2});
    until(700,[]{return false;});
    check(last().id=="a","a drag went where no display is");
    release({0,canvas->height()/2});
    pair.wait([&]{return dropped("a");},"the button stayed down");
    check(!pair.ended,"the session ended");
    qInfo()<<"Drags between displays passed";
}
}
// Going from one display to the next over their edges, on one board for the
// displays of several computers.
void crossing() {
    using namespace Arrange;
    // Two of one computer with one of another between them, and one above.
    const QVector<QRect> all{{0,0,1920,1080},{4480,100,1920,1080},{1920,0,2560,1440},{300,-800,1280,800}};
    auto door=beyond(all,0,{1,0},.5);
    check(door.to==2 && qAbs(door.along-540/1440.)<.001,"to the right");
    door=beyond(all,2,{1,0},.5);
    check(door.to==1 && qAbs(door.along-620/1080.)<.001,"on to the next computer");
    door=beyond(all,1,{-1,0},0);
    check(door.to==2 && qAbs(door.along-100/1440.)<.001,"back to the left");
    check(beyond(all,2,{1,0},.99).to==1,"below the edge of the next one it still goes there");
    check(beyond(all,0,{-1,0},.5).to==-1 && beyond(all,0,{0,1},.5).to==-1,"there is nothing on that side");
    door=beyond(all,0,{0,-1},.5);
    check(door.to==3 && qAbs(door.along-660/1280.)<.001,"upward");
    check(beyond(all,3,{0,1},.5).to==0,"and down again");
    check(beyond(all,0,{1,0},.5,{2}).to==1,"over one that cannot be entered");
    check(beyond(all,0,{1,1},.5).to==-1 && beyond(all,9,{1,0},.5).to==-1 && beyond({},0,{1,0},.5).to==-1,"nonsense");
    // There and back ends where it began, for any two that touch.
    std::mt19937 random(8);
    const auto number=[&](int below){return int(random()%unsigned(below));};
    for (int n=0;n<4000;++n) {
        const QRect a(0,0,800+number(3000),600+number(2000)),b(a.width(),number(a.height()*2)-a.height(),800+number(3000),600+number(2000));
        const double part=number(1000)/999.;
        const auto to=beyond({a,b},0,{1,0},part);
        const bool level=b.y()<a.height() && b.y()+b.height()>0;
        check(level==(to.to==1),"it went where nothing is");
        if (!level) continue;
        const double y=part*a.height();
        if (y<=b.y() || y>=b.y()+b.height()) continue;
        const auto back=beyond({a,b},1,{-1,0},to.along);
        check(back.to==0 && qAbs(back.along-part)<.002,"the way back is another");
    }
    // A computer moves as a whole until it touches the others.
    for (int n=0;n<3000;++n) {
        QVector<QRect> some{{number(9000)-4500,number(7000)-3500,1920,1080}};
        some.append(QRect(some[0].x()+1920,some[0].y()+number(900),1280,800));
        QVector<QRect> others{{0,0,2560,1440},{2560,200,1920,1080}};
        const auto by=dock(some,others);
        QVector<QRect> together=others;
        for (const auto &r:some) together.append(r.translated(by));
        check(fits(together),"a computer does not fit beside the others");
        check(dock({some[0].translated(by),some[1].translated(by)},others).isNull(),"it moves on although it fits");
    }
    // What a computer hears about its own displays hangs together.
    const auto own=joined({all[0],all[1]},0);
    check(fits(own) && own[0].topLeft().isNull() && own[1].x()==1920,"a gap reached the computer");
    check(joined({{100,50,800,600},{900,50,800,600}},1)==QVector<QRect>({{-800,0,800,600},{0,0,800,600}}),"the main display is not at 0,0");
}
// Two computers with two displays each in windows here. One says where its
// displays are, the other never does, like one with Linux.
void computers() {
    QHash<Viewer *,int> fps;    // Windows report until the very end.
    Link first,second;
    ViewingSession mac(&first,"Local",nullptr),linux_(&second,"Local",nullptr);
    mac.computer=QByteArray(32,'a');linux_.computer=QByteArray(32,'b');
    const auto config=[](QSize a,QSize b){
        Config cfg;cfg.control=cfg.liveControls=true;cfg.fps=60;
        cfg.screens={{"1","one",{QPoint(0,0),a},a},{"2","two",{QPoint(a.width(),0),b},b}};
        return cfg;
    };
    mac.start(config({1920,1080},{1920,1080}),1);
    linux_.start(config({1600,900},{1280,800}),2);
    auto &map=ScreenMap::here();
    emit first.displayLayout(1,{{0,{0,0,1920,1080}},{1,{1920,0,1920,1080}}});
    QCoreApplication::processEvents();
    const auto areas=[&]{QVector<QRect> all;for (const auto &s:map.screens()) all.append(s.area);return all;};
    check(map.sessions().size()==2 && map.screens().size()==4 && Arrange::fits(areas()),"the board does not have every screen once");
    check(mac.arrangeable() && !linux_.arrangeable(),"which computer can be arranged");
    // From the first display of one computer over the other computer to its second.
    QVector<QRect> between{{0,0,1920,1080},{4800,0,1920,1080},{1920,0,1600,900},{3520,0,1280,800}};
    check(map.arrange(between)==0,"a gap was sent to the computer, whose displays are where they should be");
    check(areas()==between,"the board forgot what was chosen");
    auto turned=between;turned[1]=QRect(0,1080,1920,1080);
    check(map.arrange(turned)==1,"the computer did not hear of its new arrangement");
    emit first.displayLayout(2,{{0,{0,0,1920,1080}},{1,{0,1080,1920,1080}}});
    QCoreApplication::processEvents();
    check(areas()==turned,"the answer of the computer changed the board");
    emit first.displayLayout(3,{{0,{0,0,1920,1080}},{1,{1920,0,1920,1080}}});
    QCoreApplication::processEvents();
    check(areas()!=turned && Arrange::fits(areas()),"someone else arranged the displays there, and the board did not follow");
    map.arrange(between);

    const auto all=mac.windows()+linux_.windows();
    check(all.size()==4,"windows");
    for (auto *w:all) QObject::connect(w,&Viewer::frameRate,w,[&fps,w](int rate){fps[w]=rate;});
    for (auto *w:{all[3],all[2],all[1],all[0]}) {w->showFullScreen();w->raise();w->activateWindow();QCoreApplication::processEvents();map.raised(w);}
    check(all[0]->isActiveWindow() && !all[0]->covered() && all[1]->covered() && all[2]->covered() && all[3]->covered(),"which windows can be seen");
    check(fps.value(all[1],-1)==0 && fps.value(all[3],-1)==0,"a display that nobody sees still takes its share");
    const auto screen=all[0]->screen()->geometry();
    const auto move=[&](Viewer *w,QPoint to,Qt::MouseButtons buttons=Qt::NoButton){
        auto *canvas=w->findChild<QWidget *>("desktop");
        const QPointF at=canvas->mapFromGlobal(QPointF(to));
        QMouseEvent e(QEvent::MouseMove,at,QPointF(to),Qt::NoButton,buttons,Qt::NoModifier);
        QApplication::sendEvent(canvas,&e);
    };
    const auto front=[&]{for (int i=0;i<4;++i) if (all[i]->isActiveWindow()) return i;return -1;};
    const auto rest=[](int ms){until(ms,[]{return false;});};
    const int middle=screen.center().y();
    // Slowly to the edge, and a moment there.
    rest(300);
    for (int x=screen.right()-12;x<=screen.right();x+=2) {move(all[0],{x,middle});rest(12);}
    check(front()==0,"the pointer went on although it only came to the edge");
    check(until(700,[&]{return front()==2;}),"resting at the edge did not go on to the next computer");
    check(!all[2]->covered() && all[0]->covered() && fps.value(all[2])==60 && fps.value(all[0])==0,"the wrong display is being sent");
    check(until(500,[&]{return QCursor::pos().x()<screen.x()+20 && qAbs(QCursor::pos().y()-middle)<120;}),"the pointer did not come in on the other side");
    // Who comes to the edge to press something there stays.
    rest(300);
    for (int x=screen.right()-12;x<=screen.right();x+=2) {move(all[2],{x,middle});rest(12);}
    {
        auto *canvas=all[2]->findChild<QWidget *>("desktop");
        const QPointF at=canvas->mapFromGlobal(QPointF(screen.right(),middle));
        QMouseEvent down(QEvent::MouseButtonPress,at,QPointF(screen.right(),middle),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&down);
        rest(500);
        check(front()==2,"the display changed under a press at the edge");
        QMouseEvent up(QEvent::MouseButtonRelease,at,QPointF(screen.right(),middle),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
        QApplication::sendEvent(canvas,&up);
    }
    // Something else needs the pictures of a display that is out of sight.
    check(all[0]->covered() && all[0]->attend(1) && fps.value(all[0])==30 && !all[0]->attend(1),"nobody gets pictures of a covered display");
    check(until(2500,[&]{return fps.value(all[0])==0;}),"it never rests again");
    // Thrown over the edge it does not stop there.
    rest(300);
    move(all[2],{screen.right()-300,middle});rest(8);move(all[2],{screen.right(),middle});
    check(until(150,[&]{return front()==3;}),"a fast pointer stopped at the edge");
    rest(300);
    // Back, with a button held, nothing happens: that is a drag.
    move(all[3],{screen.x()+300,middle},Qt::LeftButton);rest(8);move(all[3],{screen.x(),middle},Qt::LeftButton);rest(400);
    check(front()==3,"a drag switched the display");
    move(all[3],{screen.x()+300,middle});rest(8);move(all[3],{screen.x(),middle});
    check(until(150,[&]{return front()==2;}),"the way back");
    rest(300);
    // Upward there is nothing.
    move(all[2],{screen.center().x(),screen.y()+300});rest(8);move(all[2],{screen.center().x(),screen.y()});rest(400);
    check(front()==2,"it left where no screen is");
    map.setCrossing(false);
    move(all[2],{screen.right()-300,middle});rest(8);move(all[2],{screen.right(),middle});rest(400);
    check(front()==2,"it goes on although that is switched off");
    map.setCrossing(true);

    // The dialog. A whole computer moves by its name.
    ScreenMap::open(all[2]);
    auto *dialog=until(1000,[]{return true;})?qobject_cast<ScreenBoard *>(QApplication::activeModalWidget()):nullptr;
    for (auto *w:QApplication::topLevelWidgets()) if (auto *d=qobject_cast<ScreenBoard *>(w)) dialog=d;
    check(dialog,"no dialog");
    auto *board=dialog->findChild<ArrangeBoard *>();
    auto *save=dialog->findChild<QPushButton *>("primary");
    check(board && save && !save->isEnabled() && board->areas()==between,"the dialog shows something else");
    const auto drag=[&](QPoint from,QPoint to){
        for (const auto &[type,at,held]:{std::tuple(QEvent::MouseButtonPress,from,true),std::tuple(QEvent::MouseMove,to,true),std::tuple(QEvent::MouseButtonRelease,to,false)}) {
            QMouseEvent e(type,QPointF(at),board->mapToGlobal(QPointF(at)),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,held?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(board,&e);
        }
    };
    const auto name=board->nameRect(1);
    check(name.isValid(),"a computer has no name on the board");
    drag(name.center(),name.center()+QPoint(0,board->height()/3));
    const auto after=board->areas();
    check(after[3].topLeft()-after[2].topLeft()==between[3].topLeft()-between[2].topLeft() && after[2]!=between[2],"the computer did not move as a whole");
    check(!after[2].intersects(after[0]) && !after[2].intersects(after[1]) && save->isEnabled(),"it was put down on another");
    save->click();
    check(until(2000,[&]{return areas()==after;}),"the board was not kept");
    // Known computers come back to their places.
    check(!QSettings().value("screenBoard/"+QString::fromLatin1(linux_.computer.toHex().left(32))).toStringList().isEmpty(),"nothing was remembered");
}
// A slow computer with several displays: the ones that nobody uses give way.
void slowComputer() {
    ViewLoad load;
    check(!load.look(.9,0) && !load.level(),"one busy second counts already");
    check(load.look(.9,0) && load.level()==1 && ViewLoad::ceiling(1,false)==30 && !ViewLoad::ceiling(1,true),"it did not give way");
    for (int i=0;i<2;++i) load.look(.2,150);
    check(load.level()==2,"a late interface does not count");
    for (int i=0;i<20;++i) load.look(.99,300);
    check(load.level()==3 && ViewLoad::ceiling(3,false)>0 && ViewLoad::ceiling(3,true)>=30,"the level has no end");
    // Neither busy nor idle, it stays as it is.
    for (int i=0;i<100;++i) check(!load.look(.55,10),"it wavers");
    int changes=0;
    for (int i=0;i<30;++i) changes+=load.look(.1,2);
    check(changes==3 && !load.level(),"it did not come back");
    // Too much again as soon as it is faster: it tries less and less often.
    ViewLoad edge;
    int tries=0;
    for (int i=0;i<900;++i) tries+=edge.look(edge.level()?.3:.8,0);
    check(tries<100,"it goes back and forth all the time");
    // Hours later: a small hiccup every few seconds keeps nobody at a few
    // pictures a second, also after it was too much many times.
    for (const int every:{3,5,10}) {
        ViewLoad late=edge;
        for (int i=0;i<6;++i) late.look(.9,0);
        check(late.level()==3,"it did not give way");
        int took=0;
        for (;late.level() && took<3600;++took) late.look(.2,took%every?3:40);
        check(took<100,"small hiccups keep it slow");
    }
    ViewLoad jolts;
    for (int i=0;i<6;++i) jolts.look(.9,0);
    int took=0;
    for (;jolts.level() && took<3600;++took) jolts.look(.2,took%10?3:120);
    check(took<60,"single jolts keep it slow");
}
// How displays share the processors of a host.
void sharedWork() {
    // Whoever asks for less than there is never waits.
    for (int cost=50;cost<60000;cost+=37) for (const double wanted:{30.,60.,29.97,120.}) {
        Workload one(1e9);Workload::Turn film;one.join(&film);
        check(!one.done(&film,cost,wanted,true,1000000),"a film waits although nothing else has to be done");
        one.leave(&film);
    }
    // Two processors: the display in use goes first, and the other one still moves.
    Workload two(1000000);
    Workload::Turn used,beside;
    two.join(&used);two.join(&beside);
    qint64 a=0,b=0;
    for (int i=0;i<20;++i) {a=two.done(&used,20000,60,true,1000000+i*20000);b=two.done(&beside,40000,30,false,1000000+i*20000);}
    check(a>=24000 && a<=26000 && b>=190000 && b<=210000,"the time is divided in another way");
    // Letters take next to nothing, and then the other one has nearly all of it.
    for (int i=0;i<40;++i) {a=two.done(&used,200,60,true,2000000+i*20000);b=two.done(&beside,40000,30,false,2000000+i*20000);}
    check(!a && b>=38000 && b<=44000,"a display that needs little takes more");
    two.leave(&used);two.leave(&beside);
}
// Only what changed is scaled down, and it looks the same as all of it.
void smallWindow() {
    std::mt19937 random(3);
    QImage large(1920,1080,QImage::Format_RGB32);
    for (int y=0;y<1080;++y) for (int x=0;x<1920;++x) large.setPixel(x,y,(x/7+y/9)%3?0xfff0f0f0:0xff202020);
    for (int n=0;n<60;++n) {
        const QSize size(130+int(random()%820),80+int(random()%450));
        QImage whole(size,QImage::Format_RGB32),parts(size,QImage::Format_RGB32);
        shrink(large,parts,parts.rect());
        const QRect change(int(random()%1900),int(random()%1060),1+int(random()%300),1+int(random()%200));
        for (int y=change.y();y<qMin(1080,change.y()+change.height());++y) for (int x=change.x();x<qMin(1920,change.x()+change.width());++x) large.setPixel(x,y,0xff000000u|random()%0xffffff);
        shrink(large,parts,touched(large.size(),size,change));
        shrink(large,whole,whole.rect());
        check(whole==parts,"a change was left out of the small picture");
    }
    QImage one(1920,1080,QImage::Format_RGB32),small(700,400,QImage::Format_RGB32);
    one.fill(0xff123456);shrink(one,small,small.rect());
    check(small.pixel(0,0)==0xff123456 && small.pixel(699,399)==0xff123456 && small.pixel(350,200)==0xff123456,"a plain color changed");
    one.fill(0xffffffff);small=QImage(121,68,QImage::Format_RGB32);shrink(one,small,small.rect());
    check(small.pixel(60,30)==0xffffffff,"white does not stay white");
}
// Another viewer or someone there changes the size of a display. The session
// goes on with it, also when the picture stopped because of that.
void resized(bool quic) {
    for (bool stops:{true,false}) {
        Pair pair;
        pair.desk->list={{"a","First",{0,0,640,360},{640,360}},{"b","Second",{640,0,320,240},{320,240}}};
        QSize shown;
        QObject::connect(&pair.viewer,&Link::frame,&pair.session,[&](int id,const Picture &p){if (!id) shown=p.image().size();});
        const auto size=[&](const QString &id,QSize to){
            std::lock_guard lock(pair.desk->mutex);
            for (auto &d:pair.desk->list) if (d.id==id) {d.pixels=to;d.bounds.setSize(to);}
        };
        if (stops) strict=pair.desk;
        const auto done=qScopeGuard([]{strict.reset();});
        pair.connectAll(sharing(pair.desk->list),quic);
        pair.wait([&]{return shown==QSize(640,360);},"no picture before the change");
        for (const QSize to:{QSize(800,600),QSize(640,360)}) {
            size("a",to);
            pair.wait([&]{return shown==to;},"the picture did not follow its display");
            check(!pair.ended,"the session ended when a display got another size");
        }
        const int before=pair.frames;
        pair.wait([&]{return pair.frames>before+5;},"no more pictures afterwards");
        check(pair.click(0)==QPoint(320,180),"clicks do not follow a display with another size");
        if (!stops) continue;
        // One that is gone ends it, as before.
        QString reason;
        QObject::connect(&pair.host,&Link::finished,&pair.session,[&](const QString &text){reason=text;});
        {std::lock_guard lock(pair.desk->mutex);pair.desk->list.removeLast();}
        pair.wait([&]{return pair.ended;},"a display that is gone changed nothing");
        check(reason.contains("configuration changed"),"the reason is missing");
    }
    qInfo()<<"A display that someone else resizes stays in the session";
}
// Windows that open where the viewer does not see them, and ones that take no
// input from here. The windows are made up. The host shares one of two displays.
struct Helper final : Elevation {};
void reaching(bool rights) {
    std::mutex mutex;
    InFront now;
    int looks=0;
    bool moves=true,held=false;
    QSet<quintptr> open;
    QList<std::pair<quintptr,QRect>> brought;
    const auto show=[&](quintptr window,QRect area,QPoint pointer={100,100}) {
        std::lock_guard lock(mutex);
        now={};now.pointer=pointer;now.window=window;now.area=area;
    };
    const auto count=[&]{std::lock_guard lock(mutex);return brought.size();};
    const auto looked=[&]{std::lock_guard lock(mutex);return looks;};
    const QRect first(0,0,640,360),there(700,40,300,200);
    const auto begin=[&](Pair &pair) {
        {std::lock_guard lock(mutex);looks=0;brought.clear();moves=true;held=false;}
        pair.desk->list={{"a","First",first,{640,360}},{"b","Second",{640,0,640,360},{640,360}}};
        pair.host.setReach({[&]{std::lock_guard lock(mutex);++looks;return now;},[&](quintptr window,const QRect &to){
            std::lock_guard lock(mutex);
            brought.append({window,to});
            if (moves) now.area.moveTo(to.topLeft()+QPoint(20,20));
            return moves;
        },[&]{return open;},[&]{return held?quint64(0):quint64(pair.hits.size());}});
    };
    const auto click=[](Pair &pair){pair.viewer.input(0,{Action::Down,9000,9000,1});pair.viewer.input(0,{Action::Up,9000,9000,1});};
    open={1,2,20};
    if (!rights) {
        Pair pair;QList<int> told;
        QObject::connect(&pair.viewer,&Link::outOfReach,&pair.session,[&](int why){told<<why;});
        show(1,there);begin(pair);
        pair.connectAll(sharing({pair.desk->list.first()}));
        until(600,[]{return false;});
        check(!looked(),"it looks at windows although the viewer did nothing");
        // It was in front before the viewer came, so someone there put it on that display.
        click(pair);
        pair.wait([&]{return looked()>4;},"it does not look after a click");
        check(!count(),"a window that was there already was moved");
        // The viewer closes a window, and Windows brings up the next one. It was there as well.
        const auto stays=[&](const char *why){const auto before=count();until(700,[]{return false;});check(count()==before,why);};
        show(2,{50,50,300,200});stays("a window that the viewer sees was moved");
        show(0,{});stays("something was moved with nothing in front");
        show(1,there);stays("a window that came up again was moved");
        show(20,there);stays("a window that was open already was moved");
        // Then a click opens one over there.
        show(3,there);
        pair.wait([&]{return count()==1;},"a new window stayed out of sight");
        check(brought.first()==std::pair{quintptr(3),first},"another window was moved, or to another display");
        until(700,[]{return false;});
        check(count()==1 && told.isEmpty(),"a window was moved twice");
        // The viewer puts it back over there. It stays.
        show(3,there);click(pair);until(900,[]{return false;});
        check(count()==1,"a window that was moved away came back");
        // Called from the taskbar, a window comes whether it was open or not.
        const auto taskbar=[&]{{std::lock_guard lock(mutex);now.taskbar=true;}click(pair);until(100,[]{return false;});};
        show(2,{50,50,300,200});taskbar();show(20,there);
        pair.wait([&]{return count()==2;},"a window called from the taskbar stayed out of sight");
        // But the button of the one in front minimises it, and nobody called for the next.
        show(20,there);taskbar();show(1,there);stays("a window came although another one was minimised");
        {std::lock_guard lock(mutex);brought.removeLast();}
        // Someone works over there: the pointer is on that display.
        show(4,there,{800,100});click(pair);until(900,[]{return false;});
        check(count()==1,"a window of someone else was moved");
        // A show in full screen belongs on its display.
        {std::lock_guard lock(mutex);now={};now.pointer={100,100};now.window=5;now.area={640,0,640,360};now.still=true;}
        click(pair);until(900,[]{return false;});
        check(count()==1,"a window in full screen was moved");
        // Enough of it can be seen here.
        show(6,{500,40,400,200});click(pair);until(900,[]{return false;});
        check(count()==1,"a window that can be seen was moved");
        // One on no display at all, such as one that was unplugged, after a key.
        show(7,{-9000,-9000,300,200});pair.viewer.input(0,{Action::KeyDown,0,0,Qt::Key_Return});
        pair.wait([&]{return count()==2;},"a window on no display stayed there");
        // It cannot be moved, so the viewer hears about it.
        {std::lock_guard lock(mutex);moves=false;}
        show(8,there);click(pair);
        pair.wait([&]{return count()==3 && told==QList<int>{W::Elsewhere};},"nobody said where the window is");
    }
    if (rights) {
        // A program with the rights of an administrator, first where nobody can ask for them.
        Pair pair;QList<int> told;
        QObject::connect(&pair.viewer,&Link::outOfReach,&pair.session,[&](int why){told<<why;});
        show(9,{50,50,300,200});begin(pair);
        pair.connectAll(sharing(pair.desk->list));
        const auto box=[&]{
            for (auto *w:pair.session.windows()) if (auto *b=w->findChild<QMessageBox *>("administratorNeeded")) return b;
            return static_cast<QMessageBox *>(nullptr);
        };
        const auto bar=[&](bool front,bool below){std::lock_guard lock(mutex);now.barred=front;now.barredBelow=below;};
        bar(true,false);click(pair);until(700,[]{return false;});
        check(told.isEmpty(),"a click on another window counts as one on that program");
        bar(false,true);click(pair);
        pair.wait([&]{return told.size()==1;},"a click that did nothing was not explained");
        check(told.first()==W::Barred && !box(),"a question without a way to ask");
        click(pair);until(700,[]{return false;});
        check(told.size()==1,"the same message came twice in a moment");
    }
    if (rights) {
        // Then where the person there can allow it.
        Pair pair;int asked=0;
        QObject::connect(&pair.host,&Link::elevationRequested,&pair.session,[&]{++asked;});
        pair.host.enableElevation([](auto,auto){return std::make_unique<Helper>();});
        begin(pair);show(9,{50,50,300,200});
        {std::lock_guard lock(mutex);now.barred=true;}
        pair.connectAll(sharing(pair.desk->list));
        until(400,[]{return false;});
        pair.viewer.input(0,{Action::KeyDown,0,0,Qt::Key_A});
        QMessageBox *box=nullptr;
        const auto asks=[&]{box=nullptr;for (auto *w:pair.session.windows()) if (auto *b=w->findChild<QMessageBox *>("administratorNeeded")) box=b;return box!=nullptr;};
        pair.wait(asks,"a key that did nothing was not explained");
        // A key that was meant for the other computer closes it at once. It comes again.
        box->reject();until(5200,[]{return false;});
        pair.viewer.input(0,{Action::KeyDown,0,0,Qt::Key_A});
        pair.wait(asks,"the question did not come again");
        check(box->defaultButton()==box->button(QMessageBox::Cancel) && !asked,"what is typed there could accept the question");
        for (auto *b:box->buttons()) if (box->buttonRole(b)==QMessageBox::AcceptRole) b->click();
        pair.wait([&]{return asked==1;},"the request did not reach the host");
    }
    if (!rights) {
        // While someone here holds all input back, a click opens nothing.
        Pair pair;begin(pair);show(30,there);
        {std::lock_guard lock(mutex);held=true;}
        pair.connectAll(sharing({pair.desk->list.first()}));
        click(pair);until(800,[]{return false;});
        check(!looked() && !count(),"it looks although the click was held back");
    }
    if (!rights) {
        // A viewer from before hears nothing that it does not know. Its windows still come.
        Pair pair;int told=0;
        QObject::connect(&pair.viewer,&Link::outOfReach,&pair.session,[&]{++told;});
        pair.viewer.limitAbilities(~Abilities(OutOfReach));
        show(1,{50,50,300,200});begin(pair);
        pair.connectAll(sharing({pair.desk->list.first()}));
        {std::lock_guard lock(mutex);now.barredBelow=true;}
        click(pair);until(500,[]{return false;});
        show(40,there);
        pair.wait([&]{return count()==1;},"an earlier viewer did not get the window");
        check(!told && !pair.ended,"an earlier viewer got a message that it does not know");
    }
    if (!rights) {
        // Who only watches opens nothing.
        Pair pair;show(1,there);begin(pair);
        auto cfg=sharing({pair.desk->list.first()});cfg.control=false;
        pair.connectAll(cfg);click(pair);until(500,[]{return false;});
        check(!looked(),"it looks for someone who only watches");
    }
    qInfo()<<"Windows come to where the viewer sees them, and a click that does nothing is explained";
}
// The viewer looks at one display and wants to be where the pointer or the
// active window of the host is.
void following(bool quic) {
    std::mutex mutex;
    std::pair<QPoint,QRect> here{{10,10},{}};
    const auto put=[&](QPoint pointer,QRect window){std::lock_guard lock(mutex);here={pointer,window};};
    QSettings().setValue("followDisplay",0);
    Pair pair;
    pair.desk->list={{"a","First",{0,0,640,360},{640,360}},{"b","Second",{640,0,640,360},{640,360}},{"c","Third",{0,360,640,360},{640,360}}};
    pair.host.setActivePlace([&]{std::lock_guard lock(mutex);return here;});
    pair.connectAll(sharing(pair.desk->list),quic);
    pair.wait([&]{return pair.session.windows().size()==3 && pair.follows;},"following is not offered");
    const auto shown=[&]{int only=-1,n=0;for (auto *w:pair.session.windows()) if (!w->isHidden()) {only=w->displayIndex();++n;}return n==1?only:-1;};
    emit pair.window(0)->layoutRequested(Viewer::Focus,0);
    pair.wait([&]{return shown()==0;},"one display does not fill the view");
    put({700,100},{});
    until(700,[]{return false;});
    check(shown()==0,"it follows although nobody chose that");
    QSettings().setValue("followDisplay",1);emit pair.window(0)->followChanged();
    pair.wait([&]{return shown()==1;},"it does not go where the pointer is");
    put({100,500},{700,10,300,200});
    pair.wait([&]{return shown()==2;},"it does not follow the pointer on");
    put({5000,5000},{700,10,300,200}); // On a display that is not shared.
    until(500,[]{return false;});
    check(shown()==2,"it went somewhere without the pointer");
    QSettings().setValue("followDisplay",2);emit pair.window(2)->followChanged();
    pair.wait([&]{return shown()==1;},"it does not go where the active window is");
    // With several displays in view, nothing moves by itself.
    emit pair.window(1)->layoutRequested(Viewer::Tile,0);
    const auto all=[&]{const auto open=pair.session.windows();return std::none_of(open.begin(),open.end(),[](Viewer *w){return w->isHidden();});};
    pair.wait(all,"no tiles");
    put({10,10},{0,400,200,200});
    until(500,[]{return false;});
    check(all(),"following hid displays that are in view");
    QSettings().setValue("followDisplay",0);emit pair.window(1)->followChanged();
    qInfo()<<"The view follows the pointer or the active window of the host";
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("ArrangeTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    const bool quic=app.arguments().contains("--quic");
    try {
        if (app.arguments().contains("--reach")) {reaching(app.arguments().contains("--rights"));return 0;}
        if (!quic) {geometry();crossing();slowComputer();sharedWork();smallWindow();computers();memory();wire();earlier();returning();drags();}
        follow(quic);resized(quic);following(quic);dialogs(quic);
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
