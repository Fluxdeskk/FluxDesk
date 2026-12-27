#include "link.h"
#include "language.h"
#include "log.h"
#include <QFutureWatcher>
#include <QtConcurrentRun>

// Where the pointer and the active window of the host are, for a viewer that
// shows one display at a time and wants to see the one where things happen.
// Only the number of the display is told, and only while someone asked.
namespace flux {
namespace W=HostWire;
void Link::setActivePlace(std::function<std::pair<QPoint,QRect>()> look) {controls->here=std::move(look);}
void Link::followPlace(bool on) {
    controls->following=on;
    if (!hosting && phase==Phase::Live && can(PointerPlace)) send(Machine,0,QByteArray(1,char(W::FollowPointer))+char(on));
}
void Link::watchPlace(bool on) {
    auto &c=*controls;
    c.following=on;c.toldPlace={-2,-2};
    if (!on) return void(c.placeTimer.reset());
    if (!c.here) c.here=[]{return std::pair{cursorPosition(),activeWindow()};};
    if (c.placeTimer) return;
    c.placeTimer=std::make_unique<QTimer>();
    connect(c.placeTimer.get(),&QTimer::timeout,this,&Link::lookAtPlace);
    c.placeTimer->start(150);
}
void Link::lookAtPlace() {
    auto &c=*controls;
    if (phase!=Phase::Live || c.lookingAtPlace) return;
    const auto tell=[this](const std::pair<QPoint,QRect> &found){
        auto &c=*controls;
        if (phase!=Phase::Live || !c.following || !can(PointerPlace)) return;
        const auto &[pointer,window]=found;
        const auto on=[this](QPoint at) {
            for (int i=0;i<cfg.screens.size();++i) if (present(i) && !cfg.screens[i].portal && cfg.screens[i].bounds.contains(at)) return i;
            return -1;
        };
        const std::pair now{on(pointer),window.isEmpty()?-1:on(window.center())};
        if (now==c.toldPlace) return;
        c.toldPlace=now;
        send(Machine,0,QByteArray(1,char(W::PointerOn))+char(now.first+1)+char(now.second+1));
    };
#ifdef Q_OS_LINUX
    // Quick there, and all that talks to that connection of X11 is on this thread.
    return tell(c.here());
#endif
    // Other systems may take a few milliseconds, and nothing here waits for them.
    c.lookingAtPlace=true;
    auto *work=new QFutureWatcher<std::pair<QPoint,QRect>>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,tell]{
        work->deleteLater();
        controls->lookingAtPlace=false;
        tell(work->result());
    });
    work->setFuture(QtConcurrent::run([look=c.here]{return look();}));
}
}
