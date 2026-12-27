#include "sheet.h"
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollArea>
#include <QTimer>
#include <QVariantAnimation>

namespace flux {
Sheet::Sheet(QWidget *over,const QString &title,const QString &note) : QWidget(over),panel(new QFrame(this)),motion(new QVariantAnimation(this)) {
    setObjectName("sheet");setAttribute(Qt::WA_OpaquePaintEvent);setAccessibleName(title);hide();
    panel->setObjectName("sheetPanel");panel->setProperty("raised",true);
    column=new QVBoxLayout(panel);column->setContentsMargins(4,10,4,16);column->setSpacing(0);
    auto *grab=new QFrame;grab->setObjectName("grabber");grab->setFixedSize(36,4);column->addWidget(grab,0,Qt::AlignHCenter);
    head=new QVBoxLayout;head->setContentsMargins(16,14,16,8);head->setSpacing(4);column->addLayout(head);
    head->addWidget(phoneText("sheetTitle",title));
    if (!note.isEmpty()) {about=phoneText("body",note);head->addWidget(about);}
    auto *inside=new QWidget;rows=new QVBoxLayout(inside);rows->setContentsMargins(0,0,0,0);rows->setSpacing(0);
    area=phonePage(inside,QWIDGETSIZE_MAX);area->setObjectName("sheetScroll");area->widget()->setObjectName("sheetRows");
    area->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded); // A thin line says that there is more.
    area->setFocusPolicy(Qt::NoFocus);column->addWidget(area);
    motion->setDuration(220);motion->setEasingCurve(QEasingCurve::OutCubic);
    connect(motion,&QVariantAnimation::valueChanged,this,[this](const QVariant &at){away=at.toDouble();fit();update();});
    connect(motion,&QVariantAnimation::finished,this,[this]{if (leaving) {hide();deleteLater();}});
    over->installEventFilter(this);
}
Row *Sheet::add(ui::Icon icon,const QString &text,const QString &name) {
    auto *row=new Row(text);row->setObjectName(name);row->setSymbol(icon);rows->addWidget(row);
    // First in line, so that the sheet is on its way before anything else opens.
    connect(row,&QPushButton::clicked,this,&Sheet::close);
    return row;
}
void Sheet::add(QWidget *part) {rows->addWidget(part);}
void Sheet::open() {
    setGeometry(parentWidget()->rect());fit();look();
    slide(0);
}
void Sheet::close() {
    if (leaving) return;
    leaving=true;hush(false);emit closed();
    slide(1);
}
void Sheet::hush(bool on) {
    if (on) {
        for (auto *w:parentWidget()->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
            if (w!=this && !w->isWindow() && w->isEnabled() && !qobject_cast<Sheet *>(w)) {w->setEnabled(false);quiet.append(w);}
    } else for (const auto &w:std::exchange(quiet,{})) if (w) w->setEnabled(true);
}
void Sheet::look() {
    hide();hush(false);
    // The one that led here is on its way out, and no part of the page.
    for (auto *s:parentWidget()->findChildren<Sheet *>(Qt::FindDirectChildrenOnly)) if (s!=this && s->leaving) s->hide();
    behind=parentWidget()->grab();
    hush(true);show();raise();
}
void Sheet::slide(double to) {
    motion->stop();motion->setStartValue(away);motion->setEndValue(to);motion->start();
}
void Sheet::fit() {
    const int wide=qMin(width(),520),inside=wide-8;
    // Above the keyboard of a phone held sideways there is only room for what is asked.
    if (about) about->setVisible(height()>=300);
    const auto edge=column->contentsMargins();
    const int above=edge.top()+edge.bottom()+4+head->heightForWidth(inside);
    auto *content=area->widget();
    const int all=!rows->count()?0:content->hasHeightForWidth()?content->heightForWidth(inside):content->sizeHint().height();
    area->setFixedHeight(qBound(0,all,qMax(0,height()-24-above)));
    const int tall=above+area->height();
    panel->setGeometry((width()-wide)/2,height()-qRound(tall*(1-away)),wide,tall);
}
Sheet *Sheet::shown(const QWidget *window) {
    const auto all=window->findChildren<Sheet *>();
    for (auto it=all.crbegin();it!=all.crend();++it) if (!(*it)->leaving && (*it)->isVisible()) return *it;
    return nullptr;
}
bool Sheet::eventFilter(QObject *object,QEvent *event) {
    if (object==parentWidget() && event->type()==QEvent::Resize && isVisible()) {
        setGeometry(parentWidget()->rect());fit();
        // What is behind it has its new places only after this event.
        QTimer::singleShot(0,this,[this]{if (!leaving) look();});
    }
    return QWidget::eventFilter(object,event);
}
void Sheet::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.drawPixmap(0,0,behind);
    auto shade=ui::darkMode()?QColor(Qt::black):QColor(4,8,14);shade.setAlpha(qRound(130*(1-away)));
    p.fillRect(rect(),shade);
}
void Sheet::mousePressEvent(QMouseEvent *event) {
    if (!panel->geometry().contains(event->position().toPoint())) return close();
    grip=int(event->position().y());gripped=away;
}
void Sheet::mouseMoveEvent(QMouseEvent *event) {
    if (grip<0 || leaving) return;
    motion->stop();
    away=qBound(0.,gripped+(event->position().y()-grip)/panel->height(),1.);fit();update();
}
void Sheet::mouseReleaseEvent(QMouseEvent *event) {
    if (grip<0 || leaving) return;
    const bool enough=event->position().y()-grip>qMin(90,panel->height()/3);
    grip=-1;
    if (enough) close();else slide(0);
}
void askFirst(QWidget *over,const QString &name,const QString &title,const QString &text,const QString &yes,const QString &no,std::function<void(bool)> done,const QString &also) {
    auto *sheet=new Sheet(over,title,text);
    Toggle *more=nullptr;
    if (!also.isEmpty()) {more=new Toggle(also);more->setObjectName(name+"Also");sheet->add(more);}
    auto *part=new QWidget;auto *v=new QVBoxLayout(part);v->setContentsMargins(16,10,16,4);v->setSpacing(10);
    auto *go=phoneButton(yes,Weight::Danger,name+"Yes"),*stay=phoneButton(no,Weight::Soft,name+"No");
    v->addWidget(go);v->addWidget(stay);sheet->add(part);
    QObject::connect(stay,&QPushButton::clicked,sheet,&Sheet::close);
    QObject::connect(go,&QPushButton::clicked,sheet,[sheet,more,done=std::move(done)]{sheet->close();done(more && more->isChecked());});
    sheet->open();
}
namespace {
// On a phone held sideways it hides everything else, also what is asked. There it waits for a finger.
void openKeyboard(const QWidget *field) {if (field->screen()->size().height()>=480) QGuiApplication::inputMethod()->show();}
class Opener final : public QObject {
public:
    explicit Opener(QWidget *field) : QObject(field) {field->installEventFilter(this);}
    bool eventFilter(QObject *field,QEvent *event) override {
        if (event->type()!=QEvent::FocusIn) return false;
        // Qt knows the field as the one that is written in only after this event.
        QTimer::singleShot(0,field,[field]{openKeyboard(static_cast<QWidget *>(field));});
        field->removeEventFilter(this);deleteLater();
        return false;
    }
};
}
void writeIn(QWidget *field) {
    if (field->hasFocus()) return openKeyboard(field);
    // In a window that just opened, the cursor arrives a moment later.
    new Opener(field);field->setFocus();
}
void askText(QWidget *over,const TextQuestion &question,std::function<void(const QString &)> done) {
    auto *sheet=new Sheet(over,question.title,question.note);
    auto *part=new QWidget;auto *v=new QVBoxLayout(part);v->setContentsMargins(16,8,16,0);v->setSpacing(12);
    auto *text=new QLineEdit(question.text);text->setObjectName("askedText");text->setMinimumHeight(50);text->setMaxLength(question.longest);
    text->setAccessibleName(question.title);text->setPlaceholderText(question.hint);text->setInputMethodHints(Qt::ImhNoPredictiveText);
    auto *go=phoneButton(question.button,Weight::Primary,"askedYes");
    v->addWidget(text);v->addWidget(go);sheet->add(part);
    QObject::connect(text,&QLineEdit::returnPressed,go,&QPushButton::click);
    QObject::connect(go,&QPushButton::clicked,sheet,[sheet,text,empty=question.empty,done=std::move(done)]{
        QGuiApplication::inputMethod()->commit(); // A word that is still being put together counts.
        const auto typed=text->text().trimmed();
        if (typed.isEmpty() && !empty) return text->setFocus();
        sheet->close();done(typed);
    });
    sheet->open();
    writeIn(text);text->selectAll();
}
namespace {
// Above the bar at the bottom, also when the window changes its size, such as after a session.
class Toast final : public QLabel {
public:
    Toast(const QString &text,QWidget *over) : QLabel(text,over) {setTextFormat(Qt::PlainText);over->installEventFilter(this);}
    void place() {
        const auto *over=parentWidget();
        setWordWrap(false);
        int wide=sizeHint().width();
        if (wide>over->width()-32) {wide=over->width()-32;setWordWrap(true);}
        resize(wide,wordWrap()?heightForWidth(wide):sizeHint().height());
        move((over->width()-width())/2,over->height()-height()-84);
    }
protected:
    bool eventFilter(QObject *object,QEvent *event) override {
        if (object==parentWidget() && event->type()==QEvent::Resize) place();
        return QLabel::eventFilter(object,event);
    }
};
}
void toast(QWidget *over,const QString &text) {
    delete over->findChild<QLabel *>("toast",Qt::FindDirectChildrenOnly);
    auto *l=new Toast(text,over);l->setObjectName("toast");l->setAttribute(Qt::WA_TransparentForMouseEvents);l->setAlignment(Qt::AlignCenter);
    l->ensurePolished();l->place();
    l->show();l->raise();
    QTimer::singleShot(2800,l,&QObject::deleteLater);
}
}
