#include "machdr.h"
#include "log.h"
#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>

namespace flux {
namespace {
using Clock=std::chrono::steady_clock;
// A stream that has not changed over by then will not.
constexpr auto changeover=std::chrono::milliseconds(1500);
float halfValue(uint16_t h) {
    const int exponent=h>>10&31,mantissa=h&1023;
    const float v=exponent==0 ? std::ldexp(float(mantissa),-24) :
                  exponent==31 ? (mantissa ? NAN : INFINITY) : std::ldexp(float(mantissa|1024),exponent-25);
    return h&0x8000 ? -v : v;
}
// PQ of every half float in 16 bits, with 1 at 203 nits. Below zero is black.
const std::array<uint16_t,65536> &perceptual() {
    static const auto table=[]{
        std::array<uint16_t,65536> t{};
        for (int h=0;h<65536;++h) {
            const double v=halfValue(uint16_t(h)),l=std::pow(v>0 ? std::min(v*203/10000,1.) : 0.,0.1593017578125);
            t[h]=uint16_t(std::lround(65535*std::pow((0.8359375+18.8515625*l)/(1+18.6875*l),78.84375)));
        }
        return t;
    }();
    return table;
}
constexpr float kr=0.2627f,kg=0.6780f,kb=0.0593f;
void pairs(const uint8_t *from,qsizetype stride,int w,int top,int bottom,uint8_t *const planes[2],const int strides[2]) {
    const auto &pq=perceptual();
    std::vector<float> sum(size_t(w)*3);
    for (int y=top;y<bottom;y+=2) {
        for (int r=0;r<2;++r) {
            const auto *in=reinterpret_cast<const uint16_t *>(from+(y+r)*stride);
            auto *luma=reinterpret_cast<uint16_t *>(planes[0]+qsizetype(y+r)*strides[0]);
            for (int x=0;x<w;++x) {
                const float red=pq[in[4*x]],green=pq[in[4*x+1]],blue=pq[in[4*x+2]];
                luma[x]=uint16_t(int(64.5f+876.f/65535*(kr*red+kg*green+kb*blue))<<6);
                float *s=&sum[size_t(x)*3];
                if (r) {s[0]+=red;s[1]+=green;s[2]+=blue;} else {s[0]=red;s[1]=green;s[2]=blue;}
            }
        }
        // In line with the left of two columns and halfway between the rows,
        // where H.265 expects it, as Windows hosts send it.
        auto *chroma=reinterpret_cast<uint16_t *>(planes[1]+qsizetype(y/2)*strides[1]);
        for (int x=0;x<w;x+=2) {
            const float *left=&sum[size_t(x?x-1:0)*3],*mid=&sum[size_t(x)*3],*right=&sum[size_t(x+1)*3];
            float c[3];
            for (int i=0;i<3;++i) c[i]=(left[i]+2*mid[i]+right[i])/(8*65535.f);
            const float y=kr*c[0]+kg*c[1]+kb*c[2];
            chroma[x]=uint16_t(int(512.5f+896*(c[2]-y)/1.8814f)<<6);
            chroma[x+1]=uint16_t(int(512.5f+896*(c[0]-y)/1.4746f)<<6);
        }
    }
}
bool hdrCapture() {
#if defined(__arm64__) || defined(__aarch64__)
    // ScreenCaptureKit ignores HDR on Intel Macs.
    if (@available(macOS 15.0,*)) return true;
#endif
    return false;
}
}
void halfToP010(const void *rgba,qsizetype stride,QSize size,uint8_t *const planes[2],const int strides[2]) {
    const int w=size.width(),h=size.height(),bands=std::clamp(h/64,1,16);
    const auto *from=static_cast<const uint8_t *>(rgba);
    perceptual();
    dispatch_apply(size_t(bands),DISPATCH_APPLY_AUTO,^(size_t i){
        pairs(from,stride,w,int(size_t(h/2)*i/bands)*2,int(size_t(h/2)*(i+1)/bands)*2,planes,strides);
    });
}
bool deepToP010(void *pixelBuffer,QSize size,uint8_t *const planes[2],const int strides[2]) {
    auto picture=static_cast<CVPixelBufferRef>(pixelBuffer);
    if (!MacDeep::deep(picture) || int(CVPixelBufferGetWidth(picture))!=size.width() ||
        int(CVPixelBufferGetHeight(picture))!=size.height() || (size.width()|size.height())&1 ||
        CVPixelBufferLockBaseAddress(picture,kCVPixelBufferLock_ReadOnly)!=kCVReturnSuccess) return false;
    halfToP010(CVPixelBufferGetBaseAddress(picture),qsizetype(CVPixelBufferGetBytesPerRow(picture)),size,planes,strides);
    CVPixelBufferUnlockBaseAddress(picture,kCVPixelBufferLock_ReadOnly);
    return true;
}

struct MacDeep::State {
    SCStreamConfiguration *config;
    Update update;
    Headroom headroom;
    OSType format;
    CFStringRef space;
    bool asked=false; // HDR, of the stream
    Clock::time_point until{};
    std::atomic<bool> failed{false};
    bool possible() const {return hdrCapture() && !failed && headroom()>1;}
};
MacDeep::MacDeep(SCStreamConfiguration *config,Update update,Headroom headroom):s(std::make_shared<State>()) {
    s->config=config;s->update=std::move(update);s->headroom=std::move(headroom);
    s->format=config.pixelFormat;s->space=config.colorSpaceName;
}
MacDeep::~MacDeep()=default;
bool MacDeep::want(bool on,CVPixelBufferRef current) {
    auto &x=*s;
    const auto now=Clock::now();
    if (x.asked && now>=x.until && current && !deep(current)) {
        if (!x.failed) qCInfo(lcCapture)<<"The capture did not switch to HDR within 1.5 s. Sending ordinary color.";
        x.failed=true;
    }
    if (const bool hdr=on && x.possible();hdr!=x.asked) {
        x.asked=hdr;x.until=now+changeover;
        if (@available(macOS 15.0,*)) x.config.captureDynamicRange=hdr ? SCCaptureDynamicRangeHDRCanonicalDisplay : SCCaptureDynamicRangeSDR;
        // Linear, so that 1 stays ordinary white however bright the display shows it.
        x.config.pixelFormat=hdr ? kCVPixelFormatType_64RGBAHalf : x.format;
        x.config.colorSpaceName=hdr ? kCGColorSpaceExtendedLinearITUR_2020 : x.space;
        std::weak_ptr<State> weak=s;
        x.update(x.config,[weak](bool ok){if (auto state=weak.lock();state && !ok) state->failed=true;});
    }
    return stale(current);
}
bool MacDeep::stale(CVPixelBufferRef picture) const {
    return picture && deep(picture)!=s->asked && Clock::now()<s->until;
}
bool MacDeep::deep(CVPixelBufferRef picture) {
    return picture && CVPixelBufferGetPixelFormatType(picture)==kCVPixelFormatType_64RGBAHalf;
}
float MacDeep::white() const {return s->possible() ? 203.f : 0.f;}
QImage MacDeep::ordinary(CVPixelBufferRef picture) {
    static const auto encode=[]{
        std::array<uint8_t,4097> t{};
        for (int i=0;i<=4096;++i) {
            const double c=i/4096.;
            t[i]=uint8_t(std::lround(255*(c<=0.0031308 ? 12.92*c : 1.055*std::pow(c,1/2.4)-0.055)));
        }
        return t;
    }();
    const int w=int(CVPixelBufferGetWidth(picture)),h=int(CVPixelBufferGetHeight(picture));
    QImage out(w,h,QImage::Format_RGB32);
    if (out.isNull() || !deep(picture) || CVPixelBufferLockBaseAddress(picture,kCVPixelBufferLock_ReadOnly)!=kCVReturnSuccess) {
        out.fill(Qt::black);return out;
    }
    const auto *base=static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(picture));
    const auto bytes=CVPixelBufferGetBytesPerRow(picture);
    const auto code=[](float v){return encode[int((v>0 ? std::min(v,1.f) : 0.f)*4096+0.5f)];};
    for (int y=0;y<h;++y) {
        const auto *in=reinterpret_cast<const uint16_t *>(base+y*bytes);
        auto *row=reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x=0;x<w;++x) {
            const float r=halfValue(in[4*x]),g=halfValue(in[4*x+1]),b=halfValue(in[4*x+2]);
            row[x]=qRgb(code(1.6605f*r-0.5876f*g-0.0728f*b),code(-0.1246f*r+1.1329f*g-0.0083f*b),code(-0.0182f*r-0.1006f*g+1.1187f*b));
        }
    }
    CVPixelBufferUnlockBaseAddress(picture,kCVPixelBufferLock_ReadOnly);
    return out;
}
MacDeep::Headroom edrHeadroom(CGDirectDisplayID display) {
    struct Watch {std::atomic<float> value{1};std::atomic<qint64> asked{0};};
    auto watch=std::make_shared<Watch>();
    const std::weak_ptr<Watch> weak=watch;
    const auto read=[display,weak]{
        @autoreleasepool {
            float found=1;
            for (NSScreen *screen in NSScreen.screens)
                if ([screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue]==display)
                    found=float(screen.maximumPotentialExtendedDynamicRangeColorComponentValue);
            if (auto w=weak.lock()) w->value=found;
        }
    };
    const auto ms=[]{return qint64(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());};
    // The first answer decides whether the session waits to learn about HDR.
    if ([NSThread isMainThread]) read();
    else {
        auto done=dispatch_semaphore_create(0);
        dispatch_async(dispatch_get_main_queue(),^{read();dispatch_semaphore_signal(done);});
        dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,200*NSEC_PER_MSEC));
    }
    watch->asked=ms();
    return [watch,read,ms]{
        // HDR can be turned on and off in System Settings. Look again now and then.
        if (const auto now=ms();now-watch->asked>1000) {
            watch->asked=now;
            dispatch_async(dispatch_get_main_queue(),^{read();});
        }
        return watch->value.load();
    };
}
}
