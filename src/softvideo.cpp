#include "softvideo.h"
#include "crew.h"
#include "ffmpeg.h"
#include "log.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace flux {
namespace {
// When each of those that run here made its last picture. There is one for
// each display and viewer, and they share the processor.
std::mutex crowdGuard;
std::vector<const std::atomic<qint64> *> crowd;
int atWork(qint64 now) {
    std::lock_guard lock(crowdGuard);
    return int(std::count_if(crowd.begin(),crowd.end(),[now](const auto *at){return now-*at<1000000;}));
}
// In steps of libvpx, of which seven are half of the bits. What moves over much
// of the display needs less detail. It gets the rest once it stands still.
constexpr int tile=64,finest=10,moving=20,coarsest=63;
// A square of the picture from the desktop's colors to the video's, by BT.709.
// Says whether it is another one than before.
bool convert(const uint8_t *from,qsizetype line,AVFrame &to,int x,int y,int w,int h) {
    bool news=false;
    alignas(16) uint8_t row[2][tile],u[tile/2],v[tile/2];
    for (int j=0;j<h;j+=2) {
        for (int k=0;k<2;++k) {
            const auto *in=from+(y+j+k)*line+4*x;
            for (int i=0;i<w;++i) row[k][i]=uint8_t((in[4*i]*16+in[4*i+1]*157+in[4*i+2]*47+4224)>>8);
            auto *out=to.data[0]+ptrdiff_t(y+j+k)*to.linesize[0]+x;
            if (std::memcmp(out,row[k],size_t(w))) {news=true;std::memcpy(out,row[k],size_t(w));}
        }
        const auto *a=from+(y+j)*line+4*x,*c=a+line;
        for (int i=0;i<w/2;++i) {
            const int b=a[8*i]+a[8*i+4]+c[8*i]+c[8*i+4],g=a[8*i+1]+a[8*i+5]+c[8*i+1]+c[8*i+5],r=a[8*i+2]+a[8*i+6]+c[8*i+2]+c[8*i+6];
            u[i]=uint8_t((b*112-g*86-r*26+131584)>>10);v[i]=uint8_t((r*112-g*102-b*10+131584)>>10);
        }
        for (int k=0;k<2;++k) {
            const auto *part=k?v:u;
            auto *out=to.data[1+k]+ptrdiff_t((y+j)/2)*to.linesize[1+k]+x/2;
            if (std::memcmp(out,part,size_t(w/2))) {news=true;std::memcpy(out,part,size_t(w/2));}
        }
    }
    return news;
}
}
struct SoftVideo::Impl {
    QSize size;
    AVCodecContext *ctx=nullptr;
    AVPacket *packet=av_packet_alloc();
    av::Frame planes;
    QImage screen;      // All of it, from a capture that only hands over what changed.
    std::shared_ptr<weave::Crew> crew=weave::Crew::shared();
    int threads=1,speed=8,first=finest;
    int64_t pts=0;
    qint64 last=0,begun=0;
    double weight=3;    // Bits that a changed pixel takes, at the finest.
    double rough=0;     // Pixels that were sent coarse.
    double shown=1;     // How much of its detail the viewer has, where 1 is all.
    double busy=0;      // How long a picture takes, in microseconds.
    int pictures=0;
    std::atomic<qint64> workedAt{-1000000};
    explicit Impl(QSize s):size(s),threads(std::clamp(weave::Crew::processors()/3,1,4)),speed(weave::Crew::processors()>=8?7:8) {
        std::lock_guard lock(crowdGuard);crowd.push_back(&workedAt);
    }
    ~Impl() {
        {std::lock_guard lock(crowdGuard);std::erase(crowd,&workedAt);}
        avcodec_free_context(&ctx);av_packet_free(&packet);
    }
    double all() const {return double(size.width())*size.height();}
    // libvpx keeps the quality it was opened with. Each picture says how far
    // from that it should be, so that it follows the connection without a
    // whole new picture for every change.
    bool open(int quality,QString &problem) {
        const auto *codec=avcodec_find_encoder_by_name("libvpx-vp9");
        avcodec_free_context(&ctx);
        if (!codec || !(ctx=avcodec_alloc_context3(codec))) {problem="this FFmpeg has no libvpx";return false;}
        ctx->width=size.width();ctx->height=size.height();
        ctx->time_base={1,90000};ctx->framerate={60,1};
        ctx->pix_fmt=AV_PIX_FMT_YUV420P;ctx->bit_rate=0;ctx->gop_size=INT_MAX;ctx->max_b_frames=0;
        ctx->thread_count=threads;ctx->flags|=AV_CODEC_FLAG_LOW_DELAY;
        ctx->color_range=AVCOL_RANGE_MPEG;ctx->colorspace=AVCOL_SPC_BT709;ctx->color_primaries=AVCOL_PRI_BT709;ctx->color_trc=AVCOL_TRC_BT709;
        AVDictionary *options=nullptr;
        const auto set=[&](const char *key,const QByteArray &value){av_dict_set(&options,key,value.constData(),0);};
        set("deadline","realtime");set("cpu-used",QByteArray::number(speed));set("row-mt","1");set("tile-columns",size.width()>=1280?"2":"0");
        set("lag-in-frames","0");set("auto-alt-ref","0");set("tune-content","screen");set("aq-mode","0");set("crf",QByteArray::number(quality));
        const int result=avcodec_open2(ctx,codec,&options);
        av_dict_free(&options);
        if (result<0) {problem=av::error(result);avcodec_free_context(&ctx);return false;}
        first=quality;
        return true;
    }
    // The share of its detail that a picture has at a quality, and the other way round.
    static double detail(int quality) {return std::exp2((finest-quality)/7.);}
    static int quality(double detail,int least=finest) {return std::clamp(int(std::lround(finest-7*std::log2(detail))),least,coarsest);}
    // How much of it fits.
    double carried(double pixels,int kbps,qint64 now) const {
        // What the connection carried since the last one, though never more
        // than a moment's worth after a pause. The first may take longer.
        const double seconds=last?std::clamp(double(now-last)/1e6,1/120.,0.08):0.25;
        return qMax(1,kbps)*1000.*seconds/qMax(pixels*weight,1.);
    }
    QByteArray send(double pixels,int quality,qint64 now,QString &problem,bool fresh=true) {
        const bool key=!ctx;
        if (key && !open(quality,problem)) return {};
        // Without one, the last one would go on.
        av_frame_remove_side_data(planes.get(),AV_FRAME_DATA_REGIONS_OF_INTEREST);
        auto *side=av_frame_new_side_data(planes.get(),AV_FRAME_DATA_REGIONS_OF_INTEREST,sizeof(AVRegionOfInterest));
        if (!side) {problem="out of memory";return {};}
        auto *region=reinterpret_cast<AVRegionOfInterest *>(side->data);
        *region={};
        region->self_size=sizeof(AVRegionOfInterest);region->bottom=size.height();region->right=size.width();
        region->qoffset={(quality-first)*2+(quality>=first?1:-1),126}; // In sixty-thirds, rounded away from zero.
        pts=qMax<int64_t>(pts+1,av_rescale_q(now-begun,{1,1000000},ctx->time_base));
        planes->pts=pts;
        int result=avcodec_send_frame(ctx,planes.get());
        if (result>=0) result=avcodec_receive_packet(ctx,packet);
        if (result<0) {problem="no video came out: "+av::error(result);avcodec_free_context(&ctx);return {};}
        QByteArray data(reinterpret_cast<const char *>(packet->data),packet->size);
        av_packet_unref(packet);
        if (!key && fresh && pixels>=tile*tile) {
            const double took=data.size()*8./pixels/detail(quality);
            weight=std::clamp(std::exp(std::log(weight)*0.7+std::log(qMax(took,1e-3))*0.3),0.02,24.);
        }
        rough=quality>finest+4?qMin(all(),pixels):0;
        last=now;
        return data;
    }
    // Slower settings make smaller pictures. This computer shows whether it has the time.
    void measure(qint64 us) {
        workedAt=micros();
        busy+=(double(us)-busy)/(pictures<20?4:16);
        if (++pictures>=60 && speed<8 && busy>9000) {
            qCInfo(lcVideo).noquote()<<QString("A VP9 picture takes %1 ms here. Going on with the faster way.").arg(busy/1000,0,'f',1);
            speed=8;pictures=0;avcodec_free_context(&ctx);last=0;
        }
    }
};
bool SoftVideo::possible() {
    static const bool known=avcodec_find_encoder_by_name("libvpx-vp9")!=nullptr;
    return known && weave::Crew::processors()>=4;
}
SoftVideo::SoftVideo(QSize size):p(std::make_unique<Impl>(size)) {p->begun=micros();}
SoftVideo::~SoftVideo()=default;
bool SoftVideo::coarse() const {return p->ctx && p->rough>0;}
qint64 SoftVideo::spacingUs() const {
    // One alone rests for a while after each picture. Several rest longer, so
    // that together they never have more than half of the processors.
    const double share=2.*p->threads*atWork(micros())/weave::Crew::processors();
    return qint64(p->busy*1.4*qMax(1.,share));
}
QString SoftVideo::name() const {return "VP9 · processor";}
QByteArray SoftVideo::encode(Capture &source,int kbps) {
    const auto start=micros();
    problem.clear();
    const bool whole=!p->planes || !p->ctx;
    const auto image=whole?source.pixels():source.sparsePixels();
    if (image.size()!=p->size || image.depth()!=32) {problem="the display has another size";return {};}
    if (!p->planes) {
        p->planes=av::frame();
        auto &f=*p->planes;
        f.format=AV_PIX_FMT_YUV420P;f.width=p->size.width();f.height=p->size.height();
        f.color_range=AVCOL_RANGE_MPEG;f.colorspace=AVCOL_SPC_BT709;f.color_primaries=AVCOL_PRI_BT709;f.color_trc=AVCOL_TRC_BT709;
        if (av_frame_get_buffer(&f,64)<0) {problem="out of memory";p->planes.reset();return {};}
    } else if (av_frame_make_writable(p->planes.get())<0) {problem="out of memory";return {};}
    const bool sparse=source.nativeDamage();
    const auto damage=!whole && sparse?source.damage():std::span<const weave::Box>{};
    if (sparse && damage.empty()) p->screen=image.copy();
    for (const auto &b:damage) {
        if (b.width<=0 || b.height<=0) continue;
        if (b.x<0 || b.y<0 || b.width>image.width()-b.x || b.height>image.height()-b.y) {problem="the capture reports a change outside of the display";return {};}
        for (int y=b.y;y<b.y+b.height;++y) std::memcpy(p->screen.scanLine(y)+4*b.x,image.constScanLine(y)+4*b.x,size_t(b.width)*4);
    }
    // Squares that may have changed. Only those that did count.
    const int columns=(p->size.width()+tile-1)/tile,rows=(p->size.height()+tile-1)/tile;
    std::vector<uint8_t> wanted(size_t(columns)*rows,damage.empty());
    for (const auto &b:damage) if (b.width>0 && b.height>0)
        for (int r=b.y/tile;r<=(b.y+b.height-1)/tile;++r) for (int c=b.x/tile;c<=(b.x+b.width-1)/tile;++c) wanted[size_t(r)*columns+c]=1;
    std::atomic<int> changed{0};
    const auto &from=sparse?p->screen:image;
    const auto *bits=from.constBits();
    const auto line=from.bytesPerLine();
    p->crew->split(size_t(rows),2,[&](size_t begin,size_t end){
        int count=0;
        for (auto r=int(begin);r<int(end);++r) for (int c=0;c<columns;++c) if (wanted[size_t(r)*columns+c])
            count+=convert(bits,line,*p->planes,c*tile,r*tile,qMin(tile,p->size.width()-c*tile),qMin(tile,p->size.height()-r*tile));
        changed+=count;
    });
    if (!changed && p->ctx) return {};
    const auto pixels=p->ctx?qMin(p->all(),changed*double(tile*tile)+p->rough):p->all();
    const bool film=p->last && start-p->last<100000 && changed*double(tile*tile)>p->all()/4;
    const int quality=p->quality(p->carried(pixels,kbps,start),film?moving:finest);
    auto data=p->send(pixels,quality,start,problem);
    // What was coarse before and stood still did not lose anything.
    const double now=p->detail(quality),still=whole?0:pixels-qMin(pixels,changed*double(tile*tile));
    p->shown=(now*(pixels-still)+qMax(now,p->shown)*still)/pixels;
    p->measure(micros()-start);
    return data;
}
QByteArray SoftVideo::refine(int kbps) {
    const auto start=micros();
    problem.clear();
    if (!coarse() || av_frame_make_writable(p->planes.get())<0) return {};
    // What is missing takes about half of what the whole would. Each one adds to
    // what the viewer has, so that it gets sharp in the end over any connection.
    const auto pixels=p->rough,has=qMin(1.,p->shown+p->carried(pixels/2,kbps,start));
    auto data=p->send(pixels,p->quality(has),start,problem,false);
    p->shown=has;
    p->measure(micros()-start);
    return data;
}
}
