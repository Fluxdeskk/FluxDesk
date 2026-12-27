#include "screenmap.h"
#include "crew.h"
#include "arrangedialog.h"
#include "design.h"
#include "hostcontrol.h"
#include "language.h"
#include "log.h"
#include "parts.h"
#include "pointershape.h"
#include "saveddevices.h"
#include "tabwindow.h"
#include "viewingsession.h"
#include <QApplication>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace flux {
namespace {
bool wayland() {return QGuiApplication::platformName().startsWith("wayland");}
// Another monitor here begins right behind that edge. Qt keeps where a monitor
// is in its own pixels but makes its size smaller by the scale, so there seems
// to be a gap behind a scaled one.
bool monitorBehind(const QScreen *here,QPoint global,QPoint push) {
#ifdef Q_OS_MACOS
    const auto real=[](const QScreen *s){return s->geometry();};
    const double fine=1;
#else
    const auto real=[](const QScreen *s){return QRect(s->geometry().topLeft(),(QSizeF(s->geometry().size())*s->devicePixelRatio()).toSize());};
    const double fine=here->devicePixelRatio();
#endif
    const auto mine=real(here);
    const auto at=mine.topLeft()+((QPointF(global-here->geometry().topLeft())+QPointF(.5,.5))*fine).toPoint();
    const QPoint behind(push.x()>0?mine.right()+2:push.x()<0?mine.left()-2:at.x(),push.y()>0?mine.bottom()+2:push.y()<0?mine.top()-2:at.y());
    const auto all=QGuiApplication::screens();
    return std::any_of(all.begin(),all.end(),[&](const QScreen *s){return s!=here && real(s).contains(behind);});
}
// Resting at an edge that long goes on to the next display. A pointer that
// arrives faster than this, in pixels each second, does not stop there at all.
constexpr int restMs=220;
constexpr double thrown=700;
}
ScreenMap &ScreenMap::here() {
    // Lives as long as the app, like the settings it reads.
    static QPointer<ScreenMap> one;
    if (!one) {one=new ScreenMap;one->setParent(qApp);}
    return *one;
}
ScreenMap::ScreenMap() {
    roams=QSettings().value("pointerCrossing",true).toBool();
    waiting.setSingleShot(true);waiting.setInterval(restMs);
    connect(&waiting,&QTimer::timeout,this,[this]{if (at) go(at,pushed,partly);});
    // Not at once: one window often becomes active right after another.
    connect(qApp,&QGuiApplication::applicationStateChanged,this,[this]{QTimer::singleShot(0,this,&ScreenMap::settle);});
    pulse.setInterval(1000);pulse.setTimerType(Qt::PreciseTimer);
    connect(&pulse,&QTimer::timeout,this,&ScreenMap::measure);
}
double processorSeconds() {
#ifdef Q_OS_WIN
    FILETIME made,ended,kernel,user;
    if (!GetProcessTimes(GetCurrentProcess(),&made,&ended,&kernel,&user)) return 0;
    const auto seconds=[](const FILETIME &t){return double(quint64(t.dwHighDateTime)<<32|t.dwLowDateTime)/1e7;};
    return seconds(kernel)+seconds(user);
#else
    rusage all{};
    getrusage(RUSAGE_SELF,&all);
    const auto seconds=[](const timeval &t){return double(t.tv_sec)+double(t.tv_usec)/1e6;};
    return seconds(all.ru_utime)+seconds(all.ru_stime);
#endif
}
void ScreenMap::measure() {
    const double before=std::exchange(worked,processorSeconds());
    const double ms=beat.isValid()?double(beat.nsecsElapsed())/1e6:0;
    beat.start();
    // One display alone gets all there is. After sleep nothing can be told.
    const auto seen=std::count_if(order.begin(),order.end(),[](const QPointer<Viewer> &w){return w && w->isVisible() && !w->window()->isMinimized() && !w->covered();});
    if (seen<2 && !load.level()) {beat.invalidate();return pulse.stop();}
    if (ms<=0 || ms>5000) return;
    if (!load.look((worked-before)*1000/ms/weave::Crew::processors(),ms-pulse.interval())) return;
    qCInfo(lcVideo)<<"This computer"<<(load.level()?"is busy with":"keeps up again with")<<int(seen)<<"displays. Those not in use get up to"
                   <<(load.level()?ViewLoad::ceiling(load.level(),false):0)<<"pictures a second (0 for as many as there are).";
    limit();
}
void ScreenMap::limit() {
    for (const auto &w:std::as_const(order)) if (w) w->setCeiling(ViewLoad::ceiling(load.level(),w->inFront() || w==order.last()));
}
void ScreenMap::setCrossing(bool on) {
    roams=on;QSettings().setValue("pointerCrossing",on);
    if (!on) waiting.stop();
}
QString ScreenMap::key(const ViewingSession *session) {
    return session->computer.isEmpty()?QString():"screenBoard/"+QString::fromLatin1(session->computer.toHex().left(32));
}
void ScreenMap::remember(const Group &group) const {
    if (!group.session || key(group.session).isEmpty()) return;
    QStringList text;
    for (const auto &r:group.areas) text<<QString("%1,%2,%3,%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
    QSettings().setValue(key(group.session),text);
}
// Only if they are the same displays. The board may look different otherwise.
QVector<QRect> ScreenMap::recall(const Group &group) const {
    const auto text=key(group.session).isEmpty()?QStringList():QSettings().value(key(group.session)).toStringList();
    if (text.size()!=group.spots.size()) return {};
    QVector<QRect> areas;
    for (const auto &one:text) {
        const auto n=one.split(',');
        if (n.size()!=4) return {};
        areas.append(QRect(n[0].toInt(),n[1].toInt(),n[2].toInt(),n[3].toInt()));
        const auto &spot=group.spots[areas.size()-1].area;
        if (areas.last().size()!=spot.size() || qAbs(areas.last().x())>200000 || qAbs(areas.last().y())>200000) return {};
    }
    for (const auto &g:groups) if (g.session!=group.session) for (const auto &a:g.areas) for (const auto &b:areas) if (a.intersects(b)) return {};
    for (int i=0;i<areas.size();++i) for (int k=0;k<i;++k) if (areas[i].intersects(areas[k])) return {};
    return areas;
}
void ScreenMap::add(ViewingSession *session) {
    if (std::any_of(groups.begin(),groups.end(),[&](const Group &g){return g.session==session;})) return;
    groups.append({session,{},{},false,0});
    auto *link=session->transport;
    // These run after the session itself has taken notice.
    const auto look=[this,session]{refresh(session);};
    connect(link,&Link::displayAdded,this,look);
    connect(link,&Link::displayRemoved,this,look);
    connect(link,&Link::displayResized,this,look);
    connect(link,&Link::displayLayout,this,look);
    connect(link,&Link::arrangementAnswered,this,[this,s=QPointer<ViewingSession>(session)](int answer){if (s) emit answered(s,answer);});
    connect(session,&QObject::destroyed,this,[this]{
        groups.removeIf([](const Group &g){return g.session.isNull();});
        settle();emit changed();
    });
    refresh(session);
}
void ScreenMap::refresh(ViewingSession *session) {
    const auto found=std::find_if(groups.begin(),groups.end(),[&](const Group &g){return g.session==session;});
    if (found==groups.end()) return;
    auto &group=*found;
    const auto before=std::exchange(group.spots,{});
    group.told=session->layout.size()>0;
    if (group.told) group.spots=session->layout;
    else for (int i=0,x=0;i<session->config.screens.size();++i) {
        // It does not say where they are, as on Linux. Side by side will do.
        const auto &d=session->config.screens[i];
        if (d.removed) continue;
        group.spots.append({i,QRect(QPoint(x,0),d.pixels)});x+=d.pixels.width();
    }
    group.main=0;
    for (int i=0;i<group.spots.size();++i) if (group.spots[i].area.topLeft().isNull()) group.main=i;
    QVector<QRect> own;
    for (const auto &s:std::as_const(group.spots)) own.append(s.area);
    const auto sizes=[](const QVector<QRect> &all){QVector<QSize> s;for (const auto &r:all) s.append(r.size());return s;};
    // Also when it first says what else it has, or how large they are there.
    if (group.areas.isEmpty() || sizes(group.areas)!=sizes(own))
        if (const auto known=recall(group);!known.isEmpty()) group.areas=known;
    const bool same=sizes(group.areas)==sizes(own);
    // What the board made of it, or something else that was chosen there.
    if (!same || (group.told && Arrange::joined(group.areas,group.main)!=Arrange::joined(own,group.main))) {
        QPoint corner;
        QRect others;
        for (const auto &g:std::as_const(groups)) if (g.session!=session) for (const auto &r:g.areas) others|=r;
        if (!group.areas.isEmpty() && group.main<group.areas.size()) corner=group.areas[group.main].topLeft()-own.value(group.main).topLeft();
        else if (!others.isEmpty()) {
            QRect mine;for (const auto &r:std::as_const(own)) mine|=r;
            corner=QPoint(others.x()+others.width()-mine.x(),others.y()-mine.y());
        }
        for (auto &r:own) r.translate(corner);
        QVector<QRect> rest;
        for (const auto &g:std::as_const(groups)) if (g.session!=session) rest+=g.areas;
        if (std::any_of(own.begin(),own.end(),[&](const QRect &a){return std::any_of(rest.begin(),rest.end(),[&](const QRect &b){return a.intersects(b);});})) {
            const auto by=Arrange::dock(own,rest);
            for (auto &r:own) r.translate(by);
        }
        group.areas=own;
    }
    settle();
    emit changed();
}
QVector<ViewingSession *> ScreenMap::sessions() const {
    QVector<ViewingSession *> all;
    for (const auto &g:groups) if (g.session && !g.session->ending() && !g.areas.isEmpty()) all.append(g.session);
    return all;
}
QVector<ScreenMap::Screen> ScreenMap::screens() const {
    QVector<Screen> all;
    for (const auto &g:groups) {
        if (!g.session || g.session->ending()) continue;
        const auto &cfg=g.session->config;
        for (int i=0;i<g.areas.size();++i) {
            const int id=g.spots[i].display;
            const bool known=id>=0 && id<cfg.screens.size() && !cfg.screens[id].removed;
            const auto size=known?cfg.screens[id].pixels:g.areas[i].size();
            all.append({g.session,known?id:-1,known?cfg.displayName(id):tr("Not shared"),
                        QString("%1 × %2").arg(size.width()).arg(size.height()),g.areas[i],i==g.main});
        }
    }
    return all;
}
int ScreenMap::arrange(const QVector<QRect> &areas) {
    if (areas.size()!=screens().size()) return 0;
    int asked=0,at=0;
    for (auto &g:groups) {
        if (!g.session || g.session->ending()) continue;
        g.areas=areas.mid(at,g.areas.size());at+=int(g.areas.size());
        remember(g);
        if (!g.told || g.areas.size()<2) continue;
        QVector<QRect> own;
        for (const auto &s:std::as_const(g.spots)) own.append(s.area);
        const auto wanted=Arrange::joined(g.areas,g.main);
        if (wanted==Arrange::joined(own,g.main)) continue;
        QVector<QPoint> places;
        for (const auto &r:wanted) places.append(r.topLeft());
        QMetaObject::invokeMethod(g.session->transport,[l=g.session->transport,serial=g.session->layoutSerial,places]{l->requestArrangement(serial,places);});
        ++asked;
    }
    emit changed();
    return asked;
}
// The screens lie as their windows do on the monitors here. Several on one
// monitor go side by side, in their order.
QVector<QRect> ScreenMap::likeWindows() const {
    const auto all=screens();
    struct Place {int index;QPoint monitor;int turn;};
    QVector<Place> places;
    QHash<QScreen *,int> turns;
    for (int i=0;i<all.size();++i) {
        Viewer *w=all[i].session && all[i].display>=0?all[i].session->views.value(all[i].display).data():nullptr;
        auto *screen=w?w->screen():QApplication::primaryScreen();
        places.append({i,screen?screen->geometry().center():QPoint(),screen?turns[screen]++:i});
    }
    // From left to right and from top to bottom, each beside those before it.
    std::stable_sort(places.begin(),places.end(),[](const Place &a,const Place &b){
        return std::tuple(a.monitor.x(),a.monitor.y(),a.turn)<std::tuple(b.monitor.x(),b.monitor.y(),b.turn);
    });
    QVector<QRect> areas(all.size());
    QVector<QRect> done;
    for (const auto &p:places) {
        QRect r(QPoint(),all[p.index].area.size());
        int before=-1;
        bool above=false;
        for (int k=0;k<places.size() && places[k].index!=p.index;++k) {
            before=places[k].index;
            above=places[k].monitor.x()==p.monitor.x() && places[k].monitor!=p.monitor;
        }
        if (before>=0) r.moveTopLeft(above?areas[before].topLeft()+QPoint(0,areas[before].height()):areas[before].topLeft()+QPoint(areas[before].width(),0));
        if (!done.isEmpty()) r.translate(Arrange::dock({r},done));
        areas[p.index]=r;done.append(r);
    }
    return areas;
}
QVector<QRect> ScreenMap::sideBySide() const {
    QVector<QRect> areas;
    int x=0;
    for (const auto &s:screens()) {areas.append(QRect(QPoint(x,0),s.area.size()));x+=s.area.width();}
    return areas;
}
std::pair<QPointer<Viewer>,double> ScreenMap::behind(Viewer *from,QPoint push,double part) const {
    const auto all=screens();
    QVector<QRect> areas;
    QVector<int> closed;
    int index=-1;
    for (int i=0;i<all.size();++i) {
        areas.append(all[i].area);
        Viewer *w=all[i].display>=0?all[i].session->views.value(all[i].display).data():nullptr;
        if (w==from && w) index=i;
        else if (!w) closed.append(i);
    }
    const auto door=Arrange::beyond(areas,index,push,part,closed);
    if (door.to<0) return {};
    return {all[door.to].session->views.value(all[door.to].display),door.along};
}
void ScreenMap::moved(Viewer *from,QPoint global,bool pressed) {
    const double ms=moment.isValid()?double(moment.nsecsElapsed())/1e6:1000;
    const auto step=global-std::exchange(last,global);
    moment.start();
    const auto stop=[&]{stay();};
    // Wayland lets no program move the pointer or its windows to the front.
    if (!roams || wayland() || pressed || !from->window()->isFullScreen() || from->menuOpen() || (since.isValid() && since.elapsed()<250)) return stop();
    const auto *screen=QApplication::screenAt(global);
    if (!screen) return stop();
    const auto edge=screen->geometry();
    QPoint push{(global.x()>=edge.right())-(global.x()<=edge.left()),(global.y()>=edge.bottom())-(global.y()<=edge.top())};
    // In a corner the direction of the movement decides.
    if (push.x() && push.y()) (qAbs(step.x())>=qAbs(step.y())?push.ry():push.rx())=0;
    // Another monitor here begins there, and the system goes on to it.
    if (push.isNull() || monitorBehind(screen,global,push)) return stop();
    const QPointF part((global.x()-edge.x()+.5)/edge.width(),(global.y()-edge.y()+.5)/edge.height());
    const double speed=ms>0?(step.x()*push.x()+step.y()*push.y())*1000./qMax(ms,4.):0;
    if (ms<120 && speed>=thrown) return go(from,push,part);
    if (at!=from || pushed!=push) {at=from;pushed=push;waiting.start();}
    partly=part;
}
void ScreenMap::go(Viewer *from,QPoint push,QPointF part) {
    waiting.stop();at.clear();pushed={};
    if (!from || !from->window()->isFullScreen()) return;
    const auto [to,along]=behind(from,push,push.x()?part.y():part.x());
    if (!to || to==from) return;
    since.start();
    // A tab of a window that is in view on another monitor only has to come forward there.
    if (auto *tabs=TabWindow::of(to);tabs && tabs->screen()!=from->screen() && tabs->isVisible() && !tabs->isMinimized()) TabWindow::showTab(to);
    // In view on another monitor it is only a step away. Otherwise it takes the
    // place of this one.
    const bool seen=to->isVisible() && !to->window()->isMinimized() && to->screen()!=from->screen() && order.lastIndexOf(to)>=0 && !to->covered();
    if (!seen) {
        if (to->tabbed || to->screen()!=from->screen() || !to->isFullScreen()) to->openOn(from->screen(),true);
        else to->show();
    }
    to->raise();to->activateWindow();
    raised(to);
    // Just inside, so that it is seen and does not go back at once.
    const auto area=seen && !to->window()->isFullScreen()?QRect(to->mapToGlobal(QPoint()),to->size()):to->screen()->geometry();
    const auto on=[](int start,int size,int way,double along){
        return way>0?start+3:way<0?start+size-4:start+qBound(3,int(along*size),size-4);
    };
    movePointerHere({on(area.x(),area.width(),push.x(),along),on(area.y(),area.height(),push.y(),along)});
    last=QCursor::pos();
    qCDebug(lcSession)<<"The pointer went on to display"<<to->displayIndex()+1;
}
void ScreenMap::turned(Viewer *from,Viewer *to) {
    order.removeIf([&](const QPointer<Viewer> &w){return !w || w==to;});
    order.insert(order.indexOf(from)+1,to);
    settle();
}
void ScreenMap::raised(Viewer *window) {
    order.removeIf([&](const QPointer<Viewer> &w){return !w || w==window;});
    order.append(window);
    settle();
}
void ScreenMap::settle() {
    order.removeIf([](const QPointer<Viewer> &w){return w.isNull();});
    // With another program in front nobody knows what can be seen: the window in
    // full screen may be on another desktop of this computer.
    const bool front=QGuiApplication::applicationState()==Qt::ApplicationActive && !wayland();
    for (int i=0;i<order.size();++i) {
        bool under=false;
        for (int k=i+1;k<order.size() && !under;++k)
            under=order[k]->window()->isFullScreen() && order[k]->isVisible() && !order[k]->window()->isMinimized() && order[k]->screen()==order[i]->screen() &&
                  order[k]->screen() && order[k]->screen()->geometry().contains(order[i]->window()->frameGeometry());
        order[i]->setCovered(under && front && !order[i]->inFront());
    }
    if (order.size()>1 && !pulse.isActive()) {worked=processorSeconds();beat.start();pulse.start();}
    limit();
}
void ScreenMap::open(QWidget *origin) {
    static QPointer<ScreenBoard> dialog;
    if (!dialog) dialog=new ScreenBoard(origin);
    dialog->show();dialog->raise();dialog->activateWindow();
}

ScreenBoard::ScreenBoard(QWidget *parent):QDialog(parent) {
    setObjectName("screenBoard");
    setWindowTitle(tr("Arrange all screens"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto *v=new QVBoxLayout(this);
    v->setContentsMargins(20,18,20,18);v->setSpacing(12);
    auto *about=new QLabel(tr("These are the screens of every computer that is open here. Drag a screen to where you want it, or a whole computer by its name."));
    about->setObjectName("note");about->setWordWrap(true);
    v->addWidget(about);
    board=new ArrangeBoard;
    v->addWidget(board,1);
    cross=new QCheckBox(tr("In full screen, the pointer goes on to the next screen at an edge"));
    cross->setObjectName("pointerCrossing");cross->setChecked(ScreenMap::here().crossing());
    v->addWidget(cross);
    note=new QLabel;note->setObjectName("arrangeNote");note->setWordWrap(true);
    v->addWidget(note);
    auto *row=new QHBoxLayout;row->setSpacing(8);
    auto *like=new QPushButton(tr("Like my monitors"));like->setObjectName("likeMonitors");
    like->setToolTip(tr("Puts the screens next to each other the way their windows are on your monitors."));
    auto *line=new QPushButton(tr("Side by side"));line->setObjectName("sideBySide");
    auto *cancel=new QPushButton(tr("Cancel"));cancel->setObjectName("cancelArrange");
    save=new QPushButton(tr("Apply"));save->setObjectName("primary");save->setDefault(true);
    row->addWidget(like);row->addWidget(line);row->addStretch();row->addWidget(cancel);row->addWidget(save);
    v->addLayout(row);
    auto &map=ScreenMap::here();
    connect(like,&QPushButton::clicked,this,[this]{board->setAreas(ScreenMap::here().likeWindows());});
    connect(line,&QPushButton::clicked,this,[this]{board->setAreas(ScreenMap::here().sideBySide());});
    connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
    connect(board,&ArrangeBoard::edited,this,&ScreenBoard::refresh);
    connect(cross,&QCheckBox::toggled,this,&ScreenBoard::refresh);
    connect(save,&QPushButton::clicked,this,[this]{
        auto &map=ScreenMap::here();
        map.setCrossing(cross->isChecked());
        applying=true;
        open=map.arrange(board->areas());
        if (!open) return accept();
        note->setText(tr("Moving the displays there…"));
        refresh();
        // The connection may be too slow for an answer, or end.
        QTimer::singleShot(12000,this,[this]{if (applying) accept();});
    });
    connect(&map,&ScreenMap::changed,this,[this]{if (!applying) fill();});
    connect(&map,&ScreenMap::answered,this,[this](ViewingSession *session,int answer){
        if (!applying || answer==HostWire::Asking) return;
        if (answer!=HostWire::Done) {
            applying=false;open=0;
            note->setText(session->name()+": "+HostWire::layoutText(quint8(answer)));
            fill();
        } else if (--open<=0) accept();
    });
    fill();
    resize(760,540);
}
void ScreenBoard::fill() {
    const auto &map=ScreenMap::here();
    QVector<ArrangeBoard::Tile> tiles;
    QStringList names,quiet;
    const auto all=map.sessions();
    if (all.isEmpty()) return reject();
    for (auto *s:all) {
        names<<s->name();
        const auto screens=map.screens();
        if (!s->arrangeable() && std::count_if(screens.begin(),screens.end(),[&](const ScreenMap::Screen &one){return one.session==s;})>1) quiet<<names.last();
    }
    for (const auto &s:map.screens())
        tiles.append({s.display>=0?QString::number(s.display+1):QString("–"),s.name,s.detail,s.area,int(all.indexOf(s.session.data())),s.main});
    board->showComputers(tiles,names);
    if (!quiet.isEmpty()) note->setText(tr("%1 keeps its displays as they are there. The pointer follows this board all the same.").arg(quiet.join(", ")));
    refresh();
}
void ScreenBoard::refresh() {
    board->setEnabled(!applying);
    save->setEnabled(!applying && (board->changed() || cross->isChecked()!=ScreenMap::here().crossing()));
}
}
