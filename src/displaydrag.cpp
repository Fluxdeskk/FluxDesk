#include "arrangedialog.h"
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
        if (!v || v->isHidden() || v->isMinimized() || from->frameGeometry().contains(v->frameGeometry())) result.append(id);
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
    drag.on=land.display;
    emit input(land.display,{action,norm(land.at.x(),there.x(),there.width()),norm(land.at.y(),there.y(),there.height()),button});
    return true;
}
// Says whether the action went to another display. Otherwise it stays in the
// window it came from, at the nearest edge.
// `held` says whether another button stays down.
bool ViewingSession::carry(int id,Action action,QPoint global,QPointF part,int button,bool held) {
    auto *from=views.value(id).data();
    // A drag begins, or the end of the last one was lost.
    if (action==Action::Release || (action==Action::Down && !held)) {
        if (pushing) pushing->stop();
        drag={};
        return false;
    }
    if (!canControl() || !from) return false;
    if (drag.from!=id) drag={};
    drag.from=id;drag.global=global;drag.part=part;
    const bool last=action==Action::Up && !held;
    const auto done=[&](bool taken){
        if (last) {
            // It is out of sight there, so say where it went.
            if (taken && unseen(from).contains(drag.on)) {
                auto text=tr("Dropped on %1.").arg(config.displayName(drag.on));
                if (drag.on<9) text+=tr(" %1 shows it.").arg(SessionMenu::shortcut(Qt::Key(Qt::Key_1+drag.on)));
                tell(text);
            }
            if (pushing) pushing->stop();
            drag={};
        }
        return taken;
    };
    const bool inside=part.x()>=0 && part.x()<=1 && part.y()>=0 && part.y()<=1;
    auto *over=qobject_cast<Viewer *>(QApplication::topLevelAt(global));
    if (over && over!=from && views.contains(over)) {
        // What is seen under the pointer is where it goes.
        if (pushing) pushing->stop();
        quint16 x=0,y=0;
        over->approach(over->mapFromGlobal(global),x,y);
        drag.on=over->displayIndex();drag.push={};drag.shift={};
        emit input(drag.on,{action,x,y,button});
        return done(true);
    }
    // In full screen the pointer cannot leave the window. Holding it against
    // the edge of the monitor for a moment goes on to the display beyond.
    QPoint push;
    if (inside) if (const auto *screen=QApplication::screenAt(global)) {
        const auto edge=screen->geometry();
        push={(global.x()>=edge.right())-(global.x()<=edge.left()),(global.y()>=edge.bottom())-(global.y()<=edge.top())};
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
                    if (home==layout.end()) return;
                    // Far enough in that the window can be seen there.
                    drag.shift=QPointF(drag.push.x()*home->area.width()/4.,drag.push.y()*home->area.height()/4.);
                    if (!carryTo(Action::Move,drag.part,0)) drag.shift={};
                });
            }
            pushing->start();
        }
    }
    if (inside && drag.shift.isNull()) {drag.on=-1;return done(false);}
    if (carryTo(action,part,button)) return done(true);
    drag.on=-1;drag.shift={};
    return done(false);
}
}
