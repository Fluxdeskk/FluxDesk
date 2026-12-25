#pragma once
#include "crew.h"
#include <QImage>

// A picture at less than half its size, for a window that shows several displays
// next to each other. Each pixel is the average of what it covers, so no stroke
// of a letter gets lost. Only what changed is worked out anew: the pixels do not
// depend on how much of the picture was done at once.
namespace flux {
// The pixels of the small picture that `changed` of the large one touches.
inline QRect touched(QSize large,QSize small,QRect changed) {
    changed=changed.intersected(QRect(QPoint(),large));
    if (changed.isEmpty() || small.isEmpty()) return {};
    const auto first=[](int at,int from,int to){return int(qint64(at)*to/from);};
    const auto last=[](int at,int from,int to){return int((qint64(at)*to+from-1)/from);};
    const QPoint a(first(changed.x(),large.width(),small.width()),first(changed.y(),large.height(),small.height()));
    const QPoint b(last(changed.x()+changed.width(),large.width(),small.width()),last(changed.y()+changed.height(),large.height(),small.height()));
    return QRect(a,QSize(b.x()-a.x(),b.y()-a.y())).adjusted(-1,-1,1,1).intersected(QRect(QPoint(),small));
}
// Both with 32 bits for each pixel. `part` is a part of the small picture.
inline void shrink(const QImage &large,QImage &small,QRect part) {
    part=part.intersected(small.rect());
    if (part.isEmpty() || large.isNull()) return;
    const int fw=large.width(),fh=large.height(),w=small.width(),h=small.height();
    // Taken before the threads begin, as this may make a copy.
    auto *bits=small.bits();
    const auto stride=small.bytesPerLine();
    std::vector<int> from(size_t(part.width())+1),until(size_t(part.width())+1);
    for (int i=0;i<part.width();++i) {
        const qint64 x=part.x()+i;
        from[size_t(i)]=int(x*fw/w);until[size_t(i)]=qMax(from[size_t(i)]+1,int((x+1)*fw/w));
    }
    const int left=from.front(),wide=until[size_t(part.width())-1]-left;
    // The sums of a line have 16 bits for each color.
    if (fh/h>200 || fw/w>200) return;
    const auto rows=[&](size_t first,size_t end){
        std::vector<quint32> sums(size_t(wide)*2);
        for (auto j=first;j<end;++j) {
            const qint64 y=part.y()+qint64(j);
            const int y0=int(y*fh/h),y1=qMax(y0+1,int((y+1)*fh/h));
            std::fill(sums.begin(),sums.end(),0u);
            // Lines first, two colors in one number, which processors do several
            // at a time. Then the few numbers of each pixel.
            for (int v=y0;v<y1;++v) {
                const auto *row=reinterpret_cast<const QRgb *>(large.constScanLine(v))+left;
                auto *a=sums.data(),*b=a+wide;
                for (int x=0;x<wide;++x) {a[x]+=row[x]&0xff00ff;b[x]+=row[x]>>8&0xff;}
            }
            auto *to=reinterpret_cast<QRgb *>(bits+stride*y)+part.x();
            const auto *a=sums.data(),*b=a+wide;
            for (int i=0;i<part.width();++i) {
                quint32 red=0,blue=0,green=0;
                const int x0=from[size_t(i)]-left,x1=until[size_t(i)]-left;
                for (int x=x0;x<x1;++x) {red+=a[x]>>16;blue+=a[x]&0xffff;green+=b[x];}
                const auto n=quint32((x1-x0)*(y1-y0)),part_=(65536+n/2)/n;
                const auto level=[&](quint32 sum){return qMin(255u,quint32((quint64(sum)*part_+32768)>>16));};
                to[i]=0xff000000u|level(red)<<16|level(green)<<8|level(blue);
            }
        }
    };
    const auto lines=size_t(part.height());
    if (qint64(part.width())*part.height()<60000) rows(0,lines);
    else weave::Crew::shared()->split(lines,2,rows);
}
}
