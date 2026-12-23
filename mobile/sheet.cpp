#include "sheet.h"
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <QVariantAnimation>

namespace flux {
Sheet::Sheet(QWidget *over,const QString &title,const QString &note) : QWidget(over),panel(new QFrame(this)),motion(new QVariantAnimation(this)) {
    setObjectName("sheet");setAttribute(Qt::WA_OpaquePaintEvent);setAccessibleName(title);hide();
    panel->setObjectName("sheetPanel");panel->setProperty("raised",true);
    column=new QVBoxLayout(panel);column->setContentsMargins(4,10,4,16);column->setSpacing(0);
    auto *grab=new QFrame;grab->setObjectName("grabber");grab->setFixedSize(36,4);column->addWidget(grab,0,Qt::AlignHCenter);
    auto *top=new QVBoxLayout;top->setContentsMargins(16,14,16,8);top->setSpacing(4);column->addLayout(top);
    top->addWidget(phoneText("sheetTitle",title));
    if (!note.isEmpty()) top->addWidget(phoneText("body",note));
    motion->setDuration(220);motion->setEasingCurve(QEasingCurve::OutCubic);
    connect(motion,&QVariantAnimation::valueChanged,this,[this](const QVariant &at){away=at.toDouble();fit();update();});
    connect(motion,&QVariantAnimation::finished,this,[this]{if (leaving) {hide();deleteLater();}});
    over->installEventFilter(this);
}
Row *Sheet::add(ui::Icon icon,const QString &text,const QString &name) {
    auto *row=new Row(text);row->setObjectName(name);row->setSymbol(icon);column->addWidget(row);
    // First in line, so that the sheet is on its way before anything else opens.
    connect(row,&QPushButton::clicked,this,&Sheet::close);
    return row;
}
void Sheet::add(QWidget *part) {column->addWidget(part);}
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
    behind=parentWidget()->grab();
    hush(true);show();raise();
}
void Sheet::slide(double to) {
    motion->stop();motion->setStartValue(away);motion->setEndValue(to);motion->start();
}
void Sheet::fit() {
    const int wide=qMin(width(),520);
    const int tall=qMin(height()-24,qMax(panel->sizeHint().height(),panel->hasHeightForWidth()?panel->heightForWidth(wide):0));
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
    p.fillRect(rect(),QColor(4,8,14,qRound(130*(1-away))));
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
void toast(QWidget *over,const QString &text) {
    delete over->findChild<QLabel *>("toast",Qt::FindDirectChildrenOnly);
    auto *l=phoneText("toast",text,over);l->setAttribute(Qt::WA_TransparentForMouseEvents);l->setAlignment(Qt::AlignCenter);
    l->setWordWrap(false);l->ensurePolished();
    int wide=l->sizeHint().width();
    if (wide>over->width()-32) {wide=over->width()-32;l->setWordWrap(true);}
    l->resize(wide,l->wordWrap()?l->heightForWidth(wide):l->sizeHint().height());
    l->move((over->width()-l->width())/2,over->height()-l->height()-84);
    l->show();l->raise();
    QTimer::singleShot(2800,l,&QObject::deleteLater);
}
}
