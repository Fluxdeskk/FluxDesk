// Hardware video on this computer. Motion goes through the platform's encoder
// and back through the viewer's decoder frame by frame, with timing. Exits with
// 77, which CTest reports as skipped, when there is no hardware encoder.
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <cstdio>
#include "media.h"
#include <QDebug>
#include <algorithm>
#include <cmath>
#include <stdexcept>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/pixfmt.h>
}
using namespace flux;
namespace {
void verify(bool ok,const char *message) {if (!ok) throw std::runtime_error(message);}
// The frame number in large blocks, so that a decoded picture can be matched
// to the frame it came from even after lossy compression.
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
double psnr(const QImage &a,const QImage &b) {
    double error=0;
    for (int y=0;y<a.height();++y) {
        const auto *p=reinterpret_cast<const QRgb *>(a.constScanLine(y)),*q=reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x=0;x<a.width();++x) for (int s:{0,8,16}) {const int d=int(p[x]>>s&255)-int(q[x]>>s&255);error+=d*d;}
    }
    return error ? 10*std::log10(65025.0*3*a.width()*a.height()/error) : 99;
}
// Bars that move every frame over gradients and a fine checkerboard.
struct Moving final : Capture {
    QImage img;
    int n=-1;
    explicit Moving(QSize s) : img(s,QImage::Format_RGB32) {}
    bool acquire(int) override {
        ++n;
        const int w=img.width(),h=img.height();
        for (int y=0;y<h;++y) {
            auto *row=reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x=0;x<w;++x) row[x]=qRgb(x*255/w,y*255/h,((x>>3)^(y>>3))&1 ? 200 : 60);
        }
        for (int k=0;k<12;++k) {
            const int left=(n*(k+5)*4+k*141)%(w+180)-180,top=k*h/12;
            for (int y=top;y<top+h/14;++y) {
                auto *row=reinterpret_cast<QRgb *>(img.scanLine(y));
                std::fill(row+std::max(0,left),row+std::clamp(left+180,0,w),qRgb(32+k*12,198,177-k*6));
            }
        }
        stamp(img,n);
        return true;
    }
    QImage pixels() override {return img;}
    void release() override {}
};
QString times(QList<int> us) {
    std::sort(us.begin(),us.end());
    return QString("median %1 ms, p95 %2 ms").arg(us[us.size()/2]/1000.0,0,'f',2).arg(us[us.size()*95/100]/1000.0,0,'f',2);
}
// False when this computer has no hardware encoder for Motion.
bool motion(QSize size,int frames) {
    Config cfg;cfg.mode=Mode::Motion;
    Moving src(size);
    Encoder encoder(size,cfg);
    Decoder decoder(size);
    QList<int> encode,decode;
    qint64 bytes=0;
    double worst=99;
    QString shownBy;
    for (int i=0;i<frames;++i) {
        verify(src.acquire(0),"The test pattern stopped");
        auto packet=encoder.encode(src);
        src.release();
        if (!i && packet.codec!=Codec::AVC420) {
            qInfo().noquote()<<"No hardware encoder for Motion at"<<size.width()<<"x"<<size.height()<<"- the stream uses"<<encoder.name();
            return false;
        }
        verify(packet.codec==Codec::AVC420 && !packet.data.isEmpty(),"Motion left the hardware encoder mid-stream");
        packet.sequence=quint32(i+1);
        const auto pic=decoder.decode(packet);
        verify(pic.yuv && pic.yuv->width==size.width() && pic.yuv->height==size.height(),"Decoded size differs");
        if (i>=5) {encode<<int(packet.encodeUs);decode<<int(pic.decodeUs);bytes+=packet.data.size();}
        if (i%10==0 || i==frames-1) {
            const auto shown=pic.image();
            // A picture from an earlier frame would mean the encoder holds frames back.
            verify(number(shown)==(i&((1<<bits)-1)),"The decoded picture belongs to another frame");
            worst=std::min(worst,psnr(shown,src.img));
        }
        shownBy=pic.decoder;
    }
    qInfo().noquote()<<QString("%1x%2 Motion, %3 to %4 decoder, %5 frames").arg(size.width()).arg(size.height())
        .arg(encoder.name(),shownBy).arg(frames);
    qInfo().noquote()<<"  encode"<<times(encode)<<"| decode"<<times(decode)
        <<QString("| %1 bytes per frame | lowest PSNR %2 dB").arg(bytes/encode.size()).arg(worst,0,'f',1);
    verify(worst>=30,"Motion quality is too low");
    return true;
}
// Studio needs H.264 4:4:4, which only NVENC offers. Elsewhere Studio must
// fall back to Weave, which keeps every pixel.
void studio(QSize size) {
    Config cfg;cfg.mode=Mode::Studio;
    Moving src(size);
    Encoder encoder(size,cfg);
    Decoder decoder(size);
    for (int i=0;i<4;++i) {
        src.acquire(0);
        auto packet=encoder.encode(src);
        packet.sequence=quint32(i+1);
        const auto shown=decoder.decode(packet).image();
        if (packet.codec==Codec::AVC444) verify(psnr(shown,src.img)>=30,"Studio 4:4:4 quality is too low");
        else verify(packet.codec==Codec::Weave && shown==src.img,"The Studio fallback lost pixels");
    }
    qInfo().noquote()<<"Studio at"<<size.width()<<"x"<<size.height()<<"uses"<<encoder.name();
}
// A viewer shows HDR video from Windows hosts as H.265 with 10 bits and PQ.
// Make such a stream with a hardware encoder here, if there is one, and show it
// through the viewer's decoder: white at 203 nits on the left, black on the right.
void deepColor(QSize size) {
    const int w=size.width(),h=size.height();
    AVCodecContext *ctx=nullptr;
    const char *used=nullptr;
    for (auto name:{"hevc_videotoolbox","hevc_nvenc","hevc_qsv","hevc_amf"}) {
        const auto *codec=avcodec_find_encoder_by_name(name);
        if (!codec || !(ctx=avcodec_alloc_context3(codec))) continue;
        ctx->width=w;ctx->height=h;ctx->time_base={1,60};ctx->framerate={60,1};
        ctx->max_b_frames=0;ctx->bit_rate=40000000;ctx->flags|=AV_CODEC_FLAG_LOW_DELAY;
        ctx->pix_fmt=AV_PIX_FMT_P010;ctx->color_range=AVCOL_RANGE_MPEG;ctx->colorspace=AVCOL_SPC_BT2020_NCL;
        ctx->color_primaries=AVCOL_PRI_BT2020;ctx->color_trc=AVCOL_TRC_SMPTE2084;
        AVDictionary *opts=nullptr;
        av_dict_set(&opts,"profile","main10",0);
        const bool open=avcodec_open2(ctx,codec,&opts)>=0;
        av_dict_free(&opts);
        if (open) {used=name;break;}
        avcodec_free_context(&ctx);
    }
    if (!used) {qInfo()<<"No hardware H.265 10-bit encoder to make an HDR test stream";return;}
    auto *f=av_frame_alloc();
    auto *pkt=av_packet_alloc();
    verify(f && pkt,"Out of memory");
    f->format=AV_PIX_FMT_P010;f->width=w;f->height=h;
    verify(av_frame_get_buffer(f,32)>=0,"Out of memory");
    // Other encoders may hold packets back, so collect the whole stream first.
    constexpr int frames=20;
    QList<QByteArray> stream;
    auto collect=[&]{
        while (avcodec_receive_packet(ctx,pkt)>=0) {
            stream<<QByteArray(reinterpret_cast<const char *>(pkt->data),pkt->size);
            av_packet_unref(pkt);
        }
    };
    for (int i=0;i<frames;++i) {
        verify(av_frame_make_writable(f)>=0,"Frame not writable");
        const int edge=w/2+(i%2)*2; // A small change keeps every frame new.
        for (int y=0;y<h;++y) {
            auto *luma=reinterpret_cast<uint16_t *>(f->data[0]+y*f->linesize[0]);
            for (int x=0;x<w;++x) luma[x]=uint16_t((x<edge ? 572 : 64)<<6);
        }
        for (int y=0;y<h/2;++y) std::fill_n(reinterpret_cast<uint16_t *>(f->data[1]+y*f->linesize[1]),w,uint16_t(512<<6));
        f->pts=i;
        verify(avcodec_send_frame(ctx,f)>=0,"The HDR test encoder failed");
        collect();
    }
    avcodec_send_frame(ctx,nullptr);
    collect();
    verify(stream.size()==frames,"The HDR test encoder lost frames");
    Decoder decoder(size);
    QList<int> decode;
    QString shownBy;
    QImage shown;
    for (int i=0;i<frames;++i) {
        Packet packet;
        packet.codec=Codec::Deep;packet.sequence=quint32(i+1);packet.data=stream[i];
        const auto pic=decoder.decode(packet);
        verify(pic.yuv && (pic.yuv->format==AV_PIX_FMT_P010 || pic.yuv->format==AV_PIX_FMT_YUV420P10),"HDR decoded to another format");
        if (i) decode<<int(pic.decodeUs);
        shownBy=pic.decoder;
        if (i==frames-1) shown=pic.image();
    }
    av_packet_free(&pkt);av_frame_free(&f);avcodec_free_context(&ctx);
    const auto white=shown.pixel(w/4,h/2),black=shown.pixel(w*3/4,h/2);
    verify(std::min({qRed(white),qGreen(white),qBlue(white)})>=245,"HDR reference white is not white");
    verify(std::max({qRed(black),qGreen(black),qBlue(black)})<=10,"HDR black is not black");
    qInfo().noquote()<<QString("%1x%2 HDR 10-bit from %3, %4 decoder: decode %5").arg(w).arg(h).arg(QString::fromLatin1(used),shownBy,times(decode));
}
}
int main() {
    av_log_set_level(AV_LOG_ERROR);
#ifdef __APPLE__
    // A virtual machine's video encoder is paravirtualized and says nothing about the hardware.
    int vm=0;size_t size=sizeof vm;
    if (sysctlbyname("kern.hv_vmm_present",&vm,&size,nullptr,0)==0 && vm) {std::puts("Virtual machine. Skipped.");return 77;}
#endif
    try {
        studio({1280,720});
        if (!motion({1920,1080},120)) return 77;
        motion({3840,2160},60);
        if (Decoder::supportsDeep()) for (auto size:{QSize(1920,1080),QSize(3840,2160)}) deepColor(size);
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
