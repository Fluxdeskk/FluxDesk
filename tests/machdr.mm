// HDR from a Mac host without an HDR display. A stand-in stream checks how the
// capture changes between ordinary color and HDR. Synthetic half-float
// pictures go through the conversion and, in the full edition, through
// VideoToolbox into the viewer's decoder, with timing. `--real` captures this
// Mac's main display in HDR instead, which needs a display that shows HDR.
// FFmpeg and AVFoundation both name a type AVMediaType.
#define AVMediaType FFmpegMediaType
#include "media.h"
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/log.h>
#include <libavutil/pixfmt.h>
}
#endif
#undef AVMediaType
#include "machdr.h"
#include <QDebug>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <vector>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
CVPixelBufferRef make(OSType format,QSize size) {
    CVPixelBufferRef out=nullptr;
    NSDictionary *attributes=@{(id)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    check(CVPixelBufferCreate(nullptr,size.width(),size.height(),format,(__bridge CFDictionaryRef)attributes,&out)==kCVReturnSuccess,
          "no picture buffer");
    return out;
}
struct Locked {
    CVPixelBufferRef picture;
    explicit Locked(CVPixelBufferRef p):picture(p) {CVPixelBufferLockBaseAddress(p,0);}
    ~Locked() {CVPixelBufferUnlockBaseAddress(picture,0);}
    __fp16 *row(int y) const {return reinterpret_cast<__fp16 *>(static_cast<char *>(CVPixelBufferGetBaseAddress(picture))+y*CVPixelBufferGetBytesPerRow(picture));}
};
void put(__fp16 *at,double r,double g,double b) {at[0]=__fp16(r);at[1]=__fp16(g);at[2]=__fp16(b);at[3]=__fp16(1);}
// PQ as BT.2100 defines it, with 1 at 203 nits, and back to nits.
double pq(double linear) {
    const double l=std::pow(linear>0 ? std::min(linear*203/10000,1.) : 0.,0.1593017578125);
    return std::pow((0.8359375+18.8515625*l)/(1+18.6875*l),78.84375);
}
constexpr double kr=0.2627,kg=0.6780,kb=0.0593;
int lumaCode(double r,double g,double b) {return int(64.5+876*(kr*pq(r)+kg*pq(g)+kb*pq(b)));}

// The capture with a stream that only records what it is asked.
void configuration() {
    if (@available(macOS 15.0,*)) {} else {qInfo()<<"HDR capture needs macOS 15";return;}
    SCStreamConfiguration *config=[SCStreamConfiguration new];
    config.width=1920;config.height=1080;config.pixelFormat=kCVPixelFormatType_32BGRA;
    config.minimumFrameInterval=CMTimeMake(1,60);config.showsCursor=YES;config.queueDepth=3;
    struct Seen {OSType format;CFStringRef space;NSInteger range;size_t width,height;bool cursor,rate;};
    std::vector<Seen> seen;
    bool accept=true;
    float headroom=1;
    const MacDeep::Update stream=[&](SCStreamConfiguration *c,std::function<void(bool)> done){
        if (@available(macOS 15.0,*)) seen.push_back({c.pixelFormat,c.colorSpaceName,c.captureDynamicRange,c.width,c.height,
            bool(c.showsCursor),CMTimeCompare(c.minimumFrameInterval,CMTimeMake(1,60))==0});
        done(accept);
    };
    const auto display=[&]{return headroom;};
    auto sdr=make(kCVPixelFormatType_32BGRA,{64,64}),hdr=make(kCVPixelFormatType_64RGBAHalf,{64,64});
    {
        MacDeep deep(config,stream,display);
        check(!deep.want(false,sdr) && !deep.want(true,sdr) && seen.empty() && deep.white()==0,
              "HDR was asked of a display that does not show it");
        headroom=4;
#if !defined(__arm64__) && !defined(__aarch64__)
        // ScreenCaptureKit cannot capture HDR on Intel, even with EDR headroom.
        check(deep.white()==0 && !deep.want(true,sdr) && seen.empty(),
              "Intel requested an unsupported HDR capture");
        qInfo()<<"Intel capture stayed in ordinary color";
#else
        check(deep.white()>0 && !deep.want(false,sdr) && seen.empty(),"HDR was asked for a viewer without it");
        check(deep.want(true,sdr) && seen.size()==1,"the stream did not move to HDR, or kept an ordinary picture");
        if (@available(macOS 15.0,*)) {
            const auto &s=seen[0];
            check(s.format==kCVPixelFormatType_64RGBAHalf && s.space && CFEqual(s.space,kCGColorSpaceExtendedLinearITUR_2020) &&
                  s.range==SCCaptureDynamicRangeHDRCanonicalDisplay,"the HDR configuration is wrong");
            check(s.width==1920 && s.height==1080 && s.cursor && s.rate,"the HDR configuration lost size, pointer or rate");
        }
        check(deep.stale(sdr) && !deep.stale(hdr) && MacDeep::deep(hdr) && !MacDeep::deep(sdr),"pictures were told apart wrongly");
        check(!deep.want(true,hdr) && seen.size()==1,"an HDR picture was skipped");
        // The viewer turns HDR off.
        check(deep.want(false,hdr) && seen.size()==2 && seen[1].format==kCVPixelFormatType_32BGRA && !seen[1].space,
              "the stream did not go back to ordinary color");
        if (@available(macOS 15.0,*)) check(seen[1].range==SCCaptureDynamicRangeSDR,"the stream stayed HDR");
        check(!deep.want(false,sdr) && !deep.stale(sdr) && deep.stale(hdr),"ordinary pictures were skipped");
        // On again, then someone turns HDR off on the display.
        check(deep.want(true,sdr) && seen.size()==3,"HDR did not come back");
        headroom=1;
        check(deep.want(true,hdr) && seen.size()==4 && seen[3].format==kCVPixelFormatType_32BGRA && deep.white()==0,
              "the stream stayed HDR after the display left it");
#endif
    }
#if defined(__arm64__) || defined(__aarch64__)
    // A stream that turns HDR down gives ordinary color for the session.
    seen.clear();headroom=4;accept=false;
    {
        MacDeep deep(config,stream,display);
        deep.want(true,sdr);
        check(deep.white()==0 && !deep.want(true,sdr) && seen.size()==2 && seen[1].format==kCVPixelFormatType_32BGRA,
              "a refused HDR configuration was kept");
    }
    // One that takes it but goes on sending ordinary pictures is given up on.
    seen.clear();accept=true;
    {
        MacDeep deep(config,stream,display);
        check(deep.want(true,sdr),"the change to HDR did not begin");
        QThread::msleep(1600);
        check(!deep.stale(sdr) && !deep.want(true,sdr) && seen.size()==2 && deep.white()==0,
              "a stream that does not change over held up the pictures");
    }
#endif
    // An HDR picture that arrives when HDR is not wanted, in ordinary color.
    {
        Locked at(hdr);
        put(at.row(0),1,1,1);put(at.row(0)+4,0.2158,0.2158,0.2158);put(at.row(0)+8,0.6274,0.0691,0.0164);
        put(at.row(0)+12,5,5,5);put(at.row(0)+16,-1,NAN,INFINITY);
    }
    const auto shown=MacDeep::ordinary(hdr);
    const auto near=[&](int x,int r,int g,int b){
        const auto c=shown.pixel(x,0);
        return std::abs(qRed(c)-r)<=2 && std::abs(qGreen(c)-g)<=2 && std::abs(qBlue(c)-b)<=2;
    };
    check(near(0,255,255,255) && near(1,128,128,128) && near(2,255,0,0) && near(3,255,255,255) && near(4,0,0,0),
          "HDR in ordinary color is wrong");
    CVPixelBufferRelease(sdr);CVPixelBufferRelease(hdr);
    qInfo()<<"Capture configuration and HDR to ordinary color conversion passed";
}

// Every value through the conversion, against BT.2100 worked out in doubles.
void conversion() {
    const QSize size(96,32);
    auto picture=make(kCVPixelFormatType_64RGBAHalf,size);
    std::vector<std::array<double,3>> light(size_t(size.width()*size.height()));
    {
        Locked at(picture);
        quint32 seed=12345;
        const auto next=[&]{seed=seed*1664525u+1013904223u;return (seed>>8)/16777216.0;};
        for (int y=0;y<size.height();++y) for (int x=0;x<size.width();++x) {
            std::array<double,3> v;
            for (auto &c:v) c=next()<0.1 ? 0 : std::exp(next()*12-8); // 0.0003 to 55
            if (y==0 && x<8) {
                const double odd[]{NAN,INFINITY,-INFINITY,-0.5,1e-7,65504,49.26,1};
                v={odd[x],odd[x],odd[x]};
            }
            put(at.row(y)+4*x,v[0],v[1],v[2]);
            const auto *h=at.row(y)+4*x;
            light[size_t(y*size.width()+x)]={double(h[0]),double(h[1]),double(h[2])};
        }
    }
    std::vector<uint16_t> luma(size_t(size.width()*size.height())),chroma(luma.size()/2);
    uint8_t *planes[2]{reinterpret_cast<uint8_t *>(luma.data()),reinterpret_cast<uint8_t *>(chroma.data())};
    const int strides[2]{size.width()*2,size.width()*2};
    check(deepToP010(picture,size,planes,strides),"the conversion refused an HDR picture");
    check(!deepToP010(picture,size/2,planes,strides),"the conversion took a picture of another size");
    int worst=0;
    for (int y=0;y<size.height();++y) for (int x=0;x<size.width();++x) {
        const auto &v=light[size_t(y*size.width()+x)];
        const int code=luma[size_t(y*size.width()+x)];
        check(!(code&63),"P010 keeps its 10 bits at the top");
        worst=std::max(worst,std::abs((code>>6)-lumaCode(v[0],v[1],v[2])));
    }
    check(luma[0]>>6==64 && luma[1]>>6==940 && luma[2]>>6==64 && luma[5]>>6==940 && luma[6]>>6==940,
          "values beyond the range of light do not end at black or peak");
    check(std::abs((luma[7]>>6)-573)<=1,"ordinary white is not at 203 nits");
    for (int y=0;y<size.height();y+=2) for (int x=0;x<size.width();x+=2) {
        double c[3]{};
        for (int r=0;r<2;++r) for (int dx:{-1,0,0,1}) {
            const auto &v=light[size_t((y+r)*size.width()+std::max(x+dx,0))];
            for (int i=0;i<3;++i) c[i]+=pq(v[i])/8;
        }
        const double yy=kr*c[0]+kg*c[1]+kb*c[2];
        const auto *got=&chroma[size_t(y/2*size.width()+x)];
        worst=std::max({worst,std::abs((got[0]>>6)-int(512.5+896*(c[2]-yy)/1.8814)),std::abs((got[1]>>6)-int(512.5+896*(c[0]-yy)/1.4746))});
    }
    check(worst<=1,"the conversion is off by more than one step");
    CVPixelBufferRelease(picture);
    qInfo()<<"Conversion within"<<worst<<"step of BT.2100 at every pixel";
}

#ifndef FLUX_LITE
double nits(double signal) {
    const double e=std::pow(signal,1/78.84375);
    return 10000*std::pow(std::max(e-0.8359375,0.)/(18.8515625-18.6875*e),1/0.1593017578125);
}
QString times(std::vector<int> us) {
    std::sort(us.begin(),us.end());
    return QString("median %1 ms, p95 %2 ms").arg(us[us.size()/2]/1000.0,0,'f',2).arg(us[us.size()*95/100]/1000.0,0,'f',2);
}
// A Mac capture in HDR as the encoder sees it.
struct Synthetic final : Capture, DeepSwitch {
    CVPixelBufferRef picture;
    bool asked=false;
    explicit Synthetic(QSize size):picture(make(kCVPixelFormatType_64RGBAHalf,size)) {}
    ~Synthetic() override {CVPixelBufferRelease(picture);}
    bool wantDeep(bool on) override {asked=on;return false;}
    bool acquire(int) override {return true;}
    QImage pixels() override {return MacDeep::ordinary(picture);}
    void release() override {}
    void *deepTexture() override {return picture;}
    float white() const override {return 203;}
};
// Gray from black to 10000 nits, then BT.2020 red, green and blue at white.
constexpr double patches[12][3]{{0,0,0},{0.005,0.005,0.005},{0.05,0.05,0.05},{0.18,0.18,0.18},{0.5,0.5,0.5},{1,1,1},
    {2,2,2},{4.926,4.926,4.926},{49.26,49.26,49.26},{1,0,0},{0,1,0},{0,0,1}};
constexpr int block=48,bits=8;
int sample(const AVFrame &f,int plane,int x,int y) {
    if (f.format==AV_PIX_FMT_P010) {
        const auto *row=reinterpret_cast<const uint16_t *>(f.data[plane ? 1 : 0]+(plane ? y/2 : y)*f.linesize[plane ? 1 : 0]);
        return row[plane ? x/2*2+plane-1 : x]>>6;
    }
    return reinterpret_cast<const uint16_t *>(f.data[plane]+(plane ? y/2 : y)*f.linesize[plane])[plane ? x/2 : x];
}
void roundTrip(QSize size,int frames) {
    const int w=size.width(),h=size.height();
    Synthetic src(size);
    {
        // Patches above, motion below: a gradient up to twice white, bars
        // that move every frame and the frame number in blocks.
        Locked at(src.picture);
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
            const auto &p=patches[std::min(x*12/w,11)];
            if (y<h/2) put(at.row(y)+4*x,p[0],p[1],p[2]);
            else put(at.row(y)+4*x,2.0*x/w,double(y)/h,0.3);
        }
    }
    std::vector<__fp16> background(size_t(w)*4*(h-h/2));
    {
        Locked at(src.picture);
        for (int y=h/2;y<h;++y) std::memcpy(&background[size_t(y-h/2)*w*4],at.row(y),size_t(w)*8);
    }
    const auto draw=[&](int n){
        Locked at(src.picture);
        for (int y=h/2;y<h;++y) std::memcpy(at.row(y),&background[size_t(y-h/2)*w*4],size_t(w)*8);
        for (int k=0;k<12;++k) {
            const int left=(n*(k+5)*4+k*141)%(w+180)-180,top=h/2+k*(h/2-block)/12;
            for (int y=top;y<top+h/30;++y) for (int x=std::max(0,left);x<std::min(left+180,w);++x)
                put(at.row(y)+4*x,3.0*(k&1),2.0,0.5*(k%3));
        }
        for (int b=0;b<bits;++b) for (int y=h-block;y<h;++y) for (int x=b*block;x<(b+1)*block;++x) {
            const double v=n>>b&1;
            put(at.row(y)+4*x,v,v,v);
        }
    };
    // The conversion alone.
    std::vector<uint16_t> scratch(size_t(w)*h*3/2);
    uint8_t *planes[2]{reinterpret_cast<uint8_t *>(scratch.data()),reinterpret_cast<uint8_t *>(scratch.data()+size_t(w)*h)};
    const int strides[2]{w*2,w*2};
    std::vector<int> converting;
    for (int i=0;i<40;++i) {
        const auto start=std::chrono::steady_clock::now();
        check(deepToP010(src.picture,size,planes,strides),"the conversion failed");
        if (i>=5) converting.push_back(int(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count()));
    }
    Config cfg;cfg.mode=Mode::Motion;cfg.fps=60;cfg.mbps=60;
    Encoder encoder(size,cfg);
    encoder.allowDeep(true);
    Decoder decoder(size);
    std::vector<int> encoding,decoding;
    qint64 bytes=0;
    int worstLuma=0,worstChroma=0;
    double worstLight=0;
    QString shownBy;
    for (int i=0;i<frames;++i) {
        draw(i);
        auto packet=encoder.encode(src);
        if (!i && packet.codec!=Codec::Deep) {qInfo().noquote()<<"No 10-bit H.265 from VideoToolbox here, the stream uses"<<encoder.name();throw 77;}
        check(packet.codec==Codec::Deep && !packet.data.isEmpty() && src.asked && encoder.name()=="VideoToolbox HDR",
              "HDR left VideoToolbox mid-stream");
        packet.sequence=quint32(i+1);
        const auto pic=decoder.decode(packet);
        check(pic.yuv && (pic.yuv->format==AV_PIX_FMT_P010 || pic.yuv->format==AV_PIX_FMT_YUV420P10) &&
              pic.yuv->width==w && pic.yuv->height==h,"HDR decoded to another format or size");
        const auto &f=*pic.yuv;
        check(f.color_trc==AVCOL_TRC_SMPTE2084 && f.color_primaries==AVCOL_PRI_BT2020 && f.colorspace==AVCOL_SPC_BT2020_NCL &&
              f.color_range==AVCOL_RANGE_MPEG,"the stream does not say BT.2020 and PQ in video range");
        int n=0;
        for (int b=0;b<bits;++b) if (sample(f,0,b*block+block/2,h-block/2)>318) n|=1<<b;
        check(n==(i&((1<<bits)-1)),"the decoded picture belongs to another frame");
        if (i>=5) {encoding.push_back(int(packet.encodeUs));decoding.push_back(int(pic.decodeUs));bytes+=packet.data.size();}
        shownBy=pic.decoder;
        if (i%10 && i!=frames-1) continue;
        for (int k=0;k<12;++k) {
            const int x=(2*k+1)*w/24/2*2,y=h/4/2*2;
            const auto &p=patches[k];
            const int luma=sample(f,0,x,y);
            worstLuma=std::max(worstLuma,std::abs(luma-lumaCode(p[0],p[1],p[2])));
            const double c[3]{pq(p[0]),pq(p[1]),pq(p[2])},yy=kr*c[0]+kg*c[1]+kb*c[2];
            worstChroma=std::max({worstChroma,std::abs(sample(f,1,x,y)-int(512.5+896*(c[2]-yy)/1.8814)),
                                  std::abs(sample(f,2,x,y)-int(512.5+896*(c[0]-yy)/1.4746))});
            if (k>=3 && k<=8) worstLight=std::max(worstLight,std::abs(nits((luma-64)/876.)/(p[0]*203)-1));
        }
        if (i==frames-1) {
            // What viewers without HDR show: white as white, black as black.
            const auto shown=pic.image();
            const auto white=shown.pixel(11*w/24,h/4),black=shown.pixel(w/24,h/4);
            check(std::min({qRed(white),qGreen(white),qBlue(white)})>=245 && std::max({qRed(black),qGreen(black),qBlue(black)})<=10,
                  "viewers without HDR do not see white and black");
        }
    }
    check(worstLuma<=2 && worstChroma<=3 && worstLight<0.03,"light changed on its way through H.265");
    // A viewer without HDR gets ordinary color from the same capture.
    encoder.allowDeep(false);
    draw(frames);
    check(encoder.encode(src).codec==Codec::AVC420 && encoder.name()=="VideoToolbox","no ordinary color without HDR");
    qInfo().noquote()<<QString("%1x%2 HDR from a Mac, VideoToolbox HDR to %3 decoder, %4 frames").arg(w).arg(h).arg(shownBy).arg(frames);
    qInfo().noquote()<<"  conversion"<<times(converting)<<"| encode with conversion"<<times(encoding)<<"| decode"<<times(decoding)
        <<QString("| %1 bytes per frame | off by %2 luma, %3 chroma steps, %4 % light")
              .arg(bytes/qint64(encoding.size())).arg(worstLuma).arg(worstChroma).arg(worstLight*100,0,'f',2);
}
// The main display, if it shows HDR now.
int real() {
    const auto screen=displays().value(0);
    auto source=capture(screen,60,{});
    if (source->white()<=0) {qInfo()<<"The main display does not show HDR now";return 77;}
    const QSize size(screen.pixels.width()&~1,screen.pixels.height()&~1);
    check(size==screen.pixels,"the display has an odd size");
    Config cfg;cfg.mode=Mode::Motion;cfg.fps=60;
    Encoder encoder(size,cfg);
    encoder.allowDeep(true);
    int deep=0;
    std::vector<int> encoding;
    for (int i=0;i<300 && deep<60;++i) {
        if (!source->acquire(100)) continue;
        const auto packet=encoder.encode(*source);
        source->release();
        if (packet.codec==Codec::Deep) {++deep;encoding.push_back(int(packet.encodeUs));}
    }
    check(deep>0,"the capture of an HDR display gave no HDR video");
    qInfo().noquote()<<deep<<"HDR pictures from the main display with"<<encoder.name()<<"- encode"<<times(encoding);
    return 0;
}
#endif
}
int main(int argc,char **argv) {
    try {
        @autoreleasepool {
#ifndef FLUX_LITE
            av_log_set_level(AV_LOG_ERROR);
            if (argc>1 && !std::strcmp(argv[1],"--real")) return real();
#endif
            configuration();
            conversion();
#ifndef FLUX_LITE
            roundTrip({1920,1080},120);
            roundTrip({3840,2160},60);
#endif
        }
    } catch (int skipped) {
        return skipped;
    } catch (const std::exception &e) {
        qCritical()<<e.what();
        return 1;
    }
    Q_UNUSED(argc);Q_UNUSED(argv);
    return 0;
}
