#include "phonevideo.h"
#include "avcheader.h"
#include "log.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <utility>

// H.264 from the encoder of the phone, for those who see its screen. Each
// picture goes in as bytes and usually comes out before the next one, so that
// the sender stays in charge of how many there are.
namespace flux {
namespace {
constexpr auto avc="video/avc";
constexpr int sharper=3;             // A picture that rests goes in this often again.
constexpr qint64 pause=120000;       // And so long after the time before, in microseconds.
struct FreeCodec {void operator()(AMediaCodec *c) const {AMediaCodec_stop(c);AMediaCodec_delete(c);}};
struct FreeFormat {void operator()(AMediaFormat *f) const {AMediaFormat_delete(f);}};
using Codec=std::unique_ptr<AMediaCodec,FreeCodec>;
using Format=std::unique_ptr<AMediaFormat,FreeFormat>;
qint64 now() {return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
int value(AMediaFormat *f,const char *key,int usual) {
    int32_t found=0;
    return AMediaFormat_getInt32(f,key,&found)?found:usual;
}
// BT.709 with 8 bits and the usual range, two rows at a time.
void convert(const QImage &from,uchar *y,int lineY,uchar *u,uchar *v,int lineC,int step) {
    const int width=from.width(),height=from.height();
    for (int row=0;row<height;row+=2) {
        const auto *a=from.constScanLine(row),*b=from.constScanLine(row+1);
        for (const auto &[line,out]:{std::pair(a,y+qsizetype(row)*lineY),std::pair(b,y+qsizetype(row+1)*lineY)})
            for (int x=0;x<width;++x) out[x]=uchar((16*line[4*x]+157*line[4*x+1]+47*line[4*x+2]+128+(16<<8))>>8);
        auto *cb=u+qsizetype(row/2)*lineC,*cr=v+qsizetype(row/2)*lineC;
        for (int x=0;x<width/2;++x) {
            const int blue=a[8*x]+a[8*x+4]+b[8*x]+b[8*x+4],green=a[8*x+1]+a[8*x+5]+b[8*x+1]+b[8*x+5],red=a[8*x+2]+a[8*x+6]+b[8*x+2]+b[8*x+6];
            cb[step*x]=uchar((112*blue-86*green-26*red+512+(128<<10))>>10);
            cr[step*x]=uchar((112*red-102*green-10*blue+512+(128<<10))>>10);
        }
    }
}
}
struct PhoneEncoder::Impl {
    QSize size;
    int fps,rate=0;
    Codec codec;
    QString label;
    QByteArray headers;
    std::deque<QByteArray> ready;
    quint64 sent=0,got=0,fresh=0;    // Pictures so far. The last new one was number `fresh`.
    qint64 sentAt=0;                 // When the last one went in.
    int again=0;
    bool same=false;                 // The next one is that picture once more.
    int color=21,line=0,rows=0;
    bool open(int kbps) {
        struct Way {int color;bool steady,high;};
        // Two planes are what most chips take, three what Android's own encoder does.
        for (const Way &way:{Way{21,true,true},Way{21,true,false},Way{21,false,false},Way{19,true,false},Way{19,false,false},Way{0x7f420888,false,false}}) {
            Codec next(AMediaCodec_createEncoderByType(avc));
            if (!next) return false;
            Format f(AMediaFormat_new());
            AMediaFormat_setString(f.get(),AMEDIAFORMAT_KEY_MIME,avc);
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_WIDTH,size.width());
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_HEIGHT,size.height());
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_COLOR_FORMAT,way.color);
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_BIT_RATE,kbps*1000);
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_FRAME_RATE,fps);
            // The connection loses nothing, so one picture that stands alone is enough.
            AMediaFormat_setInt32(f.get(),AMEDIAFORMAT_KEY_I_FRAME_INTERVAL,-1);
            if (way.steady) AMediaFormat_setInt32(f.get(),"bitrate-mode",2);
            if (way.high) {AMediaFormat_setInt32(f.get(),"profile",8);AMediaFormat_setInt32(f.get(),"level",0x800);}
            AMediaFormat_setInt32(f.get(),"max-bframes",0);
            AMediaFormat_setInt32(f.get(),"latency",1);
            AMediaFormat_setInt32(f.get(),"priority",0);
            AMediaFormat_setInt32(f.get(),"color-range",2);
            AMediaFormat_setInt32(f.get(),"color-standard",1);
            AMediaFormat_setInt32(f.get(),"color-transfer",3);
            if (AMediaCodec_configure(next.get(),f.get(),nullptr,nullptr,AMEDIACODEC_CONFIGURE_FLAG_ENCODE)!=AMEDIA_OK || AMediaCodec_start(next.get())!=AMEDIA_OK) continue;
            char *name=nullptr;
            label="MediaCodec";
            if (AMediaCodec_getName(next.get(),&name)==AMEDIA_OK && name) {label=QString::fromUtf8(name);AMediaCodec_releaseName(next.get(),name);}
            color=way.color;line=size.width();rows=size.height();
            if (const Format in(AMediaCodec_getInputFormat(next.get()));in) {
                const int said=value(in.get(),AMEDIAFORMAT_KEY_COLOR_FORMAT,color);
                if (said==19 || said==21) color=said;
                line=std::max(line,value(in.get(),AMEDIAFORMAT_KEY_STRIDE,line));
                rows=std::max(rows,value(in.get(),AMEDIAFORMAT_KEY_SLICE_HEIGHT,rows));
            }
            codec=std::move(next);rate=kbps;
            qCInfo(lcVideo).noquote()<<QString("Encoding H.264 at %1x%2 with %3, planes %4, rows of %5.").arg(size.width()).arg(size.height()).arg(label).arg(color).arg(line);
            return true;
        }
        return false;
    }
    void setRate(int kbps) {
        // Not for every small change, which would only make the encoder restless.
        if (qAbs(kbps-rate)*10<rate) return;
        rate=kbps;
        Format f(AMediaFormat_new());
        AMediaFormat_setInt32(f.get(),"video-bitrate",kbps*1000);
        AMediaCodec_setParameters(codec.get(),f.get());
    }
    // Takes what is finished, and waits up to `ms` for picture number `wanted`.
    void collect(quint64 wanted,int ms) {
        const auto until=now()+ms*1000ll;
        for (;;) {
            AMediaCodecBufferInfo info{};
            const auto left=got>=wanted?0:std::max<qint64>(0,until-now());
            const auto at=AMediaCodec_dequeueOutputBuffer(codec.get(),&info,left);
            if (at==AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED || at==AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (at==AMEDIACODEC_INFO_TRY_AGAIN_LATER) {if (got>=wanted || !left) return;continue;}
            if (at<0) throw std::runtime_error("The video encoder stopped.");
            size_t room=0;
            const auto *data=AMediaCodec_getOutputBuffer(codec.get(),size_t(at),&room);
            QByteArray part;
            if (data && info.offset>=0 && info.size>0 && size_t(info.offset)+size_t(info.size)<=room) part=QByteArray(reinterpret_cast<const char *>(data)+info.offset,info.size);
            AMediaCodec_releaseOutputBuffer(codec.get(),size_t(at),false);
            if (part.isEmpty()) continue;
            if (info.flags&AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {headers=part;continue;}
            if (info.flags&1) { // A picture that stands alone. Whoever starts with it needs the headers.
                const auto units=avcUnits(part);
                if (std::none_of(units.begin(),units.end(),[](const AvcUnit &u){return u.type()==AvcUnit::Sequence;})) part.prepend(headers);
            }
            ready.push_back(std::move(part));++got;
        }
    }
    void submit(const QImage &picture) {
        ssize_t at=-1;
        for (const auto until=now()+1000000;(at=AMediaCodec_dequeueInputBuffer(codec.get(),5000))<0;) {
            if (at!=AMEDIACODEC_INFO_TRY_AGAIN_LATER || now()>until) throw std::runtime_error("The video encoder takes no more pictures.");
            collect(got,0);
        }
        size_t room=0;
        auto *to=AMediaCodec_getInputBuffer(codec.get(),size_t(at),&room);
        const qsizetype luma=qsizetype(line)*rows,across=color==19?(line+1)/2:line;
        const qsizetype total=color==19?luma+across*((rows+1)/2)*2:luma+across*((rows+1)/2);
        // Some leave out what is right of the last row, but none of its colors.
        const int step=color==19?1:2;
        const qsizetype atV=luma+(color==19?across*((rows+1)/2):1),end=atV+across*(size.height()/2-1)+step*(size.width()/2-1)+1;
        const bool fits=to && end<=qsizetype(room);
        if (fits) convert(picture,to,line,to+luma,to+atV,int(across),step);
        if (AMediaCodec_queueInputBuffer(codec.get(),size_t(at),0,fits?std::min(size_t(total),room):0,sent*1000000ull/quint64(fps),0)!=AMEDIA_OK || !fits)
            throw std::runtime_error("The video encoder did not take a picture.");
        ++sent;sentAt=now();
    }
};
namespace {thread_local PhoneEncoder::Impl *working=nullptr;}
bool PhoneEncoder::available() {
    static const bool found=[]{
        const Codec c(AMediaCodec_createEncoderByType(avc));
        return c!=nullptr;
    }();
    return found;
}
PhoneEncoder::PhoneEncoder(QSize size,int fps) : p(std::make_unique<Impl>()) {
    p->size=size;p->fps=qBound(1,fps,120);
}
PhoneEncoder::~PhoneEncoder() {if (working==p.get()) working=nullptr;}
QString PhoneEncoder::name() const {return p->label;}
QByteArray PhoneEncoder::encode(const QImage &picture,int kbps) {
    auto &e=*p;
    working=p.get();
    // A quarter of a bit for each pixel shows a phone well. More only costs heat.
    kbps=qBound(200,kbps,qMax(1000,int(qint64(e.size.width())*e.size.height()*e.fps/4000)));
    const bool first=!e.codec;
    if (first && !e.open(kbps)) throw std::runtime_error("No encoder takes this size.");
    e.setRate(kbps);
    // Its memory does not tell, as a smaller picture is made anew each time.
    const bool same=std::exchange(e.same,false);
    if (!same) e.again=sharper;
    // What was only late comes first.
    if (same && e.ready.empty() && e.got<e.sent) e.collect(e.sent,10);
    if (e.ready.empty()) {
        if (same && e.again>0) --e.again;
        e.submit(picture);
        if (!same) e.fresh=e.sent;
        e.collect(e.sent,first?1500:60);
    }
    if (e.ready.empty()) {
        if (first) throw std::runtime_error("The video encoder gives no picture.");
        return {};
    }
    auto result=std::move(e.ready.front());
    e.ready.pop_front();
    return result;
}
bool PhoneEncoder::unfinished() {
    auto *e=working;
    if (!e || !e->codec) return false;
    // An encoder that always holds one back may keep one that was only sent again.
    return e->same=!e->ready.empty() || e->got<e->fresh || (e->again>0 && now()-e->sentAt>=pause);
}
}
