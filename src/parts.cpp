#include "parts.h"
#include "language.h"
#include "brandinfo.h"
#include <QEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStyle>

namespace flux::parts {
QLabel *label(const QString &text,const QString &id) {
    auto *l=new QLabel(text);l->setObjectName(id);l->setTextFormat(Qt::PlainText);
    if (QStringList{"body","note","warning","error","noticeText","bannerText"}.contains(id)) {
        l->setWordWrap(true);l->setMinimumWidth(0);
        l->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    return l;
}
Symbol::Symbol(Icon id,int size,Tone color):glyph(ui::glyph(id,color,Tone::Accent)),pixels(size) {
    ui::fix(this,size,size);
}
void Symbol::setGlyph(Icon id,Tone color) {glyph=ui::glyph(id,color,Tone::Accent);update();}
void Symbol::paintEvent(QPaintEvent *e) {
    QLabel::paintEvent(e);
    QPainter p(this);
    const int size=ui::dp(pixels);
    glyph.paint(&p,QRect((width()-size)/2,(height()-size)/2,size,size),Qt::AlignCenter,
                isEnabled()?QIcon::Normal:QIcon::Disabled,property("active").toBool()?QIcon::On:QIcon::Off);
}
Symbol *icon(Icon id,int size,Tone color) {return new Symbol(id,size,color);}
Symbol *tile(Icon id,int side,int size) {
    auto *s=new Symbol(id,size,Tone::OnTint);
    s->setObjectName("glyphTile");ui::fix(s,side,side);
    return s;
}
Elided::Elided(const QString &text,const QString &id) {
    setObjectName(id);setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    say(text);
}
void Elided::say(const QString &text) {
    full=text;setAccessibleName(text);cut();
}
void Elided::cut() {
    // What a style sheet leaves free at the sides is no room for words.
    const int beside=text().isEmpty()?width()-contentsRect().width():qBound(0,QLabel::sizeHint().width()-fontMetrics().horizontalAdvance(text()),width());
    const auto shown=fontMetrics().elidedText(full,Qt::ElideRight,qMax(0,width()-beside));
    if (shown!=text()) setText(shown);
    setToolTip(shown==full?QString():ui::plainTip(full));
}
void Elided::resizeEvent(QResizeEvent *event) {QLabel::resizeEvent(event);cut();}
void Elided::changeEvent(QEvent *event) {
    QLabel::changeEvent(event);
    if (event->type()==QEvent::FontChange || event->type()==QEvent::StyleChange) cut();
}
Elided *maker(bool named) {
    return new Elided((named?QString::fromUtf8(brand::name)+"  ·  ":QString())+brand::madeBy(),"maker");
}
QPushButton *button(const QString &text,const QString &id) {
    auto *b=new QPushButton(text);b->setObjectName(id);b->setCursor(Qt::PointingHandCursor);
    b->setAutoDefault(false);return b;
}
void mark(QLabel *step,Icon icon) {
    const auto &c=ui::colors();
    step->setPixmap(ui::symbol(icon,ui::dp(18),step->property("done").toBool()?c.surface:c.onAccent));
}
QPushButton *action(const QString &text,Icon id,const QString &style,Tone color) {
    if (color==Tone::Accent && (style=="soft" || style=="paste")) color=Tone::OnTint; // On a deep fill.
    auto *b=button(text,style);b->setIcon(ui::glyph(id,color));ui::fixIcon(b,17);return b;
}
QPushButton *primary(const QString &text) {
    auto *b=button(text,"primary");b->setLayoutDirection(Qt::RightToLeft);
    b->setIcon(ui::trailing(Icon::Arrow,Tone::OnAccent));
    ui::fix(b,0,46);ui::fixIcon(b,18,25);return b;
}
QFrame *frame(const QString &name) {auto *w=new QFrame;w->setObjectName(name);return w;}
QFrame *line(bool vertical) {
    auto *f=frame("rule");
    if (vertical) f->setFixedWidth(1);else f->setFixedHeight(1);
    return f;
}
QVBoxLayout *column(QWidget *parent,int margin,int gap) {
    auto *c=new QVBoxLayout(parent);c->setContentsMargins(margin,margin,margin,margin);c->setSpacing(gap);return c;
}
QHBoxLayout *horizontal(QWidget *parent,int gap) {
    auto *h=new QHBoxLayout(parent);h->setContentsMargins(0,0,0,0);h->setSpacing(gap);return h;
}
QHBoxLayout *row(QVBoxLayout *parent,int gap) {
    auto *r=horizontal(nullptr,gap);parent->addLayout(r);return r;
}
void repolish(QWidget *w) {
    w->style()->unpolish(w);w->style()->polish(w);w->update();
}
void setFlag(QWidget *w,const char *key,bool value) {
    if (w->property(key).toBool()==value) return;
    w->setProperty(key,value);repolish(w);
}
QSize Wrap::sizeHint() const {
    int width=0,height=0;
    for (auto *item:items) if (!item->isEmpty()) {
        width+=(width?spacing():0)+item->sizeHint().width();height=qMax(height,item->sizeHint().height());
    }
    return {width,height};
}
QSize Wrap::minimumSize() const {
    QSize least;
    for (auto *item:items) if (!item->isEmpty()) least=least.expandedTo(item->minimumSize());
    return least;
}
int Wrap::arrange(const QRect &area,bool place) const {
    int x=area.x(),y=area.y(),line=0;
    for (auto *item:items) if (!item->isEmpty()) {
        const auto size=item->sizeHint().boundedTo({qMax(item->minimumSize().width(),area.width()),QLAYOUTSIZE_MAX});
        if (line && x+size.width()>area.x()+area.width()) {x=area.x();y+=line+spacing();line=0;}
        if (place) item->setGeometry(QStyle::visualRect(parentWidget()?parentWidget()->layoutDirection():Qt::LeftToRight,area,{QPoint(x,y),size}));
        x+=size.width()+spacing();line=qMax(line,size.height());
    }
    return y+line-area.y();
}
bool fold(QBoxLayout *columns,int room) {
    columns->setDirection(QBoxLayout::LeftToRight);columns->invalidate();
    const bool below=columns->minimumSize().width()>room;
    if (below) columns->setDirection(QBoxLayout::TopToBottom);
    return below;
}
void leading(QVBoxLayout *root,const QString &title,const QString &hint,QWidget *option) {
    auto *r=row(root);r->addWidget(label(title,"title"),1);
    if (option) r->addWidget(option);
    root->addSpacing(4);root->addWidget(label(hint,"body"));root->addSpacing(15);
}
QVBoxLayout *setting(QVBoxLayout *parent,const QString &title,QWidget *field) {
    auto *block=column(nullptr,0,5);
    auto *l=label(title,"field");l->setBuddy(field);
    field->setAccessibleName(title);block->addWidget(l);block->addWidget(field);
    parent->addLayout(block);return block;
}
Option::Option(const QString &title,const QString &hint,QWidget *control):control(control) {
    box=horizontal(this,18);
    auto *words=column(nullptr,0,2);box->addLayout(words,1);
    auto *name=label(title,"rowTitle");name->setWordWrap(true);
    name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    words->addWidget(name);
    if (!hint.isEmpty()) words->addWidget(label(hint,"note"));
    if (control->accessibleName().isEmpty()) control->setAccessibleName(title);
    if (control->accessibleDescription().isEmpty()) control->setAccessibleDescription(hint);
    name->setBuddy(control);
    box->addWidget(control,0,Qt::AlignVCenter);
}
void Option::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    const int taken=qMax(control->minimumWidth(),control->sizeHint().width());
    const bool below=taken>ui::dp(60) && width()-taken<ui::dp(210);
    const auto next=below?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight;
    if (box->direction()==next) return;
    box->setDirection(next);box->setSpacing(below?8:18);
    box->setAlignment(control,below?Qt::AlignLeft:Qt::AlignVCenter);
}
QWidget *scrolling(QWidget *content) {
    auto *area=new QScrollArea;area->setWidgetResizable(true);area->setFrameShape(QFrame::NoFrame);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);area->setFocusPolicy(Qt::NoFocus);
    content->setObjectName(content->objectName().isEmpty()?QString("scrolled"):content->objectName());
    area->setWidget(content);
    area->viewport()->setAutoFillBackground(false);content->setAutoFillBackground(false);
    return area;
}
QWidget *roomy(QWidget *page,QList<QLayout *> &rooms) {
    auto *around=new QWidget;auto *c=column(around);c->addWidget(page);
    rooms.append(c);
    return around;
}
QStringList modeTitles() {
    return {tr("Smooth"),tr("Fine detail"),tr("Exact colors"),tr("Balanced")};
}
QColor statusColor(Presence::State state) {
    const auto &c=ui::colors();
    switch (state) {
    case Presence::Online:case Presence::Connected: return c.green;
    case Presence::Removed: return c.warning;
    default: return c.faint;
    }
}
StatusDot::StatusDot() {
    ui::fix(this,10,10);
    setAccessibleName(tr("Status"));
}
void StatusDot::show(Presence::State next) {state=next;update();}
void StatusDot::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const auto color=statusColor(state);
    // Filled when it is there and hollow when it is not, so color is not needed.
    const bool there=state==Presence::Online || state==Presence::Connected;
    if (there) return p.fillRect(rect().adjusted(1,1,-1,-1),color);
    p.setPen(QPen(color,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(Qt::NoBrush);
    p.drawRect(rect().adjusted(2,2,-2,-2));
}
Segments::Segments(const QString &name,const QStringList &choices,const QStringList &hints):group(new QButtonGroup(this)) {
    setObjectName("segments");setAccessibleName(name);
    auto *h=horizontal(this,3);h->setContentsMargins(3,3,3,3);
    for (int i=0;i<choices.size();++i) {
        auto *b=button(choices[i],"segment");b->setCheckable(true);
        b->setAccessibleName(name+": "+choices[i]);
        if (i<hints.size()) {b->setToolTip(hints[i]);b->setAccessibleDescription(hints[i]);}
        b->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        group->addButton(b,i);h->addWidget(b,Language::current()=="en"?1:0); // Else each gets what its words need.
    }
    if (auto *first=group->button(0)) first->setChecked(true);
}
void Segments::setCurrent(int index) {
    if (auto *b=group->button(index)) b->setChecked(true);
}
Indicator::Indicator(const QString &name,int size,int tick):pixels(tick) {
    setObjectName(name);setAlignment(Qt::AlignCenter);ui::fix(this,size,size);
}
void Indicator::setChecked(bool checked) {
    setFlag(this,"active",checked);
    refreshTick();
}
void Indicator::changeEvent(QEvent *event) {
    QLabel::changeEvent(event);
    if (event->type()==QEvent::StyleChange) refreshTick();
}
void Indicator::refreshTick() {
    setPixmap(property("active").toBool()?ui::symbol(Icon::Check,ui::dp(pixels),ui::colors().onAccent):QPixmap());
}
}
