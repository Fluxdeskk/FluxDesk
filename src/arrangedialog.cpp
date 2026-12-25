#include "arrangedialog.h"
#include "language.h"
#include "design.h"
#include "hostcontrol.h"
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace flux {
ArrangeBoard::ArrangeBoard(QWidget *parent):QWidget(parent) {
    setObjectName("arrangeBoard");
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setAccessibleName(tr("Displays of the other computer"));
}
void ArrangeBoard::show(const QVector<Tile> &list) {
    const auto held=current<tiles.size() ? tiles[current].number+tiles[current].name : QString();
    tiles=list;dragging=false;first=current=0;
    for (int i=0;i<tiles.size();++i) {
        if (tiles[i].area.topLeft().isNull()) first=i;
        if (tiles[i].number+tiles[i].name==held) current=i;
    }
    before=places();
    fit();describe();
}
namespace {
// Told apart in both themes, and without relying on the color alone.
QColor owner(int group) {
    static const QColor all[]{{"#0f9d8a"},{"#c98a00"},{"#8a5cd6"},{"#d1496b"},{"#4c9a2a"},{"#6b7280"}};
    return all[group%int(std::size(all))];
}
}
void ArrangeBoard::showComputers(const QVector<Tile> &list,const QStringList &computers) {
    const auto held=current<tiles.size() ? tiles[current].name+QString::number(tiles[current].group) : QString();
    tiles=list;names=computers;several=true;dragging=false;carried=-1;first=-1;current=0;
    for (int i=0;i<tiles.size();++i) if (tiles[i].name+QString::number(tiles[i].group)==held) current=i;
    wereAt=areas();
    setAccessibleName(tr("Screens of all computers"));
    fit();describe();
}
QVector<QRect> ArrangeBoard::areas() const {
    QVector<QRect> all;
    for (const auto &t:tiles) all.append(t.area);
    return all;
}
void ArrangeBoard::setAreas(const QVector<QRect> &all) {
    if (all.size()!=tiles.size()) return;
    for (int i=0;i<all.size();++i) tiles[i].area=all[i];
    fit();emit edited();
}
QRect ArrangeBoard::nameRect(int group) const {
    if (!several || group<0 || group>=names.size()) return {};
    // On the upper left one of its screens.
    int at=-1;
    for (int i=0;i<tiles.size();++i) if (tiles[i].group==group &&
        (at<0 || tiles[i].area.x()+tiles[i].area.y()<tiles[at].area.x()+tiles[at].area.y())) at=i;
    if (at<0) return {};
    const auto r=tileRect(at);
    auto small=font();small.setPixelSize(12);small.setBold(true);
    const QFontMetrics m(small);
    return QRect(r.x()+5,r.y()+5,qMin(m.horizontalAdvance(names[group])+18,qMax(24,r.width()-10)),m.height()+6);
}
// Puts a computer down as a whole beside the others.
void ArrangeBoard::dockComputer(int group) {
    QVector<QRect> some,others;
    for (const auto &t:tiles) (t.group==group?some:others).append(t.area);
    const auto by=Arrange::dock(some,others);
    for (auto &t:tiles) if (t.group==group) t.area.translate(by);
    fit();emit edited();
}
QVector<QPoint> ArrangeBoard::places() const {
    QVector<QRect> areas;
    for (const auto &t:tiles) areas.append(t.area);
    QVector<QPoint> result;
    for (const auto &area:Arrange::around(areas,first)) result.append(area.topLeft());
    return result;
}
// Room for all of them and for moving one to any side.
void ArrangeBoard::fit() {
    QRect all;
    for (const auto &t:tiles) all|=t.area;
    if (all.isEmpty()) return;
    scale=qMin((width()-32.)/(all.width()*1.5),(height()-32.)/(all.height()*1.5));
    // One display fills a good part of the board, but not all of it.
    scale=qMax(scale,.002);
    origin=QPointF(width()/2.-(all.x()+all.width()/2.)*scale,height()/2.-(all.y()+all.height()/2.)*scale);
    update();
}
QRect ArrangeBoard::tileRect(int i) const {
    const auto &a=tiles[i].area;
    // Rounded edges, so that neighbours meet on the same pixel.
    const QPoint from(qRound(origin.x()+a.x()*scale),qRound(origin.y()+a.y()*scale));
    const QPoint to(qRound(origin.x()+(a.x()+a.width())*scale),qRound(origin.y()+(a.y()+a.height())*scale));
    return QRect(from,QSize(to.x()-from.x(),to.y()-from.y())).adjusted(1,1,-1,-1);
}
void ArrangeBoard::select(int i) {
    if (i<0 || i>=tiles.size()) return;
    current=i;
    describe();update();
}
void ArrangeBoard::makeMain(int i) {
    if (i<0 || i>=tiles.size() || several) return;
    first=i;
    describe();update();emit edited();
}
void ArrangeBoard::describe() {
    if (tiles.isEmpty()) return;
    const auto &t=tiles[current];
    setAccessibleDescription(tr("%1%2 is selected. The arrow keys move it to a side of the others.").arg(t.name,current==first?tr(", the main display,"):""));
    emit edited();
}
void ArrangeBoard::settle() {
    QVector<QRect> areas;
    for (const auto &t:tiles) areas.append(t.area);
    areas=Arrange::settle(areas,current);
    for (int i=0;i<tiles.size();++i) tiles[i].area=areas[i];
    fit();emit edited();
}
void ArrangeBoard::paintEvent(QPaintEvent *) {
    const auto &c=ui::colors();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(),c.canvas);
    p.setPen(c.border);p.drawRect(rect().adjusted(0,0,-1,-1));
    // The one that is held lies on top.
    QVector<int> order;
    for (int i=0;i<tiles.size();++i) if (i!=current) order.append(i);
    if (!tiles.isEmpty()) order.append(current);
    for (const int i:std::as_const(order)) {
        const auto r=tileRect(i);
        const bool chosen=i==current;
        p.setBrush(chosen?c.tint:c.surface);
        p.setPen(QPen(chosen?c.accent:c.outline,chosen?2:1));
        p.drawRect(QRectF(r).adjusted(.5,.5,-.5,-.5));
        if (several) p.fillRect(QRect(r.x()+1,r.y()+1,4,r.height()-2),owner(tiles[i].group));
        // The bar at the top says which one is the main display.
        if (i==first || (several && tiles[i].main)) p.fillRect(QRect(r.x()+2,r.y()+2,r.width()-4,qMax(4,r.height()/14)),chosen?c.onTint:c.muted);
        const auto inside=r.adjusted(4,8,-4,-4);
        auto font=this->font();
        font.setPixelSize(qBound(11,r.height()/3,34));font.setBold(true);
        const int big=QFontMetrics(font).height();
        auto small=this->font();small.setPixelSize(12);
        const QFontMetrics lines(small);
        QStringList text;
        if (lines.horizontalAdvance(tiles[i].name)<=inside.width()) text<<tiles[i].name;
        if (lines.horizontalAdvance(tiles[i].detail)<=inside.width()) text<<tiles[i].detail;
        while (!text.isEmpty() && big+text.size()*lines.height()>inside.height()) text.removeLast();
        int y=inside.y()+qMax(0,(inside.height()-big-int(text.size())*lines.height())/2);
        p.setFont(font);p.setPen(chosen?c.onTint:c.text);
        p.drawText(QRect(inside.x(),y,inside.width(),big),Qt::AlignCenter,tiles[i].number);
        y+=big;
        p.setFont(small);p.setPen(chosen?c.onTint:c.muted);
        for (const auto &line:std::as_const(text)) {
            p.drawText(QRect(inside.x(),y,inside.width(),lines.height()),Qt::AlignCenter,line);
            y+=lines.height();
        }
    }
    if (several) for (int g=0;g<names.size();++g) {
        const auto r=nameRect(g);
        if (r.isEmpty()) continue;
        auto small=font();small.setPixelSize(12);small.setBold(true);
        p.setFont(small);p.fillRect(r,owner(g));p.setPen(Qt::white);
        p.drawText(r.adjusted(7,0,-5,0),Qt::AlignVCenter|Qt::AlignLeft,QFontMetrics(small).elidedText(names[g],Qt::ElideRight,r.width()-12));
    }
    if (hasFocus() && !tiles.isEmpty()) {
        p.setBrush(Qt::NoBrush);p.setPen(QPen(c.accent,1,Qt::DashLine));
        p.drawRect(QRectF(tileRect(current)).adjusted(-3.5,-3.5,3.5,3.5));
    }
}
void ArrangeBoard::mousePressEvent(QMouseEvent *e) {
    if (e->button()!=Qt::LeftButton) return;
    for (int g=0;several && names.size()>1 && g<names.size();++g) if (nameRect(g).contains(e->position().toPoint())) {
        for (int i=0;i<tiles.size();++i) if (tiles[i].group==g) {select(i);break;}
        dragging=true;carried=g;
        grip=(e->position()-origin)/scale-QPointF(tiles[current].area.topLeft());
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    for (int i=0;i<tiles.size();++i) if (tileRect(i).contains(e->position().toPoint())) {
        select(i);
        dragging=true;
        grip=(e->position()-origin)/scale-QPointF(tiles[i].area.topLeft());
        setCursor(Qt::ClosedHandCursor);
        return;
    }
}
void ArrangeBoard::mouseMoveEvent(QMouseEvent *e) {
    if (!dragging) {
        bool over=false;
        for (int i=0;i<tiles.size();++i) over|=tileRect(i).contains(e->position().toPoint());
        setCursor(over?Qt::OpenHandCursor:Qt::ArrowCursor);
        return;
    }
    // Not further than the board, so that it cannot get lost.
    const QPointF inside(qBound(0.,e->position().x(),double(width())),qBound(0.,e->position().y(),double(height())));
    const auto to=((inside-origin)/scale-grip).toPoint();
    if (carried<0) tiles[current].area.moveTopLeft(to);
    else {
        const auto by=to-tiles[current].area.topLeft();
        for (auto &t:tiles) if (t.group==carried) t.area.translate(by);
    }
    update();
}
void ArrangeBoard::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button()!=Qt::LeftButton || !dragging) return;
    dragging=false;setCursor(Qt::OpenHandCursor);
    if (const int whole=std::exchange(carried,-1);whole>=0) dockComputer(whole);
    else settle();
}
void ArrangeBoard::keyPressEvent(QKeyEvent *e) {
    const int key=e->key();
    if (tiles.size()<2 || dragging || (key!=Qt::Key_Left && key!=Qt::Key_Right && key!=Qt::Key_Up && key!=Qt::Key_Down))
        return QWidget::keyPressEvent(e);
    if (several && names.size()>1 && e->modifiers()&Qt::ShiftModifier) {
        // With Shift the whole computer goes to that side of the others.
        const int group=tiles[current].group;
        QRect mine,others;
        for (const auto &t:tiles) (t.group==group?mine:others)|=t.area;
        const QPoint by(key==Qt::Key_Left?others.x()-mine.x()-mine.width():key==Qt::Key_Right?others.x()+others.width()-mine.x():0,
                        key==Qt::Key_Up?others.y()-mine.y()-mine.height():key==Qt::Key_Down?others.y()+others.height()-mine.y():0);
        for (auto &t:tiles) if (t.group==group) t.area.translate(by);
        return dockComputer(group);
    }
    QRect rest;
    for (int i=0;i<tiles.size();++i) if (i!=current) rest|=tiles[i].area;
    auto &area=tiles[current].area;
    if (key==Qt::Key_Left || key==Qt::Key_Right) {
        area.moveLeft(key==Qt::Key_Left ? rest.x()-area.width() : rest.x()+rest.width());
        // From above or below it comes level with them.
        area.moveTop(qBound(rest.y()-area.height()/2,area.y(),rest.y()+rest.height()-area.height()/2));
        if (area.y()<rest.y() || area.y()+area.height()>rest.y()+rest.height()) area.moveTop(rest.y());
    } else {
        area.moveTop(key==Qt::Key_Up ? rest.y()-area.height() : rest.y()+rest.height());
        if (area.x()<rest.x() || area.x()+area.width()>rest.x()+rest.width()) area.moveLeft(rest.x());
    }
    settle();
}
// Tab goes through the displays before it leaves the board.
bool ArrangeBoard::focusNextPrevChild(bool next) {
    const int to=current+(next?1:-1);
    if (to<0 || to>=tiles.size()) return QWidget::focusNextPrevChild(next);
    select(to);
    return true;
}

ArrangeDialog::ArrangeDialog(QWidget *parent):QDialog(parent) {
    setObjectName("arrangeDialog");
    setWindowTitle(tr("Arrange displays"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto *v=new QVBoxLayout(this);
    v->setContentsMargins(20,18,20,18);v->setSpacing(12);
    auto *about=new QLabel(tr("Drag the displays of the other computer to where you want them. Windows and the mouse there "
                           "move from one to the next where they touch."));
    about->setObjectName("note");about->setWordWrap(true);
    v->addWidget(about);
    board=new ArrangeBoard;
    v->addWidget(board,1);
    note=new QLabel;note->setObjectName("arrangeNote");note->setWordWrap(true);
    v->addWidget(note);
    auto *row=new QHBoxLayout;row->setSpacing(8);
    main=new QPushButton(tr("Use as main display"));main->setObjectName("mainDisplay");
    main->setToolTip(tr("The main display has the menu bar or the taskbar, and new windows usually open there."));
    auto *cancel=new QPushButton(tr("Cancel"));cancel->setObjectName("cancelArrange");
    save=new QPushButton(tr("Apply"));save->setObjectName("primary");save->setDefault(true);
    row->addWidget(main);row->addStretch();row->addWidget(cancel);row->addWidget(save);
    v->addLayout(row);
    // The connection may be too slow for an answer, or end.
    patience=new QTimer(this);
    patience->setSingleShot(true);patience->setInterval(12000);
    connect(patience,&QTimer::timeout,this,[this]{answered(HostWire::Failed);});
    connect(board,&ArrangeBoard::edited,this,&ArrangeDialog::refresh);
    connect(main,&QPushButton::clicked,this,[this]{board->makeMain(board->selected());});
    connect(cancel,&QPushButton::clicked,this,&QDialog::reject);
    connect(save,&QPushButton::clicked,this,[this]{
        if (waiting || !board->changed()) return;
        waiting=true;refresh();
        note->setText(tr("Moving the displays there…"));
        patience->start();
        emit apply(serial,board->places());
    });
    resize(620,470);
}
void ArrangeDialog::setLayout(int number,const QVector<ArrangeBoard::Tile> &tiles) {
    // The host tells the new places just before it says that they are applied.
    if (filled && !waiting && board->changed()) note->setText(tr("The displays there changed. This is how they are now."));
    serial=number;filled=true;
    board->show(tiles);
    refresh();
}
void ArrangeDialog::answered(int answer) {
    if (!waiting) return;
    waiting=false;patience->stop();
    if (answer==HostWire::Done) return accept();
    note->setText(HostWire::layoutText(quint8(answer)));
    refresh();
}
void ArrangeDialog::refresh() {
    board->setEnabled(!waiting);
    main->setEnabled(!waiting && board->selected()!=board->main());
    save->setEnabled(!waiting && board->changed());
}
}
