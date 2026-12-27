// MP4 and WebM through FFmpeg, for the Full edition.
#include "recording.h"
#include "ffmpeg.h"
#include "log.h"
#include <QThread>
#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
extern "C" {
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

namespace flux {
namespace {
constexpr int soundRate=48000;
std::atomic_bool weakening{false};QByteArray weak; // See testWeakEncoder().
constexpr AVRational clockBase{1,90000};
// H.264 comes from the graphics card or the system, then from OpenH264. The
// GPL encoders that some FFmpeg builds have are never used.
QList<QByteArray> encoders(MovieFile::Kind kind) {
    if (kind==MovieFile::Kind::MP4) return {
#ifdef _WIN32
        "h264_nvenc","h264_amf","h264_qsv","h264_mf",
#elif defined(__APPLE__)
        "h264_videotoolbox",
#else
        "h264_nvenc","h264_vaapi","h264_qsv",
#endif
        "libopenh264"};
    return {
#ifdef _WIN32
        "av1_nvenc","av1_amf","av1_qsv","vp9_qsv",
#elif !defined(__APPLE__)
        "av1_nvenc","av1_vaapi","av1_qsv","vp9_vaapi","vp9_qsv",
#endif
        "libvpx-vp9","libsvtav1"};
}
QString people(const QByteArray &name) {
    if (name.startsWith("h264") || name=="libopenh264") return "H.264";
    return name.startsWith("av1") || name=="libsvtav1"?"AV1":"VP9";
}
// Draws on a video picture, in its own colors by BT.709.
bool stamp(AVFrame &f,const MovieFile::Mark &mark) {
    const auto image=mark.image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    // The place comes from the other computer, so it may be anywhere.
    if (mark.at.x()<=-image.width() || mark.at.y()<=-image.height() || mark.at.x()>=f.width || mark.at.y()>=f.height) return true;
    const bool pairs=f.format==AV_PIX_FMT_NV12;
    const auto over=[](uint8_t &under,double value,double cover){under=uint8_t(qBound(0,qRound(value+under*(1-cover)),255));};
    const auto area=QRect(mark.at,image.size())&QRect(0,0,f.width,f.height);
    if (area.isEmpty()) return true;
    for (int y=area.top();y<=area.bottom();++y) {
        const auto *row=reinterpret_cast<const QRgb *>(image.constScanLine(y-mark.at.y()));
        auto *luma=f.data[0]+ptrdiff_t(y)*f.linesize[0];
        for (int x=area.left();x<=area.right();++x) if (const auto c=row[x-mark.at.x()];qAlpha(c)) {
            const double cover=qAlpha(c)/255.;
            over(luma[x],16*cover+0.1826*qRed(c)+0.6142*qGreen(c)+0.0620*qBlue(c),cover);
        }
    }
    for (int y=area.top()/2;y<=area.bottom()/2;++y) for (int x=area.left()/2;x<=area.right()/2;++x) {
        double cover=0,r=0,g=0,b=0;
        for (int i=0;i<4;++i) {
            const QPoint at(2*x+(i&1),2*y+(i>>1));
            if (!area.contains(at)) continue;
            const auto c=reinterpret_cast<const QRgb *>(image.constScanLine(at.y()-mark.at.y()))[at.x()-mark.at.x()];
            cover+=qAlpha(c)/1020.;r+=qRed(c)/4.;g+=qGreen(c)/4.;b+=qBlue(c)/4.;
        }
        if (cover<=0) continue;
        auto *u=f.data[1]+ptrdiff_t(y)*f.linesize[1]+(pairs?2*x:x),*v=pairs?u+1:f.data[2]+ptrdiff_t(y)*f.linesize[2]+x;
        over(*u,128*cover-0.1006*r-0.3386*g+0.4392*b,cover);
        over(*v,128*cover+0.4392*r-0.3989*g-0.0403*b,cover);
    }
    return true;
}
class CodecFile final : public MovieFile {
    struct Packet {AVPacket *packet;int track;};
    const Kind kind;
    Plan plan;
    AVFormatContext *out=nullptr;
    AVCodecContext *video=nullptr,*audio=nullptr;
    AVStream *streams[2]{};
    SwsContext *fromImage=nullptr,*fromFilm=nullptr;
    AVPixelFormat filmFormat=AV_PIX_FMT_NONE,inside=AV_PIX_FMT_NV12;
    av::Frame last;             // As the encoder takes it.
    int64_t lastPts=-1,heard=0;
    qint64 keyAt=0;
    std::deque<Packet> early;   // Until the file can begin.
    QByteArray rest,used;
    bool begun=false;
    static AVRational base(const AVCodecContext *c) {return c->time_base;}
    // One that fails at its first picture is not tried again in this
    // recording. One that worked until then is, once: perhaps the computer
    // slept. The next recording starts with all of them.
    // Sharp text needs more than the usual rate for a video of this size, but only while something moves.
    qint64 rate() const {return qint64(10e6*std::pow(double(plan.size.width())*plan.size.height()/(1920.*1080),0.75));}
    bool openVideo(const QByteArray &name,bool quality) {
        const auto *codec=avcodec_find_encoder_by_name(name.constData());
        avcodec_free_context(&video);
        if (!codec || !(video=avcodec_alloc_context3(codec))) return false;
        auto *c=video;
        c->width=plan.size.width();c->height=plan.size.height();
        c->time_base=clockBase;c->framerate={60,1};
        c->max_b_frames=0;c->gop_size=600;
        c->color_range=AVCOL_RANGE_MPEG;c->colorspace=AVCOL_SPC_BT709;c->color_primaries=AVCOL_PRI_BT709;c->color_trc=AVCOL_TRC_BT709;
        c->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
        const auto wanted=rate();
        c->bit_rate=wanted;c->rc_max_rate=wanted*2;c->rc_buffer_size=int(qMin<qint64>(wanted*2,INT_MAX));
        inside=AV_PIX_FMT_NV12;
        AVDictionary *options=nullptr;
        const auto set=[&](const char *key,const QByteArray &value){av_dict_set(&options,key,value.constData(),0);};
        if (name.endsWith("_nvenc")) {
            set("preset","p4");set("tune","hq");set("rc","vbr");set("delay","0");set("forced-idr","1");
            if (quality) {c->bit_rate=0;set("cq",name.startsWith("av1")?"30":"23");}
        } else if (name.endsWith("_amf")) {
            // One picture at a time, or it would only show after many of them that it does not work.
            set("usage","transcoding");set("quality","balanced");set("rc","vbr_peak");set("async_depth","1");set("forced_idr","1");
        } else if (name.endsWith("_qsv")) {
            set("preset","veryfast");set("async_depth","1");set("forced_idr","1");
            if (quality) {c->bit_rate=c->rc_max_rate=0;c->rc_buffer_size=0;c->global_quality=name.startsWith("vp9")?60:24;}
        } else if (name.endsWith("_vaapi")) {
            set("async_depth","1");
            if (quality) {c->bit_rate=c->rc_max_rate=0;c->rc_buffer_size=0;c->global_quality=name.startsWith("h264")?23:name.startsWith("vp9")?70:110;set("rc_mode","CQP");}
        } else if (name=="h264_mf") {
            set("rate_control",quality?"pc_vbr":"u_vbr");
        } else if (name=="h264_videotoolbox") {
            set("allow_sw","1");set("realtime","1");set("prio_speed","1");
            if (quality) {c->flags|=AV_CODEC_FLAG_QSCALE;c->global_quality=FF_QP2LAMBDA*68;c->rc_max_rate=0;c->rc_buffer_size=0;}
        } else {
            inside=AV_PIX_FMT_YUV420P;
            const int threads=qBound(1,QThread::idealThreadCount()/3,4);
            c->thread_count=threads;
            if (name=="libvpx-vp9") {
                set("deadline","realtime");set("cpu-used","8");set("row-mt","1");set("tile-columns","2");
                set("lag-in-frames","0");set("tune-content","screen");set("crf","24");
            } else if (name=="libsvtav1") {
                c->bit_rate=c->rc_max_rate=0;c->rc_buffer_size=0;
                set("preset","10");set("crf","32");set("svtav1-params","lp="+QByteArray::number(threads)+":pred-struct=1:scm=1");
            } else {
                set("rc_mode","quality");set("allow_skip_frames","0"); // OpenH264.
            }
        }
        c->pix_fmt=inside;
        int result=0;
        if (name.endsWith("_vaapi") && !av::useVaapi(c)) problem="VAAPI has no use for these pictures";
        else if ((result=avcodec_open2(c,codec,&options))<0) problem=av::error(result);
        else problem.clear();
        av_dict_free(&options);
        if (problem.isEmpty()) return true;
        avcodec_free_context(&video);
        return false;
    }
    bool openAudio() {
        const QList<const char *> names=kind==Kind::MP4?QList<const char *>{"aac","aac_at","aac_mf"}:QList<const char *>{"libopus","opus"};
        for (const auto *name:names) {
            const auto *codec=avcodec_find_encoder_by_name(name);
            if (!codec || !(audio=avcodec_alloc_context3(codec))) continue;
            auto *c=audio;
            c->sample_rate=soundRate;c->time_base={1,soundRate};c->bit_rate=kind==Kind::MP4?192000:128000;
            c->sample_fmt=!strcmp(name,"libopus") || !strcmp(name,"aac_at") || !strcmp(name,"aac_mf")?AV_SAMPLE_FMT_S16:AV_SAMPLE_FMT_FLTP;
            c->strict_std_compliance=FF_COMPLIANCE_EXPERIMENTAL; // FFmpeg's own Opus encoder asks for it.
            c->flags|=AV_CODEC_FLAG_GLOBAL_HEADER;
            av_channel_layout_default(&c->ch_layout,2);
            if (avcodec_open2(c,codec,nullptr)>=0 && c->frame_size>0) return true;
            avcodec_free_context(&audio);
        }
        problem=kind==Kind::MP4?"This FFmpeg has no AAC encoder.":"This FFmpeg has no Opus encoder.";
        return false;
    }
    // Hands over what the encoder has ready.
    bool collect(AVCodecContext *c,int track) {
        for (;;) {
            auto *packet=av_packet_alloc();
            const int result=packet?avcodec_receive_packet(c,packet):AVERROR(ENOMEM);
            if (result<0) {
                av_packet_free(&packet);
                if (result==AVERROR(EAGAIN) || result==AVERROR_EOF) return true;
                problem="No "+QString(track?"sound":"picture")+" came out of the encoder: "+av::error(result);
                return false;
            }
            if (!track && packet->duration<=0) packet->duration=clockBase.den/60;
            early.push_back({packet,track});
            if (!track && !begun && !begin(packet)) return false;
            if (!begun) continue;
            while (!early.empty()) {
                auto next=early.front();early.pop_front();
                next.packet->stream_index=next.track;
                av_packet_rescale_ts(next.packet,base(next.track?audio:video),streams[next.track]->time_base);
                const int wrote=av_interleaved_write_frame(out,next.packet);
                av_packet_free(&next.packet);
                if (wrote<0) {problem="The file could not be written: "+av::error(wrote);again=false;return false;}
                if (!next.track) empty=false;
            }
        }
    }
    // Some encoders of graphics cards only have their parameters in the first picture.
    void parameters(AVCodecParameters *to,const AVPacket *from) {
        const auto *filter=av_bsf_get_by_name("extract_extradata");
        AVBSFContext *bsf=nullptr;
        auto *copy=av_packet_clone(from);
        if (filter && copy && av_bsf_alloc(filter,&bsf)>=0 && avcodec_parameters_copy(bsf->par_in,to)>=0 && av_bsf_init(bsf)>=0 &&
            av_bsf_send_packet(bsf,copy)>=0 && av_bsf_receive_packet(bsf,copy)>=0) {
            size_t size=0;
            if (const auto *data=av_packet_get_side_data(copy,AV_PKT_DATA_NEW_EXTRADATA,&size);data && size) {
                to->extradata=static_cast<uint8_t *>(av_mallocz(size+AV_INPUT_BUFFER_PADDING_SIZE));
                if (to->extradata) {memcpy(to->extradata,data,size);to->extradata_size=int(size);}
            }
        }
        av_packet_free(&copy);av_bsf_free(&bsf);
    }
    bool begin(const AVPacket *first) {
        const auto path=plan.path.toUtf8();
        const auto fail=[&](const QString &what,int code){problem=what+": "+av::error(code);again=false;return false;};
        int result=avformat_alloc_output_context2(&out,nullptr,kind==Kind::MP4?"mp4":"webm",path.constData());
        if (result<0 || !out) return fail("This FFmpeg cannot write the format",result);
        for (int track=0;track<(audio?2:1);++track) {
            auto *c=track?audio:video;
            auto *s=streams[track]=avformat_new_stream(out,nullptr);
            if (!s) return fail("There is no room for a track",AVERROR(ENOMEM));
            s->time_base=c->time_base;
            if ((result=avcodec_parameters_from_context(s->codecpar,c))<0) return fail("The track cannot be described",result);
            if (const auto id=s->codecpar->codec_id;!track && !s->codecpar->extradata_size && (id==AV_CODEC_ID_H264 || id==AV_CODEC_ID_AV1)) parameters(s->codecpar,first);
            if (!track) s->avg_frame_rate={60,1};
        }
        out->flags|=AVFMT_FLAG_FLUSH_PACKETS;
        AVDictionary *options=nullptr;
        if (kind==Kind::MP4) {
            // In pieces of two seconds while it grows. A newer FFmpeg turns them into an ordinary file at the end.
            const auto *format=out->oformat->priv_class;
            const bool hybrid=format && av_opt_find(&format,"hybrid_fragmented","movflags",0,AV_OPT_SEARCH_FAKE_OBJ);
            av_dict_set(&options,"movflags",hybrid?"+hybrid_fragmented+frag_keyframe":"+frag_keyframe+delay_moov+default_base_moof",0);
            av_dict_set(&options,"frag_duration","2000000",0);
        } else av_dict_set(&options,"cluster_time_limit","2000",0);
        if ((result=avio_open(&out->pb,path.constData(),AVIO_FLAG_WRITE))<0) {av_dict_free(&options);return fail("The file could not be opened",result);}
        result=avformat_write_header(out,&options);
        av_dict_free(&options);
        if (result<0) return fail("The file could not be started",result);
        coding=audio?(kind==Kind::MP4?QString("%1 and AAC"):QString("%1 and Opus")).arg(people(used)):people(used);
        maker=QString::fromLatin1(used);
        return begun=true;
    }
    // `again` stays true as long as the encoder is to blame.
    bool encode(const av::Frame &picture,qint64 us,bool fresh) {
        auto f=picture;
        again=true;
        if (video->hw_frames_ctx && !(f=av::upload(video,picture))) {problem="The graphics card took no picture.";return false;}
        if (weakening && !fresh && (weak.isEmpty()?(weak=used):weak)==used) {problem="It fails for a test.";return false;}
        f->pts=qMax<int64_t>(lastPts+1,av_rescale_q(us,{1,1000000},clockBase));
        // A player can only jump to a whole picture. While nothing changes there is no need for another.
        const bool whole=fresh && us-keyAt>=10000000;
        if (whole) keyAt=us;
        f->pict_type=whole?AV_PICTURE_TYPE_I:AV_PICTURE_TYPE_NONE;
        if (const int sent=avcodec_send_frame(video,f.get());sent<0) {problem="The encoder refused a picture: "+av::error(sent);return false;}
        lastPts=f->pts;
        return collect(video,0);
    }
    // The first encoder that takes the first picture makes the recording.
    // One that fails now may do so in the next file as well.
    bool more(const av::Frame &picture,qint64 us,bool fresh) {
        if (encode(picture,us,fresh)) return true;
        if (again) plan.blame(used,1);
        return false;
    }
    bool show(const std::function<av::Frame()> &make,qint64 us) {
        if (video) {
            auto f=make();
            if (!f) return false;
            last=f;
            return more(f,us,true);
        }
        QStringList reasons;
        for (const auto &name:encoders(kind)) {
            if (plan.given(name)) {reasons<<QString::fromLatin1(name)+" failed before";continue;}
            for (const bool quality:{true,false}) {
                if (!openVideo(name,quality)) continue;
                used=name;
                if (auto f=make();f && encode(f,us,true)) {last=f;return true;}
                clean();
                if (!again) return false; // The file, not the encoder.
            }
            if (avcodec_find_encoder_by_name(name.constData())) {reasons<<QString::fromLatin1(name)+": "+problem;plan.blame(name,2);}
        }
        again=false;
        problem=reasons.isEmpty()?QString("This FFmpeg has no encoder for it."):reasons.join("; ");
        return false;
    }
    void clean() {
        avcodec_free_context(&video);lastPts=-1;last.reset();
        sws_freeContext(fromImage);sws_freeContext(fromFilm);fromImage=fromFilm=nullptr;filmFormat=AV_PIX_FMT_NONE;
        if (!begun) {
            std::deque<Packet> kept;
            for (auto &p:early) {if (p.track) kept.push_back(p);else av_packet_free(&p.packet);}
            early.swap(kept);
            if (out) {if (out->pb) avio_closep(&out->pb);avformat_free_context(out);out=nullptr;}
        }
    }
    av::Frame room() {
        auto f=av::frame();
        f->format=inside;f->width=plan.size.width();f->height=plan.size.height();
        f->color_range=AVCOL_RANGE_MPEG;f->colorspace=AVCOL_SPC_BT709;f->color_primaries=AVCOL_PRI_BT709;f->color_trc=AVCOL_TRC_BT709;
        if (av_frame_get_buffer(f.get(),32)>=0) return f;
        problem="There is no memory for a picture.";return {};
    }
    bool hear(const int16_t *samples,int count) {
        auto f=av::frame();
        f->nb_samples=audio->frame_size;f->format=audio->sample_fmt;f->sample_rate=soundRate;
        av_channel_layout_default(&f->ch_layout,2);
        if (av_frame_get_buffer(f.get(),0)<0) {problem="There is no memory for sound.";return false;}
        for (int i=0;i<f->nb_samples;++i) for (int k=0;k<2;++k) {
            const auto value=i<count?samples[2*i+k]:int16_t(0);
            if (f->format==AV_SAMPLE_FMT_S16) reinterpret_cast<int16_t *>(f->data[0])[2*i+k]=value;
            else reinterpret_cast<float *>(f->data[k])[i]=value/32768.f;
        }
        f->pts=heard;heard+=count;
        if (const int sent=avcodec_send_frame(audio,f.get());sent<0) {problem="The encoder refused sound: "+av::error(sent);return false;}
        return collect(audio,1);
    }
public:
    explicit CodecFile(Kind k):kind(k) {}
    ~CodecFile() override {
        avcodec_free_context(&video);avcodec_free_context(&audio);
        for (auto &p:early) av_packet_free(&p.packet);
        sws_freeContext(fromImage);sws_freeContext(fromFilm);
        if (out) {if (out->pb) avio_closep(&out->pb);avformat_free_context(out);}
    }
    bool start(const Plan &wanted) override {
        plan=wanted;
        return !plan.sound || openAudio();
    }
    bool picture(const QImage &image,qint64 us) override {
        if (image.isNull()) return !last || more(last,us,false);
        return show([&]{
            auto f=room();
            if (!f) return f;
            if (!fromImage) fromImage=av::converter(plan.size,AV_PIX_FMT_BGRA,inside,SWS_FAST_BILINEAR);
            if (fromImage && av::recolor(fromImage,*f,*av::around(image))) return f;
            problem="A picture could not be converted.";
            return av::Frame();
        },us);
    }
    bool film(const AVFrame &from,qint64 us,const Mark &mark) override {
        problem.clear();
        const auto format=AVPixelFormat(from.format);
        // Anything else has its own colors. The viewer's own conversion knows them.
        if (QSize(from.width,from.height)!=plan.size || (format!=AV_PIX_FMT_NV12 && format!=AV_PIX_FMT_YUV420P && format!=AV_PIX_FMT_YUV444P) ||
            from.color_range==AVCOL_RANGE_JPEG || (from.colorspace!=AVCOL_SPC_BT709 && from.colorspace!=AVCOL_SPC_UNSPECIFIED)) return false;
        return show([&]{
            if (format==inside) {
                av::Frame same(av_frame_clone(&from),[](AVFrame *v){av_frame_free(&v);});
                // A copy if something is drawn on it. The viewer shows this one.
                if (same && (mark.image.isNull() || (av_frame_make_writable(same.get())>=0 && stamp(*same,mark)))) return same;
                problem="There is no memory for a picture.";
                return av::Frame();
            }
            auto f=room();
            if (!f) return f;
            if (format!=filmFormat) {
                sws_freeContext(fromFilm);filmFormat=format;
                fromFilm=av::converter(plan.size,format,inside,SWS_FAST_BILINEAR);
            }
            if (fromFilm && av::recolor(fromFilm,*f,from) && (mark.image.isNull() || stamp(*f,mark))) return f;
            problem="A picture could not be converted.";
            return av::Frame();
        },us);
    }
    bool sound(const QByteArray &pcm) override {
        if (!audio) return true;
        rest+=pcm;
        const qsizetype bytes=audio->frame_size*4;
        qsizetype at=0;
        for (;rest.size()-at>=bytes;at+=bytes)
            if (!hear(reinterpret_cast<const int16_t *>(rest.constData()+at),audio->frame_size)) return false;
        rest.remove(0,at);
        return true;
    }
    bool finish(qint64 us) override {
        if (!video || !last) {problem="It has no picture.";return false;}
        // The last picture once more, so that the video is as long as the
        // recording. Whatever fails here, the file still gets its proper end.
        const auto end=us-1000000/60;
        bool good=av_rescale_q(end,{1,1000000},clockBase)<=lastPts || encode(last,end,false);
        if (audio && !rest.isEmpty()) good=hear(reinterpret_cast<const int16_t *>(rest.constData()),int(rest.size()/4)) && good;
        rest.clear();
        for (int track=0;track<(audio?2:1);++track) {
            avcodec_send_frame(track?audio:video,nullptr);
            good=collect(track?audio:video,track) && good;
        }
        if (!begun) {problem="The encoder made no picture.";return false;}
        const int wrote=av_write_trailer(out),closed=avio_closep(&out->pb);
        if (wrote>=0 && closed>=0) return good;
        problem="The file could not be completed: "+av::error(wrote<0?wrote:closed);
        return false;
    }
};
}
std::unique_ptr<MovieFile> codecFile(MovieFile::Kind kind) {return std::make_unique<CodecFile>(kind);}
void MovieFile::testWeakEncoder(bool on) {weak.clear();weakening=on;}
bool codecKnown(MovieFile::Kind kind) {
    const auto names=encoders(kind);
    return av_guess_format(kind==MovieFile::Kind::MP4?"mp4":"webm",nullptr,nullptr) &&
        std::any_of(names.begin(),names.end(),[](const QByteArray &n){return avcodec_find_encoder_by_name(n.constData())!=nullptr;});
}
}
