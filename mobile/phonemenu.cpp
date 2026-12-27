#include "phonemenu.h"
#include "language.h"
#include "brand.h"
#include <QActionEvent>
#include <QActionGroup>
#include <QApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPropertyAnimation>
#include <QScrollArea>
#include <QSettings>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

namespace flux {
namespace {
// "Frame rate  ·  30 fps" is a title and its value here.
std::pair<QString,QString> halves(QString text) {
    text.replace("&&","\x01").remove('&').replace('\x01','&');
    text=text.section('\t',0,0).trimmed(); // The rest is a shortcut, which a phone has no keys for.
    const auto dot=QString::fromUtf8("·");
    if (const auto gap=text.indexOf("    ");gap>0 && !text.contains(dot)) return {text.left(gap).trimmed(),text.mid(gap).trimmed()};
    if (text.count(dot)==1) return {text.section(dot,0,0).trimmed(),text.section(dot,1).trimmed()};
    return {text,{}};
}
QScrollArea *scrolling(QWidget *inside) {
    auto *s=phonePage(inside,QWIDGETSIZE_MAX);s->setObjectName("menuScroll");s->widget()->setObjectName("menuRows");
    s->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff); // The rows that are cut off show that there are more.
    return s;
}
class Shade final : public QWidget {
public:
    using QWidget::QWidget;
    void paintEvent(QPaintEvent *) override {QPainter(this).fillRect(rect(),QColor(0,0,0,120));}
};
}
class SessionMenu::Handle final : public QAbstractButton {
public:
    explicit Handle(QWidget *parent) : QAbstractButton(parent) {
        setObjectName("sessionHandle");setAccessibleName(tr("Session controls"));
        setAccessibleDescription(tr("Open session controls or drag to either side of the display"));
        setFocusPolicy(Qt::NoFocus);setAttribute(Qt::WA_NoMousePropagation);setCheckable(true);setFixedSize(48,48);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const QRectF tile=QRectF(rect()).adjusted(3.5,3.5,-3.5,-3.5);
        p.setPen(QPen(QColor(255,255,255,isDown()?70:38),1));p.setBrush(QColor(20,25,32,isDown()?250:215));p.drawRect(tile);
        p.translate(14.5,14.5);p.scale(19/96.,19/96.);ui::drawMark(p,Qt::white,ui::brandBlue);
    }
};
class SessionMenu::Tile final : public QPushButton {
public:
    Drawing draw;
    explicit Tile(const QString &text,Drawing draw) : QPushButton(text),draw(std::move(draw)) {
        setFocusPolicy(Qt::NoFocus);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);setFixedHeight(70);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::nightColors();
        p.setPen(Qt::NoPen);p.setBrush(isDown() || isChecked()?c.outline:c.rollover);p.drawRect(rect());
        const QRect place((width()-24)/2,13,24,24);
        p.setOpacity(isEnabled()?1:.4);
        p.drawPixmap(place.topLeft(),draw(c));
        const auto f=phoneFont(13,QFont::Medium);
        p.setFont(f);p.setPen(c.ink);
        p.drawText(QRect(4,42,width()-8,18),Qt::AlignCenter,QFontMetrics(f).elidedText(halves(text()).first.section(tr(" audio"),0,0),Qt::ElideRight,width()-8));
    }
};
// A row whose words the viewer changes as it does on a desktop.
class SessionMenu::Line final : public Row {
public:
    Line(const QString &text,ui::Icon icon) : Row(text) {setSymbol(icon);}
protected:
    QString titleText() const override {return halves(text()).first;}
    QString valueText() const override {return halves(text()).second;}
    QString noteText() const override {return isEnabled()?QString():toolTip();} // Why it cannot be used.
    void changeEvent(QEvent *event) override {
        Row::changeEvent(event);
        if (event->type()==QEvent::EnabledChange || event->type()==QEvent::ToolTipChange) updateGeometry();
    }
};

SessionMenu::SessionMenu(QWidget *viewer,QWidget *)
    : QFrame(viewer),handle(new Handle(viewer)),shade(new Shade(viewer)),pages(new QStackedWidget(this)),rows(new Group),motion(new QPropertyAnimation(this,"pos",this)) {
    setObjectName("sessionMenu");setAccessibleName(tr("Session controls"));setProperty("night",true);
    setAttribute(Qt::WA_NoMousePropagation);hide();shade->hide();
    motion->setDuration(210);motion->setEasingCurve(QEasingCurve::OutCubic);
    auto *outer=new QVBoxLayout(this);outer->setContentsMargins(0,8,0,0);outer->setSpacing(0);
    grabber=new QFrame;grabber->setObjectName("grabber");grabber->setFixedSize(36,4);outer->addWidget(grabber,0,Qt::AlignHCenter);
    outer->addWidget(pages,1);

    main=new QWidget;pages->addWidget(main);
    auto *v=new QVBoxLayout(main);v->setContentsMargins(0,0,0,0);v->setSpacing(0);
    top=new QHBoxLayout;top->setContentsMargins(20,12,16,14);top->setSpacing(12);v->addLayout(top);
    auto *names=new QVBoxLayout;names->setSpacing(2);top->addLayout(names,1);
    heading=phoneLine("sessionHeading");status=phoneLine("sessionStatus");names->addWidget(heading);names->addWidget(status);
    body=new QWidget;v->addWidget(scrolling(body),1);
    column=new QVBoxLayout(body);column->setContentsMargins(16,0,16,20);column->setSpacing(12);
    tiles=new QGridLayout;tiles->setSpacing(8);column->addLayout(tiles);
    column->addWidget(rows);column->addWidget(phoneMaker());column->addStretch(1);

    auto *below=new QWidget;pages->addWidget(below);
    v=new QVBoxLayout(below);v->setContentsMargins(0,0,0,0);v->setSpacing(0);
    QPushButton *arrow=nullptr;
    auto *head=phoneHeader({},arrow);static_cast<QHBoxLayout *>(head->layout())->setContentsMargins(8,8,16,8);v->addWidget(head);
    title=head->findChild<QLabel *>("pageTitle");title->setObjectName("sessionHeading");arrow->setObjectName("menuBack");
    connect(arrow,&QPushButton::clicked,this,&SessionMenu::back);
    auto *list=new QWidget;v->addWidget(scrolling(list),1);
    choices=new QVBoxLayout(list);choices->setContentsMargins(16,0,16,20);choices->setSpacing(0);

    const QSettings prefs;
    dockRight=prefs.value("handleRight",false).toBool();heightFraction=qBound(0.,prefs.value("handleHeight",0.).toDouble(),1.);
    connect(handle,&QAbstractButton::clicked,this,[this]{if (isVisible()) dismiss();else open(false);});
    handle->installEventFilter(this);shade->installEventFilter(this);
}
QPushButton *SessionMenu::addButton(QString name,QString text,ui::Icon icon,std::optional<Shortcuts::Action> keys) {
    QPushButton *b;
    if (name=="disconnect") {
        b=phoneButton(text,Weight::Danger);b->setProperty("compact",true);b->setMinimumHeight(0);b->setFixedHeight(40);top->addWidget(b);
    } else if (name=="displays" || name=="mute") {
        b=addTile(name,text,[this,icon,name](const ui::Colors &c){
            const bool off=name=="mute" && findChild<QPushButton *>(name)->text()==tr("Unmute audio");
            return ui::symbol(off?ui::Icon::Muted:icon,24,c.ink);
        });
    } else {b=new Line(text,icon);rows->add(b);}
    b->setObjectName(name);if (keys) b->setAccessibleDescription(Shortcuts::text(*keys));b->setFocusPolicy(Qt::NoFocus);
    if (name!="displays") connect(b,&QPushButton::clicked,this,[this,b]{if (!b->property("menu").toBool()) dismiss();});
    return b;
}
QPushButton *SessionMenu::addTile(const QString &name,const QString &text,const Drawing &draw) {
    auto *b=new Tile(text,draw);b->setObjectName(name);
    const int at=tiles->count();
    tiles->addWidget(b,at/4,at%4);tiles->setColumnStretch(at%4,1);
    return b;
}
void SessionMenu::addPanel(QWidget *panel) {column->insertWidget(1,panel);}
QMenu *SessionMenu::addMenu(QString name,QString text,ui::Icon icon,std::function<void(QMenu *)> prepare) {
    auto *b=addButton(name,text,icon);b->setProperty("menu",true);b->setAccessibleDescription(tr("Opens a submenu"));
    if (auto *row=qobject_cast<Row *>(b)) row->setOpens(true);
    auto *menu=new QMenu(text,b);menu->setObjectName(name+"Menu");
    connect(menu->menuAction(),&QAction::changed,b,[b,menu]{b->setText(menu->title());});
    connect(b,&QPushButton::clicked,this,[this,menu,prepare=std::move(prepare)]{
        if (prepare) prepare(menu);
        enter(menu);
    });
    return menu;
}
void SessionMenu::enter(QMenu *menu) {
    emit menu->aboutToShow(); // Some are filled only then.
    menu->installEventFilter(this);path.append(menu);fill(menu);
    connect(menu,&QObject::destroyed,this,&SessionMenu::settlePath,Qt::UniqueConnection);
    pages->setCurrentIndex(1);slideIn(pages->currentWidget(),28);
}
// What the desktop shows as a popup, as rows. The actions stay the same, so
// everything that listens to them works as it does there.
void SessionMenu::fill(QMenu *menu) {
    while (auto *item=choices->takeAt(0)) {
        if (auto *w=item->widget()) {w->hide();w->deleteLater();}
        delete item;
    }
    title->setText(halves(menu->title()).first);
    Group *group=nullptr;
    const auto all=menu->actions();
    for (qsizetype i=0;i<all.size();++i) {
        auto *a=all[i];
        if (!a->isVisible()) continue;
        // What the choices below it are about, and nothing to touch.
        if (!group && !a->isEnabled() && !a->isCheckable() && !a->menu() && i+1<all.size() && all[i+1]->isCheckable()) {
            if (choices->count()) choices->addSpacing(18);
            choices->addWidget(phoneText("nightField",a->text()));choices->addSpacing(8);
            continue;
        }
        if (a->isSeparator()) {
            group=nullptr;
            if (!a->text().isEmpty()) {choices->addSpacing(16);choices->addWidget(phoneText("nightField",a->text()));choices->addSpacing(8);}
            continue;
        }
        if (!group) {
            if (choices->count() && qobject_cast<Group *>(choices->itemAt(choices->count()-1)->widget())) choices->addSpacing(12);
            group=new Group;choices->addWidget(group);
        }
        const auto [name,value]=halves(a->text());
        // Nothing hovers here, so what a hint says goes below the name.
        const auto hint=a->menu()?a->menu()->toolTip():a->toolTip();
        const auto note=hint.size()>a->text().size()?hint:QString();
        const QPointer<QAction> action(a);
        if (a->isCheckable() && !(a->actionGroup() && a->actionGroup()->isExclusive())) {
            auto *t=new Toggle(name,note);t->setObjectName(a->objectName());t->setChecked(a->isChecked());t->setEnabled(a->isEnabled());group->add(t);
            // Some only ask the other computer, or this phone for a permission.
            // What came of it shows when the menu opens again.
            connect(t,&QCheckBox::clicked,this,[this,action]{
                if (action && action->property("asks").toBool()) dismiss();
                if (action) action->trigger();
            });
            connect(a,&QAction::changed,t,[t,a]{t->setChecked(a->isChecked());t->setEnabled(a->isEnabled());});
            continue;
        }
        auto *row=new Row(name,note);row->setObjectName(a->menu()?a->menu()->objectName():a->objectName());row->setValue(value);row->setEnabled(a->isEnabled());group->add(row);
        if (auto *more=a->menu()) {
            row->setOpens(true);
            connect(row,&QPushButton::clicked,this,[this,next=QPointer<QMenu>(more)]{if (next) enter(next);});
            continue;
        }
        row->setMark(a->isCheckable() && a->isChecked());
        connect(row,&QPushButton::clicked,this,[this,action]{dismiss();if (action) action->trigger();});
        connect(a,&QAction::changed,row,[row,a]{row->setMark(a->isCheckable() && a->isChecked());row->setEnabled(a->isEnabled());});
    }
    choices->addStretch(1);
}
void SessionMenu::settlePath() {
    // Not at once, as whoever removed it is still at work.
    QTimer::singleShot(0,this,[this]{
        if (path.isEmpty() || path.last()) return;
        while (!path.isEmpty() && !path.last()) path.removeLast();
        if (path.isEmpty()) pages->setCurrentIndex(0);else fill(path.last());
    });
}
bool SessionMenu::back() {
    if (!isVisible()) return false;
    if (path.isEmpty()) {dismiss();return true;}
    path.removeLast();
    while (!path.isEmpty() && !path.last()) path.removeLast();
    if (path.isEmpty()) pages->setCurrentIndex(0);else fill(path.last());
    slideIn(pages->currentWidget(),-28);
    return true;
}
void SessionMenu::setStatus(const QString &name,const QString &detail) {heading->setText(name);status->setText(detail);}
bool SessionMenu::upright() const {return parentWidget()->height()>parentWidget()->width();}
void SessionMenu::place() {
    const auto room=parentWidget()->size();
    handle->move(dockRight?room.width()-6-handle->width():6,6+qRound((room.height()-12-handle->height())*heightFraction));
    shade->setGeometry(QRect({},room));
    motion->stop();
    grabber->setVisible(upright());
    if (upright()) {
        const int wide=qMin(room.width(),520);
        const int tall=qMin(room.height()-48,12+top->sizeHint().height()+column->heightForWidth(wide));
        setGeometry((room.width()-wide)/2,room.height()-tall,wide,tall);
    } else {
        const int wide=qMin(400,room.width()-64);
        setGeometry(dockRight?room.width()-wide:0,0,wide,room.height());
    }
    if (isVisible()) {shade->raise();raise();} else handle->raise();
}
void SessionMenu::open(bool) {
    if (isVisible() || !parentWidget()->isVisible() || parentWidget()->isMinimized()) return;
    emit opened();
    pages->setCurrentIndex(0);handle->setChecked(true);
    shade->show();show();place();
    // Its own size is known only now.
    const auto there=pos();
    const auto from=upright()?QPoint(there.x(),parentWidget()->height()):QPoint(dockRight?parentWidget()->width():-width(),0);
    motion->setStartValue(from);motion->setEndValue(there);move(from);motion->start();
    emit toggled();
}
void SessionMenu::dismiss() {
    if (!isVisible()) return;
    motion->stop();path.clear();pull=-1;
    hide();shade->hide();pages->setCurrentIndex(0);handle->setChecked(false);
    emit toggled();
}
bool SessionMenu::handleKey(QKeyEvent *event,bool down) {
    const int k=event->key();
    if (Shortcuts::match(event)==Shortcuts::Menu) {
        if (down && !event->isAutoRepeat()) {if (isVisible()) dismiss();else open(true);}
        return true;
    }
    if (!isVisible()) return false;
    if (down && k==Qt::Key_Escape) back();
    return true;
}
void SessionMenu::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);p.setBrush(ui::nightColors().field);
    p.drawRect(upright()?rect().adjusted(0,0,0,40):dockRight?rect().adjusted(0,0,40,0):rect().adjusted(-40,0,0,0));
}
// Pulled down far enough, the panel closes.
void SessionMenu::mousePressEvent(QMouseEvent *event) {
    if (upright()) {motion->stop();pull=int(event->globalPosition().y());}
}
void SessionMenu::mouseMoveEvent(QMouseEvent *event) {
    if (pull>=0) move(x(),parentWidget()->height()-height()+qMax(0,int(event->globalPosition().y())-pull));
}
void SessionMenu::mouseReleaseEvent(QMouseEvent *event) {
    if (pull<0) return;
    const int by=int(event->globalPosition().y())-std::exchange(pull,-1);
    if (by>80) dismiss();else place();
}
bool SessionMenu::eventFilter(QObject *target,QEvent *event) {
    const auto type=event->type();
    if (target==shade) {
        // A touch on the picture only closes the menu.
        if (type==QEvent::MouseButtonPress) dismiss();
        return type==QEvent::MouseButtonPress || type==QEvent::MouseButtonRelease || type==QEvent::MouseButtonDblClick;
    }
    if (type==QEvent::ActionAdded || type==QEvent::ActionRemoved) {
        // Displays, for example, come and go while their list is open.
        if (!stale && !path.isEmpty() && path.last()==target) {
            stale=true;
            QTimer::singleShot(0,this,[this]{stale=false;if (!path.isEmpty() && path.last()) fill(path.last());});
        }
        return false;
    }
    if (target!=handle || (type!=QEvent::MouseButtonPress && type!=QEvent::MouseMove && type!=QEvent::MouseButtonRelease)) return false;
    auto *mouse=static_cast<QMouseEvent *>(event);
    const QPoint global=mouse->globalPosition().toPoint();
    if (type==QEvent::MouseButtonPress && mouse->button()==Qt::LeftButton) {
        dragOrigin=global;dragOffset=mouse->position().toPoint();dragging=false;
    } else if (type==QEvent::MouseMove && (mouse->buttons()&Qt::LeftButton)) {
        if (!dragging && (global-dragOrigin).manhattanLength()<QApplication::startDragDistance()) return false;
        if (!dragging) {dismiss();dragging=true;}
        const auto point=parentWidget()->mapFromGlobal(global);
        dockRight=point.x()>parentWidget()->width()/2;
        heightFraction=qBound(0.,double(point.y()-dragOffset.y()-6)/qMax(1,parentWidget()->height()-handle->height()-12),1.);
        place();return true;
    } else if (type==QEvent::MouseButtonRelease && mouse->button()==Qt::LeftButton && dragging) {
        dragging=false;handle->setDown(false);
        QSettings prefs;prefs.setValue("handleRight",dockRight);prefs.setValue("handleHeight",heightFraction);
        return true;
    }
    return false;
}
}
