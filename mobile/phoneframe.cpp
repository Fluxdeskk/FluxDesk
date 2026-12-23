#include "phonevideo.h"
#include <algorithm>

namespace flux {
bool PhoneFrame::valid() const {
    if (width<=0 || height<=0 || lineY<width || lineC<(paired?(width+1)/2*2:(width+1)/2) || (paired && lineC%2)) return false;
    const auto rows=(height+1)/2;
    const auto fits=[&](qsizetype from,qsizetype line,qsizetype count,qsizetype last){
        return from>=0 && from+line*(count-1)+last<=data.size();
    };
    return fits(0,lineY,height,width) && fits(atU,lineC,rows,paired?(width+1)/2*2:(width+1)/2) &&
           (paired || fits(atV,lineC,rows,(width+1)/2));
}
QImage PhoneFrame::image() const {
    if (!valid()) return {};
    QImage result(width,height,QImage::Format_RGB32);
    if (result.isNull()) return {};
    // Whole numbers of 1/65536. The shader in phoneplanes.cpp does the same.
    const auto part=[&](double v){return int(v*65536+(v<0?-0.5:0.5));};
    const double gain=fullRange?1:255./224;
    const int light=part(fullRange?1:255./219),dark=fullRange?0:16;
    const int redV=part((older?1.402:1.5748)*gain),greenU=part((older?-0.344136:-0.187324)*gain),
              greenV=part((older?-0.714136:-0.468124)*gain),blueU=part((older?1.772:1.8556)*gain);
    const auto *base=reinterpret_cast<const uchar *>(data.constData());
    const auto level=[](int v){return std::clamp((v+32768)>>16,0,255);};
    for (int y=0;y<height;++y) {
        const auto *luma=base+qsizetype(y)*lineY;
        const auto *u=base+atU+qsizetype(y/2)*lineC,*v=paired?u+1:base+atV+qsizetype(y/2)*lineC;
        auto *out=reinterpret_cast<QRgb *>(result.scanLine(y));
        for (int x=0;x<width;++x) {
            const int at=paired?x/2*2:x/2,l=(luma[x]-dark)*light,cb=u[at]-128,cr=v[at]-128;
            out[x]=qRgb(level(l+redV*cr),level(l+greenU*cb+greenV*cr),level(l+blueU*cb));
        }
    }
    return result;
}
}
