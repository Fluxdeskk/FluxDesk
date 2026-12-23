#include "soundcodec.h"
#ifndef FLUX_LITE
#include "log.h"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}
#include <algorithm>
#include <cmath>
#include <cstring>
#endif

namespace flux {
#ifndef FLUX_LITE
namespace {
constexpr int rate=48000,frames=480,frameBytes=frames*4;
// FFmpeg's text for an error code, such as "Invalid argument".
QString errorText(int error) {
    char text[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(error,text,sizeof text);
    return QString::fromUtf8(text);
}
const AVCodec *decoderCodec() {
    const auto *codec=avcodec_find_decoder_by_name("libopus");
    return codec?codec:avcodec_find_decoder(AV_CODEC_ID_OPUS);
}
struct Context {
    AVCodecContext *ctx=nullptr;
    AVFrame *frame=av_frame_alloc();
    AVPacket *packet=av_packet_alloc();
    ~Context() {avcodec_free_context(&ctx);av_frame_free(&frame);av_packet_free(&packet);}
};
}
struct SoundEncoder::Impl : Context {
    QByteArray rest;
    int64_t at=0;
};
bool SoundEncoder::available() {return avcodec_find_encoder_by_name("libopus")!=nullptr;}
SoundEncoder::SoundEncoder(int kbps) {
    const auto *codec=avcodec_find_encoder_by_name("libopus");
    auto next=std::make_unique<Impl>();
    if (!codec || !next->frame || !next->packet || !(next->ctx=avcodec_alloc_context3(codec))) return;
    auto *c=next->ctx;
    c->sample_rate=rate;c->sample_fmt=AV_SAMPLE_FMT_S16;c->bit_rate=kbps*1000LL;
    c->time_base={1,rate};
    av_channel_layout_default(&c->ch_layout,2);
    AVDictionary *options=nullptr;
    av_dict_set(&options,"application","lowdelay",0);
    av_dict_set(&options,"frame_duration","10",0);
    const int opened=avcodec_open2(c,codec,&options);
    av_dict_free(&options);
    if (opened<0 || c->frame_size!=frames) {
        qCWarning(lcAudio).noquote()<<QString("Could not open the Opus encoder at %1 kbit/s: %2.").arg(kbps)
            .arg(opened<0?QString("%1 (error %2)").arg(errorText(opened)).arg(opened):QString("it asks for %1 samples per frame, not %2").arg(c->frame_size).arg(frames));
        return;
    }
    p=std::move(next);
}
SoundEncoder::~SoundEncoder()=default;
QList<QByteArray> SoundEncoder::add(const QByteArray &pcm) {
    QList<QByteArray> packets;
    if (!p) return packets;
    p->rest.append(pcm);
    while (p->rest.size()>=frameBytes) {
        auto *f=p->frame;
        av_frame_unref(f);
        f->nb_samples=frames;f->format=AV_SAMPLE_FMT_S16;f->sample_rate=rate;f->pts=p->at;
        p->at+=frames;
        av_channel_layout_default(&f->ch_layout,2);
        if (av_frame_get_buffer(f,0)<0) break;
        std::memcpy(f->data[0],p->rest.constData(),frameBytes);
        p->rest.remove(0,frameBytes);
        if (avcodec_send_frame(p->ctx,f)<0) break;
        while (avcodec_receive_packet(p->ctx,p->packet)>=0) {
            packets.append(QByteArray(reinterpret_cast<const char *>(p->packet->data),p->packet->size));
            av_packet_unref(p->packet);
        }
    }
    return packets;
}
struct SoundDecoder::Impl : Context {};
bool SoundDecoder::available() {return decoderCodec()!=nullptr;}
SoundDecoder::SoundDecoder() {
    const auto *codec=decoderCodec();
    auto next=std::make_unique<Impl>();
    if (!codec) qCWarning(lcAudio)<<"Could not decode the other computer's sound: FFmpeg has no Opus decoder.";
    if (!codec || !next->frame || !next->packet || !(next->ctx=avcodec_alloc_context3(codec))) return;
    next->ctx->sample_rate=rate;next->ctx->request_sample_fmt=AV_SAMPLE_FMT_S16;
    av_channel_layout_default(&next->ctx->ch_layout,2);
    if (const int opened=avcodec_open2(next->ctx,codec,nullptr);opened<0) {
        qCWarning(lcAudio).noquote()<<QString("Could not open the Opus decoder %1: %2 (error %3).").arg(codec->name,errorText(opened)).arg(opened);
        return;
    }
    p=std::move(next);
}
SoundDecoder::~SoundDecoder()=default;
QByteArray SoundDecoder::decode(const QByteArray &packet) {
    QByteArray pcm;
    if (!p || packet.isEmpty() || packet.size()>1500 || av_new_packet(p->packet,int(packet.size()))<0) return pcm;
    std::memcpy(p->packet->data,packet.constData(),size_t(packet.size()));
    const int sent=avcodec_send_packet(p->ctx,p->packet);
    av_packet_unref(p->packet);
    if (sent<0) return pcm;
    while (avcodec_receive_frame(p->ctx,p->frame)>=0) {
        const auto *f=p->frame;
        if (f->ch_layout.nb_channels!=2 || f->sample_rate!=rate || f->nb_samples>5760) break;
        const auto start=pcm.size();
        pcm.resize(start+f->nb_samples*4);
        auto *out=reinterpret_cast<int16_t *>(pcm.data()+start);
        if (f->format==AV_SAMPLE_FMT_S16) std::memcpy(out,f->data[0],size_t(f->nb_samples)*4);
        else if (f->format==AV_SAMPLE_FMT_FLTP || f->format==AV_SAMPLE_FMT_FLT) {
            const bool planar=f->format==AV_SAMPLE_FMT_FLTP;
            for (int i=0;i<f->nb_samples;++i) for (int c=0;c<2;++c) {
                const auto *samples=reinterpret_cast<const float *>(f->data[planar?c:0]);
                out[2*i+c]=int16_t(std::lround(std::clamp(samples[planar?i:2*i+c],-1.f,1.f)*32767.f));
            }
        } else return {};
    }
    return pcm;
}
#else
struct SoundEncoder::Impl {};
struct SoundDecoder::Impl {};
bool SoundEncoder::available() {return false;}
SoundEncoder::SoundEncoder(int) {}
SoundEncoder::~SoundEncoder()=default;
QList<QByteArray> SoundEncoder::add(const QByteArray &) {return {};}
bool SoundDecoder::available() {return false;}
SoundDecoder::SoundDecoder() {}
SoundDecoder::~SoundDecoder()=default;
QByteArray SoundDecoder::decode(const QByteArray &) {return {};}
#endif
}
