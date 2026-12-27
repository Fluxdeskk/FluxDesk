#include "virtualcam.h"
#include "brandinfo.h"
#include <mutex>

namespace flux {
namespace {
std::mutex guard;
VirtualCamera::Stand stand;
VirtualCamera::Stand standing() {
    std::lock_guard lock(guard);
    return stand;
}
}
// Of the system this was built for. See virtualcamwin.cpp, virtualcamlinux.cpp and virtualcammac.mm.
namespace systemcamera {
bool possible();
VirtualCamera::Setup setup(QString *why);
bool complete();
bool setUp(QString *why);
bool tearDown(QString *why);
std::unique_ptr<VirtualCamera> open(QString *why);
}
#if defined(FLUX_MOBILE) || !(defined(Q_OS_WIN) || defined(Q_OS_MACOS) || (defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)))
// Phones only lend their camera. So does the test build of their app on a Mac.
namespace systemcamera {
bool possible() {return false;}
VirtualCamera::Setup setup(QString *) {return VirtualCamera::Setup::Impossible;}
bool complete() {return false;}
bool setUp(QString *) {return false;}
bool tearDown(QString *) {return false;}
std::unique_ptr<VirtualCamera> open(QString *) {return {};}
}
#endif
bool VirtualCamera::possible() {return standing().open || systemcamera::possible();}
VirtualCamera::Setup VirtualCamera::setup(QString *why) {
    const auto s=standing();
    if (s.open) return s.setup?s.setup():Setup::Done;
    return systemcamera::setup(why);
}
bool VirtualCamera::complete() {return standing().open?setup()==Setup::Done:systemcamera::complete();}
bool VirtualCamera::setUp(QString *why) {
    const auto s=standing();
    if (s.open) return !s.setUp || s.setUp();
    return systemcamera::setUp(why);
}
bool VirtualCamera::tearDown(QString *why) {
    return !standing().open && systemcamera::tearDown(why);
}
std::unique_ptr<VirtualCamera> VirtualCamera::open(QString *why) {
    const auto s=standing();
    return s.open?s.open():systemcamera::open(why);
}
QString VirtualCamera::label() {return QString::fromUtf8(brand::name)+" Camera";}
void VirtualCamera::setStand(Stand next) {
    std::lock_guard lock(guard);
    stand=std::move(next);
}
namespace camerapixels {
namespace {
// Whole numbers, scaled by 256. The compiler makes vectors of these loops.
inline int luma(QRgb c) {return ((66*qRed(c)+129*qGreen(c)+25*qBlue(c)+128)>>8)+16;}
inline int blueness(int r,int g,int b) {return ((-38*r-74*g+112*b+128)>>8)+128;}
inline int redness(int r,int g,int b) {return ((112*r-94*g-18*b+128)>>8)+128;}
}
void nv12(const QImage &from,uchar *to) {
    const int w=from.width(),h=from.height();
    auto *chroma=to+qsizetype(w)*h;
    for (int y=0;y<h;y+=2) {
        const auto *a=reinterpret_cast<const QRgb *>(from.constScanLine(y)),*b=reinterpret_cast<const QRgb *>(from.constScanLine(y+1));
        auto *first=to+qsizetype(w)*y,*second=first+w,*color=chroma+qsizetype(w)*(y/2);
        for (int x=0;x<w;++x) first[x]=uchar(luma(a[x]));
        for (int x=0;x<w;++x) second[x]=uchar(luma(b[x]));
        for (int x=0;x<w;x+=2) {
            const int r=(qRed(a[x])+qRed(a[x+1])+qRed(b[x])+qRed(b[x+1])+2)>>2,
                      g=(qGreen(a[x])+qGreen(a[x+1])+qGreen(b[x])+qGreen(b[x+1])+2)>>2,
                      v=(qBlue(a[x])+qBlue(a[x+1])+qBlue(b[x])+qBlue(b[x+1])+2)>>2;
            color[x]=uchar(blueness(r,g,v));color[x+1]=uchar(redness(r,g,v));
        }
    }
}
void yuyv(const QImage &from,uchar *to) {
    const int w=from.width(),h=from.height();
    for (int y=0;y<h;++y) {
        const auto *a=reinterpret_cast<const QRgb *>(from.constScanLine(y));
        auto *out=to+qsizetype(w)*2*y;
        for (int x=0;x<w;x+=2,out+=4) {
            const int r=(qRed(a[x])+qRed(a[x+1])+1)>>1,g=(qGreen(a[x])+qGreen(a[x+1])+1)>>1,b=(qBlue(a[x])+qBlue(a[x+1])+1)>>1;
            out[0]=uchar(luma(a[x]));out[1]=uchar(blueness(r,g,b));out[2]=uchar(luma(a[x+1]));out[3]=uchar(redness(r,g,b));
        }
    }
}
}
}
