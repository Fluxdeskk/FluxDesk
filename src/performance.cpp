#include "performance.h"
#include "language.h"
#include "delay.h"
#include "design.h"
#include <QPainter>
#include <algorithm>

namespace flux {
namespace {
QString ms(double value) { return value<0 ? QStringLiteral("—") : tr("%1 ms").arg(QString::number(value,'f',1)); }
QString speed(double value) { return tr("%1 Mb/s").arg(QString::number(value,'f',1)); }
}
QString ViewSample::summary() const {
    if (fps==0) return tr("%1    Idle    %2 RTT").arg(route,ms(rtt));
    return tr("%1    %2 fps    %3").arg(route).arg(fps).arg(p95<0 ? tr("%1 RTT").arg(ms(rtt)) : ms(p95/1000.)+" p95");
}
QString ViewSample::details() const {
    return tr("%1  ·  %2  ·  %3\n%4  ·  %5  ·  %6\nNetwork RTT %7   /   Encode %8   /   Decode %9\n"
                   "Frame ACK   %10 median   /   %11 p95\n"
                   "From capture readiness to viewer submission and the return ACK.\n"
                   "Excludes capture wait and physical display refresh.")
        .arg(control?tr("Remote control"):tr("View only"),format,decoder,summary(),speed(mbps),
             pace ? tr("Pacing %1 Mbps").arg(pace) : tr("Local pacing"),
             ms(rtt),ms(encode),ms(decode)).arg(ms(median/1000.),ms(p95/1000.));
}
Performance::Performance(QWidget *parent) : QWidget(parent) {
    setObjectName("performance");
    setAccessibleName(tr("Stream performance"));
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::ArrowCursor);
    setAttribute(Qt::WA_NoMousePropagation);
    // The pictures below then leave it alone, instead of drawing all of it again.
    setAttribute(Qt::WA_OpaquePaintEvent);
    history.fill(-1);
    hide();
#ifndef FLUX_MOBILE
    ui::lift(this,ui::Depth::Overlay);
#endif
}
void Performance::reset() {
    history.fill(-1);
    sample.median=sample.p95=-1;sample.pace=0;
    update();
}
void Performance::showSample(const ViewSample &value) {
    sample=value;
    if (isVisible()) {
        setAccessibleDescription(value.details());
        update();
    }
}
void Performance::record(const ViewSample &value) {
    std::move(history.begin()+1,history.end(),history.begin());
    history.back()=value.fps ? value.p95 : -1;
    showSample(value);
}
void Performance::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool compact=height()<304;
#ifdef FLUX_MOBILE
    const auto &theme=ui::nightColors(); // As all that lies on the picture.
    p.fillRect(rect(),theme.field);p.scale(width()/334.,1.);
#else
    const auto &theme=ui::colors();
    p.fillRect(rect(),theme.surface);p.scale(width()/334.,1.);
    p.setBrush(Qt::NoBrush);p.setPen(QPen(theme.outline,1));
    p.drawRect(QRectF(.5,.5,333,height()-1));
#endif
    const auto &ink=theme.ink,&muted=theme.muted,&blue=theme.accent,&orange=theme.warning,&grid=theme.grid;
    auto text=[&](int x,int y,int w,QString value,int pixels,const QColor &color,bool bold=false,bool right=false) {
        auto f=font();f.setPixelSize(pixels);f.setWeight(bold ? QFont::DemiBold : QFont::Normal);p.setFont(f);p.setPen(color);
        p.drawText(QRect(x,y,w,pixels+10),Qt::AlignVCenter|(right?Qt::AlignRight:Qt::AlignLeft),
            p.fontMetrics().elidedText(value,Qt::ElideRight,w));
    };
    auto &s=sample;
    const auto &accent=s.p95>DelayBudget::goal ? orange : blue;
    text(17,10,164,tr("Stream performance"),15,ink,true);
    text(180,12,137,s.route,12,blue,true,true);
    text(17,38,300,QString("%1 × %2   ·   %3   ·   %4").arg(s.resolution.width()).arg(s.resolution.height())
        .arg(s.format.isEmpty()?tr("Waiting"):s.format,s.control?tr("Remote control"):tr("View only")),12,muted);
    p.fillRect(17,68,300,1,grid);
    text(17,77,112,tr("Frame ACK  p95"),12,muted);
    text(138,77,90,tr("Median"),12,muted);
    text(229,77,89,tr("Network RTT"),12,muted,false,true);
    text(17,94,120,ms(s.p95/1000.),18,s.p95<0?muted:accent,true);
    text(138,94,91,ms(s.median/1000.),16,ink,true);
    text(226,94,91,ms(s.rtt),16,ink,true,true);
    if (compact) {
        text(17,123,300,tr("%1 fps    ·    %2    ·    %3").arg(s.fps).arg(speed(s.mbps),s.decoder),12,muted);
        return;
    }
    constexpr int goal=DelayBudget::goal;
    double range=std::max(goal*1.4,*std::max_element(history.begin(),history.end())*1.15);
    auto y=[&](int us){return 177-46.0*us/range;};
    p.fillRect(17,129,300,50,theme.well);
    p.setPen(QPen(theme.muted,1,Qt::DashLine));p.drawLine(QPointF(17,y(goal)),QPointF(317,y(goal)));
    if (*std::max_element(history.begin(),history.end())<0) text(25,148,260,tr("Waiting for updates"),11,muted);
    for(int i=0;i<int(history.size());++i) {
        if (history[i]<0) continue;
        QPointF point(19+i*5,y(history[i]));
        p.setPen(QPen(history[i]>goal ? orange : blue,2.2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));
        if (i && history[i-1]>=0) p.drawLine(QPointF(point.x()-5,y(history[i-1])),point);
        else p.drawPoint(point);
    }
    text(17,180,170,tr("p95   /   Last 60 seconds"),11,muted);
    text(184,180,133,tr("20 ms target"),11,blue,false,true);
    text(17,208,74,tr("Updates"),12,muted);text(17,227,76,tr("%1 fps").arg(QString::number(s.fps)),13,ink,true);
    text(94,208,92,tr("Video"),12,muted);text(94,227,96,speed(s.mbps),13,ink,true);
    text(190,208,59,tr("Encode"),12,muted);text(190,227,63,ms(s.encode),13,ink,true);
    text(253,208,64,tr("Decode"),12,muted,false,true);text(253,227,64,ms(s.decode),13,ink,true,true);
    p.fillRect(17,259,300,1,grid);
    text(17,267,175,s.decoder.isEmpty()?tr("Awaiting video"):s.decoder,12,muted);
    text(193,267,124,s.fps==0?tr("Idle"):s.pace ? tr("Pacing %1 Mbps").arg(s.pace) : tr("Local pacing"),12,muted,false,true);
}
}
