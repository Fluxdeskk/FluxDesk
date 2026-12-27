#include "computers.h"
#include "language.h"
#include "brand.h"
#include "brandinfo.h"
#include <QApplication>
#include <QCollator>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>
#include <QStyle>
#include <QVBoxLayout>

namespace flux {
ScreenView::ScreenView(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
}
void ScreenView::show(const QImage &image) {picture=image;drawn={};update();}
void ScreenView::setDim(bool on) {
    if (dim==on) return;
    dim=on;update();
}
void ScreenView::paintEvent(QPaintEvent *) {
    const auto ratio=devicePixelRatio();
    if (drawn.size()!=size()*ratio || drawnDim!=dim) {
        drawnDim=dim;
        drawn=QPixmap(size()*ratio);drawn.setDevicePixelRatio(ratio);drawn.fill(Qt::transparent);
        QPainter p(&drawn);p.setRenderHint(QPainter::Antialiasing);p.setRenderHint(QPainter::SmoothPixmapTransform);
        const QRectF edge=QRectF(rect()).adjusted(.5,.5,-.5,-.5);
        if (picture.isNull()) {
            // Nothing seen yet, so it looks like a screen that has just been turned on.
            p.fillRect(rect(),ui::brandInk);
            const double big=height()*.36;
            p.save();p.setOpacity(dim?.35:1);p.translate((width()-big)/2,(height()-big)/2);p.scale(big/96,big/96);
            ui::drawMark(p,Qt::white,ui::brandBlue);p.restore();
        } else {
            QRectF part(QPointF(),QSizeF(size()).scaled(picture.size(),Qt::KeepAspectRatio));
            part.moveCenter(QRectF(picture.rect()).center());part.moveTop(0); // Menus are at the top.
            p.drawImage(QRectF(rect()),dim?picture.convertToFormat(QImage::Format_Grayscale8):picture,part);
            if (dim) p.fillRect(rect(),QColor(8,12,18,120));
        }
        p.setPen(QPen(ui::darkMode()?QColor(255,255,255,46):QColor(10,24,48,70),1));p.setBrush(Qt::NoBrush);p.drawRect(edge);
    }
    QPainter(this).drawPixmap(0,0,drawn);
}

namespace {
constexpr int wordsHigh=66,tagsHigh=26;
// The name on one line, with a star behind it for a favorite.
class NameLine final : public QLabel {
    const bool star;
public:
    NameLine(const QString &id,const QString &name,bool star) : QLabel(name),star(star) {
        setObjectName(id);setTextFormat(Qt::PlainText);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        if (star) setAccessibleDescription(tr("Favorite"));
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const int size=fontMetrics().ascent(),behind=star?size+7:0;
        const auto words=fontMetrics().elidedText(text(),Qt::ElideRight,contentsRect().width()-behind);
        p.setPen(palette().color(isEnabled()?QPalette::Active:QPalette::Disabled,foregroundRole()));
        p.drawText(contentsRect(),int(Qt::AlignVCenter|Qt::AlignLeft|Qt::TextSingleLine),words);
        if (!star) return;
        const int at=fontMetrics().horizontalAdvance(words)+7;
        p.drawPixmap(QPoint(isRightToLeft()?width()-at-size:at,(height()-size)/2-1),ui::symbol(ui::Icon::Starred,size,ui::colors().accent));
    }
};
// The tags in frames of their own. A number stands for those without room.
class TagLine final : public QWidget {
    const QStringList tags;
public:
    explicit TagLine(const QStringList &tags) : tags(tags) {
        setObjectName("tagLine");setAccessibleName(tr("Tags: %1").arg(tags.join(", ")));
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);setFixedHeight(20);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const auto &c=ui::colors();
        const auto font=phoneFont(12,QFont::Medium);
        const QFontMetrics m(font);
        p.setFont(font);
        int x=0;
        const auto put=[&](const QString &word,int wide,bool framed){
            const QRect box(isRightToLeft()?width()-x-wide:x,0,wide,height());
            if (framed) {p.setPen(c.outline);p.drawRect(box.adjusted(0,0,-1,-1));}
            p.setPen(c.muted);p.drawText(box,Qt::AlignCenter|Qt::TextSingleLine,word);
            x+=wide+6;
        };
        for (int i=0;i<tags.size();++i) {
            const auto more=QString("+%1").arg(tags.size()-i);
            const int after=i+1<tags.size()?m.horizontalAdvance(more)+6:0,room=width()-x-after,wide=m.horizontalAdvance(tags[i])+14;
            if (wide>room && i) return put(more,m.horizontalAdvance(more),false);
            put(m.elidedText(tags[i],Qt::ElideRight,room-14),qMin(wide,room),true);
        }
    }
};
}
QString ComputerCard::looks(const Saved::Device &device,const Mark &mark,bool large) {
    return QStringList{large?"L":"S",QString::fromLatin1(device.key.toHex()),device.name,mark.name,device.place,device.via,mark.favorite?"*":"",mark.tags.join(','),
                       QString::number(LastSeen::stamp(device.key))}.join('\n');
}
ComputerCard::ComputerCard(const Saved::Device &device,const Mark &mark,bool large,QWidget *parent) : QPushButton(parent),device(device),key(device.key),mark(mark),large(large) {
    // With an address, it says itself what it takes to come in. One that only another device can reach needs that first.
    const bool usable=!key.isEmpty() || !device.place.isEmpty(),open=usable && device.via.isEmpty();
    const auto name=mark.name.isEmpty()?device.name:mark.name;
    setObjectName("computer");setAccessibleName((open?tr("Connect to "):"")+name);setAutoDefault(false);
    setProperty("large",large);setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    screen=new ScreenView;screen->show(LastSeen::of(key).picture);screen->setDim(!open);
    auto *title=new NameLine(large?"computerName":"rowTitle",name,mark.favorite);
    about=phoneText(usable?"presence":"note",usable?QString():tr("Needs a new invitation"));about->setWordWrap(false);
    about->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Preferred);
    if (!device.via.isEmpty()) about->hide();
    rest=phoneLine("note");
    auto *more=roundButton([](const ui::Colors &c){return phoneSymbol(PhoneIcon::More,22,c.muted);},tr("More for %1").arg(name),"more");
    more->setProperty("weight","bare");
    connect(more,&QPushButton::clicked,this,&ComputerCard::moreRequested);
    auto *lines=new QVBoxLayout;lines->setSpacing(3);
    auto *facts=new QHBoxLayout;facts->setSpacing(6);facts->addWidget(about);facts->addWidget(rest,1);
    lines->addStretch(1);lines->addWidget(title);lines->addLayout(facts);
    if (!mark.tags.isEmpty()) {auto *t=new TagLine(mark.tags);t->setAttribute(Qt::WA_TransparentForMouseEvents);lines->addSpacing(3);lines->addWidget(t);}
    lines->addStretch(1);
    if (large) {
        auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(0);
        v->addWidget(screen);
        auto *row=new QHBoxLayout;row->setContentsMargins(2,0,0,0);row->setSpacing(2);v->addLayout(row,1);
        row->addLayout(lines,1);row->addWidget(more);
        auto *go=phoneButton(tr("Connect"),Weight::Primary,"connectLast");go->setMinimumHeight(0);go->setFixedHeight(42);go->setProperty("compact",true);
        row->addWidget(go);
        connect(go,&QPushButton::clicked,this,&QPushButton::click);
    } else {
        auto *row=new QHBoxLayout(this);row->setContentsMargins(12,0,6,0);row->setSpacing(14);
        screen->setFixedSize(84,54);
        row->addWidget(screen);row->addLayout(lines,1);row->addWidget(more);
        setProperty("lineFrom",12+84+14);
    }
    // The card takes the touch wherever it lands.
    for (auto *l:std::initializer_list<QWidget *>{title,about,rest}) l->setAttribute(Qt::WA_TransparentForMouseEvents);
    // Held still, it shows the same as the dots.
    hold.setSingleShot(true);hold.setInterval(500);
    connect(&hold,&QTimer::timeout,this,[this]{if (isDown()) {held=true;setDown(false);emit moreRequested();}});
    tellUse();setState(Presence::Checking);
}
void ComputerCard::tellUse() {
    const auto seen=LastSeen::of(key,false);
    const bool elsewhere=!device.via.isEmpty();
    QStringList known;
    // The name of the other device can be long, so it is on the line that ends in dots.
    for (const auto &word:{elsewhere?Presence::labelOf(device,Presence::Removed).text:QString(),seen.system,LastSeen::when(seen.used)}) if (!word.isEmpty()) known.append(word);
    rest->setText(known.isEmpty()?QString():(elsewhere?QString():QString::fromUtf8("·  "))+known.join(QString::fromUtf8("  ·  ")));
}
int ComputerCard::high(int width) const {return (large?width*10/16+wordsHigh:78)+(mark.tags.isEmpty()?0:tagsHigh);}
void ComputerCard::resizeEvent(QResizeEvent *event) {
    QPushButton::resizeEvent(event);
    if (!large || event->size().width()==event->oldSize().width()) return;
    screen->setFixedHeight(width()*10/16);setFixedHeight(high(width()));
}
void ComputerCard::setState(Presence::State state) {
    if (key.isEmpty() && device.place.isEmpty()) return;
    about->setText(Presence::labelOf(device,state).text);about->setProperty("status",int(state));
    about->style()->unpolish(about);about->style()->polish(about);
    screen->setDim(!device.via.isEmpty() || state==Presence::Offline || state==Presence::Removed);
    QStringList words{about->text()};
    if (mark.favorite) words.append(tr("Favorite"));
    if (!mark.tags.isEmpty()) words.append(tr("Tags: %1").arg(mark.tags.join(", ")));
    setAccessibleDescription(words.join(". "));
}
void ComputerCard::mousePressEvent(QMouseEvent *event) {
    held=false;QPushButton::mousePressEvent(event);
    if (isDown()) hold.start();
}
void ComputerCard::mouseReleaseEvent(QMouseEvent *event) {
    hold.stop();
    if (held) {event->accept();return;}
    QPushButton::mouseReleaseEvent(event);
}
void ComputerCard::paintEvent(QPaintEvent *) {
    QPainter p(this);
    if (large) dropShadow(p,screen->geometry());
    if (!isDown() && !property("framed").toBool()) return;
    p.setRenderHint(QPainter::Antialiasing);
    const auto &c=ui::colors();
    p.setPen(isDown()?QPen(Qt::NoPen):QPen(c.accent,1.5));p.setBrush(isDown()?QBrush(c.selected):QBrush(Qt::NoBrush));
    p.drawRect(large?QRectF(rect()):QRectF(rect()).adjusted(4,4,-4,-4));
}

namespace {
QCollator alphabet() {
    QCollator c;c.setCaseSensitivity(Qt::CaseInsensitive);c.setNumericMode(true);
    return c;
}
}
ComputerList::ComputerList(QWidget *parent) : QWidget(parent) {
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(0);
    search=new Finder(tr("Search by name, group or tag"));search->setObjectName("computerSearch");search->setMaxLength(100);v->addWidget(search);
    tagPart=new QWidget;tagPart->setObjectName("tagChoice");tagPart->setAccessibleName(tr("Tags"));
    auto *chips=new WrapRow(8);chips->setContentsMargins(0,10,0,0);tagPart->setLayout(chips);v->addWidget(tagPart);
    split=new QBoxLayout(QBoxLayout::TopToBottom);v->addLayout(split);
    nothing=phoneText("body",tr("None of your computers matches."));nothing->setContentsMargins(0,18,0,0);v->addWidget(nothing);
    for (QWidget *w:{static_cast<QWidget *>(search),tagPart,static_cast<QWidget *>(nothing)}) w->hide();
    connect(search,&QLineEdit::textChanged,this,&ComputerList::arrange);
    later.setSingleShot(true);later.setInterval(300);connect(&later,&QTimer::timeout,this,&ComputerList::arrange);
}
void ComputerList::setComputers(const QList<Saved::Device> &next) {
    devices=next;marks=Mark::all();
    offerTags();
    arrange();
}
void ComputerList::clearSearch() {
    everyTag=false;
    if (picked.isEmpty() && search->text().isEmpty()) return;
    picked.clear();tags.clear(); // The buttons are made again, and none is down.
    {const QSignalBlocker quiet(search);search->clear();}
    offerTags();arrange();
}
void ComputerList::redraw() {
    shown.clear();
    for (auto *c:std::as_const(cards)) c->setProperty("old",true);
    arrange();
}
void ComputerList::offerTags() {
    QStringList next;
    QHash<QString,int> uses;
    bool favorites=false;
    for (const auto &d:std::as_const(devices)) {
        const auto mark=markOf(d);
        favorites|=mark.favorite;
        for (const auto &t:mark.tags) if (!uses[t.toLower()]++) next.append(t);
    }
    std::sort(next.begin(),next.end(),alphabet());
    // The page is for computers, so of many tags only those in use most show at first.
    const auto count=next.size();
    if (!everyTag && count>someTags+1) {
        auto most=next;
        std::stable_sort(most.begin(),most.end(),[&](const QString &a,const QString &b){return uses[a.toLower()]>uses[b.toLower()];});
        most.resize(someTags);
        next.removeIf([&](const QString &t){return !most.contains(t) && !picked.contains(t);});
    }
    const int rest=int(count-next.size());
    if (favorites) next.prepend({});
    if (next!=tags || rest!=restTags) {
        tags=next;restTags=rest;
        auto *row=tagPart->layout();
        while (auto *item=row->takeAt(0)) {item->widget()->hide();item->widget()->deleteLater();delete item;}
        QSet<QString> still;
        for (const auto &t:std::as_const(tags)) {
            auto *b=new Chip(t.isEmpty()?tr("Favorites"):t);b->setObjectName("tagChip");
            if (t.isEmpty()) b->setSymbol(ui::Icon::Star);
            b->setChecked(picked.contains(t));if (b->isChecked()) still.insert(t);
            b->setAccessibleName(t.isEmpty()?tr("Show only favorites"):tr("Show only computers with the tag %1").arg(t));
            connect(b,&QPushButton::toggled,this,[this,t](bool on){if (on) picked.insert(t);else picked.remove(t);arrange();});
            row->addWidget(b);b->show();
        }
        if (rest) {
            auto *b=new Chip(tr("%1 more").arg(rest));b->setObjectName("moreTags");b->setCheckable(false);b->setAccessibleName(tr("Show all tags"));
            connect(b,&QPushButton::clicked,this,[this]{everyTag=true;offerTags();});
            row->addWidget(b);b->show();
        }
        picked=still;
    }
    const bool many=devices.size()>few || !search->text().isEmpty() || !picked.isEmpty();
    search->setVisible(many);tagPart->setVisible(many && !tags.isEmpty());
}
bool ComputerList::wanted(const Saved::Device &d,const Mark &mark) const {
    for (const auto &t:picked) if (t.isEmpty()?!mark.favorite:!mark.tags.contains(t,Qt::CaseInsensitive)) return false;
    const auto text=(mark.name+'\n'+d.name+'\n'+mark.group+'\n'+mark.tags.join('\n')+'\n'+d.place).toLower();
    for (const auto &word:search->text().toLower().split(' ',Qt::SkipEmptyParts)) if (!text.contains(word)) return false;
    return true;
}
// One that is there already and still right, or a new one.
ComputerCard *ComputerList::card(const Saved::Device &device,bool large,QMultiHash<QString,ComputerCard *> &before) {
    const auto mark=markOf(device);
    const auto looks=ComputerCard::looks(device,mark,large);
    auto *c=before.take(looks);
    if (!c) {
        c=new ComputerCard(device,mark,large);c->setProperty("looks",looks);
        connect(c,&QPushButton::clicked,this,[this,c]{emit chosen(c->device);});
        connect(c,&ComputerCard::moreRequested,this,[this,c]{emit moreRequested(c->device);});
    }
    cards.append(c);
    return c;
}
void ComputerList::arrange() {
    // Nothing moves away below a finger.
    if (std::any_of(cards.begin(),cards.end(),[](const ComputerCard *c){return c->isDown();})) return later.start();
    const bool all=search->text().trimmed().isEmpty() && picked.isEmpty();
    // They are in the order of their last use. The first one is what most
    // people open the app for.
    const auto last=!all?devices.cend():std::find_if(devices.cbegin(),devices.cend(),[](const Saved::Device &d){return d.via.isEmpty() && (!d.key.isEmpty() || !d.place.isEmpty());});
    QStringList groups;
    QHash<QString,QList<Saved::Device>> members;
    for (auto it=devices.cbegin();it!=devices.cend();++it) if (const auto mark=markOf(*it);it!=last && wanted(*it,mark)) {
        if (!members.contains(mark.group)) groups.append(mark.group);
        members[mark.group].append(*it);
    }
    // Those without a group come last.
    const auto order=alphabet();
    std::sort(groups.begin(),groups.end(),[&](const QString &a,const QString &b){return a.isEmpty()!=b.isEmpty()?b.isEmpty():order.compare(a,b)<0;});
    for (auto &list:members) std::stable_partition(list.begin(),list.end(),[this](const Saved::Device &d){return markOf(d).favorite;});
    const bool plain=groups.size()<2 && groups.value(0).isEmpty();
    const auto titleOf=[&](const QString &group){
        return !group.isEmpty()?group:!plain?tr("Without a group"):last==devices.cend()?QString():members[group].size()==1?tr("Another computer"):tr("Other computers");
    };
    QStringList plan;
    if (last!=devices.cend()) plan.append(ComputerCard::looks(*last,markOf(*last),true));
    for (const auto &group:std::as_const(groups)) {
        plan.append("\n"+titleOf(group));
        for (const auto &d:std::as_const(members[group])) plan.append(ComputerCard::looks(d,markOf(d),false));
    }
    nothing->setVisible(!all && groups.isEmpty());
    if (const auto next=plan.join(QChar(0));next==shown) {
        for (auto *c:std::as_const(cards)) c->tellUse();
        return;
    } else shown=next;

    setUpdatesEnabled(false);
    // The same computers keep their cards, with their pictures, and whoever uses a keyboard keeps the place.
    auto *focused=QApplication::focusWidget();
    QMultiHash<QString,ComputerCard *> before;
    for (auto *c:std::exchange(cards,{})) if (!c->property("old").toBool()) before.insert(c->property("looks").toString(),c);
    auto *oldFront=front.data();
    auto *oldOthers=std::exchange(others,nullptr);
    front=last==devices.cend()?nullptr:card(*last,true,before);
    if (front!=oldFront) {
        if (oldFront) {split->removeWidget(oldFront);oldFront->hide();oldFront->deleteLater();}
        if (front) {split->insertWidget(0,front,1,Qt::AlignTop);front->show();}
    }
    if (!groups.isEmpty()) {
        others=new QWidget;split->addWidget(others,1,Qt::AlignTop);
        auto *v=new QVBoxLayout(others);v->setContentsMargins(0,0,0,0);v->setSpacing(10);
        for (const auto &group:std::as_const(groups)) {
            if (v->count()) v->addSpacing(12);
            if (const auto title=titleOf(group);!title.isEmpty()) {auto *t=phoneText("field",title);t->setProperty("group",!group.isEmpty());v->addWidget(t);}
            auto *part=new Group;part->setAccessibleName(group);v->addWidget(part);
            for (const auto &d:std::as_const(members[group])) {auto *c=card(d,false,before);part->add(c);c->show();}
        }
    }
    if (others) others->show(); // At once, so that the page keeps its height and its place.
    if (oldOthers) {split->removeWidget(oldOthers);oldOthers->hide();oldOthers->deleteLater();}
    for (auto *c:std::as_const(cards)) {c->tellUse();if (states) c->setState(states(c->device));}
    if (auto *c=qobject_cast<ComputerCard *>(focused);c && cards.contains(c)) c->setFocus(Qt::OtherFocusReason);
    setBeside(beside,widest);
    setUpdatesEnabled(true);
}
void ComputerList::showStates(const std::function<Presence::State(const Saved::Device &)> &state) {
    states=state;
    for (auto *c:std::as_const(cards)) c->setState(states(c->device));
}
void ComputerList::setBeside(bool on,int most) {
    beside=on;widest=most;
    split->setDirection(on?QBoxLayout::LeftToRight:QBoxLayout::TopToBottom);
    split->setSpacing(on?28:18);split->setContentsMargins(0,search->isHidden()?0:18,0,0);
    if (front) front->setMaximumWidth(on?widest:QWIDGETSIZE_MAX);
}

Pair::Pair(QWidget *parent) : QWidget(parent) {setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);setFixedHeight(168);}
void Pair::paintEvent(QPaintEvent *) {
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
    const auto &c=ui::colors();
    const bool dark=ui::darkMode();
    p.translate((width()-260)/2.,0);
    const QRectF screen(10,6,216,136);
    QPainterPath glass;glass.addRect(screen);
    p.fillPath(glass,ui::brandInk);
    p.save();p.translate(66,44);p.scale(.62,.62);ui::drawMark(p,Qt::white,ui::brandBlue);p.restore();
    p.setPen(QPen(dark?c.outline:ui::brandInk,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(Qt::NoBrush);p.drawPath(glass);
    p.setPen(QPen(dark?c.outline:ui::brandInk,3,Qt::SolidLine,Qt::FlatCap));p.drawLine(QPointF(84,161),QPointF(152,161));p.drawLine(QPointF(118,143),QPointF(118,160));
    const QRectF phone(178,62,62,104);
    QPainterPath body;body.addRect(phone);
    p.setPen(QPen(c.canvas,6,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.drawPath(body);
    p.fillPath(body,ui::brandInk);
    p.save();
    QPainterPath inner;inner.addRect(phone.adjusted(4,4,-4,-4));p.fillPath(inner,QColor("#101923"));p.setClipPath(inner);
    p.translate(187,92);p.scale(.46,.46);ui::drawMark(p,Qt::white,ui::brandBlue);p.restore();
    p.setPen(QPen(dark?c.outline:ui::brandInk,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(Qt::NoBrush);p.drawPath(body);
}
Welcome::Welcome(QWidget *parent) : QWidget(parent) {
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,28,0,0);v->setSpacing(0);
    const auto product=QString::fromUtf8(brand::name);
    v->addWidget(new Pair);v->addSpacing(28);
    auto *title=phoneText("welcome",tr("Your computers, on this device"));title->setAlignment(Qt::AlignCenter);v->addWidget(title);v->addSpacing(8);
    auto *about=phoneText("body",tr("Connect once with an invitation from a computer. If it allows this device for good, it appears here and opens with one tap."));
    about->setAlignment(Qt::AlignCenter);v->addWidget(about);v->addSpacing(24);
    auto *go=phoneButton(tr("Connect to a computer"),Weight::Primary,"startFirst");v->addWidget(go);v->addSpacing(4);
    auto *get=phoneButton(tr("Get %1 for your computer").arg(product),Weight::Quiet,"getDesktop");v->addWidget(get);
    connect(go,&QPushButton::clicked,this,&Welcome::started);
    connect(get,&QPushButton::clicked,this,&Welcome::downloadRequested);
}
}
