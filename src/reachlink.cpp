#include "link.h"
#include "log.h"
#ifdef Q_OS_WIN
#include "rescue.h"
#include "virtualscreen.h"
#endif
#include <QFutureWatcher>
#include <QtConcurrentRun>

// What a viewer sets off on a host, but never gets to see. A program may open
// its window on a display that is not shared, where all that shows of it is a
// button in the taskbar. That window comes to the display where the viewer
// works. And a program that runs as administrator takes no input from here, so
// a click there does nothing. The viewer hears why.
namespace flux {
namespace W=HostWire;
namespace {
constexpr qint64 watching=8000000; // Microseconds after a click or key. Some programs take their time.
constexpr qint64 patience=5000000; // Between two messages about the same.
}
void Link::setReach(Reach reach) {controls->reach=std::move(reach);}
quint64 Link::aboutToAct() {
    auto &c=*controls;
#ifdef Q_OS_WIN
    if (!c.reach.look && source==&capture) c.reach={Rescue::front,Rescue::fetch,Rescue::open,inputsPassed};
#endif
    if (!c.reach.look) return 0;
    // What is open before the first click or key was not opened by it.
    if (c.reach.open && (!c.reachTimer || !c.reachTimer->isActive())) c.openBefore=c.reach.open();
    return c.reach.passed?c.reach.passed():0;
}
void Link::acted(bool clicked,quint64 before) {
    auto &c=*controls;
    // Someone here holds all input back, or another viewer has the display.
    if (!c.reach.look || (c.reach.passed && c.reach.passed()==before)) return;
    (clicked?c.clicked:c.typed)=true;
    c.reachUntil=micros()+watching;
    if (!c.reachTimer) {
        c.reachTimer=std::make_unique<QTimer>();
        connect(c.reachTimer.get(),&QTimer::timeout,this,&Link::lookAround);
    }
    if (!c.reachTimer->isActive()) {c.viaTaskbar=false;c.astray=0;c.reachTimer->start(250);}
    // At once, while what was in front still is, and the pointer is where the click was.
    if (clicked) lookAround();
}
void Link::lookAround() {
    auto &c=*controls;
    if (phase!=Phase::Live || micros()>c.reachUntil) {
        c.clicked=c.typed=false;
        return c.reachTimer->stop();
    }
    if (c.lookingAround) return;
    // Another program can keep this waiting for a moment, so it happens elsewhere.
    c.lookingAround=true;
    auto *work=new QFutureWatcher<InFront>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,clicked=std::exchange(c.clicked,false),typed=std::exchange(c.typed,false)]{
        work->deleteLater();
        controls->lookingAround=false;
        if (phase==Phase::Live) weigh(work->result(),clicked,typed);
        if (phase==Phase::Live && controls->clicked && controls->reachTimer) lookAround();
    });
    work->setFuture(QtConcurrent::run([look=c.reach.look]{return look();}));
}
void Link::weigh(const InFront &seen,bool clicked,bool typed) {
    auto &c=*controls;
    if (!cfg.control || revoked) return;
    if ((clicked && seen.barredBelow) || (typed && seen.barred)) tellReach(W::Barred);
    const auto shared=[this](const QPoint &at) {
        for (int i=0;i<cfg.screens.size();++i) if (present(i) && cfg.screens[i].bounds.contains(at)) return i;
        return -1;
    };
    // A quarter of it is enough to see what it is and to drag it.
    const auto visible=[this](const QRect &area) {
        qint64 seen=0;
        for (int i=0;i<cfg.screens.size();++i) if (present(i)) {
            const auto part=area&cfg.screens[i].bounds;
            seen+=qint64(part.width())*part.height();
        }
        return seen*4>=qint64(area.width())*area.height();
    };
    const bool window=seen.window && !seen.area.isEmpty(),sees=window && visible(seen.area);
    if (clicked) {
        // The button of a window in front minimises it, and the next one that comes up is not what was wanted.
        c.viaTaskbar=seen.taskbar && (!window || sees);
        c.clickedWhile=seen.window;
    }
    const auto before=std::exchange(c.astray,0);
    if (!window) return;
    if (sees) return void(c.settled.insert(seen.window));
    // Another window comes to the front whenever one closes, and that may be anyone's. Only one that opened just
    // now is the viewer's doing, or one that was called from the taskbar. One that was here was moved away.
    const bool opened=!c.openBefore.contains(seen.window) && !c.settled.contains(seen.window);
    const bool called=c.viaTaskbar && seen.window!=c.clickedWhile;
    // With the pointer on another display, someone works over there.
    const int here=shared(seen.pointer);
    if ((!opened && !called) || seen.still || here<0) return;
    // Windows appear in one place and settle in another.
    const auto now=micros();
    if (before!=seen.window) c.astrayAt=now;
    c.astray=seen.window;
    if (now-c.astrayAt<200000) return;
    if (c.settled.size()>500) c.settled.clear();
    c.settled.insert(seen.window);
    c.astray=0;c.viaTaskbar=false;
    if (!c.reach.bring) return tellReach(W::Elsewhere);
    auto *work=new QFutureWatcher<bool>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work]{
        work->deleteLater();
        if (phase!=Phase::Live) return;
        if (!work->result()) return tellReach(W::Elsewhere);
        qCInfo(lcInput).noquote()<<tag()<<"brought a window that opened on another display to the one that the viewer sees.";
    });
    work->setFuture(QtConcurrent::run([bring=c.reach.bring,window=seen.window,to=cfg.screens[here].bounds]{return bring(window,to);}));
}
void Link::tellReach(W::Reach what) {
    auto &told=controls->reachTold[what==W::Barred?0:1];
    if (told && micros()-told<patience) return;
    told=micros();
    qCInfo(lcInput).noquote()<<tag()<<(what==W::Barred?"used a window that runs as administrator. Windows passes no input from here on to it.":
                                                       "opened a window on a display that is not shared, and it could not be moved.");
    if (can(OutOfReach)) send(Machine,0,QByteArray(1,char(W::Reached))+char(what));
}
}
