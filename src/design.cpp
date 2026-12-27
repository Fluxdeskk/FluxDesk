#include "design.h"
#include "language.h"
#include "brand.h"
#include "brandinfo.h"
#include "log.h"
#ifdef FLUX_MOBILE
#include "phonewidgets.h"
#endif
#include <QApplication>
#include <QAbstractButton>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPointer>
#include <QAbstractItemView>
#include <QAccessible>
#include <QFile>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHash>
#include <QIconEngine>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QProxyStyle>
#include <QSettings>
#include <QStyleHints>
#include <QStyleOption>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>
#include <QWindow>
#include <QStyle>
#include <QRegularExpression>
#include <QtConcurrentRun>
#include <QPushButton>
#include <QSet>
#include <array>
#include <vector>
#include <cmath>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

namespace flux::ui {
namespace {
bool dark=false,strong=false,following=false;
int percent=100;
// A branded build (packaging/brand.py) brings its own accent. Text on it keeps its contrast.
Colors branded(Colors c) {
    if (!*brand::accent) return c;
    const QColor accent(brand::accent);
    const bool night=c.canvas.lightness()<128;
    auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
    const double light=.2126*linear(accent.redF())+.7152*linear(accent.greenF())+.0722*linear(accent.blueF());
    c.accent=c.primary=accent;c.hover=night?accent.lighter(125):accent.darker(115);c.pressed=accent.darker(night?125:135);
    c.primaryEdge=accent.darker(150);
    c.onAccent=light>.179?(night?QColor("#00161b"):c.ink):QColor(Qt::white);
    if (night) {
        c.tint=c.picked=c.sideTint=accent;
        c.tint.setAlpha(qRound(255*.2));c.picked.setAlpha(qRound(255*.13));c.sideTint.setAlpha(qRound(255*.2));
    } else {
        // Deep enough for white text.
        auto deep=accent;
        for (int i=0;i<12 && .2126*linear(deep.redF())+.7152*linear(deep.greenF())+.0722*linear(deep.blueF())>.08;++i) deep=deep.darker(118);
        c.tint=c.sideTint=deep;
        c.picked=c.rollover=c.selected=QColor::fromRgbF(1-(1-accent.redF())*.14,1-(1-accent.greenF())*.14,1-(1-accent.blueF())*.14);
    }
    c.sideAccent=accent.lighter(accent.lightness()<110?190:100);
    return c;
}
// Text reaches 7:1 where it lies, small print and fields 4.5:1, and every line
// around something to click or type in 3:1.
const Colors day=branded({
    .canvasTop="#d2dae6", .canvas="#bac5d6", .top="#ffffff", .surface="#ffffff", .field="#ffffff", .raised="#f4f6fa", .well="#e3e8f0",
    .rollover="#d3dcea", .selected="#bccae0", .border="#93a2b8", .outline="#56657d", .edge="#33415a", .grid="#c3ccda",
    .ink="#03060d", .text="#0f1829", .muted="#33415a", .faint="#4d5b73", .disabled="#6a7890", .onAccent="#ffffff", .onTint="#ffffff",
    .accent="#0a3bb0", .tint="#11244a", .picked="#e3e8f0", .primary="#0c3fbe", .hover="#0a359f", .pressed="#07266f", .primaryEdge="#051c55",
    .green="#04573f", .warning="#7a3500", .red="#971026", .dangerTint="#ffd9df",
    .side="#070b12", .sideText="#e9edf3", .sideMuted="#adb8c7", .sideLine="#2f3a48", .sideHover="#1b2636", .sideTint="#0c3fbe", .sideAccent="#22d3ee",
    .command="#0f1829", .shortcutFill="#e3e8f0", .shortcutEdge="#56657d", .scroll="#7d8ca3", .scrollActive="#33415a"
});
// Black, with the same clear layers as the light theme: charcoal cards that stand
// out of a black window, white text and lines, and a white button for what to do
// next. There is no blue in it. Match the browser surfaces in
// team/appearance.css. Soft fills retain their alpha.
const Colors carbon=branded({
    .canvasTop="#101011", .canvas="#020202", .top="#222225", .surface="#17171a", .field="#050506", .raised="#303035", .well="#0d0d0f",
    .rollover="#3a3a40", .selected="#48484f", .border="#3d3d43", .outline="#8b8b95", .edge="#5a5a62", .grid="#2a2a2e",
    .ink="#ffffff", .text="#f2f2f4", .muted="#c0c0c8", .faint="#9b9ba5", .disabled="#73737d", .onAccent="#000000", .onTint="#ffffff",
    .accent="#ffffff", .tint="#3b3b42", .picked=QColor(255,255,255,qRound(255*.1)), .primary="#ffffff", .hover="#dedee4", .pressed="#bdbdc6", .primaryEdge="#8b8b95",
    .green="#4be3a2", .warning="#ffc94d", .red="#ff97a6", .dangerTint=QColor(255,126,146,qRound(255*.17)),
    .side="#000000", .sideText="#f2f2f4", .sideMuted="#b9b9c2", .sideLine="#2c2c30", .sideHover="#1d1d20", .sideTint="#333339", .sideAccent="#ffffff",
    .command="#f2f2f4", .shortcutFill="#303035", .shortcutEdge="#8b8b95", .scroll="#5a5a62", .scrollActive="#9b9ba5"
});
// For people who need stronger contrast. All text reaches 7:1 and every line 4.5:1.
const Colors dayStrong=branded({
    .canvasTop="#e3e8f0", .canvas="#e3e8f0", .top="#ffffff", .surface="#ffffff", .field="#ffffff", .raised="#ffffff", .well="#ffffff",
    .rollover="#c6d2e6", .selected="#aebedb", .border="#46546c", .outline="#0f1829", .edge="#000000", .grid="#7d8ca3",
    .ink="#000000", .text="#000000", .muted="#1c283d", .faint="#26344e", .disabled="#4d5b73", .onAccent="#ffffff", .onTint="#ffffff",
    .accent="#062c86", .tint="#000000", .picked="#e3e8f0", .primary="#062c86", .hover="#042063", .pressed="#000000", .primaryEdge="#000000",
    .green="#034531", .warning="#5e2800", .red="#7a081a", .dangerTint="#ffd2d9",
    .side="#000000", .sideText="#ffffff", .sideMuted="#dde2ea", .sideLine="#97a2b2", .sideHover="#26344e", .sideTint="#0c3fbe", .sideAccent="#7cebfb",
    .command="#000000", .shortcutFill="#ffffff", .shortcutEdge="#0f1829", .scroll="#46546c", .scrollActive="#000000"
});
const Colors carbonStrong=branded({
    .canvasTop="#000000", .canvas="#000000", .top="#000000", .surface="#000000", .field="#000000", .raised="#161c25", .well="#000000",
    .rollover="#262f3b", .selected="#384454", .border="#97a2b2", .outline="#dde2ea", .edge="#dde2ea", .grid="#6e7988",
    .ink="#ffffff", .text="#ffffff", .muted="#dde2ea", .faint="#c5cdd8", .disabled="#97a2b2", .onAccent="#000000", .onTint="#ffffff",
    .accent="#ffffff", .tint="#3b3b42", .picked="#26262a", .primary="#ffffff", .hover="#dedee4", .pressed="#bdbdc6", .primaryEdge="#dde2ea",
    .green="#7df0c2", .warning="#ffe14d", .red="#ffb1bc", .dangerTint=QColor(253,164,175,qRound(255*.2)),
    .side="#000000", .sideText="#ffffff", .sideMuted="#dde2ea", .sideLine="#97a2b2", .sideHover="#262f3b", .sideTint="#3b3b42", .sideAccent="#ffffff",
    .command="#ffffff", .shortcutFill="#161c25", .shortcutEdge="#dde2ea", .scroll="#97a2b2", .scrollActive="#ffffff"
});
QColor tone(Tone role) {
    const auto &c=colors();
    switch (role) {
    case Tone::Muted: return c.muted;
    case Tone::Accent: return c.accent;
    case Tone::Positive: return c.green;
    case Tone::Danger: return c.red;
    case Tone::OnAccent: return c.onAccent;
    case Tone::OnTint: return c.onTint;
    case Tone::Side: return c.sideMuted;
    case Tone::OnArtwork: return dark?c.accent:c.surface;
    case Tone::Disabled: return c.disabled;
    }
    return c.ink;
}
void draw(QPainter &p,Icon id,const QColor &color) {
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(Qt::NoBrush);
    QPen pen(color,strong?2.2:1.9,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin);
    pen.setMiterLimit(4);p.setPen(pen);
    auto line=[&](double a,double b,double c,double d){p.drawLine(QLineF(a,b,c,d));};
    auto path=[&](std::initializer_list<QPointF> points){
        p.drawPolyline(points.begin(),int(points.size()));
    };
    auto box=[&](double a,double b,double w,double h){p.drawRect(QRectF(a,b,w,h));};
    auto dot=[&](double x,double y,double r=1) {
        p.fillRect(QRectF(x-r,y-r,2*r,2*r),color);
    };
    auto check=[&](){path({{5,12},{10,17},{19,7}});};
    auto arc=[&](double x,double y,double w,double h,int start,int angle){p.drawArc(QRectF(x,y,w,h),start*16,angle*16);};
    auto monitor=[&](){box(2.5,4,19,13);line(12,17,12,20.5);line(8,20.5,16,20.5);};
    switch(id) {
    case Icon::Sun:
        p.drawEllipse(QPointF(12,12),4,4);
        for(int i=0;i<8;++i) {line(12,2,12,4);p.translate(12,12);p.rotate(45);p.translate(-12,-12);}break;
    case Icon::Moon: {
        QPainterPath moon;moon.moveTo(20.8,14.1);moon.cubicTo(18.7,23.3,5.5,23.2,3.3,14.1);
        moon.cubicTo(2,8.8,5.8,3.6,11,3);moon.cubicTo(6,10.4,13.8,18.9,20.8,14.1);
        p.drawPath(moon);break;
    }
    case Icon::History:arc(3,3,18,18,148,-295);path({{3,3.5},{3,8.5},{8,8.5}});path({{12,7.5},{12,12},{15,14}});break;
    case Icon::Recordings:box(2,5,14,14);path({{16,10},{22,6.5},{22,17.5},{16,14}});break;
    case Icon::Search:p.drawEllipse(QPointF(10.5,10.5),7,7);line(16,16,21,21);break;
    case Icon::User:p.drawEllipse(QPointF(12,7),4,4);arc(4,14,16,13,0,180);break;
    case Icon::Users:p.drawEllipse(QPointF(9,7.5),3.6,3.6);arc(2,14,14,12,0,180);
        arc(12,4,7,7,-70,140);arc(10,14,12,12,0,65);break;
    case Icon::Chevron:path({{9,5},{16,12},{9,19}});break;
    case Icon::Inbox:path({{2,13},{5,4},{19,4},{22,13},{22,20},{2,20},{2,13},{8,13},{10,16},{14,16},{16,13},{22,13}});break;
    case Icon::Folder:path({{2,5},{9,5},{11,8},{22,8},{22,20},{2,20},{2,5}});break;
    case Icon::ArrowUp:line(12,20,12,5);path({{6,11},{12,5},{18,11}});break;
    case Icon::File:path({{14,2},{5,2},{5,22},{19,22},{19,7},{14,2},{14,7},{19,7}});break;
    case Icon::Code:path({{8,6},{2,12},{8,18}});path({{16,6},{22,12},{16,18}});line(13.8,4,10.2,20);break;
    case Icon::Terminal:box(2,4,20,16);path({{6,9},{9.5,12},{6,15}});line(12,15.5,17,15.5);break;
    case Icon::Gamepad:
        path({{7,6.5},{17,6.5},{19.5,8.5},{22,17},{20,18.5},{16,14.5},{8,14.5},{4,18.5},{2,17},{4.5,8.5},{7,6.5}});
        line(8.5,8.5,8.5,12);line(6.75,10.25,10.25,10.25);dot(14.5,11);dot(17,9.5);break;
    case Icon::Monitor: monitor();break;
    case Icon::Connect:
        box(2,3,16,12);line(10,15,10,19);line(6,19,12,19);
        p.setBrush(p.pen().color());p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF{{12,9},{23,13.5},{18.7,15.1},{22,19},{20.1,20.7},{16.7,16.8},{15,21}});break;
    case Icon::Share:
        path({{2.5,15},{2.5,20},{21.5,20},{21.5,15}});line(12,15,12,3);
        path({{7,8},{12,3},{17,8}});break;
    case Icon::Settings:
        for(int i=0;i<3;++i){int y=5+7*i,x=i==1?15:8;
            line(3,y,x-3,y);line(x+3,y,21,y);box(x-2.25,y-2.25,4.5,4.5);}break;
    case Icon::Help: {
        box(2.75,2.75,18.5,18.5);
        QPainterPath q;q.moveTo(9,9);q.cubicTo(9,5.4,15,5.4,15,9);q.cubicTo(15,11.7,12,11.1,12,13.6);p.drawPath(q);
        dot(12,17);break;
    }
    case Icon::Shield: {
        QPainterPath q;q.moveTo(12,2);q.lineTo(20,5);q.lineTo(20,11);q.quadTo(20,18,12,22);
        q.quadTo(4,18,4,11);q.lineTo(4,5);q.closeSubpath();p.drawPath(q);
        path({{8.5,11.5},{11,14},{15.7,9.3}});break;
    }
    case Icon::Link: {
        p.save();p.translate(12,12);p.rotate(-45);p.translate(-12,-12);
        arc(1,8,8,8,90,180);line(5,8,10,8);line(5,16,10,16);
        arc(15,8,8,8,-90,180);line(14,8,19,8);line(14,16,19,16);
        line(7.5,12,16.5,12);p.restore();break;
    }
    case Icon::Clipboard:
        path({{8,5},{5,5},{5,21},{19,21},{19,5},{16,5}});box(8.5,2.5,7,5);break;
    case Icon::Copy:
        box(8,8,13,13);path({{4.5,16},{3,16},{3,3},{16,3},{16,4.5}});break;
    case Icon::Arrow: // It points on, which is to the left where people read that way.
        if (QGuiApplication::isRightToLeft()) {line(3,12,21,12);path({{10,5},{3,12},{10,19}});break;}
        line(3,12,21,12);path({{14,5},{21,12},{14,19}});break;
    case Icon::ArrowUpRight: line(5,19,19,5);path({{6,5},{19,5},{19,18}});break;
    case Icon::Refresh:
        arc(3.5,3.5,17,17,24,136);arc(3.5,3.5,17,17,204,136);
        path({{15,9},{20.5,9},{20.5,3.5}});path({{9,15},{3.5,15},{3.5,20.5}});break;
    case Icon::Audio:case Icon::Muted:
        path({{3,9},{7,9},{12,5},{12,19},{7,15},{3,15},{3,9}});
        if (id==Icon::Audio) {arc(8,6.5,9,11,-50,100);arc(5,3,16,18,-48,96);}
        else {line(16,10,21,15);line(21,10,16,15);}break;
    case Icon::Microphone:
        path({{8,4},{10,2},{14,2},{16,4},{16,12},{14,14},{10,14},{8,12},{8,4}});
        arc(5,4,14,14,180,180);line(12,18,12,22);line(9,22,15,22);break;
    case Icon::Mouse:
        path({{5,6},{9,2},{15,2},{19,6},{19,18},{15,22},{9,22},{5,18},{5,6}});line(12,6,12,10);break;
    case Icon::MonitorPair:
        path({{6,15},{2,15},{2,4},{17,4},{17,7}});box(7,9,15,10);line(14.5,19,14.5,21.5);line(11,21.5,18,21.5);break;
    case Icon::Motion:
        path({{13,2},{4,14},{11,14},{10,22},{20,9},{13,9},{13,2}});break;
    case Icon::Weave:
        for(int i=0;i<3;++i) {
            int y=4+i*6;
            path({{2.,y+2.},{7.,y-1.},{17.,y+3.},{22.,y+0.}});
        }break;
    case Icon::Studio:
        p.drawEllipse(QPointF(12,8),5,5);p.drawEllipse(QPointF(8,15),5,5);p.drawEllipse(QPointF(16,15),5,5);break;
    case Icon::Lossless:
        path({{12,2},{22,8},{12,14},{2,8},{12,2}});path({{2,12},{12,18},{22,12}});path({{2,16},{12,22},{22,16}});break;
    case Icon::Check: check();break;
    case Icon::Close: line(5,5,19,19);line(5,19,19,5);break;
    case Icon::Fit:box(2,4,20,16);box(6.5,7.5,11,9);break;
    case Icon::Full:
        for(int i=0;i<4;++i){path({{3,9},{3,3},{9,3}});p.translate(12,12);p.rotate(90);p.translate(-12,-12);}break;
    case Icon::Window:box(3,4,18,16);line(3,9,21,9);break;
    case Icon::Stats:line(4,19,4,13);line(9,19,9,8);line(14,19,14,11);line(19,19,19,4);break;
    case Icon::Exit:arc(3.4,3.4,17.2,17.2,125,290);line(12,2,12,11);break;
    case Icon::Globe:p.drawEllipse(QPointF(12,12),9.5,9.5);p.drawEllipse(QPointF(12,12),4,9.5);line(3,12,21,12);break;
    case Icon::Down:path({{5,9},{12,16},{19,9}});break;
    case Icon::Minus:line(5,12,19,12);break;
    case Icon::Plus:line(5,12,19,12);line(12,5,12,19);break;
    case Icon::Clock:p.drawEllipse(QPointF(12,12),9.3,9.3);path({{12,6.5},{12,12},{16,14}});break;
    case Icon::Keyboard:box(2,5,20,14);
        for(int i=5;i<20;i+=3) {dot(i,9,.8);dot(i,12,.8);}line(8,15.5,16,15.5);break;
    case Icon::Lock:box(5,10,14,11);arc(8,2,8,10,0,180);line(8,7,8,10);line(16,7,16,10);line(12,14,12,17);break;
    case Icon::Alert:path({{12,3},{22,21},{2,21},{12,3},{22,21}});line(12,10,12,14.5);dot(12,17.8,1.05);break;
    case Icon::Reset:arc(4,4,16,16,138,-300);path({{3,3},{3,9},{9,9}});break;
    case Icon::Pan:line(3,12,21,12);line(12,3,12,21);path({{9,6},{12,3},{15,6}});path({{9,18},{12,21},{15,18}});break;
    case Icon::Eye:case Icon::Hide: {
        QPainterPath q;q.moveTo(2,12);q.quadTo(12,-2,22,12);q.quadTo(12,26,2,12);p.drawPath(q);
        p.drawEllipse(QPointF(12,12),3,3);
        if (id==Icon::Hide) line(3,3,21,21);break;
    }
    case Icon::Home:path({{3,11},{12,3.5},{21,11}});path({{5.5,9.5},{5.5,20.5},{18.5,20.5},{18.5,9.5}});path({{10,20},{10,14},{14,14},{14,20}});break;
    case Icon::More:dot(5,12,1.7);dot(12,12,1.7);dot(19,12,1.7);break;
    case Icon::Key:box(3.5,12,8.5,8.5);line(12,12,20,4);line(17,6.5,20,9.5);line(14,9.5,16.3,11.8);break;
    case Icon::Wifi:arc(1,5,22,22,45,90);arc(5,9.5,14,14,45,90);dot(12,18,1.6);break;
    case Icon::Accessibility:box(2.5,2.5,19,19);dot(12,7,1.5);line(7,10.3,17,10.3);line(12,10.3,12,13.5);
        line(12,13.5,9.3,18);line(12,13.5,14.7,18);break;
    case Icon::Sliders:line(6,3,6,9);line(6,14,6,21);line(3.5,11.5,8.5,11.5);line(12,3,12,5);line(12,10,12,21);line(9.5,7.5,14.5,7.5);
        line(18,3,18,13);line(18,18,18,21);line(15.5,15.5,20.5,15.5);break;
    case Icon::Trash:line(3.5,6,20.5,6);path({{8.5,6},{9.5,3},{14.5,3},{15.5,6}});path({{5.5,6},{6.5,21},{17.5,21},{18.5,6}});line(10,10,10,17);line(14,10,14,17);break;
    case Icon::Pencil:path({{4,20},{5,15},{16,4},{20,8},{9,19},{4,20}});line(13.5,6.5,17.5,10.5);break;
    case Icon::Star:case Icon::Starred:
        if (id==Icon::Starred) p.setBrush(p.pen().color());
        p.drawPolygon(QPolygonF(QList<QPointF>{{12,3},{14.4,9.3},{21,9.6},{15.8,13.7},{17.6,20.2},{12,16.5},{6.4,20.2},{8.2,13.7},{3,9.6},{9.6,9.3}}));break;
    case Icon::Tag:path({{3,12},{12,3},{21,3},{21,12},{12,21},{3,12}});dot(16.3,7.7,1.4);break;
    case Icon::Bolt:path({{13,2},{4,14},{11,14},{10,22},{20,9},{13,9},{13,2}});break;
    case Icon::Phone:box(6.5,2,11,20);line(10.5,18.5,13.5,18.5);break;
    case Icon::Hand: // Four fingers, a thumb and the palm.
        path({{7,13},{7,5},{10,5},{10,3},{13,3},{13,4},{16,4},{16,6},{19,6},{19,17},{15,22},{9,22},{3,15},{5,12},{7,14}});
        line(10,5,10,11);line(13,4,13,11);line(16,6,16,11);break;
    case Icon::Camera:box(2.5,6,13,12);path({{15.5,10.5},{21.5,7},{21.5,17},{15.5,13.5}});break;
    }
}
// Buttons, menu actions and already-open viewers keep their icons when the
// user switches themes. Resolve the color at paint time for all of them.
class GlyphEngine final : public QIconEngine {
public:
    GlyphEngine(Icon icon,Tone normal,Tone active,bool behind=false):id(icon),off(normal),on(active),behind(behind) {}
    QIconEngine *clone() const override {return new GlyphEngine(id,off,on,behind);}
    void paint(QPainter *p,const QRect &rect,QIcon::Mode mode,QIcon::State state) override {
        auto size=qMin(rect.width(),rect.height());
        p->save();p->translate(rect.x()+(behind?rect.width()-size:0),rect.y()+(rect.height()-size)/2.);
        p->scale(size/24.,size/24.);
        // A chosen row of a list has a deep fill.
        draw(*p,id,tone(mode==QIcon::Disabled?Tone::Disabled:mode==QIcon::Selected?Tone::OnTint:state==QIcon::On?on:off));
        p->restore();
    }
    QPixmap pixmap(const QSize &size,QIcon::Mode mode,QIcon::State state) override {
        QPixmap image(size);image.fill(Qt::transparent);QPainter painter(&image);
        paint(&painter,image.rect(),mode,state);return image;
    }
private:
    Icon id;
    Tone off,on;
    bool behind;
};
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS) && !defined(FLUX_MOBILE)
#define FLUX_FRAMES // The system draws the frame, and frameWindow() makes it fit.
bool ownFrame() {return QStringList{"windows","cocoa"}.contains(QGuiApplication::platformName());}
#endif
// Shadows. Style sheets have none, and QGraphicsDropShadowEffect paints the
// whole widget through a picture every time, which is slow and makes text soft.
// Here the surface that something lies on paints the shadow, after its own
// background and before what lies on it.
struct Cast {int blur,drop,less;QColor color;}; // `less` than the box it belongs to, on every side.
QVector<Cast> casts(Depth depth) {
    if (strong && depth!=Depth::Overlay) return {}; // Its strong lines say it already.
    const auto deep=[](int alpha){return dark?QColor(0,0,0,alpha):QColor(9,18,40,alpha);};
    auto glow=colors().primary;glow.setAlpha(dark?70:92);
    switch (depth) {
    case Depth::Control: return {{4,1,0,deep(dark?150:36)}};
    case Depth::Key: return {{4,1,0,deep(dark?170:60)},{16,7,4,dark?deep(210):glow}}; // A white button needs no glow.
    case Depth::Card: return {{3,1,0,deep(dark?190:44)},{26,12,8,deep(dark?235:74)}};
    case Depth::Overlay: return {{4,1,0,deep(120)},{36,14,4,deep(dark?235:150)}};
    }
    return {};
}
// Four corners and the lines between them, in the pixels of the screen. Only
// what lies outside the box is ever seen.
struct Patch {QImage image;int reach=0;};
QHash<quint64,Patch> patches;
const Patch &patch(Depth depth,qreal ratio) {
    auto &made=patches[quint64(depth)<<32|quint32(qRound(ratio*1000))];
    if (!made.image.isNull()) return made;
    const auto parts=casts(depth);
    for (const auto &c:parts) made.reach=qMax(made.reach,qCeil((c.blur+c.drop)*ratio));
    const int reach=made.reach,side=4*reach+1;
    QVector<std::array<double,4>> sum(side*side,{0,0,0,0});
    for (const auto &c:parts) {
        // A box behind frosted glass: the same soft step on every side.
        const double soft=qMax(.5,c.blur*ratio/2)*M_SQRT2;
        const double inset=c.less*ratio,length=side-2*reach-2*inset;
        const auto step=[&](double at,double from){return .5*(std::erf((at-from-inset)/soft)-std::erf((at-from-inset-length)/soft));};
        std::vector<double> across(side),down(side);
        for (int i=0;i<side;++i) {across[i]=step(i+.5,reach);down[i]=step(i+.5,reach+c.drop*ratio);}
        for (int y=0;y<side;++y) for (int x=0;x<side;++x) {
            const double a=c.color.alphaF()*across[x]*down[y];
            auto &at=sum[y*side+x];
            const double rgb[]={c.color.redF(),c.color.greenF(),c.color.blueF()};
            for (int i=0;i<3;++i) at[i]=rgb[i]*a+at[i]*(1-a);
            at[3]=a+at[3]*(1-a);
        }
    }
    made.image=QImage(side,side,QImage::Format_ARGB32_Premultiplied);
    for (int y=0;y<side;++y) {
        auto *line=reinterpret_cast<QRgb *>(made.image.scanLine(y));
        for (int x=0;x<side;++x) {
            const auto &at=sum[y*side+x];
            line[x]=qRgba(qRound(at[0]*255),qRound(at[1]*255),qRound(at[2]*255),qRound(at[3]*255));
        }
    }
    return made;
}
void paintShadow(QPainter &p,const QRect &box,Depth depth) {
    if (box.isEmpty() || casts(depth).isEmpty()) return;
    const qreal ratio=p.device()->devicePixelRatioF();
    const auto &from=patch(depth,ratio);
    const int out=from.reach,beyond=qCeil(out/ratio),side=from.image.width();
    p.save();
    p.setClipRegion(QRegion(box.adjusted(-beyond,-beyond,beyond,beyond))-box.adjusted(1,1,-1,-1),Qt::IntersectClip);
    p.scale(1/ratio,1/ratio);
    const int left=qRound(box.left()*ratio),top=qRound(box.top()*ratio);
    const int width=qRound((box.left()+box.width())*ratio)-left,height=qRound((box.top()+box.height())*ratio)-top;
    // A small box has less room for the inner half of the corners.
    const int in=qMin(out,(qMin(width,height)-1)/2),corner=out+in,wide=width-2*in,tall=height-2*in;
    const int x[]={left-out,left+in,left+width-in},y[]={top-out,top+in,top+height-in};
    const int w[]={corner,wide,corner},h[]={corner,tall,corner};
    const int at[]={0,corner,side-corner},cut[]={corner,1,corner};
    for (int row=0;row<3;++row) for (int column=0;column<3;++column)
        if (row!=1 || column!=1)
            p.drawImage(QRect(x[column],y[row],w[column],h[row]),from.image,QRect(at[column],at[row],cut[column],cut[row]));
    p.restore();
}
class Shadows final : public QObject {
public:
    static Shadows &here() {
        static QPointer<Shadows> one;
        if (!one) one=new Shadows;
        return *one;
    }
    void add(QWidget *widget,Depth depth) {
        const bool known=lifted.contains(widget);
        lifted[widget]=depth;
        if (!known) {watch(widget);settle(widget);}
    }
    bool eventFilter(QObject *object,QEvent *event) override {
        switch (event->type()) {
        case QEvent::Paint:
            if (above.contains(object)) paint(static_cast<QWidget *>(object),static_cast<QPaintEvent *>(event)->region());
            break;
        case QEvent::Show:case QEvent::ParentChange:
            if (lifted.contains(object)) settle(static_cast<QWidget *>(object));
            [[fallthrough]];
        case QEvent::Hide:case QEvent::Move:case QEvent::Resize:case QEvent::EnabledChange:
            if (auto *surface=below.value(object).data()) surface->update();
            break;
        default:break;
        }
        return false;
    }
private:
    Shadows():QObject(qApp) {}
    void watch(QObject *object) {
        if (watched.contains(object)) return;
        watched.insert(object);
        object->installEventFilter(this);
        connect(object,&QObject::destroyed,this,[this](QObject *gone){
            watched.remove(gone);lifted.remove(gone);below.remove(gone);above.remove(gone);
            for (auto &list:above) list.removeAll(static_cast<QWidget *>(gone));
        });
    }
    // The nearest widget around it with a background of its own. What lies
    // between them may be too tight for the shadow, and moves it along.
    void settle(QWidget *widget) {
        QWidgetList between;
        auto *at=widget->parentWidget();
        while (at && !at->isWindow() && !at->testAttribute(Qt::WA_StyledBackground) && !at->autoFillBackground()
               && !at->testAttribute(Qt::WA_OpaquePaintEvent)) {
            auto *port=at->parentWidget();
            // A scroll area cuts off whatever its content paints beyond it.
            if (auto *area=qobject_cast<QAbstractScrollArea *>(port->parentWidget());area && area->viewport()==port) break;
            between.append(at);at=port;
        }
        for (auto &list:above) list.removeAll(widget);
        below.remove(widget);
        if (!at) return;
        above[at].append(widget);watch(at);
        for (auto *w:between+QWidgetList{widget}) {below[w]=at;watch(w);}
        at->update();
    }
    void paint(QWidget *surface,const QRegion &dirty) {
        QPainter p(surface);
        for (auto *w:above.value(surface)) {
            if (!w->isVisibleTo(surface)) continue;
            const QRect box(w->mapTo(surface,QPoint()),w->size());
            if (!dirty.intersects(box.adjusted(-shadowRoom*2,-shadowRoom*2,shadowRoom*2,shadowRoom*2))) continue;
            const auto depth=lifted.value(w,Depth::Control);
            if (depth==Depth::Card || w->isEnabled()) paintShadow(p,box,depth); // What cannot be pressed lies flat.
        }
    }
    QSet<QObject *> watched;
    QHash<QObject *,Depth> lifted;
    QHash<QObject *,QPointer<QWidget>> below; // The surface, for what lies on it and what lies between.
    QHash<QObject *,QWidgetList> above;       // What lies on a surface.
};
// Over the picture of a session nobody else paints, so the shadow is a widget.
class Halo final : public QWidget {
public:
    explicit Halo(QWidget *over):QWidget(over->parentWidget()),over(over) {
        setAttribute(Qt::WA_TransparentForMouseEvents);setFocusPolicy(Qt::NoFocus);
        over->installEventFilter(this);
        connect(over,&QObject::destroyed,this,&QObject::deleteLater);
        follow();
    }
    bool eventFilter(QObject *,QEvent *event) override {
        switch (event->type()) {
        case QEvent::Move:case QEvent::Resize:case QEvent::Show:case QEvent::Hide:case QEvent::ZOrderChange: follow();break;
        default:break;
        }
        return false;
    }
protected:
    void paintEvent(QPaintEvent *) override {
        // Kept, as the picture below can change with every frame.
        const auto ratio=devicePixelRatioF();const auto pixels=(QSizeF(size())*ratio).toSize();
        if (drawn.size()!=pixels || look!=dark+2*strong) {
            look=dark+2*strong;drawn=QPixmap(pixels);drawn.setDevicePixelRatio(ratio);drawn.fill(Qt::transparent);
            QPainter once(&drawn);paintShadow(once,rect().adjusted(room,room,-room,-room),Depth::Overlay);
        }
        QPainter(this).drawPixmap(0,0,drawn);
    }
private:
    QPixmap drawn;
    int look=-1;
    static constexpr int room=50;
    void follow() {
        setGeometry(over->geometry().adjusted(-room,-room,room,room));
        setVisible(!over->isHidden());
        stackUnder(over);
    }
    QWidget *over;
};
// What theme.qss draws as raised throws a shadow.
void liftByName(QWidget *widget) {
    const auto name=widget->objectName();
    if (qobject_cast<QPushButton *>(widget)) {
        if (widget->parentWidget() && widget->parentWidget()->objectName()=="sessionMenu") return; // Rows of a list.
        static const QSet<QString> flat{"nav","help","library","teamSpace","link","quiet","dismiss","step","paste","segment","theme","section",
            "workspace","agents","updates","soft","activeSessions","sessionOptions","mirrorBadge","micBadge","camBadge","userBadge"};
        if (!flat.contains(name)) Shadows::here().add(widget,name=="primary"?Depth::Key:Depth::Control);
    } else if (qobject_cast<QFrame *>(widget) && QStringList{"panel","card","sshCard"}.contains(name)) Shadows::here().add(widget,Depth::Card);
    else if (name=="display" || name=="themeSwitch" || qobject_cast<QComboBox *>(widget)) Shadows::here().add(widget,Depth::Control);
}
// A form puts the name of a field near its top. It belongs beside the middle.
void centerInForm(QLabel *label) {
    if (!label->parentWidget() || label->buddy()->sizeHint().height()>dp(60)) return;
    for (auto *form:label->parentWidget()->findChildren<QFormLayout *>()) {
        int row=-1;auto role=QFormLayout::FieldRole;
        form->getWidgetPosition(label,&row,&role);
        if (row>=0 && role==QFormLayout::LabelRole) label->setSizePolicy(label->sizePolicy().horizontalPolicy(),QSizePolicy::Expanding);
    }
}
// Fusion's native checkbox outline disappears against the dark fields.
class Style final : public QProxyStyle {
public:
    Style():QProxyStyle("Fusion") {}
    QIcon standardIcon(StandardPixmap which,const QStyleOption *option,const QWidget *widget) const override {
        if (which==SP_LineEditClearButton) return glyph(Icon::Close);
        return QProxyStyle::standardIcon(which,option,widget);
    }
    void polish(QWidget *widget) override {
        QProxyStyle::polish(widget);
#ifndef FLUX_MOBILE
        liftByName(widget);
        if (auto *label=qobject_cast<QLabel *>(widget);label && label->buddy()) centerInForm(label);
#endif
#ifdef FLUX_FRAMES
        if (widget->isWindow() && ownFrame()) widget->installEventFilter(this);
#endif
    }
#ifdef FLUX_FRAMES
    void unpolish(QWidget *widget) override {
        widget->removeEventFilter(this);
        QProxyStyle::unpolish(widget);
    }
    bool eventFilter(QObject *object,QEvent *event) override {
        const auto type=event->type();
        if (type==QEvent::Show || type==QEvent::WinIdChange || type==QEvent::WindowStateChange) {
            auto *window=qobject_cast<QWidget *>(object);
            frameWindow(window);
            // The system builds a new title bar on the way out of full screen.
            if (type==QEvent::WindowStateChange) QTimer::singleShot(1500,window,[window]{if (window->isVisible()) frameWindow(window);});
        }
        return QProxyStyle::eventFilter(object,event);
    }
#endif
    void drawPrimitive(PrimitiveElement element,const QStyleOption *opt,QPainter *p,const QWidget *w) const override {
        if (element==PE_FrameFocusRect) {
            // A clear ring for people who use the keyboard. A click shows none.
            if (!(opt->state & State_KeyboardFocusChange)) return;
            const bool button=w && w->inherits("QPushButton");
            const auto name=button?w->objectName():QString();
            const auto *push=button?static_cast<const QPushButton *>(w):nullptr;
            const bool beside=button && w->parentWidget() && w->parentWidget()->objectName()=="side";
            const bool filled=name=="primary" || (push && push->isDefault() && qobject_cast<QDialogButtonBox *>(w->parentWidget()));
            const bool chosen=QStringList{"soft","paste","activeSessions"}.contains(name) || (push && push->isChecked() && QStringList{"segment","theme","section"}.contains(name));
            // Inside the edge, so that it also shows where the edge has its color.
            const QRectF area=button?QRectF(w->rect()).adjusted(4,4,-4,-5):QRectF(opt->rect).adjusted(1,1,-1,-1);
            p->save();p->setBrush(Qt::NoBrush);
            p->setPen(QPen(beside?colors().sideAccent:filled?colors().onAccent:chosen?colors().onTint:colors().accent,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));
            p->drawRect(area);
            p->restore();return;
        }
        if (element!=PE_IndicatorCheckBox) return QProxyStyle::drawPrimitive(element,opt,p,w);
        if (opt->rect.isEmpty()) return;
        const auto &c=colors();
        bool checked=opt->state & (State_On|State_NoChange);
        bool enabled=opt->state & State_Enabled;
        bool focus=opt->state & (State_MouseOver|State_HasFocus);
        QColor stroke=!enabled?c.border:checked?c.primary:focus?c.accent:c.outline;
        p->save();p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(stroke,strong?2:1.5,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p->setBrush(checked?stroke:enabled?c.field:c.canvas);
        p->drawRect(QRectF(opt->rect).adjusted(1,1,-1,-1));
        if (checked) {
            p->translate(opt->rect.topLeft());p->scale(opt->rect.width()/24.,opt->rect.height()/24.);
            draw(*p,opt->state & State_NoChange?Icon::Minus:Icon::Check,enabled?c.onAccent:c.muted);
        }
        p->restore();
    }
};
}
#ifdef Q_OS_WIN
void frameWindow(QWidget *widget) {
    if (!widget || !widget->isWindow() || !widget->internalWinId()) return;
    // Windows handles the outer frame independently of the Qt stylesheet.
    // Earlier versions ignore unsupported attributes.
    const auto handle=reinterpret_cast<HWND>(widget->internalWinId());
    // Square, like everything inside.
    const DWM_WINDOW_CORNER_PREFERENCE corners=DWMWCP_DONOTROUND;
    // Dark like the side bar, in every theme. Windows 11 also takes the exact colors.
    const BOOL nightTitle=TRUE;
    DwmSetWindowAttribute(handle,DWMWA_WINDOW_CORNER_PREFERENCE,&corners,sizeof corners);
    DwmSetWindowAttribute(handle,DWMWA_USE_IMMERSIVE_DARK_MODE,&nightTitle,sizeof nightTitle);
    const auto exact=[](const QColor &c){return RGB(c.red(),c.green(),c.blue());};
    constexpr DWORD borderColor=34,captionColor=35,textColor=36; // DWMWA_..., newer than some SDKs.
    const COLORREF line=exact(colors().sideLine),bar=exact(colors().side),words=exact(colors().sideText);
    DwmSetWindowAttribute(handle,borderColor,&line,sizeof line);
    DwmSetWindowAttribute(handle,captionColor,&bar,sizeof bar);
    DwmSetWindowAttribute(handle,textColor,&words,sizeof words);
}
#endif
const Colors &colors() {return strong?(dark?carbonStrong:dayStrong):dark?carbon:day;}
bool darkMode() {return dark;}
bool highContrast() {return strong;}
int textSize() {return percent;}
int dp(double pixels) {return qRound(pixels*percent/100);}
QString plainTip(const QString &text) {return Qt::mightBeRichText(text)?"<span>"+text.toHtmlEscaped()+"</span>":text;}
QFont font(int pixels,QFont::Weight weight) {
    QFont f=QApplication::font();f.setPixelSize(dp(pixels));f.setWeight(weight);
    return f;
}
QFont monoFont(int pixels,QFont::Weight weight) {
    auto f=QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setFamilies(QStringList{"Geist Mono"}+f.families());f.setStyleHint(QFont::Monospace);
    if (pixels) f.setPixelSize(dp(pixels));
    f.setWeight(weight);
    return f;
}
QFont figures(QFont f) {
#if QT_VERSION >= QT_VERSION_CHECK(6,7,0)
    f.setFeature(QFont::Tag("tnum"),1);
#endif
    return f;
}
void lift(QWidget *widget,Depth depth) {
    if (depth==Depth::Overlay) new Halo(widget);
    else Shadows::here().add(widget,depth);
}
#ifndef FLUX_MOBILE
// One typeface on every system. Letters it lacks come from the system's own.
static void loadTypeface() {
    static bool loaded=false;
    if (std::exchange(loaded,true)) return;
    for (const auto *cut:{"Geist-Regular","Geist-Medium","Geist-SemiBold","Geist-Bold","GeistMono-Regular","GeistMono-SemiBold"})
        if (QFontDatabase::addApplicationFont(QString(":/ui/fonts/%1.ttf").arg(cut))<0) {
            qCWarning(lcApp)<<"Could not load the typeface"<<cut<<". The system's own takes its place.";
            return;
        }
    auto f=QApplication::font();
    f.setFamilies(QStringList{"Geist"}+f.families());
    QApplication::setFont(f);
}
#endif
static void fit(QWidget *widget) {
    if (const auto at=widget->property("fixedAt");at.isValid()) {
        const auto size=at.toSize();
        if (int width=dp(size.width())) {
            // The widths suit English. Other languages can need more for the same words.
            if (Language::current()!="en") {
                widget->ensurePolished();
                if (auto *button=qobject_cast<QPushButton *>(widget);button && !button->text().isEmpty()) width=qMax(width,button->sizeHint().width());
                else if (qobject_cast<QComboBox *>(widget)) width=qBound(width,widget->sizeHint().width(),dp(250));
                else if (widget->objectName()=="segments") {
                    int all=8;
                    for (auto *b:widget->findChildren<QPushButton *>()) {b->ensurePolished();all+=b->sizeHint().width();}
                    width=qBound(width,all,dp(430));
                }
            }
            widget->setFixedWidth(width);
        }
        if (size.height()) widget->setFixedHeight(dp(size.height()));
    }
    if (const auto at=widget->property("iconAt");at.isValid())
        if (auto *button=qobject_cast<QAbstractButton *>(widget)) button->setIconSize({dp(at.toSize().width()),dp(at.toSize().height())});
}
void fix(QWidget *widget,int width,int height) {
    widget->setProperty("fixedAt",QSize(width,height));
    fit(widget);
}
void fitHeight(QWidget *window,int least) {
    auto *layout=window->layout();
    if (!layout) return;
    for (auto *w:window->findChildren<QWidget *>()) w->ensurePolished();
    layout->invalidate();layout->activate();
    const int need=layout->hasHeightForWidth()?layout->totalHeightForWidth(window->width()):layout->totalSizeHint().height();
    const auto *screen=window->screen();
    window->resize(window->width(),qMin(qMax(need,least),screen?screen->availableGeometry().height()-80:need));
}
void fixIcon(QAbstractButton *button,int size,int width) {
    button->setProperty("iconAt",QSize(width?width:size,size));
    fit(button);
}
namespace {
bool asking() {return QThread::currentThread()->loopLevel()>1 || QApplication::activeModalWidget();}
// What waits for an answer to be given.
class Leftovers final : public QTimer {
    QList<QPointer<QWidget>> parts;
public:
    explicit Leftovers(QObject *parent):QTimer(parent) {
        setInterval(150);
        callOnTimeout(this,[this]{
            if (asking()) return;
            stop();
            // Not deleteLater(), which counts only once.
            for (const auto &part:std::exchange(parts,{})) delete part.data();
        });
    }
    void keep(QWidget *part) {if (!parts.contains(part)) parts.append(part);start();}
};
Leftovers *leftovers() {
    static QPointer<Leftovers> all;
    if (!all) all=new Leftovers(qApp);
    return all;
}
// The same for every window that is closed or deleted while a question is open
// in it, also by Qt: its own file window asks before it replaces a file, and
// goes on afterwards.
class KeepAsked final : public QObject {
public:
    using QObject::QObject;
private:
    bool eventFilter(QObject *object,QEvent *event) override {
        if (event->type()!=QEvent::DeferredDelete || !object->isWidgetType() || QThread::currentThread()->loopLevel()<2) return false;
        if (!qobject_cast<QDialog *>(object) && !object->findChild<QDialog *>()) return false;
        leftovers()->keep(static_cast<QWidget *>(object));
        return true;
    }
};
}
void discard(QWidget *part) {
    if (!part) return;
    part->hide();
    if (!asking()) return part->deleteLater();
    part->setParent(nullptr);
    leftovers()->keep(part);
}
void silenceDialogs(QWidget *window) {
    const auto all=window->findChildren<QDialog *>();
    for (auto *dialog:all) dialog->blockSignals(true);
    if (!asking()) return;
    for (auto *dialog:all) {
        // Those inside of another one go with it.
        bool inside=false;
        for (auto *p=dialog->parentWidget();p && p!=window && !inside;p=p->parentWidget()) inside=qobject_cast<QDialog *>(p);
        if (!inside && dialog->isVisible()) discard(dialog);
    }
}
void announce(QWidget *where,const QString &text) {
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    if (!where || text.isEmpty() || !QAccessible::isActive()) return;
    QAccessibleAnnouncementEvent event(where,text);
    QAccessible::updateAccessibility(&event);
#else
    Q_UNUSED(where);Q_UNUSED(text);
#endif
}
QPixmap symbol(Icon id,int size,QColor color) {
    QPixmap pm(size*3,size*3);pm.fill(Qt::transparent);
    QPainter p(&pm);p.scale(pm.width()/24.,pm.height()/24.);draw(p,id,color);p.end();
    pm.setDevicePixelRatio(3);return pm;
}
QIcon glyph(Icon id,Tone normal,Tone active) {
    return QIcon(new GlyphEngine(id,normal,active));
}
QIcon trailing(Icon id,Tone tone) {
    return QIcon(new GlyphEngine(id,tone,tone,true));
}
QPixmap logo(int height,bool onDark) {
    QPixmap pm(qCeil(logoWidth*height/96)*3,height*3);pm.fill(Qt::transparent);
    QPainter p(&pm);p.scale(height/32.,height/32.);
    drawLogo(p,onDark?QColor(Qt::white):brandInk,dark?QColor(Qt::white):onDark?brandBlue:brandDeep);
    p.end();pm.setDevicePixelRatio(3);return pm;
}
Combo::Combo(QWidget *parent) : QComboBox(parent) {
    setCursor(Qt::PointingHandCursor);
    // Takes any room there is. Ignored would tell a row that it needs none, and what comes next would cover it.
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    setSizeAdjustPolicy(AdjustToMinimumContentsLengthWithIcon);
    view()->setTextElideMode(Qt::ElideMiddle);
    setFocusPolicy(Qt::StrongFocus);
}
void Combo::paintEvent(QPaintEvent *event) {
    QComboBox::paintEvent(event);
    QPainter p(this);
    const double size=dp(16);
    p.translate(isRightToLeft()?13:width()-size-13,(height()-size)/2.);p.scale(size/24,size/24);
    draw(p,Icon::Down,isEnabled()?colors().muted:colors().disabled);
}
void Combo::wheelEvent(QWheelEvent *event) {
    if (hasFocus()) QComboBox::wheelEvent(event); else event->ignore();
}
Switch::Switch(const QString &name):QCheckBox(name) {
    setAccessibleName(name);setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
}
void Switch::paintEvent(QPaintEvent *) {
    const auto &c=colors();
    QPainter p(this);
    auto f=font();f.setWeight(QFont::DemiBold);p.setFont(f);
    const int w=dp(40),h=dp(22),gap=dp(4);
    const bool on=isChecked(),over=underMouse() && isEnabled();
    p.setPen(!isEnabled()?c.disabled:over?c.accent:c.ink);
    p.drawText(QRectF(0,0,width()-w-10,height()),Qt::AlignVCenter|Qt::AlignLeft|Qt::TextSingleLine,
               p.fontMetrics().elidedText(text(),Qt::ElideRight,width()-w-10));
    // On is a filled track with the block on the right. Off is hollow with it
    // on the left, so color is not needed.
    const QRect track(width()-w-2,(height()-h)/2,w,h);
    const QColor edge=!isEnabled()?c.border:over?c.accent:on?c.primaryEdge:c.outline;
    p.fillRect(track,edge);
    p.fillRect(track.adjusted(1,1,-1,-1),!isEnabled()?c.canvas:on?(over?c.hover:c.primary):c.well);
    const int side=h-2*gap;
    p.fillRect(QRect(on?track.right()+1-gap-side:track.left()+gap,track.top()+gap,side,side),
               !isEnabled()?c.disabled:on?c.onAccent:over?c.accent:c.muted);
    if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange)) {
        p.setPen(QPen(c.accent,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.setBrush(Qt::NoBrush);
        p.drawRect(track.adjusted(-1,-2,2,3));
    }
}
// The night picture has a blue cabin and river. The dark theme is black, so
// they turn gray, and the warm light in the windows stays.
static QImage withoutBlue(QImage image) {
    image=image.convertToFormat(QImage::Format_RGB32);
    for (int y=0;y<image.height();++y) {
        auto *line=reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x=0;x<image.width();++x)
            if (const auto c=line[x];qBlue(c)>qRed(c)) {const int gray=qGray(c);line[x]=qRgb(gray,gray,gray);}
    }
    return image;
}
// Decode each theme once, only when used, and share the result with thumbnails.
static QFuture<QImage> &loadArtwork() {
    if (dark) {
        static auto nightArt=QtConcurrent::run([]{return withoutBlue(QImage(":/ui/alpine-night.png"));});
        return nightArt;
    }
    static auto future=QtConcurrent::run([]{return QImage(":/ui/alpine.png");});
    return future;
}
QImage artwork() {return loadArtwork().result();}
Landscape::Landscape(QWidget *parent,bool banner):QWidget(parent),banner(banner) {
    setSizePolicy(QSizePolicy::Ignored,banner?QSizePolicy::Fixed:QSizePolicy::Ignored);
    if (!banner) setAccessibleName(tr("Alpine cable car"));
}
void Landscape::paintEvent(QPaintEvent *) {
    const auto image=artwork();
    QPainter p(this);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (image.isNull()) p.fillRect(rect(),colors().primary);
    else {
        QRectF crop(QPointF(),QSizeF(size()).scaled(image.size(),Qt::KeepAspectRatio));
        crop.moveCenter(QRectF(image.rect()).center());
        // The peak and the cabin on its cable.
        if (banner) crop.moveTop(qBound(0.,image.height()*.374-crop.height()/2,image.height()-crop.height()));
        p.drawImage(QRectF(rect()),image,crop);
    }
    if (!banner) return;
    if (isRightToLeft()) {p.translate(width(),0);p.scale(-1,1);} // The text is on the right then.
    // White text on the left keeps at least 7:1 over snow and sky.
    QLinearGradient shade(0,0,width(),0);
    const QColor deep=dark?QColor(3,3,4):QColor(5,14,34);
    for (const auto &[at,alpha]:std::initializer_list<std::pair<double,int>>{{0,244},{.42,214},{.72,56},{1,0}})
        shade.setColorAt(at,QColor(deep.red(),deep.green(),deep.blue(),strong && at<.7?252:alpha));
    p.fillRect(rect(),shade);
    p.setPen(colors().border);p.drawRect(rect().adjusted(0,0,-1,-1));
}
static void applyTheme(bool useDark) {
    dark=useDark;patches.clear();
#if defined(Q_OS_WIN) && QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    // Qt's Windows backend reapplies the native border when it processes
    // ApplicationPaletteChange. Keep its scheme in sync with our palette.
    if (QGuiApplication::platformName()=="windows") {
        if (following) qApp->styleHints()->unsetColorScheme();
        else qApp->styleHints()->setColorScheme(dark?Qt::ColorScheme::Dark:Qt::ColorScheme::Light);
    }
#endif
#ifndef FLUX_MOBILE
    loadArtwork(); // The phone app has none.
#endif
#ifndef Q_OS_MACOS
    qApp->setWindowIcon(mark()); // A Mac shows the icon of the bundle, in the shape of its neighbors.
#endif
    const auto &c=colors();
    QPalette pal;
    pal.setColor(QPalette::Window,c.surface);
    pal.setColor(QPalette::Button,c.field);
    pal.setColor(QPalette::Base,c.field);
    pal.setColor(QPalette::AlternateBase,c.canvas);
    pal.setColor(QPalette::Mid,c.outline);
    pal.setColor(QPalette::Light,c.border);
    pal.setColor(QPalette::Dark,c.muted);
    for (auto role:{QPalette::Text,QPalette::WindowText,QPalette::ButtonText}) {
        pal.setColor(role,c.ink);pal.setColor(QPalette::Disabled,role,c.disabled);
    }
    pal.setColor(QPalette::Highlight,c.primary);pal.setColor(QPalette::HighlightedText,c.onAccent);
    pal.setColor(QPalette::PlaceholderText,c.faint);pal.setColor(QPalette::Link,c.accent);
    pal.setColor(QPalette::ToolTipBase,dark?c.raised:c.ink);pal.setColor(QPalette::ToolTipText,dark?c.ink:c.surface);
    if (dark) {
        pal.setColor(QPalette::LinkVisited,"#818cf8");
        pal.setColor(QPalette::Accent,c.accent);
    }
    qApp->setPalette(pal);
    QFile sheet(":/ui/theme.qss");
    if (!sheet.open(QIODevice::ReadOnly)) {
        qCWarning(lcApp).noquote()<<"Could not load the theme"<<sheet.fileName()+":"<<sheet.errorString()+". Windows keep the plain style.";
        return;
    }
    auto css=QString::fromUtf8(sheet.readAll());
#ifdef FLUX_MOBILE
    // Rounder and larger, for fingers. mobile/phone.qss comes last, so it wins.
    if (QFile phone(":/phone/phone.qss");phone.open(QIODevice::ReadOnly)) css+=QString::fromUtf8(phone.readAll());
#endif
    // What marks or indents the start of a line is on the other side from right to left.
    // Qt turns the alignment around by itself.
    if (QGuiApplication::isRightToLeft()) {
        for (const char *part:{"border","padding","margin"}) {
            const auto left=QString("%1-left").arg(part),right=QString("%1-right").arg(part);
            css.replace(left,"\1").replace(right,left).replace("\1",right);
        }
    }
    // Space between letters pulls apart the scripts that join or stack them.
    if (Language::joined()) css.remove(QRegularExpression("letter-spacing:[^;}]*;?"));
    // Lengths that follow the text size: every font, and what is written as dp(n).
    static const QRegularExpression length(QStringLiteral("(font-size:)(\\d+)px|dp\\((\\d+)\\)"));
    QString sized;qsizetype from=0;
    for (auto it=length.globalMatch(css);it.hasNext();) {
        const auto m=it.next();
        sized+=css.mid(from,m.capturedStart()-from)+m.captured(1)+QString::number(dp((m.captured(2)+m.captured(3)).toInt()))+"px";
        from=m.capturedEnd();
    }
    css=sized+css.mid(from);
    const QMap<QString,QColor> tokens{
        {"canvas",c.canvas},{"surface",c.surface},{"field",c.field},{"ink",c.ink},{"text",c.text},
        {"muted",c.muted},{"disabled",c.disabled},{"border",c.border},{"outline",c.outline},
        {"accent",c.accent},{"tint",c.tint},{"primary",c.primary},{"hover",c.hover},
        {"green",c.green},{"warning",c.warning},{"red",c.red},{"dangerTint",c.dangerTint},
        {"onAccent",c.onAccent},{"pressed",c.pressed},{"rollover",c.rollover},{"selected",c.selected},
        {"scroll",c.scroll},{"scrollActive",c.scrollActive},{"grid",c.grid},
        {"command",c.command},{"shortcutEdge",c.shortcutEdge},{"shortcutFill",c.shortcutFill},
        {"tipFill",pal.color(QPalette::ToolTipBase)},{"tipText",pal.color(QPalette::ToolTipText)},
        {"hoverRow",dark?QColor("#212124"):QColor("#edf0f5")},
        {"well",c.well},{"raised",c.raised},{"edge",c.edge},{"primaryEdge",c.primaryEdge},{"faint",c.faint},
        {"canvasTop",c.canvasTop},{"top",c.top},{"onTint",c.onTint},{"picked",c.picked},
        {"side",c.side},{"sideText",c.sideText},{"sideMuted",c.sideMuted},{"sideLine",c.sideLine},{"sideHover",c.sideHover},
        {"sideTint",c.sideTint},{"sideAccent",c.sideAccent},
        {"tintEdge",dark?QColor(c.accent.red(),c.accent.green(),c.accent.blue(),strong?255:64):strong?QColor("#000000"):QColor("#0a1833")},
        {"tipEdge",dark?c.outline:c.ink},{"tintHover",dark?QColor("#53535b"):c.primary},
        {"badgeFill",QColor("#a11a30")},{"badgeHover",QColor("#7d1022")},
#ifdef FLUX_MOBILE
        {"nightSheet",carbon.field},{"nightKey",carbon.selected},{"nightInk",carbon.ink},{"nightMuted",carbon.muted},
        {"nightRed",carbon.red},{"nightRedTint",carbon.dangerTint},{"nightRow",carbon.rollover},
        {"nightAccent",carbon.primary},{"nightOnAccent",carbon.onAccent},
        {"press",dark?c.selected:QColor("#dbe3ee")},{"soft",dark?c.rollover:QColor("#e6ecf4")}
#endif
    };
    // Replace longer names before their prefixes and keep translucent fills
    // composited against each control's actual background.
    for (auto it=tokens.cend();it!=tokens.cbegin();) {
        const auto color=(--it).value();
        const auto value=color.alpha()==255?color.name():QString("rgba(%1,%2,%3,%4)")
            .arg(color.red()).arg(color.green()).arg(color.blue()).arg(color.alpha());
        css.replace("@"+it.key(),value);
    }
    qApp->setStyleSheet(css);
#ifdef FLUX_FRAMES
    // Apply after Qt's posted palette events, including on Qt 6.6 and 6.7
    // where there is no color scheme override.
    if (ownFrame())
        QMetaObject::invokeMethod(qApp,[]{
            for (auto *window:QApplication::topLevelWidgets()) frameWindow(window);
        },Qt::QueuedConnection);
#endif
}
#ifdef FLUX_MOBILE
const Colors &nightColors() {return carbon;}
#endif
void setDarkMode(bool enabled) {
    QSettings().setValue("darkMode",enabled);QSettings().remove("followSystem");
    const bool before=std::exchange(following,false);
    if (enabled!=dark || before) applyTheme(enabled);
}
bool followsSystem() {return following;}
static bool systemDark() {
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    // Our own choice would otherwise answer for the system.
    qApp->styleHints()->unsetColorScheme();
#endif
    return qApp->styleHints()->colorScheme()==Qt::ColorScheme::Dark;
}
void followSystem() {
    QSettings().remove("darkMode");
    QSettings().setValue("followSystem",true);
    following=true;
    applyTheme(systemDark());
}
void setHighContrast(bool on) {
    QSettings().setValue("highContrast",on);
    if (std::exchange(strong,on)!=on) applyTheme(dark);
}
void setTextSize(int size) {
    size=qBound(100,size,150);
    QSettings().setValue("textSize",size);
    if (std::exchange(percent,size)==size) return;
    applyTheme(dark);
    for (auto *widget:QApplication::allWidgets()) fit(widget);
}
#if !defined(Q_OS_MACOS) || defined(FLUX_MOBILE)
bool systemWantsContrast() {
#ifdef Q_OS_WIN
    HIGHCONTRASTW mode{sizeof mode,0,nullptr};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof mode,&mode,0) && (mode.dwFlags&HCF_HIGHCONTRASTON);
#else
    return false;
#endif
}
#endif
// Windows has a text size for all apps, which Qt does not apply by itself.
static int systemTextSize() {
#ifdef Q_OS_WIN
    return QSettings("HKEY_CURRENT_USER\\Software\\Microsoft\\Accessibility",QSettings::NativeFormat).value("TextScaleFactor",100).toInt();
#else
    return 100;
#endif
}
}
namespace flux {
QIcon mark() {
    QIcon result;
    if constexpr (brand::branded) {
        // A renamed build has its own icon, or its initial on its accent.
        QPixmap own;
        if (brand::iconSize && own.loadFromData(brand::icon,brand::iconSize,"PNG")) return QIcon(own);
        for (int size:{16,32,64,256}) {
            QPixmap tile(size,size);tile.fill(Qt::transparent);
            QPainter p(&tile);p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);p.setBrush(ui::colors().primary);
            p.drawRect(0,0,size,size);
            QFont f;f.setPixelSize(qRound(size*.6));f.setBold(true);p.setFont(f);p.setPen(ui::colors().onAccent);
            p.drawText(tile.rect(),Qt::AlignCenter,QString::fromUtf8(brand::name).left(1).toUpper());
            p.end();result.addPixmap(tile);
        }
        return result;
    }
    for (int size:{16,20,24,32,48,64,128,256}) result.addPixmap(QPixmap::fromImage(ui::appTile(size)));
    return result;
}
namespace {
// A question holds up the window it belongs to and no other. Otherwise one that
// is open somewhere behind freezes a session in full screen, or a terminal.
class OwnWindow final : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *object,QEvent *event) override {
        // Names and messages of other computers show up in questions and hints. None may be read as HTML, which could
        // open a file or call a server of its choice.
        if (event->type()==QEvent::ToolTip) if (auto *w=qobject_cast<QWidget *>(object);w && Qt::mightBeRichText(w->toolTip())) {
            // One that plainTip() made already has no tag inside.
            const auto tip=w->toolTip();
            if (!tip.startsWith("<span>") || !tip.endsWith("</span>") || QStringView(tip).mid(6,tip.size()-13).contains('<')) w->setToolTip(ui::plainTip(tip));
        }
        // It arrives right before the window appears.
        if (event->type()!=QEvent::Show || event->spontaneous()) return false;
        if (auto *box=qobject_cast<QMessageBox *>(object)) for (auto *l:box->findChildren<QLabel *>()) if (l->textFormat()==Qt::AutoText) l->setTextFormat(Qt::PlainText);
        auto *d=qobject_cast<QDialog *>(object);
        if (!d || d->windowModality()!=Qt::ApplicationModal || !d->parentWidget() || !d->parentWidget()->window()->isVisible()) return false;
        // Each waits in a loop inside that of the one before, so a second one at
        // the same time holds up everything until it is answered.
        if (asked && asked->isVisible()) return false;
        asked=d;
        d->setWindowModality(Qt::WindowModal);
        // The window is there already, and does not follow by itself.
        if (auto *w=d->windowHandle()) w->setModality(Qt::WindowModal);
        return false;
    }
private:
    QPointer<QDialog> asked;
};
}
void styleApp() {
    using namespace ui;
    static QPointer<ui::KeepAsked> asked;
    if (!asked) {asked=new ui::KeepAsked(qApp);qApp->installEventFilter(asked);}
    static QPointer<OwnWindow> questions;
    if (!questions) qApp->installEventFilter(questions=new OwnWindow(qApp));
    const QSettings prefs;
    qApp->setStyle(new Style);
#ifdef FLUX_MOBILE
    preparePhone();
#else
    loadTypeface();
#endif
    percent=qBound(100,prefs.value("textSize",systemTextSize()).toInt(),150);
    strong=prefs.value("highContrast",systemWantsContrast()).toBool();
    // Light unless someone asks for dark, or for whatever the system has.
    following=!prefs.contains("darkMode") && prefs.value("followSystem").toBool();
    applyTheme(following?systemDark():prefs.value("darkMode",false).toBool());
    static bool watching=false;
    if (std::exchange(watching,true)) return;
    QObject::connect(qApp->styleHints(),&QStyleHints::colorSchemeChanged,qApp,[](Qt::ColorScheme scheme){
        if (following && (scheme==Qt::ColorScheme::Dark)!=dark) applyTheme(scheme==Qt::ColorScheme::Dark);
    });
}
}
