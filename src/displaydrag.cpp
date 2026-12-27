#include "arrangedialog.h"
#include "shortcuts.h"
#ifndef FLUX_MOBILE
#include "filedrag.h"
#endif
#include "language.h"
#include "sessionmenu.h"
#include "viewingsession.h"
#include <QApplication>
#include <QScreen>
#include <QTimer>

// What the viewer does with the places of the host's displays: it arranges
// them, and it takes a drag from one to the next, as the mouse there would.
// The other display may be in another window, behind this one or hidden.
namespace flux {
void ViewingSession::watchLayout() {
    connect(transport,&Link::displayLayout,this,[this](int serial,const QVector<Arrange::Spot> &spots){
        if (stopping) return;
        layout=spots;layoutSerial=serial;
        for (auto &v:views) if (v) v->setArrangeable(layout.size()>1);
        if (!arranging) return;
        if (layout.size()>1) showLayout();
        else arranging->reject();
    });
    connect(transport,&Link::arrangementAnswered,this,[this](int answer){
        if (arranging) arranging->answered(answer);
    });
#ifndef FLUX_MOBILE
    connect(transport,&Link::controlRevoked,this,[this]{FileDrag::here().withdraw(tools.get());});
    connect(&FileDrag::here(),&FileDrag::withdrawn,this,[this](const Collaboration *from){
        if (from!=tools.get() || !canControl()) return;
        // The button is up here and waits. Escape has to go before it.
        if (parting && parting->isActive()) return parting->start(0);
        const int at=qMax(0,drag.there);
        deliver(at,{Action::KeyDown,0,0,Qt::Key_Escape});deliver(at,{Action::KeyUp,0,0,Qt::Key_Escape});
    });
    connect(&FileDrag::here(),&FileDrag::released,this,[this]{
        if (!parting || !parting->isActive()) return;
        parting->stop();
        release();
    });
#endif
}
void ViewingSession::openArrange(Viewer *origin) {
    if (stopping || layout.size()<2) return;
    if (!arranging) {
        arranging=new ArrangeDialog(origin);
        connect(arranging,&ArrangeDialog::apply,this,[this](int serial,const QVector<QPoint> &places){
            if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,serial,places]{l->requestArrangement(serial,places);});
        });
        showLayout();
    }
    arranging->show();arranging->raise();arranging->activateWindow();
}
void ViewingSession::showLayout() {
    QVector<ArrangeBoard::Tile> tiles;
    for (const auto &spot:std::as_const(layout)) {
        const int id=spot.display;
        const bool known=id>=0 && id<config.screens.size() && !config.screens[id].removed;
        const auto size=known ? config.screens[id].pixels : spot.area.size();
        tiles.append({known?QString::number(id+1):QString("–"),known?config.displayName(id):tr("Not shared"),
                      QString("%1 × %2").arg(size.width()).arg(size.height()),spot.area});
    }
    arranging->setLayout(layoutSerial,tiles);
}

// Displays that a drag can enter although the pointer here cannot get over
// their picture: the window is hidden, or lies behind the one of the drag.
QVector<int> ViewingSession::unseen(const Viewer *from) const {
    QVector<int> result;
    for (const auto &spot:layout) {
        const int id=spot.display;
        if (id<0 || id==from->displayIndex() || id>=config.screens.size() || config.screens[id].removed) continue;
        const Viewer *v=views.value(id);
        if (!v || v->isHidden() || v->window()->isMinimized() || from->window()->frameGeometry().contains(v->window()->frameGeometry())) result.append(id);
    }
    return result;
}
// `beyond` is where the pointer is on the display the drag came from, in parts
// of its size. Sends the action to the display that is there.
bool ViewingSession::carryTo(Action action,QPointF beyond,int button) {
    auto *from=views.value(drag.from).data();
    const auto home=std::find_if(layout.begin(),layout.end(),[&](const Arrange::Spot &s){return s.display==drag.from;});
    if (!from || home==layout.end()) return false;
    const QRect area=home->area;
    const QPointF at(area.x()+beyond.x()*(area.width()-1)+drag.shift.x(),area.y()+beyond.y()*(area.height()-1)+drag.shift.y());
    const auto land=Arrange::land(layout,drag.from,at.toPoint(),unseen(from));
    if (land.display<0 || land.display==drag.from) return false;
    const auto there=std::find_if(layout.begin(),layout.end(),[&](const Arrange::Spot &s){return s.display==land.display;})->area;
    const auto norm=[](int v,int start,int size){return quint16(qBound(0,qRound((v-start)*65535./qMax(1,size-1)),65535));};
    drag.on=drag.there=land.display;
    drag.x=norm(land.at.x(),there.x(),there.width());drag.y=norm(land.at.y(),there.y(),there.height());
    emit input(land.display,{action,drag.x,drag.y,button});
    return true;
}
#ifndef FLUX_MOBILE
// The button came up outside of the session with files. Over there it comes up
// where the pointer was left, over a window of FluxDesk that swallows them.
void ViewingSession::part(Action action,int button) {
    late.append({drag.there,{action,drag.x,drag.y,button}});
    if (!parting) {
        parting=new QTimer(this);parting->setSingleShot(true);
        connect(parting,&QTimer::timeout,this,[this]{
            // Nothing is heard from there. A drop could move the files, so end
            // the drag the way a person would.
            FileDrag::here().end();
            const int at=late.isEmpty()?0:late.first().id;
            late.prepend({at,{Action::KeyUp,0,0,Qt::Key_Escape}});
            late.prepend({at,{Action::KeyDown,0,0,Qt::Key_Escape}});
            release();
        });
    }
    parting->start(1500);
}
#endif
// Says whether the action went to another display. Otherwise it stays in the
// window it came from, at the nearest edge.
// `held` says whether another button stays down.
bool ViewingSession::carry(int id,Action action,QPoint global,QPointF part,int button,bool held) {
    auto *from=views.value(id).data();
    // A drag begins, or the end of the last one was lost.
    if (action==Action::Release || (action==Action::Down && !held)) {
        if (pushing) pushing->stop();
        drag={};
#ifndef FLUX_MOBILE
        FileDrag::here().begin(action==Action::Down && button==1 && canControl() && !mirrored ? tools.get() : nullptr);
#endif
        return false;
    }
    if (!canControl() || !from) return false;
    if (drag.from!=id) {
        const auto last=drag;
        drag={};drag.there=last.there;drag.x=last.x;drag.y=last.y;
    }
    drag.from=id;drag.global=global;drag.part=part;
    const bool last=action==Action::Up && !held;
    const auto done=[&](bool taken){
        if (last) {
            // It is out of sight there, so say where it went.
            if (taken && unseen(from).contains(drag.on)) {
                auto text=tr("Dropped on %1.").arg(config.displayName(drag.on));
                if (drag.on<9) text+=tr(" %1 shows it.").arg(Shortcuts::text(Shortcuts::Display,drag.on+1));
                tell(text);
            }
            if (pushing) pushing->stop();
            drag={};
        }
        return taken;
    };
    const bool inside=part.x()>=0 && part.x()<=1 && part.y()>=0 && part.y()<=1;
    auto *over=Viewer::at(global);
    // In full screen the pointer cannot leave the window. Holding it against
    // the edge of the monitor for a moment goes on to the display beyond.
    QPoint push;
    if (inside) if (const auto *screen=QApplication::screenAt(global)) {
        const auto edge=screen->geometry();
        push={(global.x()>=edge.right())-(global.x()<=edge.left()),(global.y()>=edge.bottom())-(global.y()<=edge.top())};
    }
#ifndef FLUX_MOBILE
    // Files leave the session: for this computer, or for another session. A
    // program here may cover the window, which Qt does not see on a Mac.
    auto &files=FileDrag::here();
    const bool outside=!over || !views.contains(over) || files.covered(global,action==Action::Up);
    // Another button may be down as well. The left one alone holds the files.
    if (action==Action::Up && button==1) {
        const auto drop=files.dropped(global,outside);
        if (drop!=FileDrag::Drop::No) {
            if (pushing) pushing->stop();
            drag.on=drag.there; // It may be hidden, see send().
            if (drop==FileDrag::Drop::Later) this->part(action,button);
            else emit input(drag.there,{action,drag.x,drag.y,button});
            return true;
        }
    } else if (action==Action::Move && files.moved(global,outside,!push.isNull() && push==drag.push)) {
        if (pushing) pushing->stop();
        drag.push=push;
        return true;
    }
#endif
    if (over && over!=from && views.contains(over)) {
        // What is seen under the pointer is where it goes.
        if (pushing) pushing->stop();
        over->approach(over->mapFromGlobal(global),drag.x,drag.y);
        drag.on=drag.there=over->displayIndex();drag.push={};drag.shift={};
        emit input(drag.on,{action,drag.x,drag.y,button});
        return done(true);
    }
    if (last || push!=drag.push) {
        drag.push=push;
        if (pushing) pushing->stop();
        if (!last && !push.isNull()) {
            if (!pushing) {
                pushing=new QTimer(this);
                pushing->setSingleShot(true);pushing->setInterval(450);
                connect(pushing,&QTimer::timeout,this,[this]{
                    const auto *from=views.value(drag.from).data();
                    if (!from || !canControl() || drag.on>=0) return;
                    const auto home=std::find_if(layout.begin(),layout.end(),[this](const Arrange::Spot &s){return s.display==drag.from;});
                    if (home!=layout.end()) {
                        // Far enough in that the window can be seen there.
                        drag.shift=QPointF(drag.push.x()*home->area.width()/4.,drag.push.y()*home->area.height()/4.);
                        if (carryTo(Action::Move,drag.part,0)) return;
                        drag.shift={};
                    }
#ifndef FLUX_MOBILE
                    // No display of that computer is beyond, and no monitor here.
                    if (!QApplication::screenAt(drag.global+drag.push*8)) FileDrag::here().pushed(drag.global);
#endif
                });
            }
            pushing->start();
        }
    }
    if (!inside || !drag.shift.isNull()) {
        if (carryTo(action,part,button)) return done(true);
        drag.shift={};
    }
    // The window sends it on, to the nearest place in the picture.
    from->approach(from->mapFromGlobal(global),drag.x,drag.y);
    drag.on=-1;drag.there=id;
    return done(false);
}
}
