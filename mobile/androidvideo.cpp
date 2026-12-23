#include "phonevideo.h"
#include "language.h"
#include "avcheader.h"
#include "log.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <vector>

// H.264 through MediaCodec. The pictures come back as bytes, because the
// session also needs them for screenshots and the zoomed view.
namespace flux {
namespace {
constexpr auto avc="video/avc";
using Clock=std::chrono::steady_clock;
struct FreeCodec {void operator()(AMediaCodec *c) const {AMediaCodec_stop(c);AMediaCodec_delete(c);}};
struct FreeFormat {void operator()(AMediaFormat *f) const {AMediaFormat_delete(f);}};
using Codec=std::unique_ptr<AMediaCodec,FreeCodec>;
using Format=std::unique_ptr<AMediaFormat,FreeFormat>;
// How the decoder lays out a picture, from its output format.
struct Layout {
    int width=0,height=0,left=0,top=0;
    int lineY=0,lineC=0;
    qint64 atU=0,atV=0;
    int step=1;             // Bytes from one color sample to the next.
};
// android.media.MediaCodec's own description of the planes, "image-data". Its
// form has not changed since Android 6.
struct ImageData {
    quint32 type,planes,width,height,depth,allocated;
    struct Plane {quint32 offset;qint32 column,row;quint32 across,down;} plane[4];
};
int value(AMediaFormat *f,const char *key,int usual) {
    int32_t found=0;
    return AMediaFormat_getInt32(f,key,&found)?found:usual;
}
Layout describe(AMediaFormat *f,QSize expected) {
    Layout l;
    const int whole=value(f,AMEDIAFORMAT_KEY_WIDTH,expected.width()),tall=value(f,AMEDIAFORMAT_KEY_HEIGHT,expected.height());
    int32_t left=0,top=0,right=whole-1,bottom=tall-1;
    if (AMediaFormat_getRect(f,AMEDIAFORMAT_KEY_DISPLAY_CROP,&left,&top,&right,&bottom) && (left<0 || top<0 || right<left || bottom<top))
        {left=top=0;right=whole-1;bottom=tall-1;}
    // Colors come in pairs of columns and rows.
    l.left=left&~1;l.top=top&~1;l.width=right-left+1;l.height=bottom-top+1;
    void *raw=nullptr;size_t size=0;
    if (AMediaFormat_getBuffer(f,"image-data",&raw,&size) && size>=sizeof(ImageData)) {
        ImageData d;memcpy(&d,raw,sizeof d);
        const auto &y=d.plane[0],&u=d.plane[1],&v=d.plane[2];
        if (d.type==1 && d.planes==3 && d.depth==8 && d.allocated==8 && y.column==1 && y.row>=l.width && !y.offset &&
            u.across==2 && u.down==2 && v.across==2 && v.down==2 && u.column==v.column && u.row==v.row && u.row>0 &&
            (u.column==1 || u.column==2)) {
            l.lineY=y.row;l.lineC=u.row;l.atU=u.offset;l.atV=v.offset;l.step=u.column;
            return l;
        }
    }
    const int color=value(f,AMEDIAFORMAT_KEY_COLOR_FORMAT,21);
    l.lineY=std::max(value(f,AMEDIAFORMAT_KEY_STRIDE,whole),whole);
    const int rows=std::max(value(f,AMEDIAFORMAT_KEY_SLICE_HEIGHT,tall),tall);
    const qint64 colors=qint64(l.lineY)*rows;
    if (color==19 || color==20) { // Three planes.
        l.lineC=(l.lineY+1)/2;l.atU=colors;l.atV=colors+qint64(l.lineC)*((rows+1)/2);
    } else {                      // Brightness, then pairs of colors.
        l.lineC=l.lineY;l.atU=colors;l.atV=colors+1;l.step=2;
    }
    return l;
}
}
struct PhoneVideo::Impl {
    QSize size;
    Codec codec;
    Layout layout;
    AvcHeader header;
    QString label;
    quint64 sent=0,shown=0;     // Numbers of the pictures that went in, and of the newest that came out.
    int patience=60;            // Milliseconds. Less while this decoder is always some pictures behind.
    bool started=false;
    int idle=0;                 // Times in a row that waiting for a late picture gave nothing.
    std::vector<std::shared_ptr<PhoneFrame>> pool;
    std::shared_ptr<PhoneFrame> newest;
    explicit Impl(QSize s) : size(s) {}
    // Tries the decoder of the phone for quick answers, then as usual, then
    // Android's own on the processor, which every phone has.
    void open(const QByteArray &sequence,const QByteArray &settings) {
        struct Way {const char *name;bool prompt;};
        QString why;
        for (const Way &way:{Way{nullptr,true},Way{nullptr,false},Way{"c2.android.avc.decoder",false},Way{"OMX.google.h264.decoder",false}}) {
            Codec next(way.name?AMediaCodec_createCodecByName(way.name):AMediaCodec_createDecoderByType(avc));
            if (!next) {why=QString("there is no such decoder");continue;}
            Format f(AMediaFormat_new());
            AMediaFormat_setString(f.get(),AMEDIAFORMAT_KEY_MIME,avc);
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_WIDTH,size.width());
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_HEIGHT,size.height());
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_COLOR_FORMAT,0x7f420888); // Any 4:2:0 as bytes.
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_MAX_INPUT_SIZE,std::max(1024*1024,size.width()*size.height()));
            AMediaFormat_setBuffer(f.get(),"csd-0",sequence.constData(),size_t(sequence.size()));
            AMediaFormat_setBuffer(f.get(),"csd-1",settings.constData(),size_t(settings.size()));
            if (way.prompt) {
                AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_PRIORITY,0);
                // The first name is Android's, since version 11. Before that
                // each maker had its own. Decoders skip names they do not know.
                for (const char *key:{"low-latency","vendor.qti-ext-dec-low-latency.enable","vendor.rtc-ext-dec-low-latency.enable",
                                      "vendor.low-latency.enable","vdec-lowlatency"})
                    AMediaFormat_setInt32(f.get(),key,1);
            }
            auto result=AMediaCodec_configure(next.get(),f.get(),nullptr,nullptr,0);
            if (result==AMEDIA_OK) result=AMediaCodec_start(next.get());
            if (result!=AMEDIA_OK) {why=QString("error %1").arg(int(result));continue;}
            char *name=nullptr;
            label="MediaCodec";
            if (AMediaCodec_getName(next.get(),&name)==AMEDIA_OK && name) {
                label=QString::fromUtf8(name);AMediaCodec_releaseName(next.get(),name);
            }
            codec=std::move(next);
            Format out(AMediaCodec_getOutputFormat(codec.get()));
            layout=describe(out.get(),size);
            qCInfo(lcVideo).noquote()<<QString("Decoding H.264 at %1x%2 with %3%4.").arg(size.width()).arg(size.height())
                .arg(label,way.prompt?"":", without quick answers");
            return;
        }
        qCWarning(lcVideo).noquote()<<QString("No decoder on this device takes H.264 at %1x%2: %3.").arg(size.width()).arg(size.height()).arg(why);
        throw std::runtime_error("This device cannot decode video of this size. Choose Weave for the picture on the other computer.");
    }
    std::shared_ptr<PhoneFrame> spare() {
        for (auto &f:pool) if (f.use_count()==1) {
            std::atomic_thread_fence(std::memory_order_acquire); // The window has finished reading it.
            return f;
        }
        auto f=std::make_shared<PhoneFrame>();
        if (pool.size()<6) pool.push_back(f);
        return f;
    }
    void copy(const uint8_t *from,qint64 room) {
        const auto &l=layout;
        if (l.width!=size.width() || l.height!=size.height()) throw std::runtime_error("Video dimensions do not match.");
        const int across=(l.width+1)/2,down=(l.height+1)/2;
        const auto startY=qint64(l.top)*l.lineY+l.left,start=qint64(l.top/2)*l.lineC+l.left/2*l.step;
        const auto lastC=start+qint64(down-1)*l.lineC+qint64(across-1)*l.step;
        if (startY+qint64(l.height-1)*l.lineY+l.width>room || l.atU+lastC>=room || l.atV+lastC>=room)
            throw std::runtime_error("The decoder gave an incomplete picture.");
        auto f=spare();
        f->width=l.width;f->height=l.height;f->fullRange=header.fullRange;f->older=header.older;
        // Pairs with V first, as some phones have them, become separate planes.
        const bool ordered=l.step==2 && l.atV==l.atU+1;
        f->paired=ordered;f->lineY=l.width;f->lineC=ordered?across*2:across;
        f->atU=qsizetype(l.width)*l.height;f->atV=ordered?f->atU+1:f->atU+qsizetype(across)*down;
        const auto total=f->atU+qsizetype(across)*down*2;
        if (f->data.size()!=total) f->data=QByteArray(total,Qt::Uninitialized);
        auto *to=reinterpret_cast<uchar *>(f->data.data());
        const auto *y=from+startY;
        if (l.lineY==l.width) memcpy(to,y,size_t(l.width)*l.height);
        else for (int i=0;i<l.height;++i) memcpy(to+qsizetype(i)*l.width,y+qint64(i)*l.lineY,size_t(l.width));
        for (int i=0;i<down;++i) {
            const auto *u=from+l.atU+start+qint64(i)*l.lineC,*v=from+l.atV+start+qint64(i)*l.lineC;
            auto *first=to+f->atU+qsizetype(i)*f->lineC;
            if (ordered) {memcpy(first,u,size_t(across)*2);continue;}
            auto *second=to+f->atV+qsizetype(i)*f->lineC;
            if (l.step==1) {memcpy(first,u,size_t(across));memcpy(second,v,size_t(across));}
            else for (int x=0;x<across;++x) {first[x]=u[2*x];second[x]=v[2*x];}
        }
        newest=std::move(f);
    }
    // Takes what is ready, and waits up to `ms` for picture `number`. Only the
    // newest is copied.
    void collect(quint64 number,int ms) {
        const auto until=Clock::now()+std::chrono::milliseconds(ms);
        ssize_t held=-1;
        AMediaCodecBufferInfo about{};
        const auto release=[&]{if (held>=0) AMediaCodec_releaseOutputBuffer(codec.get(),size_t(std::exchange(held,-1)),false);};
        for (;;) {
            const auto left=std::chrono::duration_cast<std::chrono::microseconds>(until-Clock::now()).count();
            AMediaCodecBufferInfo info{};
            const auto got=AMediaCodec_dequeueOutputBuffer(codec.get(),&info,shown>=number?0:std::max<qint64>(0,left));
            if (got>=0) {
                if (info.size<=0) {AMediaCodec_releaseOutputBuffer(codec.get(),size_t(got),false);continue;}
                release();
                held=got;about=info;shown=std::max(shown,quint64(info.presentationTimeUs)/1000);
            } else if (got==AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                // Pictures from before the change have the earlier layout.
                if (held>=0) {take(held,about);release();}
                Format out(AMediaCodec_getOutputFormat(codec.get()));
                layout=describe(out.get(),size);
            } else if (got==AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                continue;
            } else if (got==AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                if (shown>=number || left<=0) break;
            } else {
                release();
                throw std::runtime_error("Failed to decode video.");
            }
        }
        if (held>=0) {
            try {take(held,about);} catch (...) {release();throw;}
            release();
        }
    }
    void take(ssize_t index,const AMediaCodecBufferInfo &info) {
        size_t room=0;
        const auto *bytes=AMediaCodec_getOutputBuffer(codec.get(),size_t(index),&room);
        if (!bytes || info.offset<0 || size_t(info.offset)>=room) throw std::runtime_error("The decoder gave no picture.");
        copy(bytes+info.offset,qint64(room)-info.offset);
    }
    void submit(QByteArrayView data,bool whole) {
        // Decoders have a few places for input. They free up as pictures leave.
        const auto until=Clock::now()+std::chrono::seconds(2);
        ssize_t index=-1;
        while ((index=AMediaCodec_dequeueInputBuffer(codec.get(),5000))<0) {
            if (index!=AMEDIACODEC_INFO_TRY_AGAIN_LATER || Clock::now()>until) throw std::runtime_error("The video decoder stopped.");
            collect(shown,0);
        }
        size_t room=0;
        auto *to=AMediaCodec_getInputBuffer(codec.get(),size_t(index),&room);
        const bool fits=to && size_t(data.size())<=room;
        if (fits) memcpy(to,data.data(),size_t(data.size()));
        const auto result=AMediaCodec_queueInputBuffer(codec.get(),size_t(index),0,fits?size_t(data.size()):0,(sent+1)*1000,0);
        if (!fits || result!=AMEDIA_OK || !whole) throw std::runtime_error("The video decoder did not take a picture.");
        ++sent;
    }
    std::shared_ptr<PhoneFrame> decode(QByteArrayView data) {
        // Keyframes bring their headers. The one for the size is replaced.
        QByteArray stream;
        static constexpr char start[]{0,0,0,1};
        const auto units=avcUnits(data);
        const bool headers=std::any_of(units.begin(),units.end(),[](const AvcUnit &u){return u.type()==AvcUnit::Sequence;});
        if (headers) {
            QByteArray sequence,settings;
            stream.reserve(data.size()+64);
            for (const auto &u:units) {
                QByteArrayView part=u.data;
                AvcHeader next;
                if (u.type()==AvcUnit::Sequence) {
                    next=readAvcHeader(part);
                    if (!next.valid || next.chroma!=1 || next.depth!=8)
                        throw std::runtime_error("This device shows only ordinary video. Choose Motion or Weave for the picture on the other computer.");
                    if (QSize(next.width,next.height)!=size) throw std::runtime_error("Video dimensions do not match.");
                    header=next;part=header.prompt;
                    sequence.append(start,4).append(part);
                } else if (u.type()==AvcUnit::Settings) settings.append(start,4).append(part);
                stream.append(start,4).append(part);
            }
            if (!codec) open(sequence,settings);
            data=stream;
        }
        if (!codec) throw std::runtime_error("Video began without its header.");
        submit(data,!units.isEmpty());
        // The first picture takes longer, while the decoder starts.
        collect(sent,started?patience:3000);
        if (!newest) throw std::runtime_error("The video decoder gave no picture.");
        started=true;idle=0;
        patience=shown>=sent?60:std::max(4,patience/2);
        return newest;
    }
};
bool PhoneVideo::available() {
    static const bool found=[]{
        Codec c(AMediaCodec_createDecoderByType(avc));
        return c!=nullptr;
    }();
    return found;
}
PhoneVideo::PhoneVideo(QSize size) : p(std::make_unique<Impl>(size)) {}
PhoneVideo::~PhoneVideo()=default;
std::shared_ptr<PhoneFrame> PhoneVideo::decode(QByteArrayView data) {return p->decode(data);}
bool PhoneVideo::behind() const {return p->started && p->shown<p->sent && p->idle<250;}
std::shared_ptr<PhoneFrame> PhoneVideo::late(int waitMs) {
    const auto before=p->shown;
    p->collect(p->sent,waitMs);
    if (p->shown==before) {++p->idle;return {};}
    p->idle=0;
    return p->newest;
}
QString PhoneVideo::name() const {return p->label;}
}
