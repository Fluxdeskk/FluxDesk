// Studio as H.265 4:4:4, which a host without H.264 4:4:4 sends to a viewer
// that can show it. Quick Sync and NVENC make it in FluxDesk. Here libx265
// stands in for them behind a switch for tests, because it is GPL and never
// part of FluxDesk. Exits with 77, which CTest reports as skipped, where this
// FFmpeg has no libx265.
#include "link.h"
#include "media.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QSslSocket>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <stdexcept>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}
using namespace flux;
using Testing = Encoder::Testing;
namespace {
void verify(bool ok,const char *message) {if (!ok) throw std::runtime_error(message);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
// The frame number in large blocks, so that a decoded picture can be matched
// to the frame it came from.
constexpr int block=48,bits=10;
void stamp(QImage &img,int n) {
    for (int b=0;b<bits;++b) for (int y=0;y<block;++y) {
        auto *row=reinterpret_cast<QRgb *>(img.scanLine(y))+b*block;
        std::fill(row,row+block,n>>b&1 ? qRgb(255,255,255) : qRgb(0,0,0));
    }
}
int number(const QImage &img) {
    int n=0;
    for (int b=0;b<bits;++b) if (qGray(img.pixel(b*block+block/2,block/2))>128) n|=1<<b;
    return n;
}
double psnr(const QImage &a,const QImage &b,QRect area={}) {
    if (area.isNull()) area=a.rect();
    double error=0;
    for (int y=area.top();y<=area.bottom();++y) {
        const auto *p=reinterpret_cast<const QRgb *>(a.constScanLine(y)),*q=reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x=area.left();x<=area.right();++x) for (int s:{0,8,16}) {const int d=int(p[x]>>s&255)-int(q[x]>>s&255);error+=d*d;}
    }
    return error ? 10*std::log10(65025.0*3*area.width()*area.height()/error) : 99;
}
// BT.709 color differences in 8-bit steps.
struct Chroma {double cb,cr;};
Chroma chroma(QRgb c) {
    const double y=0.2126*qRed(c)+0.7152*qGreen(c)+0.0722*qBlue(c);
    return {(qBlue(c)-y)/1.8556,(qRed(c)-y)/1.5748};
}
// Text in color, as letters of one-pixel strokes on light and dark ground,
// which is what chroma subsampling smears. Bars move across the lower third
// and the frame number changes, so that every frame is new. With hints it
// also says what changed, like the capture of a real display.
struct Page final : Capture {
    QImage still,img;
    QRect text;
    std::vector<QPoint> edges; // Strokes and the pixels next to them.
    QPoint red,blue;           // A stem with ground on both sides.
    bool hinted;
    int n=-1;
    std::vector<weave::Box> changed;
    explicit Page(QSize s,bool hints=false) : still(s,QImage::Format_RGB32),hinted(hints) {
        const int w=s.width(),h=s.height();
        text=QRect(0,block+4,w,h*2/3-block-4);
        const int middle=text.top()+text.height()/2;
        for (int y=0;y<h;++y) std::fill_n(reinterpret_cast<QRgb *>(still.scanLine(y)),w,y<middle ? qRgb(255,255,255) : qRgb(30,30,30));
        static const QRgb onLight[]{qRgb(220,30,30),qRgb(20,60,220),qRgb(20,150,40),qRgb(190,30,190),qRgb(230,120,0),qRgb(0,140,160)};
        static const QRgb onDark[]{qRgb(255,110,110),qRgb(110,170,255),qRgb(120,220,120),qRgb(235,200,80),qRgb(200,140,255),qRgb(80,220,220)};
        std::vector<uchar> near(size_t(w)*h);
        // Letters in cells of seven by fourteen pixels: a stem, a bar and a dot.
        for (int top=text.top()+2;top+12<text.bottom();top+=14) {
            if (top<middle && top+12>=middle) continue;
            for (int left=4,k=0;left+7<w;left+=7,++k) {
                const QRgb c=(top<middle ? onLight : onDark)[(k/5+top/14)%6];
                auto put=[&](int x,int y){
                    still.setPixel(x,y,c);
                    for (auto d:{QPoint(0,0),QPoint(-1,0),QPoint(1,0),QPoint(0,-1),QPoint(0,1)}) near[size_t(y+d.y())*w+x+d.x()]=1;
                };
                for (int y=1;y<10;++y) put(left+1,top+y);
                for (int x=2;x<5;++x) put(x+left,top+5);
                put(left+4,top+2);
                if (red.isNull() && c==onLight[0]) red={left+1,top+8};
                if (blue.isNull() && c==onLight[1]) blue={left+1,top+8};
            }
        }
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) if (near[size_t(y)*w+x]) edges.push_back({x,y});
        verify(!red.isNull() && !blue.isNull(),"The test page has no letters");
    }
    std::vector<weave::Box> bars(int frame) const {
        std::vector<weave::Box> list;
        const int w=still.width(),h=still.height(),top=text.bottom()+1;
        for (int k=0;k<6;++k) {
            const int left=(frame*(k+3)*6+k*97)%(w+160)-160,from=std::max(0,left),to=std::clamp(left+160,0,w);
            if (to>from) list.push_back({from,top+k*(h-top)/6,to-from,(h-top)/8});
        }
        return list;
    }
    bool acquire(int) override {
        ++n;
        img=still.copy();
        const auto now=bars(n);
        for (size_t k=0;k<now.size();++k) for (int y=now[k].y;y<now[k].y+now[k].height;++y) {
            auto *row=reinterpret_cast<QRgb *>(img.scanLine(y));
            std::fill_n(row+now[k].x,now[k].width,qRgb(40+int(k)*30,180-int(k)*20,200-int(k)*25));
        }
        stamp(img,n);
        changed=bars(n-1);
        changed.insert(changed.end(),now.begin(),now.end());
        changed.push_back({0,0,bits*block,block});
        return true;
    }
    QImage pixels() override {return img;}
    bool nativeDamage() const override {return hinted;}
    std::span<const weave::Box> damage() const override {return changed;}
    void release() override {}
};
// How far colors run into the pixels next to them: the mean error of Cb and
// Cr on the strokes of the letters and around them.
double bleeding(const QImage &shown,const Page &page) {
    double sum=0;
    for (auto p:page.edges) {
        const auto a=chroma(shown.pixel(p)),b=chroma(page.still.pixel(p));
        sum+=std::abs(a.cb-b.cb)+std::abs(a.cr-b.cr);
    }
    return sum/double(page.edges.size());
}
// The same page through 4:2:0 without any compression, for comparison.
QImage subsampled(const QImage &img) {
    const int w=img.width(),h=img.height();
    auto *there=sws_getContext(w,h,AV_PIX_FMT_BGRA,w,h,AV_PIX_FMT_YUV420P,SWS_BILINEAR,nullptr,nullptr,nullptr);
    auto *back=sws_getContext(w,h,AV_PIX_FMT_YUV420P,w,h,AV_PIX_FMT_BGRA,SWS_BILINEAR|SWS_FULL_CHR_H_INT|SWS_ACCURATE_RND,nullptr,nullptr,nullptr);
    verify(there && back,"No scaler for 4:2:0");
    const int *coeff=sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(there,coeff,1,coeff,0,0,65536,65536);
    sws_setColorspaceDetails(back,coeff,0,coeff,1,0,65536,65536);
    std::vector<uint8_t> y(size_t(w)*h),u(size_t(w/2)*(h/2)),v(u.size());
    uint8_t *planes[4]{y.data(),u.data(),v.data()};
    int lines[4]{w,w/2,w/2};
    const uint8_t *from[4]{img.constBits()};
    int stride[4]{int(img.bytesPerLine())};
    sws_scale(there,from,stride,0,h,planes,lines);
    QImage out(w,h,QImage::Format_RGB32);
    uint8_t *to[4]{out.bits()};
    int outStride[4]{int(out.bytesPerLine())};
    sws_scale(back,planes,lines,0,h,to,outStride);
    sws_freeContext(there);sws_freeContext(back);
    return out;
}
QString times(QList<int> us) {
    std::sort(us.begin(),us.end());
    return QString("median %1 ms, p95 %2 ms").arg(us[us.size()/2]/1000.0,0,'f',2).arg(us[us.size()*95/100]/1000.0,0,'f',2);
}
// The decoded planes themselves carry a one-pixel step of color.
void fullChroma(const AVFrame &f,const Page &page) {
    const auto *format=av_pix_fmt_desc_get(AVPixelFormat(f.format));
    verify(format && !format->log2_chroma_w && !format->log2_chroma_h,"The decoded picture has less color than 4:4:4");
    const auto step=[&](QPoint at,int plane,bool cr){
        const auto here=chroma(page.still.pixel(at)),next=chroma(page.still.pixel(at+QPoint(1,0)));
        const double wanted=std::abs((cr ? here.cr-next.cr : here.cb-next.cb)*224/255);
        const auto *row=f.data[plane]+ptrdiff_t(at.y())*f.linesize[plane];
        return std::abs(int(row[at.x()])-int(row[at.x()+1]))>=0.6*wanted;
    };
    verify(step(page.red,2,true) && step(page.blue,1,false),"A one-pixel letter lost its color in the decoded planes");
}
// libx265 into the viewer's decoder, frame by frame, at the default 80 Mbps:
// every column keeps its own color, and the times of the decoder at this
// size. The first picture fits the encoder's buffer of two frames, and the
// letters sharpen in the frames after it. At 4K each letter gets a quarter of
// the bits, so `least` and `better` (how much less color error than 4:2:0
// without any compression) apply to the last picture.
void roundtrip(QSize size,int frames,double least,int better) {
    Encoder::testHevc444(Testing::Software);
    Config cfg;cfg.mode=Mode::Studio;cfg.fps=60;cfg.mbps=80;
    Page src(size);
    Encoder encoder(size,cfg);
    encoder.allowHevc444(true);
    Decoder decoder(size);
    QList<int> encode,decode,display;
    qint64 bytes=0;
    int first=0;
    double lowest=99,last=0,smear=0;
    QString shownBy;
    for (int i=0;i<frames;++i) {
        verify(src.acquire(0),"The test page stopped");
        auto packet=encoder.encode(src);
        verify(packet.codec==Codec::HEVC444 && !packet.data.isEmpty(),"Studio did not use H.265 4:4:4");
        packet.sequence=quint32(i+1);
        const auto pic=decoder.decode(packet);
        verify(pic.yuv && pic.yuv->format==AV_PIX_FMT_YUV444P && pic.yuv->width==size.width() && pic.yuv->height==size.height(),
               "The viewer decoded another format or size");
        if (!i) first=int(pic.decodeUs);
        else if (i>=5) {encode<<int(packet.encodeUs);decode<<int(pic.decodeUs);bytes+=packet.data.size();}
        if (i%10==9 || i==frames-1) {
            QElapsedTimer clock;clock.start();
            const auto shown=pic.image();
            display<<int(clock.nsecsElapsed()/1000);
            verify(number(shown)==(i&((1<<bits)-1)),"The decoded picture belongs to another frame");
            fullChroma(*pic.yuv,src);
            last=psnr(shown,src.img);
            lowest=std::min(lowest,last);
            smear=bleeding(shown,src);
        }
        shownBy=pic.decoder;
    }
    Encoder::testHevc444(Testing::Off);
    const double subsampledSmear=bleeding(subsampled(src.still),src);
    qInfo().noquote()<<QString("%1x%2 Studio, %3 to the %4 decoder, %5 frames").arg(size.width()).arg(size.height())
        .arg(encoder.name(),shownBy).arg(frames);
    qInfo().noquote()<<"  decode: first picture"<<QString::number(first/1000.0,'f',2)<<"ms, then"<<times(decode)
        <<"| shown by the processor"<<times(display)<<"| encode"<<times(encode);
    qInfo().noquote()<<QString("  %1 bytes per frame | lowest PSNR %2 dB, %3 dB at the end | color error at letters %4, uncompressed 4:2:0 %5")
        .arg(bytes/encode.size()).arg(lowest,0,'f',1).arg(last,0,'f',1).arg(smear,0,'f',2).arg(subsampledSmear,0,'f',2);
    verify(lowest>=20 && last>=least,"Studio quality is too low");
    verify(subsampledSmear>=20,"The letters do not show chroma subsampling");
    verify(smear*better<=subsampledSmear,"Colors ran into neighbouring pixels");
}
// The host's choice in Studio: Weave until the viewer can show H.265 4:4:4,
// H.265 then, and Weave again with a whole picture once it cannot. Weave has
// to start over, because the capture only says what changed since the
// previous frame.
void choice() {
    const QSize size(640,360);
    Config cfg;cfg.mode=Mode::Studio;cfg.fps=30;
    Page src(size,true);
    Decoder decoder(size);
    quint32 sequence=0;
    const auto step=[&](Encoder &encoder,bool allowed){
        encoder.allowHevc444(allowed);
        src.acquire(0);
        auto packet=encoder.encode(src);
        packet.sequence=++sequence;
        return std::make_pair(packet.codec,decoder.decode(packet).image());
    };
    Encoder::testHevc444(Testing::Software);
    {
        Encoder encoder(size,cfg);
        for (int i=0;i<3;++i) {
            const auto [codec,shown]=step(encoder,false);
            verify(codec==Codec::Weave && shown==src.img,"A viewer without H.265 4:4:4 did not get exact Weave");
        }
        for (int i=0;i<3;++i) {
            const auto [codec,shown]=step(encoder,true);
            verify(codec==Codec::HEVC444 && psnr(shown,src.img)>=34,"Studio did not change over to H.265 4:4:4");
        }
        for (int i=0;i<3;++i) {
            const auto [codec,shown]=step(encoder,false);
            verify(codec==Codec::Weave && shown==src.img,"Weave after H.265 4:4:4 lost pixels");
        }
    }
    // A broken host sends it anyway. Motion never does.
    Encoder::testHevc444(Testing::Forced);
    Encoder forced(size,cfg);
    verify(step(forced,false).first==Codec::HEVC444,"The switch for tests did not force H.265 4:4:4");
    Config motion=cfg;motion.mode=Mode::Motion;
    Encoder moving(size,motion);
    moving.allowHevc444(true);
    src.acquire(0);
    verify(moving.encode(src).codec!=Codec::HEVC444,"Motion used H.265 4:4:4");
    Encoder::testHevc444(Testing::Off);
    qInfo()<<"Studio changed between Weave and H.265 4:4:4 with what the viewer can show";
}
// A short stream from libx265 itself, in any format.
QList<QByteArray> stream(QSize size,AVPixelFormat format,const char *profile,int frames) {
    const auto *codec=avcodec_find_encoder_by_name("libx265");
    auto *ctx=codec ? avcodec_alloc_context3(codec) : nullptr;
    verify(ctx,"No libx265");
    ctx->width=size.width();ctx->height=size.height();ctx->time_base={1,30};ctx->framerate={30,1};
    ctx->pix_fmt=format;ctx->max_b_frames=0;ctx->bit_rate=4000000;
    ctx->colorspace=AVCOL_SPC_BT709;ctx->color_range=AVCOL_RANGE_MPEG;
    AVDictionary *opts=nullptr;
    av_dict_set(&opts,"preset","ultrafast",0);av_dict_set(&opts,"tune","zerolatency",0);
    av_dict_set(&opts,"profile",profile,0);av_dict_set(&opts,"x265-params","log-level=none",0);
    const bool open=avcodec_open2(ctx,codec,&opts)>=0;
    av_dict_free(&opts);
    verify(open,"libx265 did not start");
    auto *f=av_frame_alloc();
    auto *pkt=av_packet_alloc();
    verify(f && pkt,"Out of memory");
    f->format=format;f->width=size.width();f->height=size.height();
    verify(av_frame_get_buffer(f,32)>=0,"Out of memory");
    const auto *desc=av_pix_fmt_desc_get(format);
    QList<QByteArray> out;
    auto collect=[&]{
        while (avcodec_receive_packet(ctx,pkt)>=0) {out<<QByteArray(reinterpret_cast<const char *>(pkt->data),pkt->size);av_packet_unref(pkt);}
    };
    for (int i=0;i<frames;++i) {
        verify(av_frame_make_writable(f)>=0,"Frame not writable");
        for (int p=0;p<3;++p) {
            const int w=p ? AV_CEIL_RSHIFT(size.width(),desc->log2_chroma_w) : size.width();
            const int h=p ? AV_CEIL_RSHIFT(size.height(),desc->log2_chroma_h) : size.height();
            for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
                const int value=(x*3+y*2+i*5+p*60)&255;
                if (desc->comp[0].depth>8) reinterpret_cast<uint16_t *>(f->data[p]+y*f->linesize[p])[x]=uint16_t(value*4);
                else f->data[p][y*f->linesize[p]+x]=uint8_t(value);
            }
        }
        f->pts=i;
        verify(avcodec_send_frame(ctx,f)>=0,"libx265 failed");
        collect();
    }
    avcodec_send_frame(ctx,nullptr);
    collect();
    av_packet_free(&pkt);av_frame_free(&f);avcodec_free_context(&ctx);
    verify(out.size()==frames,"libx265 lost frames");
    return out;
}
// The viewer's decoder takes 8-bit 4:4:4 of the agreed size for Studio in
// H.265 and nothing else, and survives damaged pictures.
void malformed() {
    av_log_set_level(AV_LOG_QUIET);
    const QSize size(320,240);
    const auto refused=[&](const QList<QByteArray> &packets,Codec codec=Codec::HEVC444,QSize at=QSize(320,240)){
        Decoder decoder(at);
        for (int i=0;i<packets.size();++i) {
            Packet p;p.codec=codec;p.sequence=quint32(i+1);p.data=packets[i];
            Picture pic;
            try {pic=decoder.decode(p);} catch (const std::exception &) {return true;}
            verify(pic.yuv && pic.yuv->format==AV_PIX_FMT_YUV444P && pic.yuv->width==at.width() && pic.yuv->height==at.height(),
                   "The decoder let another picture through");
        }
        return false;
    };
    const auto good=stream(size,AV_PIX_FMT_YUV444P,"main444-8",3);
    verify(!refused(good),"A valid H.265 4:4:4 stream was refused");
    verify(refused(stream(size,AV_PIX_FMT_YUV420P,"main",3)),"H.265 4:2:0 passed as 4:4:4");
    verify(refused(stream(size,AV_PIX_FMT_YUV444P10,"main444-10",3)),"10-bit H.265 passed as 8-bit 4:4:4");
    verify(refused(good,Codec::HEVC444,QSize(640,480)),"H.265 4:4:4 of another size passed");
    verify(refused({QByteArray(4096,'\x5a')}),"Noise passed as H.265 4:4:4");
    verify(refused({QByteArray("\x00\x00\x00\x01\x40\x01",6)+QByteArray(64,'\xff')}),"A broken parameter set passed");
    verify(refused({good[0].left(40)}),"Parameter sets without a picture passed");
    verify(refused(good,Codec::VP9) && refused(good,Codec::AV1),"H.265 passed as VP9 or AV1");
    verify(refused(good,Codec(quint8(Codec::AV1)+1)),"An unknown kind of video passed");
    // Damaged pictures may fail or show damage. Nothing else may happen.
    std::mt19937 random(444);
    int failed=0;
    for (int i=0;i<200;++i) {
        auto packets=good;
        auto &target=packets[i%3];
        if (i%4==0) target.truncate(int(random()%quint32(target.size())));
        else for (int k=0;k<1+i%5;++k) target[int(random()%quint32(target.size()))]^=char(1<<(random()%8));
        failed+=refused(packets);
    }
    av_log_set_level(AV_LOG_ERROR);
    qInfo()<<"The decoder refused other formats, sizes and kinds, and survived"<<200<<"damaged streams, of which"<<failed<<"failed";
}
// Complete sessions on this computer, over TLS and QUIC.
const QSize sessionSize(640,360);
std::unique_ptr<Capture> page(const Display &d,int,Sound) {return std::make_unique<Page>(d.pixels);}
struct Result {QList<int> codecs;quint32 abilities=0;bool ended=false;QString why;QImage last;int frames=0;};
Result session(bool quic,Testing testing,bool oldViewer,bool oldHost,const std::function<bool(const Result &)> &done) {
    Encoder::testHevc444(testing);
    Link host(&page),viewer;
    if (oldViewer) viewer.limitAbilities(~quint32(StudioHevc));
    if (oldHost) host.limitAbilities(~quint32(StudioHevc));
    Result r;
    QObject here;
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
    QObject::connect(&viewer,&Link::abilitiesChanged,&here,[&](quint32 a){r.abilities=a;});
    QObject::connect(&viewer,&Link::finished,&here,[&](QString why){r.ended=true;r.why=why;});
    QObject::connect(&viewer,&Link::frame,&here,[&](int id,const Picture &p){
        if (r.codecs.isEmpty() || r.codecs.last()!=int(p.codec)) r.codecs.append(int(p.codec));
        r.last=p.image();++r.frames;
        viewer.presented(id,p.sequence);
    });
    Config cfg;cfg.mode=Mode::Studio;cfg.fps=30;cfg.mbps=40;
    cfg.screens.append({"one","One",{{},sessionSize},sessionSize});
    if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
    else host.host(cfg,QHostAddress::LocalHost,0);
    until(quic?20000:10000,[&]{return done(r);});
    // Ending it here is not part of the result.
    QObject::disconnect(&viewer,nullptr,&here,nullptr);
    viewer.stop();host.stop();
    Encoder::testHevc444(Testing::Off);
    return r;
}
QString told(const char *what,const Result &r) {
    static const QStringList names{"RGB","H.264 4:2:0","H.264 4:4:4","Weave","Weave 2","HDR","H.265 4:4:4"};
    QStringList seen;
    for (int c:r.codecs) seen<<names.value(c,"?");
    return QString("  %1: %2 in %3 frames%4").arg(what,seen.isEmpty() ? "nothing" : seen.join(" then ")).arg(r.frames)
        .arg(r.ended ? ", then the viewer ended it: "+r.why : QString());
}
void sessions(bool quic) {
    const Page reference(sessionSize);
    const auto letters=reference.text;
    const auto frames=[](int n){return [n](const Result &r){return r.ended || r.frames>=n;};};
    // Both sides know it. This computer has no H.264 4:4:4, so the session
    // uses H.265 4:4:4 from the start or soon after.
    auto both=session(quic,Testing::Software,false,false,[](const Result &r){
        return r.ended || (r.frames>=30 && r.codecs.last()==int(Codec::HEVC444));
    });
    qInfo().noquote()<<told("both new",both);
    verify(!both.ended && (both.abilities&StudioHevc) && both.codecs.last()==int(Codec::HEVC444),"A session did not use H.265 4:4:4");
    verify(psnr(both.last,reference.still,letters)>=34 && bleeding(both.last,reference)<=8,"H.265 4:4:4 in a session lost colors");
    // An earlier viewer, and an earlier host, get what they got before.
    for (const bool oldViewer:{true,false}) {
        auto old=session(quic,Testing::Software,oldViewer,!oldViewer,frames(30));
        qInfo().noquote()<<told(oldViewer ? "earlier viewer" : "earlier host",old);
        verify(!old.ended && !(old.abilities&StudioHevc) && !old.codecs.contains(int(Codec::HEVC444)),
               "H.265 4:4:4 was used without an agreement");
        verify(old.codecs==QList<int>{int(Codec::Weave)} || old.codecs==QList<int>{int(Codec::AVC444)},"An earlier version got another kind of video");
        if (old.codecs.first()==int(Codec::Weave))
            verify(old.last.copy(letters)==reference.still.copy(letters),"The Weave fallback lost pixels");
    }
    // A host that sends it to a viewer that did not say it can show it, or
    // after it said itself that it would not.
    for (const bool oldViewer:{true,false}) {
        auto forged=session(quic,Testing::Forced,oldViewer,!oldViewer,[](const Result &r){return r.ended;});
        qInfo().noquote()<<told(oldViewer ? "forged to an earlier viewer" : "forged by a host that declined",forged);
        verify(forged.ended && forged.why.contains("Invalid"),"A viewer accepted H.265 4:4:4 without an agreement");
        if (oldViewer) verify(!forged.codecs.contains(int(Codec::HEVC444)),"An earlier viewer showed H.265 4:4:4");
    }
    qInfo()<<"Sessions with H.265 4:4:4, with earlier versions and with forged video passed"<<(quic?"over QUIC":"over TLS");
}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
    av_log_set_level(AV_LOG_ERROR);
    if (!avcodec_find_encoder_by_name("libx265")) {
        qInfo()<<"This FFmpeg has no libx265 to make H.265 4:4:4 with";
        return 77;
    }
    try {
        verify(Decoder::supportsHevc444(),"This FFmpeg cannot decode H.265 4:4:4");
        malformed();
        choice();
        roundtrip({1920,1080},60,42,8);
        roundtrip({3840,2160},60,30,3);
        sessions(false);
        sessions(true);
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
