#include "computers.h"
#include "language.h"
#include "brand.h"
#include "brandinfo.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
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
constexpr int wordsHigh=66;
}
ComputerCard::ComputerCard(const Saved::Device &device,bool large,QWidget *parent) : QPushButton(parent),device(device),key(device.key),large(large) {
    const bool usable=!key.isEmpty() || !device.place.isEmpty(); // With an address, it says itself what it takes to come in.
    setObjectName("computer");setAccessibleName((usable?tr("Connect to "):"")+device.name);setAutoDefault(false);
    setProperty("large",large);setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    const auto seen=LastSeen::of(key);
    screen=new ScreenView;screen->show(seen.picture);screen->setDim(!usable);
    auto *title=phoneLine(large?"computerName":"rowTitle",device.name);
    about=phoneText(usable?"presence":"note",usable?QString():tr("Needs a new invitation"));about->setWordWrap(false);
    about->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Preferred);
    QStringList known;
    for (const auto &word:{seen.system,LastSeen::when(seen.used)}) if (!word.isEmpty()) known.append(word);
    rest=phoneLine("note",known.isEmpty()?QString():QString::fromUtf8("·  ")+known.join(QString::fromUtf8("  ·  ")));
    auto *more=roundButton([](const ui::Colors &c){return phoneSymbol(PhoneIcon::More,22,c.muted);},tr("More for %1").arg(device.name),"more");
    more->setProperty("weight","bare");
    connect(more,&QPushButton::clicked,this,&ComputerCard::moreRequested);
    auto *lines=new QVBoxLayout;lines->setSpacing(3);
    auto *facts=new QHBoxLayout;facts->setSpacing(6);facts->addWidget(about);facts->addWidget(rest,1);
    lines->addStretch(1);lines->addWidget(title);lines->addLayout(facts);lines->addStretch(1);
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
    for (auto *l:{title,about,rest}) l->setAttribute(Qt::WA_TransparentForMouseEvents);
    // Held still, it shows the same as the dots.
    hold.setSingleShot(true);hold.setInterval(500);
    connect(&hold,&QTimer::timeout,this,[this]{if (isDown()) {held=true;setDown(false);emit moreRequested();}});
}
int ComputerCard::high(int width) const {return large?width*10/16+wordsHigh:78;}
void ComputerCard::resizeEvent(QResizeEvent *event) {
    QPushButton::resizeEvent(event);
    if (!large || event->size().width()==event->oldSize().width()) return;
    screen->setFixedHeight(width()*10/16);setFixedHeight(high(width()));
}
void ComputerCard::setState(Presence::State state) {
    if (key.isEmpty() && device.place.isEmpty()) return;
    about->setText(Presence::labelOf(device,state).text);about->setProperty("status",int(state));
    about->style()->unpolish(about);about->style()->polish(about);
    screen->setDim(state==Presence::Offline || state==Presence::Removed);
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
