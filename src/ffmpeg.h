#pragma once
// What the parts that use FFmpeg share. Full edition only.
#include <QImage>
#include <QString>
#include <QThread>
#include <memory>
#include <new>
#include <utility>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace flux::av {
using Frame=std::shared_ptr<AVFrame>;
inline Frame frame() {
    auto *f=av_frame_alloc();
    if (!f) throw std::bad_alloc();
    return Frame(f,[](AVFrame *v){av_frame_free(&v);});
}
// FFmpeg's text for an error code, for the log.
inline QString error(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code,text,sizeof text);
    return QString("%1 (FFmpeg error %2)").arg(QString::fromUtf8(text)).arg(code);
}
// Changes the colors of whole pictures, for recolor(). The threads give the same
// bytes as one, and a small picture is done before they have started.
inline SwsContext *recolors(QSize size,AVPixelFormat from,AVPixelFormat to,int how) {
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(6,4,100)
    if (qint64(size.width())*size.height()>=1000000) {
        auto *s=sws_alloc_context();
        if (!s) return nullptr;
        const std::pair<const char *,int> all[]{{"srcw",size.width()},{"srch",size.height()},{"dstw",size.width()},{"dsth",size.height()},
            {"src_format",from},{"dst_format",to},{"sws_flags",how},{"threads",qBound(1,QThread::idealThreadCount()/2,4)}};
        bool fine=true;
        for (const auto &[name,value]:all) fine=fine && av_opt_set_int(s,name,value,0)>=0;
        if (fine && sws_init_context(s,nullptr,nullptr)>=0) return s;
        sws_freeContext(s);
    }
#endif
    return sws_getContext(size.width(),size.height(),from,size.width(),size.height(),to,how,nullptr,nullptr,nullptr);
}
// Both frames own their memory, or they are copied first.
inline bool recolor(SwsContext *s,AVFrame &to,const AVFrame &from) {
#if LIBSWSCALE_VERSION_INT >= AV_VERSION_INT(6,4,100)
    return sws_scale_frame(s,&to,&from)>=0;
#else
    return sws_scale(s,from.data,from.linesize,0,from.height,to.data,to.linesize)>0;
#endif
}
// A frame that shares the memory of a picture and keeps it. Without `write`
// nobody changes that. FFmpeg would copy a frame that owns nothing.
inline Frame around(const QImage &image,AVPixelFormat format=AV_PIX_FMT_BGRA,bool write=false) {
    auto f=frame();
    f->format=format;f->width=image.width();f->height=image.height();
    auto *held=new QImage(image);
    f->data[0]=const_cast<uint8_t *>(held->constBits());f->linesize[0]=int(held->bytesPerLine());
    f->buf[0]=av_buffer_create(f->data[0],size_t(held->sizeInBytes()),[](void *held,uint8_t *){delete static_cast<QImage *>(held);},
                               held,write?0:AV_BUFFER_FLAG_READONLY);
    if (!f->buf[0]) {delete held;throw std::bad_alloc();}
    return f;
}
// From the desktop's full range to the video's by BT.709, or between two videos.
inline SwsContext *converter(QSize size,AVPixelFormat from,AVPixelFormat to,int how) {
    auto *s=recolors(size,from,to,how);
    if (!s) return nullptr;
    const int *coeff=sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(s,coeff,from==AV_PIX_FMT_BGRA,coeff,0,0,65536,65536);
    return s;
}
// VAAPI encoders take pictures only from the memory of the graphics card.
inline bool useVaapi(AVCodecContext *ctx,AVPixelFormat inside=AV_PIX_FMT_NV12,int pictures=8) {
    AVBufferRef *device=nullptr;
    if (av_hwdevice_ctx_create(&device,AV_HWDEVICE_TYPE_VAAPI,nullptr,nullptr,0)<0) return false;
    ctx->hw_frames_ctx=av_hwframe_ctx_alloc(device);
    av_buffer_unref(&device);
    if (!ctx->hw_frames_ctx) return false;
    auto *pool=reinterpret_cast<AVHWFramesContext *>(ctx->hw_frames_ctx->data);
    pool->width=ctx->width;pool->height=ctx->height;
    pool->format=AV_PIX_FMT_VAAPI;pool->sw_format=inside;pool->initial_pool_size=pictures;
    ctx->pix_fmt=AV_PIX_FMT_VAAPI;
    return av_hwframe_ctx_init(ctx->hw_frames_ctx)>=0;
}
// The same picture there. Empty if the card has no room for it.
inline Frame upload(AVCodecContext *ctx,const Frame &here) {
    auto there=frame();
    if (av_hwframe_get_buffer(ctx->hw_frames_ctx,there.get(),0)<0 || av_hwframe_transfer_data(there.get(),here.get(),0)<0) return {};
    av_frame_copy_props(there.get(),here.get());
    return there;
}
}
