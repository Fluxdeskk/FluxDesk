#include "sessionmenu.h"
#include "language.h"
#include "brand.h"
#include "brandinfo.h"
#include <QApplication>
#include <QAccessible>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QToolTip>
#include <QVBoxLayout>

namespace flux {
namespace {
class Handle final : public QAbstractButton {
public:
    explicit Handle(QWidget *parent) : QAbstractButton(parent) {
        setObjectName("sessionHandle");setAccessibleName(tr("Session controls"));
        setAccessibleDescription(tr("Open session controls or drag to either side of the display"));
        setFocusPolicy(Qt::NoFocus);setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_NoMousePropagation);
        setFixedSize(28,28);move(8,8);
    }
    void paintEvent(QPaintEvent *) override {
        static const auto tile=ui::appTile(96);
        QPainter p(this);p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.setRenderHint(QPainter::Antialiasing);
        p.setOpacity(underMouse() || isDown() || isChecked() || property("news").toBool() ? 1. : .52);
        p.fillRect(rect(),ui::colors().surface);
        p.drawImage(rect().adjusted(2,2,-2,-2),tile);
        if (property("news").toBool()) {p.fillRect(QRect(width()-11,0,11,11),Qt::white);p.fillRect(QRect(width()-9,1,8,8),QColor("#12a150"));}
    }
};
}

class SessionMenu::Row final : public QPushButton {
public:
    QString hint;
    bool news=false;
    std::optional<Shortcuts::Action> keys; // The hint, when it is one of them.
    QMenu *submenu=nullptr;
    std::function<void(QMenu *)> prepare;
    bool selected=false;
    explicit Row(QWidget *parent) : QPushButton(parent) {
        setFocusPolicy(Qt::NoFocus);setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Ignored);
        setMinimumHeight(22);setMaximumHeight(ui::dp(32));
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const bool danger=objectName()=="disconnect";
        const bool active=selected || isDown() || isChecked();
        const auto &theme=ui::colors();
        const auto color=!isEnabled() ? theme.disabled : danger ? theme.red : active ? theme.onTint : theme.ink;
        if (active) p.fillRect(rect(),danger?theme.dangerTint:theme.tint);
        icon().paint(&p,QRect(9,(height()-17)/2,17,17),Qt::AlignCenter,QIcon::Normal,active?QIcon::On:QIcon::Off);
        auto f=font();f.setPixelSize(ui::dp(13));f.setWeight(QFont::Medium);p.setFont(f);p.setPen(color);
        p.drawText(rect().adjusted(36,0,-10,0),Qt::AlignVCenter|Qt::AlignLeft,text());
        f.setWeight(QFont::Normal);f.setPixelSize(ui::dp(11));p.setFont(f);p.setPen(active?color:theme.muted);
        if (submenu) {
            static const auto arrow=ui::glyph(ui::Icon::Arrow);
            arrow.paint(&p,QRect(width()-25,(height()-15)/2,15,15),Qt::AlignCenter,QIcon::Normal,active?QIcon::On:QIcon::Off);
        } else if (isEnabled()) p.drawText(rect().adjusted(0,0,-10,0),Qt::AlignVCenter|Qt::AlignRight,news?tr("New"):hint);
    }
};

void SessionMenu::nameKeys() {
    handle->setToolTip(tr("Session controls (%1)").arg(Shortcuts::text(Shortcuts::Menu)));
    for (auto *row:rows) if (row->keys) {
        row->hint=Shortcuts::text(*row->keys);row->setAccessibleDescription(row->hint);row->update();
    }
}
SessionMenu::SessionMenu(QWidget *viewer,QWidget *surface)
    : QFrame(viewer),canvas(surface),handle(new Handle(viewer)) {
    setObjectName("sessionMenu");setAccessibleName(tr("Session controls"));
    setAttribute(Qt::WA_NoMousePropagation);hide();
    nameKeys();connect(&Shortcuts::here(),&Shortcuts::changed,this,&SessionMenu::nameKeys);
    column=new QVBoxLayout(this);column->setSpacing(0);column->setContentsMargins(5,5,5,5);
    column->setSizeConstraint(QLayout::SetNoConstraint);
    heading=new QLabel(this);heading->setObjectName("sessionHeading");heading->setFixedHeight(24);
    status=new QLabel(this);status->setObjectName("sessionStatus");status->setFixedHeight(24);
    maker=new QLabel(brand::madeBy(),this);maker->setObjectName("maker");maker->setFixedHeight(22);maker->setIndent(9);
    for (auto *l:{heading,status,maker}) {l->setTextFormat(Qt::PlainText);column->addWidget(l);}
    ui::lift(this,ui::Depth::Overlay);
    handle->setCheckable(true);
    reveal.setSingleShot(true);leave.setSingleShot(true);
    connect(&reveal,&QTimer::timeout,this,[this]{
        if (!QApplication::mouseButtons() && !QApplication::activePopupWidget()) {
            open(false);hoverPreview=true;
        }
    });
    connect(&leave,&QTimer::timeout,this,&SessionMenu::dismiss);
    connect(handle,&QAbstractButton::clicked,this,[this]{
        if (isVisible() && !hoverPreview) dismiss();else open(false);
    });
    handle->installEventFilter(this);installEventFilter(this);canvas->installEventFilter(this);
}

QPushButton *SessionMenu::addButton(QString name,QString text,ui::Icon icon,std::optional<Shortcuts::Action> keys) {
    if (name=="disconnect") {
        auto *rule=new QFrame(this);rule->setObjectName("rule");rule->setFixedHeight(1);column->insertWidget(column->indexOf(maker),rule);
    }
    auto *row=new Row(this);row->setObjectName(name);row->setText(text);row->keys=keys;if (keys) row->hint=Shortcuts::text(*keys);
    row->setIcon(name=="disconnect" ? ui::glyph(icon,ui::Tone::Danger,ui::Tone::Danger) : ui::glyph(icon));
    row->setAccessibleDescription(row->hint);
    rows.append(row);column->insertWidget(column->indexOf(maker),row,1);row->installEventFilter(this);
    connect(row,&QPushButton::clicked,this,[this,row]{
        if (row->prepare) row->prepare(row->submenu);
        if (row->submenu) showSubmenu(row->submenu,row);
        else dismiss();
    });
    return row;
}
void SessionMenu::setNews(const QString &name,bool on) {
    for (auto *row:std::as_const(rows)) if (row->objectName()==name) {row->news=on;row->setAccessibleDescription(on?tr("New"):row->hint);row->update();}
    handle->setProperty("news",std::any_of(rows.begin(),rows.end(),[](const Row *r){return r->news;}));
    handle->update();
}
void SessionMenu::addHideButton() {
    auto *button=addButton("hideHandle",tr("Hide button"),ui::Icon::Hide,Shortcuts::Menu);
    connect(button,&QPushButton::clicked,this,[this]{
        handle->hide();
        QToolTip::showText(handle->mapToGlobal(QPoint(0,28)),tr("Restore controls with %1").arg(Shortcuts::text(Shortcuts::Menu)),parentWidget(),{},3000);
    });
}
QMenu *SessionMenu::addMenu(QString name,QString text,ui::Icon icon,std::function<void(QMenu *)> prepare) {
    auto *row=static_cast<Row *>(addButton(name,text,icon));
    row->setAccessibleDescription(tr("Opens a submenu"));
    auto *menu=new QMenu(text,row);menu->setObjectName(name+"Menu");
    row->submenu=menu;row->prepare=std::move(prepare);
    connect(menu,&QMenu::aboutToShow,this,[this,row]{
        if (compact && compact->isVisible() && row->prepare) row->prepare(row->submenu);
    });
    connect(menu->menuAction(),&QAction::changed,row,[row,menu]{row->setText(menu->title());});
    connect(menu,&QMenu::triggered,this,&SessionMenu::dismiss);
    connect(menu,&QMenu::aboutToHide,this,[this]{
        popup=nullptr;
        if (!keyboardMode && (!compact || !compact->isVisible()) &&
            !rect().contains(mapFromGlobal(QCursor::pos()))) leave.start(240);
    });
    return menu;
}
void SessionMenu::showSubmenu(QMenu *menu,QPushButton *button) {
    leave.stop();popup=menu;
    menu->setAttribute(Qt::WA_NoMouseReplay);
    const int x=dockRight ? -menu->sizeHint().width()-5 : button->width()+5;
    menu->popup(button->mapToGlobal(QPoint(x,-5)));
    if (keyboardMode && !menu->actions().isEmpty()) menu->setActiveAction(menu->actions().first());
}
void SessionMenu::setStatus(const QString &title,const QString &detail) {
    heading->setText(heading->fontMetrics().elidedText(title,Qt::ElideMiddle,ui::dp(250)-24));status->setText(status->fontMetrics().elidedText(detail,Qt::ElideRight,ui::dp(250)-24));
}
void SessionMenu::place() {
    if (isVisible() && (parentWidget()->width()<306 || parentWidget()->height()<224)) dismiss();
    const int height=parentWidget()->height();
    const int right=parentWidget()->width()-8;
    handle->move(dockRight ? right-handle->width() : 8,8+qRound((height-16-handle->height())*heightFraction));
    const int n=qMax(1,int(std::count_if(rows.begin(),rows.end(),[](const Row *row){return !row->isHidden();})));
    // Spend margins before shrinking the keyboard and pointer targets.
    const int margin=qBound(0,(height-n*22-3)/2,8);
    const int room=height-2*margin;
    const int padding=qBound(0,(room-n*22-3)/2,5);
    column->setContentsMargins(5,padding,5,padding);
    for (auto *row:rows) row->setMinimumHeight(qBound(18,(room-2*padding-3)/n,22));
    // Everything grows with the text size.
    const int line=ui::dp(24),foot=ui::dp(22),tall=ui::dp(32),wide=qMin(ui::dp(250),parentWidget()->width()-56);
    heading->setFixedHeight(line);status->setFixedHeight(line);maker->setFixedHeight(foot);
    for (auto *row:rows) row->setMaximumHeight(tall);
    status->setVisible(room>=n*ui::dp(28)+line+38);heading->setVisible(room>=n*line+line+14);
    maker->setVisible(room>=n*ui::dp(28)+line+foot+38);
    const int h=qMin(room,n*tall+13+(heading->isHidden()?0:line)+(status->isHidden()?0:line)+(maker->isHidden()?0:foot));
    setGeometry(dockRight ? handle->x()-wide-5 : 41,qMin(handle->y(),room+margin-h),wide,h);
    raise();handle->raise();
}
void SessionMenu::open(bool keyboard) {
    reveal.stop();leave.stop();
    if (!parentWidget()->isVisible() || parentWidget()->isMinimized()) return;
    keyboardMode=keyboard;hoverPreview=false;
    handle->show();handle->setChecked(true);
    // A dense tile can be smaller than the in-window panel. Use the same
    // actions in a native popup so controls remain reachable without resizing.
    if (parentWidget()->width()<306 || parentWidget()->height()<224) {
        emit opened();
        if (!compact) {
            compact=new QMenu(this);compact->setObjectName("compactControls");
            compact->setAttribute(Qt::WA_NoMouseReplay);
            connect(compact,&QMenu::aboutToHide,this,[this]{handle->setChecked(false);emit toggled();});
        }
        compact->clear();
        for (auto *row:rows) {
            if (row->objectName()=="disconnect") compact->addSeparator();
            auto *action=compact->addAction(row->icon(),row->text());
            action->setEnabled(row->isEnabled());
            if (row->submenu) action->setMenu(row->submenu);
            else connect(action,&QAction::triggered,row,&QPushButton::click);
        }
        compact->popup(handle->mapToGlobal(QPoint(handle->width(),0)));
        if (keyboard) compact->setActiveAction(compact->actions().first());
        emit toggled();
        return;
    }
    if (!isVisible()) {emit opened();place();show();emit toggled();}
    select(keyboard?0:-1);
}
void SessionMenu::dismiss() {
    if (compact && compact->isVisible()) compact->close();
    if (popup) popup->close();
    reveal.stop();leave.stop();hide();handle->setChecked(false);select(-1);
    emit toggled();
}
bool SessionMenu::isOpen() const {
    return isVisible() || popup || (compact && compact->isVisible());
}
void SessionMenu::select(int index) {
    if (current==index) return;
    auto change=[this](bool on){
        if (current<0) return;
        auto *row=rows[current];row->selected=on;row->update();
    };
    change(false);current=index;change(true);
    if (keyboardMode && current>=0 && QAccessible::isActive()) {
        QAccessibleEvent focus(rows[current],QAccessible::Focus);
        QAccessible::updateAccessibility(&focus);
    }
}
bool SessionMenu::handleKey(QKeyEvent *event,bool down) {
    const int k=event->key();
    if (Shortcuts::match(event)==Shortcuts::Menu) {
        if (down && !event->isAutoRepeat()) {if (isVisible()) dismiss();else open(true);}
        return true;
    }
    if (!isVisible()) return false;
    if (!down) return true;
    if (k==Qt::Key_Escape) {dismiss();return true;}
    if (k!=Qt::Key_Up && k!=Qt::Key_Down && k!=Qt::Key_Tab && k!=Qt::Key_Backtab &&
        k!=Qt::Key_Return && k!=Qt::Key_Enter && k!=Qt::Key_Space && k!=Qt::Key_Right) return true;
    keyboardMode=true;leave.stop();
    const int n=int(rows.size());
    if (k==Qt::Key_Up || k==Qt::Key_Backtab) select(current<=0 ? n-1 : current-1);
    if (k==Qt::Key_Down || k==Qt::Key_Tab) select((current+1)%n);
    if (current>=0 && !event->isAutoRepeat() &&
        (k==Qt::Key_Return || k==Qt::Key_Enter || k==Qt::Key_Space ||
         (k==Qt::Key_Right && rows[current]->submenu))) rows[current]->click();
    return true;
}
bool SessionMenu::eventFilter(QObject *target,QEvent *event) {
    const auto type=event->type();
    if (target==canvas) {
        if (type==QEvent::MouseButtonRelease) {
            auto button=static_cast<QMouseEvent *>(event)->button();
            if (consumed.testFlag(button)) {consumed.setFlag(button,false);return true;}
        }
        if (!isVisible()) return false;
        // A touch on the picture only closes the menu, like a click.
        if (type==QEvent::TouchBegin) {dismiss();return true;}
        if (type==QEvent::MouseButtonPress || type==QEvent::MouseButtonDblClick) {
            consumed|=static_cast<QMouseEvent *>(event)->button();
            dismiss();return true;
        }
        return type==QEvent::MouseMove || type==QEvent::Wheel || type==QEvent::MouseButtonRelease;
    }
    if (target==handle && (type==QEvent::MouseButtonPress || type==QEvent::MouseMove || type==QEvent::MouseButtonRelease)) {
        auto *mouse=static_cast<QMouseEvent *>(event);
        const QPoint global=mouse->globalPosition().toPoint();
        if (type==QEvent::MouseButtonPress && mouse->button()==Qt::LeftButton) {
            reveal.stop();dragOrigin=global;dragOffset=mouse->position().toPoint();dragging=false;
        } else if (type==QEvent::MouseMove && (mouse->buttons()&Qt::LeftButton)) {
            if (!dragging && (global-dragOrigin).manhattanLength()<QApplication::startDragDistance()) return false;
            if (!dragging) {dismiss();dragging=true;handle->setCursor(Qt::ClosedHandCursor);}
            auto point=parentWidget()->mapFromGlobal(global);
            dockRight=point.x()>parentWidget()->width()/2;
            heightFraction=qBound(0.,double(point.y()-dragOffset.y()-8)/(parentWidget()->height()-handle->height()-16),1.);
            place();return true;
        } else if (type==QEvent::MouseButtonRelease && mouse->button()==Qt::LeftButton && dragging) {
            dragging=false;handle->setDown(false);handle->setCursor(Qt::PointingHandCursor);return true;
        }
    }
    if (type==QEvent::Enter) {
        leave.stop();
        if (target==handle) {
            handle->update();
            if (!isVisible() && !QApplication::mouseButtons()) reveal.start(160);
        } else if (target!=this) {
            keyboardMode=false;select(int(rows.indexOf(static_cast<Row *>(target))));
        }
    } else if (type==QEvent::Leave) {
        if (target==handle) {reveal.stop();handle->update();}
        if ((target==handle || target==this) && !popup && !keyboardMode && isVisible()) leave.start(240);
        if (target!=this && target!=handle && !popup && !keyboardMode) select(-1);
    }
    return false;
}
}
