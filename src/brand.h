#pragma once
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QtMath>

namespace flux::ui {
// The colors of the logo, the same in every theme. On dark the F is white.
inline const QColor brandInk("#0b0f14"),brandBlue("#22d3ee"),brandDeep("#0a8fad");
// The mark: a D in a square of 96, divided by one even gap into an F and the
// part that holds it. docs/mark.svg and the web pages repeat this shape. Give
// `pixels` for a small icon to put every straight edge on a whole pixel.
inline void drawMark(QPainter &p,QColor letter,QColor rest,int pixels=0) {
    const auto whole=[&](double v){return pixels?qRound(v*pixels/96)*96./pixels:v;};
    const double gap=pixels?qMax(96./pixels,whole(7)):7;
    const double stem=whole(25),arm=whole(57),top=whole(23),middle=whole(52.5);
    const QRectF round(0,0,96,96);
    const auto angle=[](double y){return qRadiansToDegrees(qAsin((48-y)/48));};
    QPainterPath f,d;
    f.lineTo(48,0);
    f.arcTo(round,90,angle(top)-90);
    for (QPointF at:{QPointF(stem,top),QPointF(stem,top+gap),QPointF(arm,top+gap),QPointF(arm,middle),
                     QPointF(stem,middle),QPointF(stem,96),QPointF(0,96)}) f.lineTo(at);
    f.closeSubpath();
    d.arcMoveTo(round,angle(top+gap));
    d.arcTo(round,angle(top+gap),-90-angle(top+gap));
    for (QPointF at:{QPointF(stem+gap,96),QPointF(stem+gap,middle+gap),QPointF(arm+gap,middle+gap),QPointF(arm+gap,top+gap)})
        d.lineTo(at);
    d.closeSubpath();
    p.setRenderHint(QPainter::Antialiasing);
    p.fillPath(f,letter);p.fillPath(d,rest);
}
// The mark with the name beside it, 96 high. The name is set in Instrument
// Sans (SIL Open Font License) and kept as outlines, so every computer shows
// the same letters.
constexpr double logoWidth=448;
inline void drawLogo(QPainter &p,QColor ink,QColor rest) {
    static const char steps[]=
        "MVHVHVHVHVZMVHVZMQQQVHVQQQQQVHVHVQQZMLLHLLHLLHLLZMVHQQQQQQZMVHQQQQQQZMQQQQQQQQQQQHQQQQHQQZMHQQQQZMQQ"
        "HQQQQQQLQQQQQQHQQQQQQLQQQQZMVHVLHLLHLVZ";
    static const float numbers[]={
        0,0,-56,38.73,-47.52,10.89,-30.64,36.87,-22.17,10.89,0,44.88,0,-56,55.46,0,76.53,0.78,72.41,
        0.78,69.42,-1.01,66.42,-2.8,64.83,-5.83,63.23,-8.87,63.23,-12.68,-39.67,73.81,-14.78,73.81,
        -11.28,75.56,-9.53,77.31,-7.78,80.5,-7.78,83.38,-7.78,85.56,-9.1,87.73,-10.42,89.06,-12.83,90.38,
        -15.24,90.38,-18.36,-39.67,100.96,0,90.61,-7.31,88.74,-4.04,85.63,-1.87,81.82,0.78,76.53,0.78,
        134.56,0,125.38,-13.38,115.73,0,104.22,120.17,-20.77,105.86,-39.67,117.76,125.84,-27.77,134.24,
        -39.67,145.83,131.13,-20.38,146.46,0,151.12,0,-56,172.04,181.38,-56,188.26,-52.62,195.14,-49.23,
        198.96,-42.97,202.77,-36.71,202.77,-28.16,202.77,-19.6,198.92,-13.26,195.07,-6.92,188.22,-3.46,
        181.38,0,172.12,0,162.01,-47.44,-8.56,172.04,178.34,-8.56,182.74,-11.08,187.13,-13.61,189.47,
        -18.08,191.8,-22.56,191.8,-28.31,191.8,-33.99,189.51,-38.31,187.21,-42.62,182.82,-45.03,178.42,
        -47.44,172.04,-47.44,226.72,0.78,220.27,0.78,215.48,-1.83,210.7,-4.43,208.06,-9.1,205.41,-13.77,
        205.41,-19.83,205.41,-25.98,208.06,-30.61,210.7,-35.23,215.44,-37.84,220.19,-40.44,226.41,-40.44,
        232.48,-40.44,236.87,-37.96,241.27,-35.47,243.72,-31.07,246.17,-26.68,246.17,-20.69,246.17,-19.52,
        246.09,-18.55,246.01,-17.58,245.86,-16.64,216.14,216.69,-12.6,218.71,-10.19,221.43,-7,226.72,-7,
        229.68,-7,231.89,-8.09,234.11,-9.18,235.2,-11.43,245.16,243.21,-5.76,238.51,-2.49,233.8,0.78,
        226.72,0.78,216.3,-23.88,235.51,235.12,-27.92,233.1,-30.1,230.61,-32.67,226.33,-32.67,221.43,
        -32.67,218.71,-29.4,216.92,-27.22,216.3,-23.88,267.12,0.78,258.69,0.78,253.71,-2.7,248.73,-6.18,
        248.24,-12.34,257.77,258.19,-9.46,260.59,-7.96,262.98,-6.47,267.15,-6.47,270.9,-6.47,272.7,-7.62,
        274.51,-8.77,274.51,-10.9,274.51,-12.49,273.47,-13.45,272.42,-14.4,269.58,-15.04,263.2,-16.43,
        256.45,-17.89,253.23,-20.87,250.01,-23.85,250.01,-28.45,250.01,-34.08,254.32,-37.26,258.63,-40.44,
        266.28,-40.44,273.86,-40.44,278.4,-37.3,282.94,-34.16,283.42,-28.58,273.89,273.53,-30.83,271.55,
        -32.01,269.58,-33.2,266.05,-33.2,262.8,-33.2,261.16,-32.19,259.53,-31.19,259.53,-29.35,259.53,
        -27.83,260.83,-26.88,262.13,-25.93,265.14,-25.23,272.11,-23.71,278.01,-22.42,281.03,-19.1,284.04,
        -15.79,284.04,-11.26,284.04,-5.55,279.61,-2.39,275.18,0.78,267.12,0.78,288.63,0,-56.31,299.21,
        -23.41,313.68,-39.67,326.2,308.39,-20.84,326.98,0,314.14,299.21,-17.73,0
    };
    static const QPainterPath name=[]{
        QPainterPath path;
        path.setFillRule(Qt::WindingFill);
        const float *n=numbers;
        QPointF at;
        for (const char *step=steps;*step;++step) {
            switch (*step) {
            case 'M': at={n[0],n[1]};n+=2;path.moveTo(at);break;
            case 'L': at={n[0],n[1]};n+=2;path.lineTo(at);break;
            case 'H': at.setX(*n++);path.lineTo(at);break;
            case 'V': at.setY(*n++);path.lineTo(at);break;
            case 'Q': at={n[2],n[3]};path.quadTo({n[0],n[1]},at);n+=4;break;
            default: path.closeSubpath();
            }
        }
        return path.translated(121,76);
    }();
    drawMark(p,ink,rest);
    p.fillPath(name,ink);
}
// The application icon. Small ones give the mark more of the space, and whole
// pixels around it.
inline QImage appTile(int pixels,bool inset=false) {
    QImage image(pixels,pixels,QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);p.setRenderHint(QPainter::Antialiasing);
    // A Mac leaves a margin around its icons.
    const double edge=inset?pixels*.84375:pixels,margin=(pixels-edge)/2;
    // A Mac rounds every icon. Everywhere else it is square, like the app.
    QPainterPath tile;
    if (inset) tile.addRoundedRect(QRectF(margin,margin,edge,edge),edge*.225,edge*.225);
    else tile.addRect(QRectF(0,0,pixels,pixels));
    p.fillPath(tile,brandInk);
    double size=edge*(pixels<=24?.74:pixels<=32?.68:.625);
    int whole=0;
    if (!inset) {
        whole=qRound(size);
        size=whole-=(pixels-whole)%2;
    }
    p.translate((pixels-size)/2,(pixels-size)/2);p.scale(size/96,size/96);
    drawMark(p,Qt::white,brandBlue,whole);
    p.end();return image;
}
}
