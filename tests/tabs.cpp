// Displays of several computers as tabs of one window: which one gets pictures
// and keys, closing, moving in and out, full screen, lost connections and a
// restart of the app. Real connections and windows, with made-up screens.
#include "home.h"
#include "saveddevices.h"
#include "shortcuts.h"
#include "tabwindow.h"
#include "viewer.h"
#include "viewingsession.h"
#include "virtualscreen.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDialog>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QNetworkInterface>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <array>
#include <atomic>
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
void wait(const std::function<bool()> &ready,const char *why,int ms=8000) {check(until(ms,ready),why);}
void pause(int ms) {until(ms,[]{return false;});}
constexpr QRgb blue=qRgb(40,90,140),green=qRgb(40,140,60);
flux::Display screen(const QString &id,QRect bounds,int computer=1) {
    flux::Display d{id,id,bounds,bounds.size()};
    d.hardwareId=QString("hw-%1-%2").arg(id).arg(computer);
    return d;
}
// A desktop of one color that changes a little all the time.
struct Still final : Capture {
    QImage image;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(d.hardwareId.endsWith('2')?green:blue);}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> still(const flux::Display &d,int,Sound) {return std::make_unique<Still>(d);}
// Another computer with two displays, and the session with it here.
struct Computer {
    const int number;
    QList<std::pair<QString,Input>> hits;
    Link host{&still,{},[this](const flux::Display &d,Input e){hits.append({d.id,e});}};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    std::array<int,2> frames{0,0};
    bool ended=false;
    explicit Computer(int number):number(number) {
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,this->number);});
        QObject::connect(&viewer,&Link::finished,&session,[this]{ended=true;});
        QObject::connect(&viewer,&Link::frame,&session,[this](int id){++frames[size_t(id)];});
        Config cfg;
        cfg.screens={screen("left",{0,0,640,360},number),screen("right",{640,0,480,360},number)};
        cfg.control=true;cfg.mode=Mode::Weave;cfg.fps=20;
        host.host(cfg,QHostAddress::LocalHost,0);
        wait([&]{return frames[0]+frames[1]>0;},"no picture");
    }
    ~Computer() {viewer.stop();host.stop();}
    Viewer *window(int id) const {
        for (auto *w:session.windows()) if (w->displayIndex()==id) return w;
        return nullptr;
    }
    // Pictures go to this display and not to any other of this computer. -1: to none.
    bool streamsOnly(int id) {
        pause(250); // What was on its way.
        const auto before=frames;
        pause(600);
        for (int i=0;i<2;++i) if ((frames[size_t(i)]-before[size_t(i)]>2)!=(i==id)) {qWarning()<<"display"<<i+1<<"got"<<frames[size_t(i)]-before[size_t(i)];return false;}
        return true;
    }
    int keys(int code) const {return int(std::count_if(hits.begin(),hits.end(),[code](const auto &h){return h.second.action==Action::KeyDown && h.second.code==code;}));}
};
QTabBar *bar() {return TabWindow::here()?TabWindow::here()->findChild<QTabBar *>("sessionTabs"):nullptr;}
QStringList names() {
    QStringList all;
    if (auto *b=bar()) for (int i=0;i<b->count();++i) all.append(b->accessibleTabName(i));
    return all;
}
void press(QWidget *w,int key,Qt::KeyboardModifiers held={}) {
    QKeyEvent down(QEvent::KeyPress,key,held),up(QEvent::KeyRelease,key,held);
    QApplication::sendEvent(w,&down);QApplication::sendEvent(w,&up);
}
void mouse(QWidget *w,QEvent::Type type,QPointF at,Qt::MouseButton button,Qt::MouseButtons held) {
    QMouseEvent e(type,at,w->mapToGlobal(at),button,held,{});
    QApplication::sendEvent(w,&e);
}
QList<Viewer *> windows() {
    QList<Viewer *> all;
    for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<Viewer *>(w);v && v->isVisible()) all.append(v);
    return all;
}
// What someone sees there, away from the corner that changes.
QRgb seen(Viewer *v) {
    auto *picture=v->findChild<QWidget *>("desktop");
    const auto image=picture->grab().toImage();
    return image.pixel(image.width()/2,image.height()/2);
}
bool alike(QRgb a,QRgb b) {return qAbs(qRed(a)-qRed(b))+qAbs(qGreen(a)-qGreen(b))+qAbs(qBlue(a)-qBlue(b))<12;}
// How often a display is told that it is in front, or no longer.
struct Told final : QObject {
    int on=0,off=0;
    bool eventFilter(QObject *,QEvent *e) override {on+=e->type()==QEvent::WindowActivate;off+=e->type()==QEvent::WindowDeactivate;return false;}
};

// Where tabs go when they come back in any order, without a connection.
void places() {
    Config cfg;cfg.control=true;cfg.screens={screen("only",{0,0,640,360})};
    auto viewer=[&cfg,number=0](const QString &name) mutable {
        auto *v=new Viewer(0,cfg,++number);
        v->setComputer(name,name.toUtf8());
        return v;
    };
    const auto place=[](int tab,bool front=false,int kept=0){
        WindowPlace p;
        p.area={70,60,600,420};p.tab=tab;p.front=front;p.kept=kept;
        return p;
    };
    auto *third=viewer("third"),*first=viewer("first"),*second=viewer("second"),*closed=viewer("closed");
    third->restore(place(5));
    auto *w=TabWindow::here();
    check(w && w->geometry()==QRect(70,60,600,420) && w->front()==third,"the window did not open where it was");
    first->restore(place(1,true));
    check(w->front()==first && names()==QStringList({"first","third"}),"the tab that was in front is not, or the order is wrong");
    second->restore(place(3));
    check(w->front()==first && names()==QStringList({"first","second","third"}),"a tab that comes back late is not in its place");
    auto away=place(4);away.shown=false;
    closed->restore(away);
    check(w->count()==3 && !closed->isOpen() && closed->place().tab==4 && !closed->place().shown,"a display that was closed opened");
    closed->comeForward();
    check(names()==QStringList({"first","second","closed","third"}) && w->front()==closed,"a closed tab does not know its place");
    check(second->place().tab==3 && !second->place().front && closed->place().front && second->home().area==w->geometry(),"what is written down for a tab");
    // A computer is away, and someone opens it by hand before it is back.
    const int kept=w->keep(second,"It is away.");
    check(kept && w->count()==4 && !second->isOpen() && names()[1]=="second, Reconnecting" && w->tells(),"a tab that waits");
    delete second;
    auto *again=viewer("second");
    TabWindow::add(again,TabWindow::Front);
    check(names().size()==5 && names().last()=="second","it took the place of one that still waits");
    again->restore(place(3,false,kept));
    check(names()==QStringList({"first","second","closed","third"}) && w->front()==again && !w->tells(),"it is there twice, or somewhere else");
    // Away again. This time it comes back by itself, while someone works in another tab.
    const int later=w->keep(again,"It is away.");
    delete again;
    bar()->setCurrentIndex(3);
    again=viewer("second");
    again->restore(place(0,true,later));
    check(names()==QStringList({"first","second, Something happened here","closed","third"}) && w->front()==third,"it came back into another tab, or took the front");
    // Nobody waits any longer.
    w->keep(first,"It is away.");w->settle({});
    check(names()[0]=="first, The session has ended" && !w->tells() && w->count()==4,"a tab says that it waits, but nobody does");
    delete first;
    first=viewer("first");
    TabWindow::add(first,TabWindow::Behind);
    check(w->count()==4 && w->views().first()==first && w->front()==third,"one that is over did not get its tab back");
    // Closing the window closes them all. They are sessions, so it asks.
    w->close();
    auto *question=w->findChild<QMessageBox *>("closeTabs");
    check(question,"no question");
    question->button(QMessageBox::Yes)->click();
    pause(50);
    check(!TabWindow::here(),"tabs are left");
    // Two displays as windows and one as a tab. Going from window to window leaves the tab as it is.
    cfg.screens.append(screen("two",{640,0,640,360}));cfg.screens.append(screen("three",{1280,0,640,360}));
    QList<Viewer *> all;
    for (int i=0;i<3;++i) {all.append(new Viewer(i,cfg,9));all.last()->setComputer("Office");}
    TabWindow::add(all[2],TabWindow::Front);all[0]->show();all[1]->show();
    Viewer::arrange(all,all[0],Viewer::Focus,1);
    check(all[1]->isVisible() && !all[0]->isVisible() && all[2]->isVisible() && TabWindow::here()->front()==all[2],"going to a window emptied the one with the tabs");
    Viewer::arrange(all,all[1],Viewer::Focus,2);
    check(all[1]->isVisible() && all[2]->isVisible() && names()==QStringList({"Office · Display 3"}),"going to a tab closed the window beside it");
    // The pointer crosses an edge in full screen, onto a display behind the tab in front.
    TabWindow::add(all[0],TabWindow::Behind);
    all[0]->openOn(all[0]->screen(),true);
    check(TabWindow::here()->isFullScreen() && TabWindow::here()->front()==all[0],"a tab does not open in full screen");
    check(Viewer::windowsOn(all[0]->screen())==2 && Viewer::windowsOn(all[0]->screen(),{all[0],all[2]})==1,"tabs count as several windows, or as none");
    for (auto *v:std::as_const(all)) v->close();
    pause(50);
    check(!TabWindow::here(),"tabs are left after closing them one by one");
}
void together() {
    TabWindow::setWanted(true);
    Computer a(1);
    auto *w=TabWindow::here();
    check(w && w->isVisible() && w->count()==2 && windows().isEmpty(),"the displays of a computer did not open as tabs");
    check(w->front()==a.window(0) && w->isActiveWindow() && a.window(0)->hasFocus(),"the first display is not in front");
    check(names()==QStringList({"Session 1 · Display 1","Session 1 · Display 2"}),"the tabs have other names");
    Computer b(2);
    check(TabWindow::here()==w && w->count()==4 && windows().isEmpty() && w->front()==b.window(0),"the second computer did not open beside the first");
    check(names().mid(2)==QStringList({"Session 2 · Display 1","Session 2 · Display 2"}),"the tabs are in another order");
    check(b.streamsOnly(0) && a.streamsOnly(-1),"a tab that is not in front gets pictures");
    // Another tab, by a click on it.
    const auto tab=bar()->tabRect(1).center();
    mouse(bar(),QEvent::MouseButtonPress,tab,Qt::LeftButton,Qt::LeftButton);mouse(bar(),QEvent::MouseButtonRelease,tab,Qt::LeftButton,{});
    check(w->front()==a.window(1) && a.window(1)->isVisible() && !b.window(0)->isVisible(),"a click on a tab does not show it");
    check(a.streamsOnly(1) && b.streamsOnly(-1),"the pictures did not follow to the other tab");
    check(alike(seen(a.window(1)),blue),"the picture is another one");
    // The keyboard goes to the one in front.
    auto *focused=QApplication::focusWidget();
    check(focused==a.window(1),"the keyboard is not at the display in front");
    press(focused,Qt::Key_K);
    wait([&]{return a.keys(Qt::Key_K)==1;},"a key did not arrive");
    check(!b.keys(Qt::Key_K) && a.hits.last().first=="right","a key went to another display");
    // Shortcuts, also around the ends.
    constexpr auto held=Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier;
    press(w->front(),Qt::Key_PageDown,held);check(w->front()==b.window(0),"the shortcut for the next tab");
    press(w->front(),Qt::Key_PageDown,held);press(w->front(),Qt::Key_PageDown,held);check(w->front()==a.window(0),"after the last tab comes the first");
    press(w->front(),Qt::Key_PageUp,held);check(w->front()==b.window(1),"the shortcut for the previous tab");
    pause(200);
    check(!a.keys(Qt::Key_PageDown) && !b.keys(Qt::Key_PageDown),"a shortcut went to another computer");
    // The list of sessions, and the displays in the menu.
    a.session.focus();check(w->front()==a.window(0),"the list of sessions does not show the tab that was used last");
    emit a.window(0)->layoutRequested(Viewer::Focus,1);check(w->front()==a.window(1),"the menu for displays does not show the other tab");
    check(a.window(0)->isOpen() && b.window(0)->isOpen() && w->count()==4,"another tab went away");
    // What happens behind the one in front leaves a mark until someone looks.
    emit b.viewer.warning("Someone there says hello.");QApplication::processEvents();
    check(names()[3].contains("Something happened") && !names()[1].contains("Something happened"),"nothing marks the tab where something happened");
    emit a.viewer.warning("Someone here says hello.");QApplication::processEvents();
    check(!names()[1].contains("Something happened"),"the tab in front is marked");
    b.session.focus();check(w->front()==b.window(1) && !names()[3].contains("Something happened"),"the mark stays");
    emit a.viewer.stalled(true,true);QApplication::processEvents();
    check(names()[0].contains("Does not answer") && names()[1].contains("Does not answer") && !names()[2].contains("Does not"),"nothing says that a computer does not answer");
    emit a.viewer.stalled(false,true);QApplication::processEvents();
    check(!names()[0].contains("Does not answer"),"it still says so");
    // A microphone or a camera that is on there shows while another tab is in front.
    emit a.viewer.microphonesChanged(true,false,false);QApplication::processEvents();
    check(names()[0].contains("Your microphone is on") && !names()[2].contains("microphone"),"nothing says that a computer behind hears the microphone");
    emit a.viewer.microphonesChanged(false,false,false);QApplication::processEvents();
    check(!names()[0].contains("microphone"),"it still says that the microphone is on");
    // A question from behind waits until someone looks at that computer, as it would hold up all tabs.
    emit a.viewer.signedInTold({{1,"Anna",true,true,true},{2,"Ben",false,true,false}});QApplication::processEvents();
    check(!w->findChild<QDialog *>("sessionsDialog"),"a computer behind asks over the one in front");
    a.session.focus();
    wait([&]{return w->findChild<QDialog *>("sessionsDialog");},"the question got lost");
    w->findChild<QDialog *>("sessionsDialog")->reject();
    wait([&]{return !w->findChild<QDialog *>("sessionsDialog");},"the question stays");
    emit b.viewer.signedInTold({{1,"Anna",true,true,true},{2,"Ben",false,true,false}});
    emit b.viewer.signedInTold({{1,"Anna",true,true,true}});QApplication::processEvents();
    b.session.focus();pause(80);
    check(!w->findChild<QDialog *>("sessionsDialog"),"it asks although the others have signed out");
    // Its title is that of the display in front.
    check(w->windowTitle()==b.window(1)->windowTitle() && w->windowTitle().contains("Display 2"),"the window has another title");
    // Files on their way over another tab open it. The bar itself takes none.
    {
        QMimeData files;files.setUrls({QUrl::fromLocalFile("/tmp/report.txt")});
        const auto over=bar()->tabRect(0).center();
        QDragEnterEvent enter(over,Qt::CopyAction,&files,Qt::LeftButton,{});QApplication::sendEvent(bar(),&enter);
        QDragMoveEvent move(over,Qt::CopyAction,&files,Qt::LeftButton,{});QApplication::sendEvent(bar(),&move);
        check(!move.isAccepted() && w->front()==b.window(1),"the bar takes files, or opens a tab at once");
        wait([&]{return w->front()==a.window(0);},"files over a tab do not open it",3000);
        QDragLeaveEvent leave;QApplication::sendEvent(bar(),&leave);
        // Which display a place in the window stands for.
        check(w->pictureAt(a.window(0)->mapToGlobal(QPoint(40,60)))==a.window(0) && !w->pictureAt(bar()->mapToGlobal(over)) &&
              w->tabAt(bar()->mapToGlobal(bar()->tabRect(3).center()))==b.window(1) && !w->tabAt(a.window(0)->mapToGlobal(QPoint(40,60))) &&
              Viewer::at(a.window(0)->mapToGlobal(QPoint(40,60)))==a.window(0),"another display is said to be there");
        b.session.focus();
    }
    // Moving a tab with the mouse changes only the order.
    bar()->moveTab(3,0);
    check(w->views()==QList<Viewer *>({b.window(1),a.window(0),a.window(1),b.window(0)}) && w->front()==b.window(1),"the order after moving a tab");
    // Another window of this app comes to the front and goes again. Only the display that can be seen hears of it.
    {
        Told seenOne,hiddenOne;
        b.window(1)->installEventFilter(&seenOne);a.window(0)->installEventFilter(&hiddenOne);
        QWidget other;other.setGeometry(5,5,120,90);other.show();other.activateWindow();
        wait([&]{return QApplication::activeWindow()==&other;},"no other window");
        QApplication::processEvents();
        check(seenOne.off==1 && !hiddenOne.off && !b.window(1)->inFront(),"the display in front does not hear that its window went behind");
        w->activateWindow();
        wait([&]{return seenOne.on==1;},"the display in front does not hear that its window came back");
        check(!hiddenOne.on && b.window(1)->inFront() && !a.window(0)->inFront() && b.window(1)->hasFocus(),"a display behind it counts as in front");
        // Between tabs, one hears that it went and the other that it came.
        bar()->setCurrentIndex(w->views().indexOf(a.window(0)));
        check(seenOne.off==2 && hiddenOne.on==1 && a.window(0)->inFront() && !b.window(1)->inFront(),"changing tabs is no change of windows for the sessions");
        bar()->setCurrentIndex(w->views().indexOf(b.window(1)));
        check(seenOne.on==2 && hiddenOne.off==1,"changing back is not");
    }
    // The window goes behind and comes back, and so does the display in front.
    w->showMinimized();QApplication::processEvents();
    check(b.streamsOnly(-1),"a minimized window gets pictures");
    b.session.focus();
    check(!w->isMinimized() && b.streamsOnly(1),"no pictures after the window came back");
}
void closing() {
    TabWindow::setWanted(true);
    {
        Computer a(1),b(2);
        auto *w=TabWindow::here();
        const QPointer<Viewer> gone=a.window(0);
        static_cast<QAbstractButton *>(bar()->tabButton(0,QTabBar::RightSide))->click();
        check(w->count()==3 && gone && !gone->isOpen() && windows().isEmpty(),"closing a tab");
        pause(300);
        check(!a.ended && gone,"a session ended although another display of it is open");
        // From the menu of the other one it opens again, where it was.
        emit a.window(1)->layoutRequested(Viewer::ToggleDisplay,0);
        check(w->count()==4 && w->views().first()==gone && w->front()==gone,"a closed tab does not open again in its place");
        // What it says goes to its open tab, although the closed one was used last.
        TabWindow::showTab(a.window(1));a.window(1)->close();
        check(w->front()==b.window(0),"the next tab is not in front");
        emit a.viewer.warning("Someone there says hello.");QApplication::processEvents();
        check(names()[0].contains("Something happened"),"words of a session went to a display that is closed");
        emit a.window(0)->layoutRequested(Viewer::ToggleDisplay,1);
        // Two of them, and the session is over.
        a.window(0)->close();
        QPointer<Viewer> last=a.window(1);
        // Out of an event, as a click is. Qt keeps what is deleted later outside of one until the app ends.
        QMetaObject::invokeMethod(last.data(),&QWidget::close,Qt::QueuedConnection);
        wait([&]{return a.ended && !last;},"closing the last tab of a session does not end it");
        check(w->count()==2 && !b.ended && w->isVisible() && b.streamsOnly(w->front()->displayIndex()),"the other session did not stay");
        // One is a window by itself. Closing the rest leaves the session alone.
        w->takeOut(b.window(1));
        check(w->count()==1 && windows()==QList<Viewer *>({b.window(1)}),"no window of its own");
        w->close();
        QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        check(!TabWindow::here() && !b.ended && b.window(1)->isOpen() && !b.window(0)->isOpen(),"closing the window with the tabs ended a session that is still open");
        check(b.streamsOnly(1),"the display in its own window has no pictures");
        // The closed one comes back as a tab.
        emit b.window(1)->layoutRequested(Viewer::ToggleDisplay,0);
        check(TabWindow::here() && TabWindow::here()->front()==b.window(0) && b.window(1)->isOpen(),"a closed tab opens as something else");
        b.window(1)->close();b.window(0)->close();
        wait([&]{return b.ended;},"the session did not end");
        check(!TabWindow::here(),"an empty window stays");
    }
    Computer a(1),b(2);
    const QPointer<TabWindow> w=TabWindow::here();
    w->close();
    auto *question=w->findChild<QMessageBox *>("closeTabs");
    check(question && w->count()==4 && w->isVisible() && question->informativeText().contains("Session 1, Session 2"),"closing several computers at once asks nothing");
    question->button(QMessageBox::Cancel)->click();pause(200);
    check(w && w->count()==4 && !a.ended && !b.ended,"they are closed although nobody agreed");
    w->close();w->findChild<QMessageBox *>("closeTabs")->button(QMessageBox::Yes)->click();
    wait([&]{return a.ended && b.ended && !w;},"the sessions go on after the window was closed");
}
void moving() {
    TabWindow::setWanted(false);
    Computer a(1);
    check(!TabWindow::here() && windows().size()==2,"with the setting off, displays are no windows of their own");
    auto *left=a.window(0),*right=a.window(1);
    const auto was=left->geometry();
    const auto entry=[](Viewer *v,const char *name){
        auto *displays=v->findChild<QMenu *>("displaysMenu");
        emit v->displaysRequested();
        static_cast<QPushButton *>(displays->parentWidget())->click();
        auto *a=displays->findChild<QAction *>(name);
        if (!a) for (auto *one:displays->actions()) if (one->objectName()==name) a=one;
        displays->close();
        return a;
    };
    auto *into=entry(left,"asTab");
    check(into && into->text()=="Show as a tab","the menu does not offer a tab");
    into->trigger();
    wait([&]{return TabWindow::here();},"the menu did nothing");
    auto *w=TabWindow::here();
    check(w && w->front()==left && !left->isWindow() && windows()==QList<Viewer *>({right}),"a window did not become a tab");
    check(qAbs(w->width()-was.width())<4,"the window with the tabs has another size than the display had");
    check(a.streamsOnly(0)==false,"both displays are in view, but one has no pictures");
    // In and out while pictures arrive.
    for (int i=0;i<12;++i) {
        w=TabWindow::here();
        if (i%2) TabWindow::add(right,i%4==1?TabWindow::Front:TabWindow::Behind);
        else if (auto *in=TabWindow::of(right)) in->takeOut(right);
        pause(40+30*(i%3));
    }
    check(TabWindow::of(right) && TabWindow::here()->count()==2,"a display got lost on the way");
    TabWindow::showTab(right);
    check(a.streamsOnly(1) && alike(seen(right),blue),"no picture after moving in and out");
    auto *out=entry(right,"asTab");
    check(out->text()=="Show in a window of its own","the menu of a tab does not offer a window");
    out->trigger();
    wait([&]{return right->isWindow() && right->isActiveWindow();},"the menu did nothing for a tab");
    check(right->isWindow() && right->isActiveWindow() && right->hasFocus() && TabWindow::here()->count()==1,"a tab did not become a window");
    press(right,Qt::Key_J);
    wait([&]{return a.keys(Qt::Key_J)==1;},"a key did not arrive from the new window");
    // Dragged out of the bar with the mouse.
    TabWindow::add(right,TabWindow::Front);
    w=TabWindow::here();
    const int at=int(w->views().indexOf(right));
    const QPointF start=bar()->tabRect(at).center();
    mouse(bar(),QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
    mouse(bar(),QEvent::MouseMove,start+QPointF(12,2),Qt::NoButton,Qt::LeftButton);
    mouse(bar(),QEvent::MouseMove,start+QPointF(20,120),Qt::NoButton,Qt::LeftButton);
    check(w->count()==2 && bar()->findChild<QLabel *>("tabNote"),"nothing shows that the tab is on its way");
    // Back in the bar nothing happens.
    mouse(bar(),QEvent::MouseMove,start,Qt::NoButton,Qt::LeftButton);mouse(bar(),QEvent::MouseButtonRelease,start,Qt::LeftButton,{});
    check(w->count()==2 && !right->isWindow() && !bar()->findChild<QLabel *>("tabNote"),"a tab that came back to the bar left it");
    mouse(bar(),QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
    mouse(bar(),QEvent::MouseMove,start+QPointF(20,120),Qt::NoButton,Qt::LeftButton);
    const auto drop=bar()->mapToGlobal(start+QPointF(30,160)).toPoint();
    mouse(bar(),QEvent::MouseButtonRelease,start+QPointF(30,160),Qt::LeftButton,{});
    check(right->isWindow() && right->isVisible() && right->frameGeometry().contains(drop),"a tab that was dragged out has no window there");
    check(right->size()==left->size(),"the picture has another size in the new window");
    // All at once by a real click in the menu, and side by side again.
    const auto click=[](Viewer *v,const char *name){
        auto *displays=v->findChild<QMenu *>("displaysMenu");
        static_cast<QPushButton *>(displays->parentWidget())->click();
        QApplication::processEvents();
        for (auto *one:displays->actions()) if (one->objectName()==name) {
            const QPointF at=displays->actionGeometry(one).center();
            for (const auto type:{QEvent::MouseMove,QEvent::MouseButtonPress,QEvent::MouseButtonRelease})
                mouse(displays,type,at,type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton);
            pause(60);return;
        }
        throw std::runtime_error("no such entry in the menu");
    };
    click(left,"asTabs");
    check(TabWindow::here() && TabWindow::here()->views()==QList<Viewer *>({left,right}) && TabWindow::here()->front()==left && windows().isEmpty(),"not all displays became tabs");
    click(left,"tile");
    QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
    check(!TabWindow::here() && windows().size()==2 && !left->geometry().intersects(right->geometry()),"tiling does not show both");
    wait([&,before=a.frames]{return a.frames[0]>before[0]+3 && a.frames[1]>before[1]+3;},"no pictures while tiled");
    // By the menu of a tab, all but one are closed.
    emit left->layoutRequested(Viewer::Tabs,0);
    const auto place=bar()->tabRect(1).center();
    QContextMenuEvent ask(QContextMenuEvent::Mouse,place,bar()->mapToGlobal(place));
    QApplication::sendEvent(bar(),&ask);
    auto *menu=TabWindow::here()->findChild<QMenu *>("tabMenu");
    check(menu,"a tab has no menu");
    for (auto *one:menu->actions()) if (one->objectName()=="closeOthers") one->trigger();
    menu->close();
    check(TabWindow::here()->views()==QList<Viewer *>({right}) && !left->isOpen() && !a.ended,"closing the other tabs");
}
void fullScreen() {
    TabWindow::setWanted(true);
    Computer a(1),b(2);
    auto *w=TabWindow::here();
    auto *strip=w->findChild<QWidget *>("sessionStrip");
    auto *v=w->front();
    check(strip->isVisible() && v->height()<w->height(),"no room for the bar");
    QCursor::setPos(w->screen()->geometry().center());
    press(v,Qt::Key_F11);
    wait([&]{return w->isFullScreen();},"no full screen");
    QApplication::processEvents();
    check(!strip->isVisible() && v->size()==w->size() && v->mapToGlobal(QPoint())==w->screen()->geometry().topLeft(),"the picture does not have all of the monitor");
    check(v->findChild<QPushButton *>("fullscreen")->text()=="Exit full screen","the menu says something else");
    // The pointer rests at the top edge.
    auto *picture=v->findChild<QWidget *>("desktop");
    const auto to=[&](QPoint at){QCursor::setPos(at);if (picture->isVisible()) mouse(picture,QEvent::MouseMove,picture->mapFromGlobal(QPointF(at)),Qt::NoButton,{});};
    const auto top=w->screen()->geometry().topLeft()+QPoint(300,0);
    to(top+QPoint(0,40));to(top);pause(200);
    check(!strip->isVisible(),"the bar covers the picture at once");
    wait([&]{return strip->isVisible();},"the bar does not come back at the top edge",3000);
    check(v->size()==w->size(),"the picture moves when the bar comes");
    pause(1500);
    check(strip->isVisible(),"the bar goes away under the pointer");
    to(top+QPoint(0,300));
    wait([&]{return !strip->isVisible();},"the bar stays in the picture",3000);
    // Another tab: the bar tells for a moment whose screen this is.
    press(v,Qt::Key_PageUp,Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier);
    check(w->front()==a.window(1) && w->isFullScreen() && strip->isVisible() && a.window(1)->size()==w->size(),"another tab in full screen");
    wait([&]{return !strip->isVisible();},"the bar stays after another tab came",4000);
    press(w->front(),Qt::Key_F11);
    wait([&]{return !w->isFullScreen();},"full screen does not end");
    QApplication::processEvents();
    check(strip->isVisible() && w->front()->y()==0 && w->front()->mapTo(w,QPoint()).y()==strip->height(),"the bar is not back");
}
// A session that nobody works in changes its displays, and leaves the front and the keyboard alone.
void quiet() {
    TabWindow::setWanted(false);QSettings().setValue("followDisplay",1);
    Computer a(1),b(2);
    emit b.window(0)->layoutRequested(Viewer::Focus,0);
    auto *typing=a.window(0);
    const auto back=[&]{typing->activateWindow();wait([&]{return typing->inFront() && QApplication::focusWidget()==typing;},"no window to type in");};
    const auto follow=[&](int display){emit b.viewer.placeChanged(display,-1);pause(80);};
    back();
    const auto was=b.window(0)->geometry();
    follow(1);
    check(b.window(1)->isVisible() && !b.window(0)->isVisible() && b.window(1)->geometry()==was,"the view does not follow the pointer there");
    check(typing->inFront() && QApplication::focusWidget()==typing,"following the pointer took the keyboard");
    b.window(1)->showMinimized();back();
    follow(0);
    check(!b.window(0)->isVisible() && b.window(1)->isMinimized() && typing->inFront(),"a minimized session opened by itself");
    // The same as tabs.
    b.window(1)->showNormal();
    emit b.window(1)->layoutRequested(Viewer::Tabs,0);
    auto *w=TabWindow::here();
    back();
    follow(0);
    check(w->front()==b.window(0) && typing->inFront(),"the tabs do not follow, or took the keyboard");
    w->showMinimized();back();
    follow(1);
    check(w->front()==b.window(0) && w->isMinimized() && typing->inFront(),"a minimized window with tabs opened by itself");
    // In front, the keyboard goes along.
    b.session.focus();
    wait([&]{return b.window(0)->inFront();},"the tabs did not come back");
    follow(1);
    check(b.window(1)->inFront() && b.window(1)->hasFocus(),"the keyboard stayed at the display before");
    // One display has a window of its own, the other is a tab behind the computer that someone types in.
    w->takeOut(b.window(0));
    TabWindow::add(typing,TabWindow::Front);typing->comeForward();
    wait([&]{return typing->inFront() && QApplication::focusWidget()==typing;},"no tab to type in");
    check(b.window(0)->isVisible() && !b.window(1)->isVisible() && w->front()==typing,"sample windows");
    follow(1);
    check(w->front()==typing && typing->inFront() && QApplication::focusWidget()==typing,"following turned the tabs away from the computer in use");
    press(QApplication::focusWidget(),Qt::Key_L);
    wait([&]{return a.keys(Qt::Key_L)==1;},"the next key did not arrive where someone types");
    check(!b.keys(Qt::Key_L),"the next key went to the other computer");
    QSettings().remove("followDisplay");
}
// The main window with two saved computers.
struct Saves {
    struct One {QByteArray key,id;Saved::Device grant;QString name;};
    QList<One> all;
    static QByteArray secret() {QByteArray value(32,Qt::Uninitialized);for (auto &c:value) c=char(QRandomGenerator::system()->generate());return value;}
    Config shared;
    bool usable=true;
    std::shared_ptr<std::atomic_int> made=std::make_shared<std::atomic_int>(0); // Virtual screens.
    Saves() {
        shared.control=true;shared.screens={screen("first",{0,0,400,300})};
        for (const char *name:{"OFFICE","STUDIO"}) {
            One o;o.name=name;o.key=secret();o.id=Saved::publicKey(o.key);
            const auto viewer=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),o.id);
            auto contact=Saved::fromHost(Saved::hostInfo(o.id,true,QNetworkInterface::allAddresses()));
            if (contact.routes.isEmpty()) {usable=false;return;}
            contact.name=name;contact.local=true;contact.key=o.id;
            check(Saved::save(contact,false),"could not save the computer");
            o.grant=Saved::fromViewer(Saved::viewerInfo(viewer,"test"),"test",true,shared);
            all.append(o);
        }
    }
    std::unique_ptr<Link> start(int i,bool screens=false) {
        std::unique_ptr<Link> host(new Link(&still,{},[](const flux::Display &,Input){}));
        auto *l=host.get();
        if (screens) {
            host->enableVirtualScreen([made=made](const CancelScreen &){
                ++*made;
                VirtualScreen v;v.display=screen("extra",{400,0,640,480});v.display.virtualScreen=true;
                v.lease=std::shared_ptr<void>(new int,[](void *p){delete static_cast<int *>(p);});
                return v;
            });
            QObject::connect(l,&Link::virtualScreenRequested,l,[l]{l->answerVirtualScreen(true);});
        }
        QObject::connect(l,&Link::returning,l,[l,shared=shared]{auto cfg=shared;cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;l->acceptSaved(cfg);});
        l->openSaved(Saved::port(all[i].id),all[i].key,all[i].grant.key,RelayAccess::Disabled);
        return host;
    }
    QString place(int i,int tab,bool front) const {
        return QString(R"({"key":"%1","privacy":false,"windows":[{"x":90,"y":80,"w":620,"h":460,"shown":true,"full":false,"max":false,"extra":false,"pw":400,"ph":300,"tab":%2,"front":%3}]})")
            .arg(QString::fromLatin1(all[i].id.toBase64())).arg(tab).arg(front?"true":"false");
    }
};
QString stored() {return QSettings().value("openSessions").toString();}
void restart() {
    TabWindow::setWanted(false); // What was a tab comes back as one all the same.
    Saves saves;
    if (!saves.usable) {qInfo()<<"Skipped the restart: it needs a private IPv4 address";return;}
    // The one that was in front answers last.
    QSettings().setValue("openSessions","["+saves.place(0,0,false)+","+saves.place(1,1,true)+"]");
    Home home;home.show();home.reopenSessions();
    auto office=saves.start(0);
    wait([&]{return TabWindow::here() && TabWindow::here()->count()==1;},"the first computer did not come back as a tab",30000);
    auto *w=TabWindow::here();
    check(w->geometry()==QRect(90,80,620,460) && names()==QStringList({"OFFICE"}) && windows().isEmpty(),"the window with the tabs is another one");
    auto studio=saves.start(1);
    wait([&]{return w->count()==2;},"the second computer did not come back",30000);
    check(names()==QStringList({"OFFICE","STUDIO"}),"the tabs are in another order");
    check(w->front()==w->views().value(1),"the tab that was in front is not");
    wait([&]{return stored().count("\"tab\"")==2 && stored().contains("\"front\":true");},"the tabs were not written down");
    // One goes away for a while. Its tab stays, says so and leaves the other alone.
    QPointer<Viewer> front=w->front();
    QMetaObject::invokeMethod(office.get(),&Link::leave);
    wait([&]{return names().value(0)=="OFFICE, Reconnecting";},"the tab does not say that its computer is away",15000);
    check(w->count()==2 && w->front()==front && w->isVisible() && !home.isVisible(),"the tab in front, or the main window, took notice");
    check(stored().count("\"tab\"")==2,"the computer that is away was forgotten");
    office.reset();
    pause(500);
    office=saves.start(0);
    wait([&]{return w->views().size()==2;},"the computer did not come back into its tab",30000);
    check(w->count()==2 && w->front()==front && names().value(0).startsWith("OFFICE") && w->views().value(0)->computerName()=="OFFICE","it came back somewhere else");
    check(names().value(0).contains("Something happened"),"nothing tells that it is back");
    // Now it is the one in front, and the page in its place has the keyboard.
    bar()->setCurrentIndex(0);
    QMetaObject::invokeMethod(office.get(),&Link::leave);
    wait([&]{return !w->front();},"nothing took the place of the picture",15000);
    auto *page=w->findChild<QWidget *>("absentPage");
    check(page && page->isVisible() && page->accessibleName().contains("OFFICE"),"nothing says what goes on");
    check(w->isActiveWindow() && page->hasFocus(),"the keyboard is not at the page that says it");
    press(page,Qt::Key_PageDown,Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier);
    check(w->front()==front,"the shortcuts do not work beside a computer that is away");
    bar()->setCurrentIndex(0);
    office.reset();pause(500);
    office=saves.start(0);
    wait([&]{return w->front() && w->front()!=front;},"it did not come back in front",30000);
    check(w->front()->hasFocus() && w->count()==2,"the keyboard did not go back to it");
    // Someone does not want to wait.
    QMetaObject::invokeMethod(office.get(),&Link::leave);
    wait([&]{return !w->front();},"the third break",15000);
    office.reset();
    w->findChild<QPushButton *>("closeAbsent")->click();
    check(w->count()==1 && w->front()==front,"a tab that nobody waits for stays");
    wait([&]{return !stored().contains(QString::fromLatin1(saves.all[0].id.toBase64()));},"it would open again although nobody waits");
    check(!home.isVisible(),"the main window came although a session is open");
    // The other computer ends its session. That is the last tab, so the main window says it.
    studio->stop();
    wait([&]{return !TabWindow::here() && home.isVisible();},"the window with the tabs stays without a session",15000);
}
// A virtual screen is a tab as well. It goes and comes, also while someone works in another computer.
void extras() {
    TabWindow::setWanted(true);
    Saves saves;
    if (!saves.usable) return;
    Home home;home.show();
    auto office=saves.start(0,true),studio=saves.start(1);
    auto first=saves.place(0,0,false);
    const auto extra=QString(R"(,{"x":90,"y":80,"w":620,"h":460,"shown":true,"full":false,"max":false,"extra":true,"pw":640,"ph":480,"tab":1,"front":true}]})");
    check(first.endsWith("}]}"),"sample place");
    first.chop(2);first+=extra;
    QSettings().setValue("openSessions","["+first+","+saves.place(1,2,false)+"]");
    home.reopenSessions();
    wait([&]{return TabWindow::here() && TabWindow::here()->views().size()==3;},"no three tabs",60000);
    auto *w=TabWindow::here();
    const auto computers=[&]{QStringList all;for (auto *v:w->views()) all.append(v->computerName());return all;};
    check(computers()==QStringList({"OFFICE","OFFICE","STUDIO"}),"the tabs are in another order");
    // Someone types on the virtual screen when that computer goes away.
    TabWindow::showTab(w->views()[1]);
    wait([&]{return w->views()[1]->inFront();},"the virtual screen is not in front");
    QMetaObject::invokeMethod(office.get(),&Link::leave);
    wait([&]{return w->views().size()==1;},"the computer did not go",15000);
    check(!w->front() && w->count()==3 && names()[0].contains("Reconnecting") && names()[1].contains("Reconnecting"),"the keyboard went on to the next computer");
    office.reset();pause(500);
    office=saves.start(0,true);
    wait([&]{return w->views().size()==3;},"the virtual screen did not come back into its tab",60000);
    check(w->count()==3 && computers()==QStringList({"OFFICE","OFFICE","STUDIO"}) && w->front()==w->views()[1] && w->front()->inFront(),"it came back into another tab");
    // The host takes it away and wants it again, while someone works in the other computer.
    // Its tab can be here a moment before the host shares it. Until then there is nothing to take away, so ask again.
    const auto taken=[&]{QMetaObject::invokeMethod(office.get(),[l=office.get()]{l->removeVirtualScreen();});return w->count()==2;};
    auto *busy=w->views()[2];
    TabWindow::showTab(busy);
    wait(taken,"the virtual screen stays",20000);
    check(w->front()==busy && busy->inFront(),"a screen that went away there brought its computer to the front");
    pause(400);
    QMetaObject::invokeMethod(office.get(),[l=office.get()]{l->requestVirtualScreen();});
    wait([&]{return w->count()==3;},"the host cannot ask for a virtual screen",20000);
    check(w->front()==busy && busy->inFront() && names()[1].contains("Something happened"),"a screen that the host wanted took the front");
    // Of the computer in front, the other display comes next, and not the next computer.
    TabWindow::showTab(w->views()[1]);
    wait(taken,"the virtual screen stays the second time",20000);
    check(w->front() && w->front()->computerName()=="OFFICE" && w->front()->inFront(),"the next computer came to the front");
    office->stop();studio->stop();
    wait([&]{return !TabWindow::here() || TabWindow::here()->views().isEmpty();},"the sessions did not end",15000);
    if (auto *rest=TabWindow::here()) rest->close();
}
// The virtual screen of a computer was all that was open of it, while someone works in another one.
void onlyExtra() {
    TabWindow::setWanted(true);
    Saves saves;
    if (!saves.usable) return;
    Home home;home.show();
    auto office=saves.start(0,true),studio=saves.start(1);
    QSettings().setValue("openSessions","["+saves.place(0,0,false)+","+saves.place(1,2,false)+"]");
    home.reopenSessions();
    wait([&]{return TabWindow::here() && TabWindow::here()->views().size()==2;},"no two tabs",60000);
    auto *w=TabWindow::here();
    auto *busy=w->views()[1];
    check(busy->computerName()=="STUDIO","the tabs are in another order");
    const auto work=[&]{TabWindow::showTab(busy);wait([&]{return busy->inFront() && QApplication::focusWidget()==busy;},"nobody can work in the other computer");};
    const auto host=[&](auto what){QMetaObject::invokeMethod(office.get(),[l=office.get(),what]{what(l);});};
    const auto add=[&]{pause(300);host([](Link *l){l->requestVirtualScreen();});};
    const auto remove=[&]{host([](Link *l){l->removeVirtualScreen();});};
    const auto go=[&](int left){host([](Link *l){l->leave();});wait([&]{return w->views().size()==left;},"the computer did not go",15000);office.reset();pause(500);};
    work();add();
    wait([&]{return w->views().size()==3;},"no virtual screen",20000);
    // Its own display is closed. It goes away and comes back, and nobody is disturbed.
    w->views()[0]->close();
    check(w->count()==2 && busy->inFront(),"closing a tab behind changed the front");
    Told told;busy->installEventFilter(&told);
    go(1);
    check(w->count()==2 && names()[0].contains("Reconnecting"),"the virtual screen does not wait");
    office=saves.start(0,true);
    wait([&]{return w->views().size()==3;},"the computer did not come back with its virtual screen",60000);
    check(!told.off && busy->inFront() && QApplication::focusWidget()==busy,"a computer that came back took the keyboard");
    check(w->views()[2]==busy && *saves.made==2,"it came back somewhere else, or with another number of screens");
    // Nobody waits for the virtual screen: the computer comes back without one.
    go(1);
    check(w->count()==3,"not both of its tabs wait");
    bar()->setCurrentIndex(1);
    const auto stop=[&]{for (auto *b:w->findChildren<QPushButton *>("closeAbsent")) if (b->isVisible()) return b->click();throw std::runtime_error("no page to give up");};
    stop();
    check(w->count()==2 && names()[0].contains("Reconnecting"),"the computer itself is given up too");
    office=saves.start(0,true);
    wait([&]{return w->views().size()==2;},"it did not come back without its virtual screen",30000);
    pause(1500);
    check(w->count()==2 && *saves.made==2,"a virtual screen that nobody waits for was made");
    // Nobody waits for the computer: its virtual screen does not bring it back either.
    work();add();
    wait([&]{return w->views().size()==3;},"no virtual screen the second time",20000);
    go(1);
    bar()->setCurrentIndex(0);stop();
    check(w->count()==1 && busy->isVisible(),"a page of its virtual screen is left");
    wait([&]{return !stored().contains(QString::fromLatin1(saves.all[0].id.toBase64()));},"it is still waited for");
    // Given up in the main window, and opened again from its tab: one tab for each display, and none that says it is over.
    office=saves.start(0,true);
    QSettings().setValue("openSessions","["+saves.place(0,0,false)+"]");home.reopenSessions();
    wait([&]{return w->views().size()==2;},"it does not open once more",30000);
    work();add();
    wait([&]{return w->views().size()==3;},"no virtual screen the third time",20000);
    go(1);
    for (auto *b:home.findChildren<QPushButton *>()) if (b->text()=="Stop trying") {b->click();break;}
    wait([&]{return names().filter("The session has ended").size()==2;},"the pages still wait");
    office=saves.start(0,true);pause(300);
    for (int i=0;i<w->count();++i) if (names()[i].contains("has ended")) {bar()->setCurrentIndex(i);break;}
    for (auto *b:w->findChildren<QPushButton *>("primary")) if (b->isVisible()) {b->click();break;}
    wait([&]{return w->views().size()==2;},"it does not open again from its tab",30000);
    check(w->count()==2 && names().filter("has ended").isEmpty(),"a tab says that the session is over although it is open");
    // The last display that was open is a virtual screen, and it goes: another one opens. In front only if that one was.
    const auto last=[&](bool front){
        if (front) TabWindow::showTab(w->views()[0]);else work();
        add();
        wait([&]{return w->views().size()==3;},"no virtual screen at the end",20000);
        auto *own=w->views()[0];
        own->close();
        check(!own->isOpen() && w->count()==2,"its own display is still open");
        if (front) {TabWindow::showTab(w->views()[0]);wait([&]{return w->views()[0]->inFront();},"the virtual screen is not in front");} else work();
        remove();
        wait([&]{return own->isOpen() && w->count()==2;},"a session goes on without any window",20000);
        check(front?own->inFront():busy->inFront() && QApplication::focusWidget()==busy,"the wrong computer is in front afterwards");
    };
    last(true);last(false);
    // The same with windows.
    TabWindow::showTab(w->views()[0]);
    add();
    wait([&]{return w->views().size()==3;},"no virtual screen for the windows",20000);
    auto *own=w->views()[0];
    emit own->layoutRequested(Viewer::Tile,0);
    wait([&]{return windows().size()==2;},"no windows");
    emit own->layoutRequested(Viewer::Focus,1);
    check(windows().size()==1 && !own->isVisible(),"its own display is not hidden");
    remove();
    wait([&]{return windows()==QList<Viewer *>({own});},"a session goes on without any window of its own",20000);
    // And behind the computer in use.
    work();add();
    wait([&]{return windows().size()==2;},"no second window",20000);
    check(busy->inFront(),"a window that the other computer asked for came in front");
    own->close();
    check(windows().size()==1 && !own->isOpen() && busy->inFront(),"its own window is still open");
    remove();
    wait([&]{return windows()==QList<Viewer *>({own});},"a session in windows goes on without any",20000);
    check(busy->inFront() && QApplication::focusWidget()==busy,"the window that opened took the keyboard");
    office->stop();studio->stop();
    wait([&]{return !TabWindow::here() || TabWindow::here()->views().isEmpty();},"the sessions did not end",15000);
    if (auto *rest=TabWindow::here()) rest->close();
}
// A session that ended there while others go on.
void over() {
    TabWindow::setWanted(true);
    Saves saves;
    if (!saves.usable) return;
    Home home;home.show();
    auto office=saves.start(0),studio=saves.start(1);
    QSettings().setValue("openSessions","["+saves.place(0,0,false)+","+saves.place(1,1,false)+"]");
    home.reopenSessions();
    wait([&]{return TabWindow::here() && TabWindow::here()->views().size()==2;},"no two tabs",40000);
    auto *w=TabWindow::here();
    office->stop();
    wait([&]{return names().value(0).contains("The session has ended");},"nothing says that a session is over",15000);
    check(w->count()==2 && w->views().size()==1 && !home.isVisible(),"another tab went away too");
    bar()->setCurrentIndex(0);
    auto *again=w->findChild<QWidget *>("absentPage")->findChild<QPushButton *>("primary");
    check(again && again->isVisible(),"it cannot be opened again");
    office.reset();pause(500);
    office=saves.start(0);pause(300);
    again->click();
    wait([&]{return w->views().size()==2;},"the computer did not open again",30000);
    check(w->count()==2 && w->views().value(0)->computerName()=="OFFICE" && w->front()==w->views().value(0),"it did not open in its old tab");
    // Quitting closes the window without a question, and nothing is forgotten.
    QEvent quit(QEvent::Quit);home.eventFilter(qApp,&quit);
    w->close();
    pause(300);
    check(!TabWindow::here() && stored().count("\"tab\"")==2,"quitting asks, or forgets the tabs");
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("FluxDeskTest");app.setApplicationName(QString("Tabs-%1").arg(app.applicationPid()));
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir scratch;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,scratch.path());
    int result=0;
    const bool saved=app.arguments().contains("--saved"),screens=app.arguments().contains("--screens");
    try {
        const QList<void (*)()> parts=screens?QList<void (*)()>{extras,onlyExtra}:saved?QList<void (*)()>{restart,over}:QList<void (*)()>{places,together,closing,moving,quiet,fullScreen};
        for (auto *part:parts) {
            part();
            QSettings().remove("openSessions");
            QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
            check(!TabWindow::here() || TabWindow::here()->count()==0,"a window with tabs is left over");
            for (auto *w:QApplication::allWidgets()) check(!qobject_cast<Viewer *>(w) && !qobject_cast<TabWindow *>(w),"a display or its window is left over");
        }
        qInfo()<<(screens?"Virtual screens in tabs go and come":saved?"Tabs come back after a restart and a lost connection":"Displays of several computers share a window");
    } catch (const std::exception &e) {qCritical()<<e.what()<<names();result=1;}
    QSettings().clear();
    std::fflush(stderr);
    if (result) std::_Exit(result); // Sessions may be in the middle of something.
    return result;
}
