#include "soundcodec.h"
#include "log.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <algorithm>
#include <cstring>

// Opus through MediaCodec. Every Android version that Qt supports can decode
// it, and since Android 10 also encode it, for the sound of a phone that is shared.
namespace flux {
struct SoundEncoder::Impl {
    AMediaCodec *codec=nullptr;
    QByteArray rest;
    quint64 samples=0;
    ~Impl() {if (codec) {AMediaCodec_stop(codec);AMediaCodec_delete(codec);}}
};
bool SoundEncoder::available() {
    static const bool found=[]{
        auto *c=AMediaCodec_createEncoderByType("audio/opus");
        if (c) AMediaCodec_delete(c);
        return c!=nullptr;
    }();
    return found;
}
SoundEncoder::SoundEncoder(int kbps) {
    auto next=std::make_unique<Impl>();
    next->codec=AMediaCodec_createEncoderByType("audio/opus");
    if (!next->codec) return;
    auto *f=AMediaFormat_new();
    AMediaFormat_setString(f,AMEDIAFORMAT_KEY_MIME,"audio/opus");
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_SAMPLE_RATE,48000);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_CHANNEL_COUNT,2);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_BIT_RATE,kbps*1000);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_PCM_ENCODING,2); // 16 bit.
    const bool good=AMediaCodec_configure(next->codec,f,nullptr,nullptr,AMEDIACODEC_CONFIGURE_FLAG_ENCODE)==AMEDIA_OK && AMediaCodec_start(next->codec)==AMEDIA_OK;
    AMediaFormat_delete(f);
    if (!good) {qCWarning(lcAudio)<<"The Opus encoder of this phone does not start. Its sound goes uncompressed.";return;}
    p=std::move(next);
}
SoundEncoder::~SoundEncoder()=default;
// Runs on the network thread, so it never waits. What is not ready comes with the next block.
QList<QByteArray> SoundEncoder::add(const QByteArray &pcm) {
    QList<QByteArray> packets;
    if (!p) return packets;
    p->rest+=pcm;
    while (!p->rest.isEmpty()) {
        const auto in=AMediaCodec_dequeueInputBuffer(p->codec,0);
        if (in<0) break;
        size_t room=0;
        auto *to=AMediaCodec_getInputBuffer(p->codec,size_t(in),&room);
        const auto size=to?std::min<size_t>(size_t(p->rest.size()),room)/4*4:0;
        if (size) memcpy(to,p->rest.constData(),size);
        AMediaCodec_queueInputBuffer(p->codec,size_t(in),0,size,p->samples*1000000/48000,0);
        if (!size) break;
        p->samples+=size/4;p->rest.remove(0,qsizetype(size));
    }
    if (p->rest.size()>192000) p->rest.clear(); // A second that nobody could hear any more.
    for (;;) {
        AMediaCodecBufferInfo info{};
        const auto out=AMediaCodec_dequeueOutputBuffer(p->codec,&info,0);
        if (out==AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED || out==AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (out<0) break;
        size_t room=0;
        const auto *from=AMediaCodec_getOutputBuffer(p->codec,size_t(out),&room);
        if (from && !(info.flags&AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) && info.offset>=0 && info.size>0 && size_t(info.offset)+size_t(info.size)<=room)
            packets.append(QByteArray(reinterpret_cast<const char *>(from)+info.offset,info.size));
        AMediaCodec_releaseOutputBuffer(p->codec,size_t(out),false);
    }
    return packets;
}

struct SoundDecoder::Impl {
    AMediaCodec *codec=nullptr;
    quint64 packets=0;
    int channels=2;
    ~Impl() {if (codec) {AMediaCodec_stop(codec);AMediaCodec_delete(codec);}}
    void look() {
        auto *f=AMediaCodec_getOutputFormat(codec);
        if (!f) return;
        int32_t value=0;
        if (AMediaFormat_getInt32(f,AMEDIAFORMAT_KEY_CHANNEL_COUNT,&value)) channels=value;
        AMediaFormat_delete(f);
    }
};
bool SoundDecoder::available() {
    static const bool found=[]{
        auto *c=AMediaCodec_createDecoderByType("audio/opus");
        if (c) AMediaCodec_delete(c);
        return c!=nullptr;
    }();
    return found;
}
SoundDecoder::SoundDecoder() {
    auto next=std::make_unique<Impl>();
    next->codec=AMediaCodec_createDecoderByType("audio/opus");
    if (!next->codec) {qCWarning(lcAudio)<<"This device has no Opus decoder.";return;}
    // The header of an Ogg file: version 1, two channels, nothing to skip, 48 kHz.
    static constexpr unsigned char head[]{'O','p','u','s','H','e','a','d',1,2,0,0,0x80,0xbb,0,0,0,0,0};
    const quint64 skip=0,before=80000000; // Nanoseconds. Android asks for both.
    auto *f=AMediaFormat_new();
    AMediaFormat_setString(f,AMEDIAFORMAT_KEY_MIME,"audio/opus");
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_SAMPLE_RATE,48000);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_CHANNEL_COUNT,2);
    AMediaFormat_setInt32(f,AMEDIAFORMAT_KEY_PCM_ENCODING,2); // 16 bit.
    AMediaFormat_setInt32(f,"low-latency",1);
    AMediaFormat_setBuffer(f,"csd-0",head,sizeof head);
    AMediaFormat_setBuffer(f,"csd-1",&skip,sizeof skip);
    AMediaFormat_setBuffer(f,"csd-2",&before,sizeof before);
    auto result=AMediaCodec_configure(next->codec,f,nullptr,nullptr,0);
    AMediaFormat_delete(f);
    if (result==AMEDIA_OK) result=AMediaCodec_start(next->codec);
    if (result!=AMEDIA_OK) {
        qCWarning(lcAudio).noquote()<<QString("Could not start the Opus decoder: error %1.").arg(int(result));
        AMediaCodec_delete(std::exchange(next->codec,nullptr));
        return;
    }
    p=std::move(next);
}
SoundDecoder::~SoundDecoder()=default;
QByteArray SoundDecoder::decode(const QByteArray &packet) {
    if (!p || packet.isEmpty()) return {};
    const auto in=AMediaCodec_dequeueInputBuffer(p->codec,2000);
    if (in>=0) {
        size_t room=0;
        auto *to=AMediaCodec_getInputBuffer(p->codec,size_t(in),&room);
        const auto size=to && size_t(packet.size())<=room?size_t(packet.size()):0;
        if (size) memcpy(to,packet.constData(),size);
        // Each packet is ten milliseconds.
        AMediaCodec_queueInputBuffer(p->codec,size_t(in),0,size,++p->packets*10000,0);
    }
    // Runs on the network thread, so it waits briefly. What is not ready
    // comes with the next packet.
    QByteArray pcm;
    for (;;) {
        AMediaCodecBufferInfo info{};
        const auto out=AMediaCodec_dequeueOutputBuffer(p->codec,&info,pcm.isEmpty()?3000:0);
        if (out==AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {p->look();continue;}
        if (out==AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (out<0) break;
        size_t room=0;
        const auto *from=AMediaCodec_getOutputBuffer(p->codec,size_t(out),&room);
        if (from && info.offset>=0 && info.size>0 && size_t(info.offset)+size_t(info.size)<=room) {
            const auto *data=reinterpret_cast<const char *>(from)+info.offset;
            if (p->channels==2) pcm.append(data,info.size/4*4);
            else if (p->channels==1) for (int i=0;i+1<info.size;i+=2) pcm.append(data+i,2).append(data+i,2);
        }
        AMediaCodec_releaseOutputBuffer(p->codec,size_t(out),false);
    }
    return pcm;
}
}
