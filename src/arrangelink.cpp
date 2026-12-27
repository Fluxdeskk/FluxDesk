#include "link.h"
#include "log.h"
#include <QFutureWatcher>
#include <QtConcurrentRun>

// Where the displays of the host are. Someone may arrange them at any time, in
// the system's settings or from the viewer, and clicks and captures have to
// follow. The system can take tens of milliseconds to answer, so it is asked
// on another thread and never holds up the transport.
namespace flux {
namespace {
namespace W=HostWire;
constexpr int lookEvery=500;
// The system is still moving displays around for a virtual screen.
bool rearranging() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return changingVirtualScreen();
#else
    return false;
#endif
}
}
void Link::enableArranging(std::shared_ptr<Arranger> arranger) {
    controls->arranger=std::move(arranger);
    stateAbilities();
    if (hosting && phase==Phase::Live) tellLayout();
}
void Link::watchDisplays() {
    auto &c=*controls;
    if (!hosting || lookout) return;
    if (!c.look && source==&capture) c.look=[]{
#ifdef Q_OS_WIN
        joinInputDesktop();
#endif
        return displays();
    };
    // A source the system chose, as on Wayland, has no place on the desktop.
    if (!c.look || std::all_of(cfg.screens.begin(),cfg.screens.end(),[](const Display &d){return d.portal;})) return;
    lookout=new QTimer(this);
    connect(lookout,&QTimer::timeout,this,&Link::lookAtDisplays);
    lookout->start(lookEvery);
    lookAtDisplays();
}
void Link::lookAtDisplays() {
    auto &c=*controls;
    if (phase!=Phase::Live) return lookout->stop();
    for (int i=0;i<cfg.screens.size();++i) if (!c.screens[i].lost.isEmpty() && micros()>c.screens[i].lostUntil) return giveUpDisplay(i);
    if (c.looking || c.placing) return;
    c.looking=true;
    auto *work=new QFutureWatcher<QVector<Display>>(this);
    connect(work,&QFutureWatcher<QVector<Display>>::finished,this,[this,work,round=c.round]{
        work->deleteLater();
        auto &c=*controls;
        c.looking=false;
        // A change since then makes the answer old.
        if (phase==Phase::Live && round==c.round) followDisplays(work->result());
    });
    work->setFuture(QtConcurrent::run([look=c.look]{return look();}));
}
// The capture of a display ended. Perhaps it only has another size, because of
// another viewer or someone there. The next look at the displays tells.
bool Link::lookAgain(int i,quint64 serial,const QString &reason) {
    auto &c=*controls;
    if (phase!=Phase::Live || !lookout || cfg.screens[i].portal || cfg.screens[i].virtualScreen || !takesSizes()) return false;
    if (serial!=places[i].serial) return true; // It has a new one already.
    c.screens[i].lost=reason.isEmpty()?QString("?"):reason;c.screens[i].lostUntil=micros()+5000000;
    ++c.round; // An answer on its way may be from before.
    lookAtDisplays();
    return true;
}
void Link::giveUpDisplay(int i) {
    const auto reason=std::exchange(controls->screens[i].lost,{});
    // The viewer comes back at once, to whatever displays there are then.
    const bool returns=cfg.unattended || ((saved || cfg.resumable) && cfg.control);
    qCWarning(lcSession).noquote()<<tag()<<"lost"<<cfg.displayName(i)+":"<<reason
                                  <<(returns?"The visit ends, and the viewer may come back by itself.":"The session ends.");
    if (returns) leave();else stop(reason);
}
void Link::moveTo(int i,QRect bounds) {
    auto &d=cfg.screens[i];
    if (d.bounds==bounds) return;
    qCInfo(lcCapture).noquote()<<tag()<<"follows"<<cfg.displayName(i)<<QString("from %1,%2 to %3,%4.").arg(d.bounds.x()).arg(d.bounds.y())
                               .arg(bounds.x()).arg(bounds.y());
    d.bounds=bounds;
    emit displayMoved(i,d);
}
void Link::followDisplays(const QVector<Display> &found) {
    auto &c=*controls;
    QVector<Display> now;
    for (const auto &d:found) if (!d.portal) now.append(d);
    // Nothing for a moment is a change in progress, not an arrangement.
    if (now.isEmpty()) return;
    for (int i=0;i<cfg.screens.size() && phase==Phase::Live;++i) {
        const auto &d=cfg.screens[i];
        if (d.removed || d.portal) continue;
        const auto same=std::find_if(now.begin(),now.end(),[&](const Display &n){return n.id==d.id && n.hardwareId==d.hardwareId;});
        auto &s=c.screens[i];
        const bool lost=!s.lost.isEmpty();
        if (same!=now.end() && same->pixels!=d.pixels) {
            // It goes on at its new size, once that stays for two looks or
            // its capture ended. A change this viewer asked for has its own way.
            if (d.virtualScreen || c.applying || !takesSizes()) continue;
            if (!lost && std::exchange(s.next,same->pixels)!=same->pixels) continue;
            const auto wanted=*same;
            refitDisplay(i,wanted);
            if (phase==Phase::Live && can(DisplayModes)) sendModes(i);
            continue;
        }
        s.next={};
        if (same!=now.end()) moveTo(i,same->bounds);
        if (lost && !c.applying) giveUpDisplay(i);
    }
    if (phase!=Phase::Live) return;
    // What the system does while a screen comes or goes is not an arrangement
    // of someone, also when only the look after that shows it.
    const bool calm=!rearranging() && !settingUpScreen();
    const bool moved=std::exchange(c.calm,calm) && now.size()==c.layout.size() &&
                     displaysPresent(c.layout,now) && !displaysIntact(c.layout,now);
    c.layout=now;
    tellLayout();
    if (phase!=Phase::Live || !calm) return;
    if (std::exchange(c.recall,false) && c.arranger)
        if (const auto wanted=Arrange::recall(now);!wanted.isEmpty()) {
            qCInfo(lcCapture).noquote()<<tag()<<"puts the displays back where they were the last time.";
            return arrange(wanted,false);
        }
    // The system forgets an arrangement with a virtual screen once that goes.
    if (moved && cfg.virtualScreens()) Arrange::remember(now);
}
void Link::tellLayout() {
    auto &c=*controls;
    if (!can(ArrangeDisplays)) {c.spots.clear();return;}
    if (c.layout.isEmpty() || c.layout.size()>W::maxSpots || settingUpScreen()) return;
    QVector<Arrange::Spot> spots;
    for (const auto &d:std::as_const(c.layout)) {
        int id=-1;
        for (int i=0;i<cfg.screens.size();++i) if (present(i) && cfg.screens[i].id==d.id) id=i;
        spots.append({id,d.bounds});
    }
    if (spots==c.spots) return;
    c.spots=spots;
    ++c.layoutSerial;
    for (const auto &part:W::layout(c.layoutSerial,spots)) if (phase==Phase::Live) send(Machine,0,part);
}
void Link::askArrangement(const QByteArray &b) {
    auto &c=*controls;
    quint8 serial=0;
    QVector<QPoint> places;
    W::readPlaces(b,serial,places);
    const auto answer=[&](quint8 what){send(Machine,0,QByteArray(1,char(W::LayoutResult))+char(what));};
    if (!can(ArrangeDisplays)) return answer(W::Unavailable);
    if (c.placing || c.applying || asking() || stalledAt || settingUpScreen() || rearranging()) return answer(W::Busy);
    // The viewer arranged what it was told last, and nothing changed since.
    if (serial!=c.layoutSerial || places.size()!=c.layout.size() || c.spots.size()!=c.layout.size()) return answer(W::Unavailable);
    auto wanted=c.layout;
    QVector<QRect> areas;
    bool main=false;
    for (int i=0;i<wanted.size();++i) {
        if (wanted[i].bounds!=c.spots[i].area) return answer(W::Unavailable);
        wanted[i].bounds.moveTopLeft(places[i]);
        areas.append(wanted[i].bounds);main|=places[i].isNull();
    }
    if (!main || !Arrange::fits(areas)) {
        qCWarning(lcCapture).noquote()<<tag()<<"refused an arrangement in which displays overlap or stand apart.";
        return answer(W::Failed);
    }
    if (displaysIntact(wanted,c.layout)) return answer(W::Done);
    qCInfo(lcCapture).noquote()<<tag()<<"arranges the displays as the viewer asked.";
    arrange(wanted,true);
}
void Link::arrange(const QVector<Display> &wanted,bool tell) {
    auto &c=*controls;
    c.placing=true;++c.round;
    // Nothing stays pressed on a display that moves away.
    if (cfg.control) inputSink(cfg.screens.first(),{Action::Release});
    auto *work=new QFutureWatcher<QVector<Display>>(this);
    connect(work,&QFutureWatcher<QVector<Display>>::finished,this,[this,work,tell,before=c.layout]{
        work->deleteLater();
        auto &c=*controls;
        c.placing=false;++c.round;
        if (phase!=Phase::Live) return;
        const auto now=work->result();
        const bool done=!now.isEmpty() && !displaysIntact(before,now);
        if (!done) qCWarning(lcCapture).noquote()<<tag()<<"could not arrange the displays.";
        followDisplays(now);
        if (phase!=Phase::Live) return;
        if (done && cfg.virtualScreens()) Arrange::remember(c.layout);
        if (tell) send(Machine,0,QByteArray(1,char(W::LayoutResult))+char(done?W::Done:W::Failed));
    });
    work->setFuture(QtConcurrent::run([arranger=c.arranger,wanted]{return arranger->arrange(wanted);}));
}
void Link::requestArrangement(int serial,QVector<QPoint> places) {
    if (hosting || phase!=Phase::Live || !can(ArrangeDisplays) || places.isEmpty() || places.size()>W::maxSpots) return;
    for (const auto &p:places) if (qAbs(p.x())>32767 || qAbs(p.y())>32767) return;
    send(Machine,0,W::places(quint8(serial),places));
}
bool Link::layoutMessage(const QByteArray &b) {
    auto &c=*controls;
    if (hosting) {
        quint8 serial=0;
        QVector<QPoint> places;
        if (!W::readPlaces(b,serial,places)) return false;
        askArrangement(b);
        return true;
    }
    if (!(abilities()&ArrangeDisplays)) return false;
    if (quint8(b[0])==W::LayoutResult) {
        if (b.size()!=2 || quint8(b[1])>W::Asking) return false;
        emit arrangementAnswered(quint8(b[1]));
        return true;
    }
    const auto part=W::readLayout(b);
    if (!part) return false;
    // The host may have taken it back while this was on its way.
    if (!can(ArrangeDisplays)) return true;
    if (!part->part) {c.spots.clear();c.nextSpots=0;c.layoutSerial=part->serial;}
    if (part->part!=c.nextSpots || part->serial!=c.layoutSerial) return false;
    for (const auto &spot:part->spots) {
        if (spot.display>=0 && std::any_of(c.spots.begin(),c.spots.end(),[&](const Arrange::Spot &s){return s.display==spot.display;})) return false;
        c.spots.append(spot);
    }
    if (++c.nextSpots==part->parts) {c.nextSpots=0;emit displayLayout(c.layoutSerial,c.spots);}
    return true;
}
}
