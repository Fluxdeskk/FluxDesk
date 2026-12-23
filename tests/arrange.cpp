// Where the host's displays are: following them, arranging them from the
// viewer, and dragging from one to the next. Real connections, viewer windows,
// menus and dialogs. The desktop is made up, so no display ever moves here.
#include "arrangedialog.h"
#include "viewingsession.h"
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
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
struct Still final : Capture {
    QImage image;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(40,90,140));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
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
    bool ended=false,ready=false;
    QString why;
    void connectAll(Config cfg,bool quic=false) {
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::displayMoved,&session,[this]{++moved;});
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&viewer,&Link::finished,&session,[this](QString text){ended=true;why=text;});
        QObject::connect(&viewer,&Link::frame,&session,[this]{++frames;});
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
        if (!quic) {geometry();memory();wire();earlier();returning();drags();}
        follow(quic);dialogs(quic);
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
