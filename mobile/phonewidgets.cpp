#include "phonewidgets.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include <QFocusEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QScroller>
#include <QScrollerProperties>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <QApplication>

namespace flux {
namespace {
// The frame around a button is for people who go from one to the next with keys.
// Qt also names Tab as the reason when the one with the focus just went away.
class Frames final : public QObject {
    bool keys=false;
public:
    using QObject::QObject;
    bool eventFilter(QObject *object,QEvent *event) override {
        const auto type=event->type();
        if (type==QEvent::MouseButtonPress || type==QEvent::TouchBegin) keys=false;
        else if (type==QEvent::KeyPress) {
            const int key=static_cast<QKeyEvent *>(event)->key();
            keys=keys || key==Qt::Key_Tab || key==Qt::Key_Backtab || (key>=Qt::Key_Left && key<=Qt::Key_Down);
        }
        if (type!=QEvent::FocusIn && type!=QEvent::FocusOut) return false;
        auto *b=qobject_cast<QAbstractButton *>(object);
        if (!b) return false;
        const auto why=static_cast<QFocusEvent *>(event)->reason();
        const bool on=keys && type==QEvent::FocusIn && (why==Qt::TabFocusReason || why==Qt::BacktabFocusReason);
        if (b->property("framed").toBool()!=on) {b->setProperty("framed",on);b->style()->unpolish(b);b->style()->polish(b);b->update();}
        return false;
    }
};
}
void preparePhone() {
    qApp->installEventFilter(new Frames(qApp));
    QString family;
    for (const auto *cut:{"Regular","Medium","SemiBold","Bold"}) {
        const int id=QFontDatabase::addApplicationFont(QString(":/phone/Geist-%1.ttf").arg(cut));
        if (id<0) {qCWarning(lcApp)<<"Could not load the typeface"<<cut<<". The phone's own takes its place.";return;}
        if (family.isEmpty()) family=QFontDatabase::applicationFontFamilies(id).value(0);
    }
    auto f=QApplication::font();
    f.setFamilies(QStringList{family}+f.families());f.setHintingPreference(QFont::PreferNoHinting);
    QApplication::setFont(f);
}
QFont phoneFont(int pixels,QFont::Weight weight) {
    auto f=QApplication::font();f.setPixelSize(pixels);f.setWeight(weight);
    return f;
}
QPixmap phoneSymbol(PhoneIcon id,int size,QColor color) {
    QPixmap pm(size*3,size*3);pm.fill(Qt::transparent);
    QPainter p(&pm);p.setRenderHint(QPainter::Antialiasing);p.scale(pm.width()/24.,pm.height()/24.);
    const QPen pen(color,1.75,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin);
    p.setPen(pen);
    const auto line=[&](double a,double b,double c,double d){p.drawLine(QLineF(a,b,c,d));};
    const auto path=[&](std::initializer_list<QPointF> points){p.drawPolyline(points.begin(),int(points.size()));};
    const auto solid=[&]{p.setPen(Qt::NoPen);p.setBrush(color);};
    const auto shoulders=[&](double x,double y,double w,double h){
        QPainterPath s;s.moveTo(x,y+h);s.arcTo(QRectF(x,y,w,h*2),180,-180);s.closeSubpath();p.drawPath(s);
    };
    switch (id) {
    case PhoneIcon::Computers:
        solid();p.drawRect(QRectF(1.75,3.25,20.5,14.5));p.setPen(pen);line(8,20.5,16,20.5);line(12,17,12,20.5);break;
    case PhoneIcon::Teams:
        solid();p.drawEllipse(QPointF(9,7.5),4.3,4.3);shoulders(1.2,13.5,15.6,7);
        p.setPen(pen);p.setBrush(Qt::NoBrush);
        p.drawArc(QRectF(12,4,7,7),-70*16,140*16);p.drawArc(QRectF(10,14,12,12),5*16,60*16);break;
    case PhoneIcon::Settings:
        for (int i=0;i<3;++i) {const int y=5+7*i,x=i==1?15:8;line(3,y,21,y);p.save();solid();p.drawEllipse(QPointF(x,y),3.2,3.2);p.restore();}break;
    case PhoneIcon::More:
        solid();for (double y:{5.5,12.,18.5}) p.drawEllipse(QPointF(12,y),1.7,1.7);break;
    case PhoneIcon::Trackpad:
        p.drawRect(QRectF(3,4.5,18,15));line(3,14.5,21,14.5);line(12,14.5,12,19.5);break;
    case PhoneIcon::Finger:
        p.drawEllipse(QPointF(12,12),8.5,8.5);solid();p.drawEllipse(QPointF(12,12),3.4,3.4);break;
    case PhoneIcon::Enter:
        path({{20,5},{20,14},{5,14}});path({{9.5,9.5},{5,14},{9.5,18.5}});break;
    case PhoneIcon::Phone:
        p.drawRect(QRectF(6.5,2.5,11,19));line(10.5,18,13.5,18);break;
    case PhoneIcon::Write:
        line(3.5,6,20.5,6);line(3.5,11.5,11,11.5);line(3.5,17,8,17);
        path({{12,20},{12.8,16.6},{19,10.4},{21.6,13},{15.4,19.2},{12,20}});break;
    }
    p.end();pm.setDevicePixelRatio(3);
    return pm;
}
const ui::Colors &colorsOf(const QWidget *widget) {
    for (;widget;widget=widget->parentWidget()) if (widget->property("night").toBool()) return ui::nightColors();
    return ui::colors();
}
QLabel *phoneText(const QString &name,const QString &text,QWidget *parent) {
    auto *l=new QLabel(text,parent);l->setObjectName(name);l->setWordWrap(true);l->setTextFormat(Qt::PlainText);
    return l;
}
namespace {
class Line final : public QLabel {
public:
    explicit Line(const QString &text) : QLabel(text) {
        setTextFormat(Qt::PlainText);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setPen(palette().color(isEnabled()?QPalette::Active:QPalette::Disabled,foregroundRole()));
        p.drawText(contentsRect(),int(Qt::AlignVCenter|Qt::AlignLeft|Qt::TextSingleLine),fontMetrics().elidedText(text(),Qt::ElideRight,contentsRect().width()));
    }
};
}
QLabel *phoneMaker() {
    auto *l=phoneText("maker",brand::madeBy());l->setAlignment(Qt::AlignCenter);
    return l;
}
QLabel *phoneLine(const QString &name,const QString &text) {
    auto *l=new Line(text);l->setObjectName(name);
    return l;
}
QPushButton *phoneButton(const QString &text,Weight weight,const QString &name) {
    auto *b=new QPushButton(text);b->setObjectName(name);b->setAutoDefault(false);
    b->setProperty("weight",QStringList{"primary","soft","quiet","danger"}[int(weight)]);
    b->setMinimumHeight(weight==Weight::Primary?52:48);
    return b;
}
namespace {
class Drawn final : public QPushButton {
    const Drawing draw;
public:
    explicit Drawn(Drawing draw) : draw(std::move(draw)) {}
    void paintEvent(QPaintEvent *event) override {
        QPushButton::paintEvent(event);
        const auto picture=draw(colorsOf(this));
        const auto size=picture.deviceIndependentSize().toSize();
        QPainter p(this);p.setOpacity(isEnabled()?1:.4);p.drawPixmap((width()-size.width())/2,(height()-size.height())/2,picture);
    }
};
}
QPushButton *roundButton(Drawing draw,const QString &spoken,const QString &name) {
    auto *b=new Drawn(std::move(draw));b->setObjectName(name);b->setProperty("weight","round");b->setAccessibleName(spoken);
    b->setFixedSize(44,44);b->setAutoDefault(false);
    return b;
}
void scrollByFinger(QAbstractScrollArea *area) {
    // Not TouchGesture: with it a button below the finger still gets its click.
    // This one takes the press back once the page moves.
    QScroller::grabGesture(area->viewport(),QScroller::LeftMouseButtonGesture);
    auto *scroller=QScroller::scroller(area->viewport());
    auto how=scroller->scrollerProperties();
    how.setScrollMetric(QScrollerProperties::MousePressEventDelay,.09);
    how.setScrollMetric(QScrollerProperties::DragStartDistance,.0025);
    how.setScrollMetric(QScrollerProperties::HorizontalOvershootPolicy,QVariant::fromValue(QScrollerProperties::OvershootAlwaysOff));
    how.setScrollMetric(QScrollerProperties::VerticalOvershootPolicy,QVariant::fromValue(QScrollerProperties::OvershootWhenScrollable));
    scroller->setScrollerProperties(how);
}
namespace {
class Page final : public QScrollArea {
public:
    // The keyboard of the phone makes the window lower. The field that is
    // written in stays in sight, with its name and with what follows it, such
    // as the button for what comes next or what is wrong with it.
    void resizeEvent(QResizeEvent *event) override {
        QScrollArea::resizeEvent(event);
        if (event->size().height()<event->oldSize().height()) QTimer::singleShot(0,this,[this]{
            auto *now=QApplication::focusWidget();
            if (!now || !widget() || !widget()->isAncestorOf(now) || !now->testAttribute(Qt::WA_InputMethodEnabled)) return;
            constexpr int name=36,next=120;
            const int room=viewport()->height(),high=now->height(),top=now->mapTo(widget(),QPoint()).y();
            if (high+24>room) return ensureWidgetVisible(now,0,24); // Of a long one, the line with the cursor.
            const int least=top+high+qBound(0,room-high-name,next)-room;
            verticalScrollBar()->setValue(qBound(least,verticalScrollBar()->value(),qMax(least,top-name)));
        });
    }
};
}
QScrollArea *phonePage(QWidget *content,int widest) {
    auto *s=new Page;s->setWidgetResizable(true);s->setFrameShape(QFrame::NoFrame);
    s->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);s->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *middle=new QWidget;middle->setObjectName("pageArea");
    auto *row=new QHBoxLayout(middle);row->setContentsMargins(0,0,0,0);
    content->setMaximumWidth(widest);
    row->addStretch(1);row->addWidget(content,1000);row->addStretch(1);
    s->setWidget(middle);
    scrollByFinger(s);
    return s;
}
QWidget *phoneHeader(const QString &title,QPushButton *&back) {
    auto *w=new QWidget;
    auto *row=new QHBoxLayout(w);row->setContentsMargins(0,0,0,0);row->setSpacing(4);
    // The arrow of the menus, the other way around.
    back=roundButton([](const ui::Colors &c){return ui::symbol(ui::Icon::Arrow,24,c.ink).transformed(QTransform().scale(-1,1));},tr("Back"),"backArrow");
    back->setProperty("weight","bare");
    row->addWidget(back);row->addWidget(phoneText("pageTitle",title),1);
    return w;
}
void slideIn(QWidget *page,int from) {
    delete page->findChild<QVariantAnimation *>("slide",Qt::FindDirectChildrenOnly);
    if (!page->isVisible()) return;
    auto *a=new QVariantAnimation(page);a->setObjectName("slide");
    a->setStartValue(double(from));a->setEndValue(0.);a->setDuration(190);a->setEasingCurve(QEasingCurve::OutCubic);
    QObject::connect(a,&QVariantAnimation::valueChanged,page,[page](const QVariant &at){page->move(qRound(at.toDouble()),page->y());});
    a->start(QAbstractAnimation::DeleteWhenStopped);
}

namespace {
constexpr int side=16,pad=14;
struct Lines {
    QRect title,note;
    int height=0;
};
// Where the words of a row go. Both wrap, as no phone is wide enough for all.
Lines lines(int width,int left,int right,const QString &title,const QString &note) {
    Lines l;
    const int room=qMax(40,width-left-right);
    const auto high=[room](const QFont &f,const QString &t){return QFontMetrics(f).boundingRect(QRect(0,0,room,10000),Qt::TextWordWrap,t).height();};
    l.title=QRect(left,pad,room,high(phoneFont(16,QFont::Medium),title));
    if (!note.isEmpty()) l.note=QRect(left,l.title.bottom()+3,room,high(phoneFont(14),note));
    const int used=(note.isEmpty()?l.title.bottom():l.note.bottom())+1-pad;
    l.height=qMax(54,used+2*pad);
    const int down=(l.height-used)/2-pad;
    l.title.translate(0,down);l.note.translate(0,down);
    return l;
}
void words(QPainter &p,const Lines &l,const QString &title,const QString &note,const QColor &ink,const QColor &soft) {
    p.setPen(ink);p.setFont(phoneFont(16,QFont::Medium));p.drawText(l.title,Qt::TextWordWrap|Qt::AlignLeft|Qt::AlignTop,title);
    if (note.isEmpty()) return;
    p.setPen(soft);p.setFont(phoneFont(14));p.drawText(l.note,Qt::TextWordWrap|Qt::AlignLeft|Qt::AlignTop,note);
}
void touched(QPainter &p,const QWidget *w,bool down) {
    if (!down && !w->property("framed").toBool()) return;
    p.setPen(down?QPen(Qt::NoPen):QPen(colorsOf(w).accent,1.5));p.setBrush(down?QBrush(colorsOf(w).selected):QBrush(Qt::NoBrush));
    p.drawRect(QRectF(w->rect()).adjusted(4,4,-4,-4));
}
int valueRoom(int width,const QString &value) {
    return value.isEmpty()?0:qMin(QFontMetrics(phoneFont(15)).horizontalAdvance(value)+12,width/2);
}
template<class T> void asRow(T *w) {
    QSizePolicy s(QSizePolicy::Expanding,QSizePolicy::Fixed);s.setHeightForWidth(true);w->setSizePolicy(s);
    w->setFocusPolicy(Qt::TabFocus); // A touch leaves no frame behind.
}
}
Row::Row(const QString &title,const QString &note,QWidget *parent) : QPushButton(parent),about(note) {
    asRow(this);setText(title);setAutoDefault(false);setProperty("lineFrom",side);describe();
}
// The title is read out as the text of the button. This is what comes after it.
void Row::describe() {
    QStringList words;
    for (const auto &word:{valueText(),noteText(),marked?tr("Chosen"):QString()}) if (!word.isEmpty()) words.append(word);
    setAccessibleDescription(words.join(". "));
}
void Row::setNote(const QString &text) {about=text;describe();updateGeometry();update();}
void Row::setValue(const QString &text) {value=text;describe();update();}
void Row::setPicture(const QPixmap &p) {picture=p;setProperty("lineFrom",side+picture.deviceIndependentSize().toSize().width()+14);updateGeometry();update();}
void Row::setSymbol(ui::Icon icon) {symbol=int(icon);setProperty("lineFrom",side+22+14);updateGeometry();update();}
void Row::setOpens(bool on) {opens=on;update();}
void Row::setMark(bool on) {marked=on;describe();update();}
void Row::setDanger(bool on) {danger=on;update();}
int Row::heightForWidth(int width) const {
    return lines(width,property("lineFrom").toInt(),side+(opens||marked||isChecked()?26:0)+valueRoom(width,valueText()),titleText(),noteText()).height;
}
void Row::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=colorsOf(this);
    touched(p,this,isDown());
    const int left=property("lineFrom").toInt();
    const auto ink=!isEnabled()?c.disabled:danger?c.red:c.ink;
    if (symbol>=0) p.drawPixmap(QPoint(side,(height()-22)/2),ui::symbol(ui::Icon(symbol),22,!isEnabled()?c.disabled:danger?c.red:c.muted));
    else if (!picture.isNull()) {
        p.setOpacity(isEnabled()?1:.4);
        p.drawPixmap(QPoint(side,(height()-picture.deviceIndependentSize().toSize().height())/2),picture);p.setOpacity(1);
    }
    int right=side;
    const auto value=valueText();
    if (opens) {p.drawPixmap(QPoint(width()-side-16,(height()-16)/2),ui::symbol(ui::Icon::Chevron,16,isEnabled()?c.muted:c.disabled));right+=26;}
    if (marked || isChecked()) {p.drawPixmap(QPoint(width()-side-20,(height()-20)/2),ui::symbol(ui::Icon::Check,20,c.accent));right+=26;}
    if (!value.isEmpty()) {
        const QFontMetrics m(phoneFont(15));
        const int room=valueRoom(width(),value);
        p.setFont(phoneFont(15));p.setPen(isEnabled()?c.muted:c.disabled);
        p.drawText(QRect(width()-right-room,0,room,height()),Qt::AlignVCenter|Qt::AlignRight,m.elidedText(value,Qt::ElideRight,room));right+=room;
    }
    words(p,lines(width(),left,right,titleText(),noteText()),titleText(),noteText(),ink,isEnabled()?c.muted:c.disabled);
}

Toggle::Toggle(const QString &title,const QString &note,QWidget *parent) : QCheckBox(parent),about(note) {
    asRow(this);setText(title);setAccessibleName(title);setAccessibleDescription(note);setProperty("lineFrom",side);
    connect(this,&QCheckBox::toggled,this,[this](bool on){
        delete findChild<QVariantAnimation *>("knob");
        if (!isVisible()) {knob=on;return;}
        auto *a=new QVariantAnimation(this);a->setObjectName("knob");a->setDuration(140);a->setEasingCurve(QEasingCurve::OutCubic);
        a->setStartValue(knob);a->setEndValue(on?1.:0.);
        connect(a,&QVariantAnimation::valueChanged,this,[this](const QVariant &at){knob=at.toDouble();update();});
        a->start(QAbstractAnimation::DeleteWhenStopped);
    });
}
void Toggle::setNote(const QString &text) {about=text;setAccessibleDescription(text);updateGeometry();update();}
int Toggle::heightForWidth(int width) const {return lines(width,side,side+62,text(),about).height;}
void Toggle::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=colorsOf(this);
    touched(p,this,isDown());
    words(p,lines(width(),side,side+62,text(),about),text(),about,isEnabled()?c.ink:c.disabled,isEnabled()?c.muted:c.disabled);
    const QRectF track(width()-side-48,(height()-28)/2.,48,28);
    const auto mix=[](const QColor &a,const QColor &b,double t){
        return QColor::fromRgbF(float(a.redF()+(b.redF()-a.redF())*t),float(a.greenF()+(b.greenF()-a.greenF())*t),float(a.blueF()+(b.blueF()-a.blueF())*t));
    };
    p.setOpacity(isEnabled()?1:.4);p.setPen(Qt::NoPen);
    p.setBrush(mix(c.outline,c.primary,knob));p.drawRect(track);
    p.setBrush(mix(Qt::white,c.onAccent,knob));p.drawRect(QRectF(track.x()+3+20*knob,track.y()+3,22,22));
}

namespace {
constexpr int shadowHigh=5; // Below a surface, for its shadow.
}
void dropShadow(QPainter &p,const QRect &face) {
    // Light comes from above, so it falls below. Its ends are as square as the surface.
    for (int i=0;i<shadowHigh;++i) p.fillRect(QRect(face.x()+2,face.bottom()+1+i,face.width()-4,1),(ui::darkMode()?QColor(0,0,0,120*(shadowHigh-i)/shadowHigh):QColor(8,20,44,46*(shadowHigh-i)/shadowHigh)));
}
Group::Group(QWidget *parent) : QFrame(parent),column(new QVBoxLayout(this)) {
    setObjectName("group");column->setContentsMargins(0,0,0,shadowHigh);column->setSpacing(0);
}
void Group::add(QWidget *row) {column->addWidget(row);}
void Group::add(QLayout *part) {part->setContentsMargins(side,pad,side,pad);column->addLayout(part);}
void Group::clear() {
    while (auto *item=column->takeAt(0)) {
        if (auto *w=item->widget()) {w->hide();w->deleteLater();}
        delete item;
    }
}
int Group::count() const {return column->count();}
void Group::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=colorsOf(this);
    const bool over=&c!=&ui::colors() || property("raised").toBool();
    const auto face=rect().adjusted(0,0,0,-shadowHigh);
    p.setRenderHint(QPainter::Antialiasing,false);
    p.fillRect(face,over?c.rollover:c.field);
    if (!over) {dropShadow(p,face);p.setPen(c.border);p.setBrush(Qt::NoBrush);p.drawRect(face.adjusted(0,0,-1,-1));}
    auto thin=over?c.outline:c.border;if (over) thin.setAlpha(120);
    const QWidget *above=nullptr;
    for (int i=0;i<column->count();++i) {
        const auto *w=column->itemAt(i)->widget();
        if (!w || w->isHidden()) continue;
        const auto from=w->property("lineFrom");
        if (above) p.fillRect(QRect(from.isValid()?from.toInt():side,w->y(),width(),1),thin);
        above=w;
    }
}

namespace {
class Part final : public QRadioButton {
public:
    Part(const QString &text,QWidget *parent) : QRadioButton(text,parent) {
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);setFixedHeight(40);setFocusPolicy(Qt::TabFocus);
    }
    QSize sizeHint() const override {return {60,40};}
    QSize minimumSizeHint() const override {return {40,40};}
    bool hitButton(const QPoint &at) const override {return rect().contains(at);}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=colorsOf(this);
        const bool dark=c.canvas.lightness()<128;
        if (isChecked()) {
            p.setPen(QPen(property("framed").toBool()?c.accent:dark?c.outline:c.outline.lighter(108),1));p.setBrush(dark?c.outline:c.surface);
            p.drawRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5));
        }
        const auto f=phoneFont(14,isChecked()?QFont::DemiBold:QFont::Medium);
        p.setFont(f);p.setPen(isChecked()?c.ink:c.muted);
        p.drawText(rect(),Qt::AlignCenter,QFontMetrics(f).elidedText(text(),Qt::ElideRight,width()-8));
    }
};
}
Segments::Segments(const QStringList &names,int chosen,QWidget *parent) : QFrame(parent) {
    auto *row=new QHBoxLayout(this);row->setContentsMargins(3,3,3,3);row->setSpacing(2);
    for (const auto &name:names) {
        auto *b=new Part(name,this);b->setChecked(parts.size()==chosen);row->addWidget(b,1);
        connect(b,&QRadioButton::toggled,this,[this,i=int(parts.size())](bool on){if (on) emit this->chosen(i);});
        parts.append(b);
    }
}
int Segments::current() const {
    for (int i=0;i<parts.size();++i) if (parts[i]->isChecked()) return i;
    return -1;
}
void Segments::choose(int index) {if (index>=0 && index<parts.size()) parts[index]->setChecked(true);}
void Segments::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=colorsOf(this);
    p.setPen(Qt::NoPen);p.setBrush(c.canvas.lightness()<128?c.selected:QColor("#e6ecf4"));p.drawRect(rect());
}

QSize WrapRow::minimumSize() const {
    QSize least;
    for (const auto *item:items) least=least.expandedTo(item->minimumSize());
    const auto m=contentsMargins();
    return least+QSize(m.left()+m.right(),m.top()+m.bottom());
}
int WrapRow::arrange(const QRect &area,bool place) const {
    const auto inside=area.marginsRemoved(contentsMargins());
    int x=0,y=0,high=0;
    for (auto *item:items) {
        if (item->isEmpty()) continue;
        const QSize size=item->sizeHint().boundedTo({qMax(1,inside.width()),QWIDGETSIZE_MAX});
        if (x && x+size.width()>inside.width()) {x=0;y+=high+spacing();high=0;}
        if (place) item->setGeometry(QStyle::visualRect(QGuiApplication::layoutDirection(),inside,QRect(inside.topLeft()+QPoint(x,y),size)));
        x+=size.width()+spacing();high=qMax(high,size.height());
    }
    return y+high+contentsMargins().top()+contentsMargins().bottom();
}
Chip::Chip(const QString &text,QWidget *parent) : QPushButton(text,parent) {
    setCheckable(true);setAutoDefault(false);setFocusPolicy(Qt::TabFocus);setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);
}
QSize Chip::sizeHint() const {return {QFontMetrics(phoneFont(15,QFont::DemiBold)).horizontalAdvance(text())+28+(symbol<0?0:22),40};}
void Chip::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const auto &c=colorsOf(this);
    const auto ink=isChecked()?c.canvas:c.ink;
    p.fillRect(rect(),isChecked()?c.ink:isDown()?c.selected:c.field);
    p.setPen(property("framed").toBool()?QPen(c.accent,3):QPen(isChecked()?c.ink:c.outline));p.drawRect(rect().adjusted(0,0,-1,-1));
    auto words=rect().adjusted(14,0,-14,0);
    if (symbol>=0) {
        p.drawPixmap(QPoint(isRightToLeft()?width()-12-16:12,(height()-16)/2),ui::symbol(ui::Icon(symbol),16,ink));
        words.adjust(isRightToLeft()?0:20,0,isRightToLeft()?-20:0,0);
    }
    const auto f=phoneFont(15,isChecked()?QFont::DemiBold:QFont::Medium);
    p.setFont(f);p.setPen(ink);p.drawText(words,Qt::AlignCenter,QFontMetrics(f).elidedText(text(),Qt::ElideRight,words.width()));
}
Finder::Finder(const QString &hint,QWidget *parent) : QLineEdit(parent) {
    setPlaceholderText(hint);setAccessibleName(hint);setMinimumHeight(48);
    // What is typed counts letter by letter, and keyboards have nothing to suggest for it.
    setInputMethodHints(Qt::ImhNoPredictiveText|Qt::ImhNoAutoUppercase);
    setTextMargins(isRightToLeft()?40:28,0,isRightToLeft()?28:40,0);
    empty=roundButton([](const ui::Colors &c){return ui::symbol(ui::Icon::Close,18,c.muted);},tr("Clear"),"clearSearch");
    empty->setProperty("weight","bare");empty->setParent(this);empty->setCursor(Qt::ArrowCursor);empty->hide();
    connect(empty,&QPushButton::clicked,this,&QLineEdit::clear);
    connect(this,&QLineEdit::textChanged,empty,[this](const QString &text){empty->setVisible(!text.isEmpty());});
}
void Finder::resizeEvent(QResizeEvent *event) {
    QLineEdit::resizeEvent(event);
    empty->move(isRightToLeft()?2:width()-empty->width()-2,(height()-empty->height())/2);
}
void Finder::paintEvent(QPaintEvent *event) {
    QLineEdit::paintEvent(event);
    QPainter p(this);
    p.drawPixmap(QPoint(isRightToLeft()?width()-14-18:14,(height()-18)/2),ui::symbol(ui::Icon::Search,18,ui::colors().muted));
}

class NavBar::Item final : public QAbstractButton {
    const PhoneIcon full;
    const ui::Icon icon;
public:
    Item(PhoneIcon full,ui::Icon icon,const QString &text,QWidget *parent) : QAbstractButton(parent),full(full),icon(icon) {
        setText(text);setAccessibleName(text);setCheckable(true);setAutoExclusive(true);setFocusPolicy(Qt::TabFocus);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);setFixedHeight(60);
    }
    QSize sizeHint() const override {return {80,60};}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const auto &c=ui::colors();
        const auto color=isChecked()?c.ink:c.muted;
        p.setOpacity(isDown()?.55:1);
        p.drawPixmap(QPoint(width()/2-12,10),isChecked()?phoneSymbol(full,24,color):ui::symbol(icon,24,color));
        p.setFont(phoneFont(12,isChecked()?QFont::DemiBold:QFont::Medium));p.setPen(color);
        p.drawText(QRect(0,37,width(),18),Qt::AlignCenter,text());
        if (property("framed").toBool()) {p.setPen(QPen(c.accent,1.5));p.setBrush(Qt::NoBrush);p.drawRect(QRectF(rect()).adjusted(6,4,-6,-2));}
    }
};
NavBar::NavBar(QWidget *parent) : QFrame(parent) {
    setObjectName("navBar");
    auto *row=new QBoxLayout(QBoxLayout::LeftToRight,this);row->setContentsMargins(8,1,8,0);row->setSpacing(0);
}
void NavBar::setRail(bool on) {
    if (rail==on) return;
    rail=on;
    auto *row=static_cast<QBoxLayout *>(layout());
    row->setDirection(on?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
    row->setContentsMargins(on?QMargins(4,10,5,10):QMargins(8,1,8,0));row->setAlignment(on?Qt::AlignVCenter:Qt::Alignment());row->setSpacing(on?14:0);
    setSizePolicy(on?QSizePolicy::Fixed:QSizePolicy::Preferred,on?QSizePolicy::Expanding:QSizePolicy::Preferred);
    updateGeometry();update();
}
void NavBar::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(),ui::colors().canvas);
    p.fillRect(rail?QRect(width()-1,0,1,height()):QRect(0,0,width(),1),ui::colors().border);
}
void NavBar::add(PhoneIcon full,ui::Icon icon,const QString &text,const QString &name) {
    auto *item=new Item(full,icon,text,this);item->setObjectName(name);
    const int index=int(items.size());
    items.append(item);layout()->addWidget(item);
    connect(item,&QAbstractButton::clicked,this,[this,index]{emit chosen(index);});
    if (!index) item->setChecked(true);
}
void NavBar::select(int index) {if (index>=0 && index<items.size()) items[index]->setChecked(true);}
}
