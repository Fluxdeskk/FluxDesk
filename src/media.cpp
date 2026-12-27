#include "media.h"
#ifdef FLUX_PHONE_VIDEO
#include "phonevideo.h"
#endif
#include "log.h"
#include "crew.h"
#include "screen.h"
#include <QtEndian>
#include <lz4.h>
#include <QScopeGuard>
#include <QSet>
#include <array>
#include <atomic>
#include <cmath>
#include <stdexcept>
#ifndef FLUX_LITE
#include "ffmpeg.h"
#include "softvideo.h"
#ifdef _WIN32
#include "colorpass.h"
#elif defined(__APPLE__)
#include "machdr.h"
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
#ifdef _WIN32
#include <libavutil/hwcontext_d3d11va.h>
#endif
}
#endif
namespace flux {
namespace {
#ifndef FLUX_LITE
using av::Frame;
using av::frame;
struct Engine {
    AVCodecContext *ctx = nullptr;
    AVPacket *pkt = av_packet_alloc();
    SwsContext *convert = nullptr;
    void reset() {
        avcodec_free_context(&ctx);
        av_packet_unref(pkt);
        sws_freeContext(convert);
        convert = nullptr;
    }
    ~Engine() { reset(); av_packet_free(&pkt); }
};
std::atomic<int> hevcTesting{0};
std::atomic_bool cardless{false},cardlessViewer{false};
std::atomic<int> failing{0};
// Most graphics cards make no AV1. Every session would lose its start to finding out.
std::mutex cardGuard;
QSet<QByteArray> &unableCards() {static QSet<QByteArray> names;return names;}
// Quick Sync takes 4:4:4 only packed, which FFmpeg 6 added.
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57,34,100)
constexpr auto packed444 = AV_PIX_FMT_VUYX;
#else
constexpr auto packed444 = AV_PIX_FMT_NONE;
#endif
// Studio as H.265 4:4:4, after H.264 4:4:4. Quick Sync makes it on Intel
// since Ice Lake, and NVENC also above 4096 pixels, where H.264 ends. AMD's
// encoder cannot. libx265 stands in for them in tests only.
QList<QByteArray> hevc444Hardware() {
    QList<QByteArray> names;
    if (packed444 != AV_PIX_FMT_NONE) names << "hevc_qsv";
    return names << "hevc_nvenc";
}
QList<QByteArray> hevc444Encoders() {
    return hevcTesting ? QList<QByteArray>{"libx265"} : hevc444Hardware();
}
QString avError(int code) {return av::error(code);}
QString modeName(Mode m) {
    const char *names[]{"Motion","Studio","Lossless","Weave"};
    return QString::fromLatin1(names[int(m)]);
}
QString codecName(Codec c) {
    if (c==Codec::VP9 || c==Codec::AV1) return c==Codec::VP9?"VP9":"AV1";
    return QString::fromLatin1(c==Codec::AVC444?"H.264 4:4:4":c==Codec::Deep?"H.265 10-bit HDR":c==Codec::HEVC444?"H.265 4:4:4":"H.264 4:2:0");
}
#else
struct Engine { static constexpr bool ctx=false; void reset() {} };
#endif
void check(bool ok, const char *error) {
    if (!ok) throw std::runtime_error(error);
}
// The same for a picture of the capture, and the log says what it was.
void check(bool ok, const char *error, const QImage &img, QSize size) {
    if (!ok) qCWarning(lcCapture).noquote()<<QString("The capture gave a picture of %1x%2 with %3 bits per pixel, not %4x%5.")
        .arg(img.width()).arg(img.height()).arg(img.depth()).arg(size.width()).arg(size.height());
    check(ok,error);
}
constexpr int tile = 64;
// Repeated text and UI patterns across tiles can survive Weave encoding.
// Keep the original bytes unless a second pass saves at least an eighth.
void packWeave(Packet &frame,bool first) {
    const int size=int(frame.data.size());
    if (size<(first?16384:2048)) return;
    // Bound extra work on full-screen noise or video. A failed sample
    // simply leaves the original (already lossless) update intact.
    if (!first && size>256*1024) {
        constexpr int sample=16384;
        char probe[sample-sample/16];
        if (!LZ4_compress_fast(frame.data.constData()+size/2,probe,sample,sizeof(probe),2)) return;
    }
    QByteArray packed(size-size/8,Qt::Uninitialized);
    const int written=LZ4_compress_default(frame.data.constData(),packed.data()+4,size,int(packed.size())-4);
    if (!written) return;
    qToLittleEndian(quint32(size),packed.data());
    packed.resize(written+4);
    frame.data=std::move(packed);
    frame.packed=true;
}
QByteArray unpackWeave(const Packet &frame,QSize size) {
    check(frame.data.size()>4,"Invalid compressed frame.");
    const auto bytes=qFromLittleEndian<quint32>(frame.data.constData());
    // Each tile has at most four header bytes and three bytes per pixel.
    const auto tiles=[](int n){return (n+weave::edge-1)/weave::edge;};
    const auto limit=3*size.width()*size.height()+4*tiles(size.width())*tiles(size.height());
    check(bytes<=quint32(limit) && bytes>frame.data.size(),"Invalid compressed frame size.");
    QByteArray raw(bytes,Qt::Uninitialized);
    check(LZ4_decompress_safe(frame.data.constData()+4,raw.data(),int(frame.data.size())-4,int(bytes))==int(bytes),
          "Invalid compressed frame data.");
    return raw;
}
// Only the advertised pixels of a sparse readback are valid. Merge those
// pixels into a complete reference before emitting whole 64-pixel tiles.
QByteArray difference(const QImage &img, QImage &last, std::span<const weave::Box> damage) {
    const bool first = last.isNull();
    const int w = img.width(), h = img.height();
    const int cols=(w+tile-1)/tile, count=cols*((h+tile-1)/tile);
    std::vector<uchar> changed(count,first);
    if (first) {
        last=img.copy();
        check(!last.isNull(),"Cannot allocate RGB reference.");
    } else {
        const weave::Box full{0,0,w,h};
        if (damage.empty()) damage={&full,1};
        auto *base=last.bits();
        for (auto r:damage) {
            if (r.width<=0 || r.height<=0) continue;
            check(r.x>=0 && r.y>=0 && r.width<=w-r.x && r.height<=h-r.y,"Invalid RGB damage.");
            for (int y=r.y;y<r.y+r.height;++y) {
                const auto *src=img.constScanLine(y);
                auto *dst=base+y*last.bytesPerLine();
                if (!memcmp(src+4*r.x,dst+4*r.x,4*r.width)) continue;
                auto *row=changed.data()+(y/tile)*cols;
                for (int x=r.x;x<r.x+r.width;) {
                    const int end=std::min((x/tile+1)*tile,r.x+r.width);
                    if (!row[x/tile] && memcmp(src+4*x,dst+4*x,4*(end-x))) row[x/tile]=1;
                    x=end;
                }
                memcpy(dst+4*r.x,src+4*r.x,4*r.width);
            }
        }
    }
    const auto updates=std::count(changed.begin(),changed.end(),uchar(1));
    if (!updates) return {};
    QByteArray raw(updates*(tile*tile*4+2),Qt::Uninitialized);
    auto *dst=raw.data();
    for (int id=0;id<count;++id) {
        if (!changed[id]) continue;
        const int x=(id%cols)*tile, y=(id/cols)*tile;
        const int n=std::min(tile,w-x)*4, rows=std::min(tile,h-y);
        qToLittleEndian(quint16(id),dst);
        dst+=2;
        for (int i=0;i<rows;++i,dst+=n) memcpy(dst,last.constScanLine(y+i)+4*x,n);
    }
    raw.resize(dst-raw.constData());
    QByteArray packed(4 + LZ4_compressBound(int(raw.size())), Qt::Uninitialized);
    qToLittleEndian(quint32(raw.size()), packed.data());
    int len = LZ4_compress_fast(raw.constData(), packed.data()+4, int(raw.size()), int(packed.size()-4), 2);
    check(len > 0, "RGB compression failed.");
    packed.resize(len+4);
    return packed;
}
void patch(Surface &surface, QSize size, QByteArrayView packed) {
    check(packed.size() > 4, "Incomplete RGB frame.");
    const int w = size.width(), h = size.height(), columns = (w+tile-1)/tile;
    const int count = columns * ((h+tile-1)/tile);
    int bytes = int(qFromLittleEndian<quint32>(packed.constData()));
    check(bytes > 0 && bytes <= w*h*4 + count*2, "Invalid RGB frame size.");
    QByteArray raw(bytes, Qt::Uninitialized);
    check(LZ4_decompress_safe(packed.constData()+4, raw.data(), int(packed.size()-4), bytes) == bytes,
          "Invalid RGB block.");
    std::lock_guard lock(surface.guard);
    auto &img=surface.image;
    bool first = img.isNull();
    if (first) img = QImage(size, QImage::Format_RGB32);
    check(!img.isNull(),"Cannot allocate RGB surface.");
    auto *base=img.bits();
    int prev = -1, seen = 0;
    QRect news;
    const char *p = raw.constData(), *end = p + bytes;
    while (p < end) {
        check(end-p >= 2, "Truncated tile.");
        int id = qFromLittleEndian<quint16>(p);
        p += 2;
        check(id > prev && id < count, "Invalid tile index.");
        prev = id;
        ++seen;
        int x = (id%columns)*tile, y = (id/columns)*tile;
        int n = qMin(tile,w-x)*4, rows = qMin(tile,h-y);
        check(end-p >= n*rows, "Truncated pixels.");
        for (int i=0; i<rows; ++i, p+=n) memcpy(base+(y+i)*img.bytesPerLine()+4*x, p, n);
        news |= QRect(x,y,n/4,rows);
    }
    surface.drew(news);
    check(!first || seen == count, "Missing initial RGB tiles.");
}
}

struct Encoder::Impl : Engine {
    Config cfg;
    int targetKbps;
    QSize size;
    QImage last;
    std::unique_ptr<weave::Encoder> weaveEncoder;
    QString label;
    int64_t pts = 0;
    bool direct = false;
    QList<QByteArray> options;
    bool deepWanted=false,deep=false,deepFailed=false;
    bool fullWanted=false,full=false; // Studio as H.265 4:4:4.
    Codec made=Codec::AVC420;         // By the encoder that is open.
    Shows shows;                      // What the viewer shows in Motion.
    bool choosing=false;              // The list of encoders has to be made again.
    QByteArray used;
    bool uneven = false;              // It cannot code exactly this size.
    QSet<QByteArray> spent;           // They failed here.
    QString problem;                  // Why the last picture failed, for the log.
#ifdef FLUX_PHONE_VIDEO
    std::unique_ptr<PhoneEncoder> phone;
    bool phoneFailed = false;
    // An Android phone that is shared. False if Weave has to do.
    bool encodeOnPhone(Capture &source, Packet &out) {
        if (cfg.mode != Mode::Motion || phoneFailed || (size.width()|size.height()) & 1) return false;
        try {
            if (!phone) phone = std::make_unique<PhoneEncoder>(size,cfg.fps);
            const auto img = source.pixels();
            check(img.size()==size && img.depth()==32,"The display size changed. Share it again.",img,size);
            out.data = phone->encode(img,targetKbps);
            out.codec = Codec::AVC420;
            label = phone->name();
            weaveEncoder.reset();
            return true;
        } catch (const std::exception &e) {
            qCWarning(lcVideo).noquote()<<"The encoder of this phone failed:"<<e.what()<<"Sending Weave from now on.";
            phone.reset(); phoneFailed = true;
            return false;
        }
    }
#endif
    Impl(QSize s, const Config &c) : cfg(c), targetKbps(c.mbps*1000), size(s) {
        check(supported(s), "Unsupported capture dimensions.");
        if (c.mode == Mode::Weave || c.mode == Mode::Exact || (s.width()|s.height()) & 1) return;
        choosing = c.mode == Mode::Motion;
#ifndef __APPLE__
        if (c.mode == Mode::Studio) options << "h264_nvenc";
#endif
    }
#ifndef FLUX_LITE
    std::unique_ptr<SoftVideo> soft;
    QByteArray sized() const {return ' '+QByteArray::number(size.width())+'x'+QByteArray::number(size.height());}
    bool working() const {return ctx || soft;}
    void reset() {Engine::reset();soft.reset();}
    // Motion, the best first: AV1 from the graphics card, H.264 from there, and
    // VP9 from the processor. What fails is not tried again.
    void chooseMotion(Capture &source) {
        if (cfg.mode!=Mode::Motion || deep || !std::exchange(choosing,false) || (size.width()|size.height())&1) return;
        QList<QByteArray> list;
        const auto cards=[&](const QByteArray &codec){
#ifdef _WIN32
            if (source.texture() && source.vendor()==0x10de) list<<"@"+codec+"_nvenc";
            if (source.texture() && source.vendor()==0x1002) list<<"@"+codec+"_amf";
            list<<codec+"_nvenc"<<codec+"_amf"<<codec+"_qsv";
#elif defined(__APPLE__)
            if (codec=="h264") list<<"h264_videotoolbox";
#else
            list<<codec+"_nvenc"<<codec+"_qsv"<<codec+"_vaapi";
#endif
        };
        if (shows.av1 && !cardless) cards("av1");
        if (shows.avc && !cardless) cards("h264");
        if (shows.vp9 && SoftVideo::possible()) list<<"libvpx-vp9";
        Q_UNUSED(source);
        std::lock_guard lock(cardGuard);
        list.removeIf([&](const QByteArray &name){
            return spent.contains(name) || unableCards().contains(name) || unableCards().contains(name+sized()) ||
                   !avcodec_find_encoder_by_name(name.constData()+(name.startsWith('@')?1:0));
        });
        // The one that runs stays, unless the viewer cannot show it or one before it may work.
        const auto at=list.indexOf(used);
        if (working() && at==0) list.removeFirst();
        else if (working()) reset();
        if (!working()) pts=0;
        options=list;
    }
#ifdef _WIN32
    template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    std::unique_ptr<ColorPass> pass;
    ComPtr<ID3D11Texture2D> wide, memory; // For encoders that cannot take a texture.
    // Switch between ordinary color and HDR when the display or the viewer does.
    void chooseDepth(Capture &source) {
        const bool now = deepWanted && !deepFailed && cfg.mode==Mode::Motion && !((size.width()|size.height())&1) && source.deepTexture();
        if (now == deep) return;
        reset(); pass.reset(); wide.Reset(); memory.Reset();choosing=!now;
        deep = now; pts = 0; label.clear();
        if (deep) {
            options = {"hevc_nvenc","hevc_amf","hevc_qsv"};
            if (source.vendor() == 0x10de) options.prepend("@hevc_nvenc");
            if (source.vendor() == 0x1002) options.prepend("@hevc_amf");
        } else options.clear(); // See chooseMotion().
    }
    bool widen(Capture &source, ID3D11Texture2D *target) {
        auto *desktop = static_cast<ID3D11Texture2D *>(source.deepTexture());
        if (!desktop) return false;
        if (!pass) {
            ComPtr<ID3D11Device> device;
            desktop->GetDevice(&device);
            pass = std::make_unique<ColorPass>(device.Get());
        }
        return pass->wide(desktop,target,source.white());
    }
    bool readWide(Capture &source, AVFrame &f) {
        auto *desktop = static_cast<ID3D11Texture2D *>(source.deepTexture());
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        if (!desktop || av_frame_get_buffer(&f,32) < 0) return false;
        desktop->GetDevice(&device); device->GetImmediateContext(&context);
        if (!wide) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = UINT(size.width()); desc.Height = UINT(size.height()); desc.MipLevels = desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_P010; desc.SampleDesc.Count = 1; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            if (FAILED(device->CreateTexture2D(&desc,nullptr,&wide))) return false;
            desc.BindFlags = 0; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device->CreateTexture2D(&desc,nullptr,&memory))) return false;
        }
        if (!widen(source,wide.Get())) return false;
        context->CopyResource(memory.Get(),wide.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context->Map(memory.Get(),0,D3D11_MAP_READ,0,&map))) return false;
        const auto *from = static_cast<const uint8_t *>(map.pData);
        for (int y=0; y<size.height(); ++y) memcpy(f.data[0]+y*f.linesize[0],from+size_t(y)*map.RowPitch,size_t(size.width())*2);
        from += size_t(size.height())*map.RowPitch;
        for (int y=0; y<size.height()/2; ++y) memcpy(f.data[1]+y*f.linesize[1],from+size_t(y)*map.RowPitch,size_t(size.width())*2);
        context->Unmap(memory.Get(),0);
        return true;
    }
    bool useTexture(ID3D11Texture2D *tex) {
        AVBufferRef *dev = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
        if (!dev) return false;
        auto *hw = reinterpret_cast<AVHWDeviceContext *>(dev->data);
        auto *d3d = static_cast<AVD3D11VADeviceContext *>(hw->hwctx);
        tex->GetDevice(&d3d->device);
        if (av_hwdevice_ctx_init(dev) >= 0) ctx->hw_frames_ctx = av_hwframe_ctx_alloc(dev);
        av_buffer_unref(&dev);
        if (!ctx->hw_frames_ctx) return false;
        auto *pool = reinterpret_cast<AVHWFramesContext *>(ctx->hw_frames_ctx->data);
        pool->width = size.width(); pool->height = size.height();
        pool->format = AV_PIX_FMT_D3D11;
        pool->sw_format = deep ? AV_PIX_FMT_P010 : AV_PIX_FMT_BGRA;
        if (deep) static_cast<AVD3D11VAFramesContext *>(pool->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
        ctx->pix_fmt = AV_PIX_FMT_D3D11;
        return av_hwframe_ctx_init(ctx->hw_frames_ctx) >= 0;
    }
#elif defined(__APPLE__)
    bool skip = false;
    // The capture changes between ordinary color and HDR when the display or
    // the viewer does. Until it has, its pictures have the other kind.
    void chooseDepth(Capture &source) {
        const bool want = deepWanted && !deepFailed && cfg.mode==Mode::Motion && !((size.width()|size.height())&1);
        auto *mac = dynamic_cast<DeepSwitch *>(&source);
        skip = mac && mac->wantDeep(want);
        const bool now = want && mac && source.deepTexture();
        if (skip || now == deep) return;
        reset();
        deep = now; pts = 0; label.clear();
        options.clear();choosing=!deep; // See chooseMotion().
        if (deep) options<<"hevc_videotoolbox";
    }
#endif
    bool open(QByteArray name, Capture &source) {
        used = name;uneven = false;
        if (name == "libvpx-vp9") {
            soft = std::make_unique<SoftVideo>(size);
            made = Codec::VP9;label = soft->name();
            qCInfo(lcVideo).noquote()<<QString("No graphics card here makes video for this viewer. The processor makes VP9 at %1x%2.").arg(size.width()).arg(size.height());
            return true;
        }
        direct = name.startsWith('@');
        if (direct) name.remove(0,1);
        // Most computers lack some of these. Only the one for this graphics card is worth a warning.
        const auto fail=[&](const QString &why){
            const auto text=QString("Could not open the %1 encoder%2 for %3x%4 in %5 mode: %6.").arg(QString::fromLatin1(name))
                .arg(direct?" with Direct3D 11 textures":"").arg(size.width()).arg(size.height()).arg(modeName(cfg.mode),why);
            if (direct) qCWarning(lcVideo).noquote()<<text;
            else qCInfo(lcVideo).noquote()<<text;
            return false;
        };
        const auto *codec = avcodec_find_encoder_by_name(name.constData());
        if (!codec) return fail("this FFmpeg has no such encoder");
        if (!(ctx = avcodec_alloc_context3(codec))) return fail("out of memory");
        ctx->width = size.width(); ctx->height = size.height();
        ctx->time_base = {1,cfg.fps}; ctx->framerate = {cfg.fps,1};
        // QUIC and TLS deliver every frame, so nothing is ever lost that a
        // fresh keyframe would have to mend. On a narrow connection a
        // regular one only takes bits away from the picture.
        ctx->max_b_frames = 0; ctx->gop_size = qMin(cfg.fps*600,32000);
        ctx->bit_rate = targetKbps * 1000LL;
        ctx->rc_max_rate = ctx->bit_rate;
        // A two-frame reservoir at 120 Hz gives a full desktop keyframe
        // just 16 ms of bits. Allow at least 33 ms on new Internet sessions
        // without increasing the target bitrate or lowering resolution.
        ctx->rc_buffer_size = int(ctx->bit_rate*2/(cfg.compactStart?qMin(cfg.fps,60):cfg.fps));
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->pix_fmt = AV_PIX_FMT_BGRA;
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->colorspace = AVCOL_SPC_BT709;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc = AVCOL_TRC_BT709;
        if (deep) {
            ctx->pix_fmt = AV_PIX_FMT_P010;
            ctx->colorspace = AVCOL_SPC_BT2020_NCL;
            ctx->color_primaries = AVCOL_PRI_BT2020;
            ctx->color_trc = AVCOL_TRC_SMPTE2084;
            ctx->chroma_sample_location = AVCHROMA_LOC_LEFT;
        }
        // Studio in H.265 gets every color, converted here by the same
        // standard as the rest. The encoders would each do it their own way.
        const bool whole = cfg.mode == Mode::Studio && !deep && !direct && codec->id == AV_CODEC_ID_HEVC;
        if (whole) ctx->pix_fmt = name == "hevc_qsv" ? packed444 : AV_PIX_FMT_YUV444P;
        made = codec->id == AV_CODEC_ID_AV1 ? Codec::AV1 : deep ? Codec::Deep : whole ? Codec::HEVC444 : cfg.mode == Mode::Studio ? Codec::AVC444 : Codec::AVC420;
#ifdef _WIN32
        if (direct && !useTexture(static_cast<ID3D11Texture2D *>(deep ? source.deepTexture() : source.texture())))
            return fail("FFmpeg cannot use the textures of the capture");
#endif
        AVDictionary *opts = nullptr;
        auto set = [&](const char *key, const char *value){ av_dict_set(&opts, key, value, 0); };
        if (deep) set("profile","main10");
        if (whole) set("profile",name == "libx265" ? "main444-8" : "rext");
        if (name == "hevc_nvenc") {
            set("preset","p1"); set("tune","ull"); set("delay","0"); set("surfaces","3");
            set("zerolatency","1"); set("rc","cbr"); set("rc-lookahead","0");
            label = whole ? "NVENC H.265 4:4:4" : "NVENC HDR";
        } else if (name == "hevc_amf") {
            set("usage","ultralowlatency"); set("quality","speed"); set("rc","cbr");
            set("async_depth","1"); // Otherwise FFmpeg hands out an older picture.
            label = "AMD AMF HDR";
        } else if (name == "hevc_qsv") {
            set("async_depth","1"); set("preset","veryfast");
            label = whole ? "Quick Sync H.265 4:4:4" : "Quick Sync HDR";
        } else if (name == "libx265") {
            // Like the hardware: one picture in and one out, in one slice
            // without wavefronts, which the viewer decodes on one thread.
            set("preset","ultrafast"); set("tune","zerolatency"); set("x265-params","log-level=error:wpp=0");
            label = "libx265 H.265 4:4:4 (tests only)";
        } else if (name == "av1_nvenc") {
            set("preset","p1"); set("tune","ull"); set("delay","0"); set("surfaces","3");
            set("zerolatency","1"); set("rc","cbr"); set("rc-lookahead","0");
            if (!direct) ctx->pix_fmt = AV_PIX_FMT_NV12;
            label = "NVENC AV1";
        } else if (name == "av1_amf") {
            set("usage","ultralowlatency"); set("quality","speed"); set("rc","cbr");
            set("async_depth","1"); // Otherwise FFmpeg hands out an older picture.
            if (!direct) ctx->pix_fmt = AV_PIX_FMT_NV12;
            label = "AMD AMF AV1";
        } else if (name == "av1_qsv") {
            set("async_depth","1"); set("preset","veryfast");
            ctx->pix_fmt = AV_PIX_FMT_NV12;
            label = "Quick Sync AV1";
        } else if (name == "h264_vaapi" || name == "av1_vaapi") {
            set("async_depth","1"); set("rc_mode","CBR");
            label = name == "av1_vaapi" ? "VAAPI AV1" : "VAAPI";
        } else if (name == "h264_nvenc") {
            set("preset","p1"); set("tune","ull"); set("delay","0"); set("surfaces","3");
            set("zerolatency","1"); set("rc","cbr"); set("rc-lookahead","0");
            if (cfg.mode == Mode::Studio) {
                set("profile","high444p"); set("rgb_mode","yuv444");
                ctx->slices = 4; // The viewer has a thread of the processor for each.
            }
            label = "NVENC";
        } else if (name == "h264_amf") {
            set("usage","ultralowlatency"); set("quality","speed"); set("rc","cbr");
            set("async_depth","1"); // Otherwise FFmpeg hands out an older picture.
            label = "AMD AMF";
        } else if (name == "h264_qsv") {
            set("async_depth","1"); set("preset","veryfast"); set("look_ahead","0");
            ctx->pix_fmt = AV_PIX_FMT_NV12;
            label = "Quick Sync";
        } else {
            set("realtime","1"); set("allow_sw","0"); set("prio_speed","1");
            if (!deep) ctx->pix_fmt = AV_PIX_FMT_NV12;
            label = deep ? "VideoToolbox HDR" : "VideoToolbox";
        }
        if (name.endsWith("_vaapi") && !av::useVaapi(ctx)) {av_dict_free(&opts);return fail("VAAPI has no use for these pictures");}
        const int result = avcodec_open2(ctx, codec, &opts);
        const bool missing444 = av_dict_get(opts,"rgb_mode",nullptr,0) != nullptr;
        av_dict_free(&opts);
        if (result < 0) return fail(avError(result));
        if (missing444) return fail("this FFmpeg cannot make 4:4:4 with it");
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61,10,100)
        // AMD's first cards with AV1 make 1082 lines of 1080. Only a note beside
        // the stream says how many count, and the viewer does not get that.
        for (int i=0; i<ctx->nb_coded_side_data; ++i) if (ctx->coded_side_data[i].type == AV_PKT_DATA_FRAME_CROPPING) {
            uneven = true;
            return fail("this graphics card makes pictures of another size");
        }
#endif
        if (direct) label += " · D3D11";
        const bool uploads = ctx->pix_fmt == AV_PIX_FMT_VAAPI;
        if (ctx->pix_fmt == AV_PIX_FMT_NV12 || uploads || whole) {
            // Without full chroma input, swscale takes the color of every
            // other pixel only, even for 4:4:4.
            convert = av::converter({ctx->width,ctx->height},AV_PIX_FMT_BGRA,uploads ? AV_PIX_FMT_NV12 : ctx->pix_fmt,
                whole ? SWS_POINT|SWS_FULL_CHR_H_INP : SWS_FAST_BILINEAR);
            if (!convert) return fail("swscale cannot convert the pictures for it");
        }
        qCInfo(lcVideo).noquote()<<QString("Encoding %1x%2 in %3 mode with %4 (%5): %6, %7, %8 Mbit/s at %9 fps.").arg(size.width())
            .arg(size.height()).arg(modeName(cfg.mode),label,QString::fromLatin1(name),codecName(made),
                                    QString(name=="libx265"?"software":"hardware")).arg(targetKbps/1000).arg(cfg.fps);
        return true;
    }
    bool compress(Capture &source, Packet &out) {
        auto f = frame();
        f->format = ctx->pix_fmt; f->width = ctx->width; f->height = ctx->height;
        f->pts = pts++;
        QImage img;
#ifdef _WIN32
        if (deep) {
            if (direct ? av_hwframe_get_buffer(ctx->hw_frames_ctx,f.get(),0) < 0 ||
                         !widen(source,reinterpret_cast<ID3D11Texture2D *>(f->data[0])) : !readWide(source,*f)) {
                problem="the HDR picture could not be prepared on the graphics card";return false;
            }
            f->color_range = AVCOL_RANGE_MPEG; f->colorspace = ctx->colorspace;
            f->color_primaries = ctx->color_primaries; f->color_trc = ctx->color_trc;
        } else if (direct) {
            if (!source.texture() || av_hwframe_get_buffer(ctx->hw_frames_ctx,f.get(),0) < 0) {
                problem=source.texture() ? "no frame of the graphics card was free" : "the capture has no Direct3D 11 texture now";return false;
            }
            auto *pool = reinterpret_cast<AVHWFramesContext *>(ctx->hw_frames_ctx->data);
            auto *gpu = static_cast<AVD3D11VADeviceContext *>(pool->device_ctx->hwctx);
            gpu->device_context->CopyResource(reinterpret_cast<ID3D11Texture2D *>(f->data[0]),
                                              static_cast<ID3D11Texture2D *>(source.texture()));
        } else
#elif defined(__APPLE__)
        if (deep) {
            if (av_frame_get_buffer(f.get(),32) < 0 || !deepToP010(source.deepTexture(),size,f->data,f->linesize)) {
                problem="the HDR picture has another size or format";return false;
            }
            f->color_range = AVCOL_RANGE_MPEG; f->colorspace = ctx->colorspace;
            f->color_primaries = ctx->color_primaries; f->color_trc = ctx->color_trc;
        } else
#endif
        {
            img = source.pixels();
            check(img.size() == size, "The display size changed. Share it again.", img, size);
            if (convert) {
                if (ctx->hw_frames_ctx) f->format = AV_PIX_FMT_NV12;
                if (av_frame_get_buffer(f.get(),32) < 0) {problem="out of memory";return false;}
                if (!av::recolor(convert,*f,*av::around(img))) {problem="swscale failed";return false;}
            } else {
                const auto shown = f->pts;
                f = av::around(img,ctx->pix_fmt);
                f->pts = shown;
            }
        }
        if (ctx->pix_fmt == AV_PIX_FMT_VAAPI && !(f = av::upload(ctx,f))) {problem="the graphics card took no picture";return false;}
        if (const int sent=avcodec_send_frame(ctx,f.get()); sent < 0) {problem="it refused a picture: "+avError(sent);return false;}
        int result = avcodec_receive_packet(ctx,pkt);
        // Some hardware drivers need one or two frames to start. Prime them
        // with the initial image, including on a completely static desktop.
        for (int i=0; result == AVERROR(EAGAIN) && i<3; ++i) {
            f->pts = pts++;
            if (const int sent=avcodec_send_frame(ctx,f.get()); sent < 0) {problem="it refused a picture: "+avError(sent);return false;}
            result = avcodec_receive_packet(ctx,pkt);
        }
        if (result < 0) {problem="no video came out: "+avError(result);return false;}
        out.codec = made;
        out.data = QByteArray(reinterpret_cast<char *>(pkt->data),pkt->size);
        av_packet_unref(pkt);
        return true;
    }
    // H.264 4:4:4 keeps working where it does. Otherwise H.265 4:4:4 is tried
    // once the viewer can show it, also after a start with Weave.
    void chooseStudio() {
        if (cfg.mode != Mode::Studio || (size.width()|size.height()) & 1) return;
        const bool now = fullWanted || hevcTesting == int(Testing::Forced);
        if (now == full) return;
        full = now;
        const auto names = hevc444Encoders();
        if (!full) {
            options.removeIf([&](const QByteArray &name){ return names.contains(name); });
            if (made == Codec::HEVC444) reset();
        } else if (!ctx) {
            if (options.isEmpty()) pts = 0;
            options << names;
        }
    }
#endif
#ifndef FLUX_LITE
    bool soften(Capture &source, Packet &out) {
        auto data = soft->encode(source,targetKbps);
        if (!soft->problem.isEmpty()) {problem = soft->problem;return false;}
        ++pts;
        out.codec = made;out.data = std::move(data);
        return true;
    }
#endif
    Packet encode(Capture &source) {
        auto start = micros();
        Packet out;
#ifdef FLUX_PHONE_VIDEO
        if (encodeOnPhone(source,out)) {
            out.encodeUs = quint32(micros()-start);
            return out;
        }
#endif
#ifndef FLUX_LITE
#ifdef _WIN32
        chooseDepth(source);
        if (label.isEmpty() && cfg.mode == Mode::Studio && source.texture() && !options.isEmpty() && source.vendor() == 0x10de)
            options.prepend("@h264_nvenc");
#elif defined(__APPLE__)
        chooseDepth(source);
        if (skip) return out;
#endif
        chooseStudio();
        chooseMotion(source);
        const bool trying = !working() && !options.isEmpty();
        while (working() || !options.isEmpty()) {
            if (!working() && !open(options.takeFirst(),source)) {
                spent << used;
                if (used.contains("av1_")) {std::lock_guard lock(cardGuard);unableCards() << (uneven ? used+sized() : used);}
                reset(); continue;
            }
            if (soft ? soften(source,out) : compress(source,out)) break;
            // Another one starts with a whole picture, and Weave does as well.
            const bool more = cfg.mode == Mode::Motion && !deep && !options.isEmpty();
            qCWarning(lcVideo).noquote()<<QString("The %1 encoder failed after %2 pictures of %3x%4: %5.%6").arg(label).arg(pts).arg(size.width())
                .arg(size.height()).arg(problem,pts > 4 && !more ? QString(" Sending Weave RGB from now on.") : QString());
            spent << used;
            reset();
            if (pts > 4 && !more) options.clear();
        }
        // This graphics card cannot do it after all. Ordinary color can.
        if (deep && !working()) {
            qCInfo(lcVideo).noquote()<<QString("No HDR encoder works for %1x%2. Sending ordinary color.").arg(size.width()).arg(size.height());
            deepFailed = true; return encode(source);
        }
        if (trying && !working()) qCInfo(lcVideo).noquote()<<QString("No video encoder opened for %1x%2 in %3 mode. Sending Weave RGB.")
            .arg(size.width()).arg(size.height()).arg(modeName(cfg.mode));
        // The viewer's Weave picture is old now. Should this encoder fail
        // later, Weave starts again with a whole one.
        if (working()) weaveEncoder.reset();
        const bool video = working();
#else
        constexpr bool video = false;
#endif
        if (!video && cfg.mode!=Mode::Exact) {
            label = "Weave RGB";
            const bool first = !weaveEncoder;
            if (first) weaveEncoder = std::make_unique<weave::Encoder>();
            auto img = first ? source.pixels() : source.sparsePixels();
            check(img.size()==size,"The display size changed. Share it again.",img,size);
            out.data = weaveEncoder->encode({img.constBits(),img.width(),img.height(),int(img.bytesPerLine())},
                                            source.damage(),source.nativeDamage());
            out.codec = Codec::Weave;
            if (cfg.mode==Mode::Weave && (first?cfg.compactStart:cfg.compactUpdates))
                packWeave(out,first);
        } else if (!video) {
            label = "Lossless RGB";
            auto img = last.isNull() ? source.pixels() : source.sparsePixels();
            check(img.size()==size && img.depth()==32, "The display format changed. Share it again.", img, size);
            out.data = difference(img,last,source.nativeDamage() ? source.damage() : std::span<const weave::Box>{});
        }
        out.encodeUs = quint32(micros()-start);
        return out;
    }
};
Encoder::Encoder(QSize size,const Config &cfg) : p(std::make_unique<Impl>(size,cfg)) {}
Encoder::~Encoder() = default;
void Encoder::setTargetKbps(int kbps) {
    if (p->targetKbps==kbps) return;
    p->targetKbps=kbps;
#ifndef FLUX_LITE
    // NVENC supports in-place bitrate updates. Other backends retain
    // their original configuration and the sender adjusts capture pacing.
    if (p->ctx && p->label.startsWith("NVENC")) {
        p->ctx->bit_rate=kbps*1000LL;
        p->ctx->rc_max_rate=p->ctx->bit_rate;
        p->ctx->rc_buffer_size=int(p->ctx->bit_rate*2/(p->cfg.compactStart?qMin(p->cfg.fps,60):p->cfg.fps));
    }
#endif
}
void Encoder::allowDeep(bool on) { p->deepWanted=on; }
void Encoder::allowHevc444(bool on) { p->fullWanted=on; }
void Encoder::allowVideo(Shows what) {
    if (p->shows==what) return;
    p->shows=what;p->choosing=true;
}
#ifdef FLUX_LITE
void Encoder::testWithoutCards(bool) {}
bool Encoder::supportsVp9() {return false;}
bool Encoder::supportsAv1() {return false;}
bool Encoder::coarse() const {return false;}
Packet Encoder::refine() {return {};}
qint64 Encoder::spacingUs() const {return 0;}
#else
void Encoder::testWithoutCards(bool on) {cardless=on;}
bool Encoder::supportsVp9() {return SoftVideo::possible();}
bool Encoder::supportsAv1() {
    static const bool known=[]{
        for (const auto *name:{"av1_nvenc","av1_amf","av1_qsv","av1_vaapi"}) if (avcodec_find_encoder_by_name(name)) return true;
        return false;
    }();
    return known;
}
bool Encoder::coarse() const {return p->soft && p->soft->coarse();}
Packet Encoder::refine() {
    Packet out;
    const auto start=micros();
    if (!coarse()) return out;
    auto data=p->soft->refine(p->targetKbps);
    // Whatever is wrong comes up again with the next picture.
    if (!p->soft->problem.isEmpty()) return out;
    ++p->pts;
    out.codec=p->made;out.data=std::move(data);out.encodeUs=quint32(micros()-start);
    return out;
}
qint64 Encoder::spacingUs() const {return p->soft?p->soft->spacingUs():0;}
#endif
bool Encoder::supportsHevc444() {
#ifdef FLUX_LITE
    return false;
#else
    const auto any=[](const QList<QByteArray> &names){
        return std::any_of(names.begin(),names.end(),[](const QByteArray &n){return avcodec_find_encoder_by_name(n.constData())!=nullptr;});
    };
    static const bool hardware=any(hevc444Hardware()),software=any({"libx265"});
    return hevcTesting ? software : hardware;
#endif
}
void Encoder::testHevc444(Testing how) {
#ifndef FLUX_LITE
    hevcTesting=int(how);
#else
    Q_UNUSED(how);
#endif
}
QString Encoder::name() const { return p->label; }
bool Encoder::makesVideo() {
#ifdef FLUX_PHONE_VIDEO
    return PhoneEncoder::available();
#elif defined(FLUX_LITE)
    return false;
#else
    return true;
#endif
}
Packet Encoder::encode(Capture &c) { return p->encode(c); }

struct Decoder::Impl : Engine {
    QSize size;
    bool gpu;
    int beyond = 0;         // Codecs that the graphics card failed at, by their number.
    std::shared_ptr<Surface> rgb;
    std::unique_ptr<weave::Decoder> weaveDecoder;
    std::unique_ptr<weave::ViewerScreen> screen;
    std::shared_ptr<weave::Crew> crew;
    std::shared_ptr<Surface> surface;
#ifdef FLUX_PHONE_VIDEO
    std::unique_ptr<PhoneVideo> phone;
    Picture waiting;        // What its latest packet said.
#endif
    explicit Impl(QSize s,bool g) : size(s),gpu(g) { check(supported(size),"Invalid stream dimensions."); }
#ifndef FLUX_LITE
#ifdef _WIN32
    static constexpr auto hwType = AV_HWDEVICE_TYPE_D3D11VA;
    static constexpr auto hwFmt = AV_PIX_FMT_D3D11;
#elif defined(__APPLE__)
    static constexpr auto hwType = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
    static constexpr auto hwFmt = AV_PIX_FMT_VIDEOTOOLBOX;
#else
    static constexpr auto hwType = AV_HWDEVICE_TYPE_VAAPI;
    static constexpr auto hwFmt = AV_PIX_FMT_VAAPI;
#endif
    static AVPixelFormat pick(AVCodecContext *, const AVPixelFormat *formats) {
        for (auto f=formats; *f!=AV_PIX_FMT_NONE; ++f) if (*f == hwFmt) return *f;
        for (auto f=formats; *f!=AV_PIX_FMT_NONE; ++f)
            if (*f==AV_PIX_FMT_YUV420P || *f==AV_PIX_FMT_YUV444P || *f==AV_PIX_FMT_YUV420P10) return *f;
        return AV_PIX_FMT_NONE;
    }
    // Studio in H.265 is 8-bit 4:4:4 and nothing else. Other parameter sets
    // fail before they make a picture.
    static AVPixelFormat onlyFull(AVCodecContext *, const AVPixelFormat *formats) {
        for (auto f=formats; *f!=AV_PIX_FMT_NONE; ++f) if (*f==AV_PIX_FMT_YUV444P) return *f;
        return AV_PIX_FMT_NONE;
    }
    Codec opened = Codec::RGB;
    void init(Codec kind) {
        check(kind==Codec::AVC420 || kind==Codec::AVC444 || kind==Codec::Deep || kind==Codec::HEVC444 || kind==Codec::VP9 || kind==Codec::AV1, "Unknown kind of video.");
        opened = kind;
        const bool hevc = kind==Codec::Deep || kind==Codec::HEVC444;
        // Graphics cards rarely decode 4:4:4, so it stays on the processor.
        const bool card = gpu && !(beyond>>int(kind)&1) && kind != Codec::AVC444 && kind != Codec::HEVC444;
        AVBufferRef *device = nullptr;
        const auto release = qScopeGuard([&]{av_buffer_unref(&device);});
        const int hw = !card ? 0 : cardlessViewer ? AVERROR(ENODEV) : av_hwdevice_ctx_create(&device,hwType,nullptr,nullptr,0);
        const AVCodec *codec = nullptr;
        // FFmpeg's own AV1 only works with a graphics card. dav1d is the one for the processor.
        if (kind==Codec::AV1) codec = avcodec_find_decoder_by_name(device ? "av1" : "libdav1d");
        if (!codec) codec = avcodec_find_decoder(kind==Codec::AV1 ? AV_CODEC_ID_AV1 : kind==Codec::VP9 ? AV_CODEC_ID_VP9 : hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
        check(codec && (ctx=avcodec_alloc_context3(codec)), hevc ? "No H.265 decoder." : kind==Codec::VP9 || kind==Codec::AV1 ? "No decoder for this video." : "No H.264 decoder.");
        ctx->max_pixels = maxPixels + 512*1024;
        ctx->thread_count = 4;
        ctx->thread_type = FF_THREAD_SLICE;
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        if (kind == Codec::HEVC444) ctx->get_format = onlyFull;
        else if (device) {ctx->hw_device_ctx = std::exchange(device,nullptr);ctx->get_format = pick;}
        const auto type = QString::fromLatin1(av_hwdevice_get_type_name(hwType));
        const int started = avcodec_open2(ctx,codec,nullptr);
        if (started < 0) qCWarning(lcVideo).noquote()<<QString("Could not open the %1 decoder for %2 at %3x%4: %5.").arg(QString::fromLatin1(codec->name),
            codecName(kind)).arg(size.width()).arg(size.height()).arg(avError(started));
        check(started >= 0, "Decoder could not start.");
        qCInfo(lcVideo).noquote()<<QString("Decoding %1 at %2x%3 %4.").arg(codecName(kind)).arg(size.width()).arg(size.height())
            .arg(ctx->hw_device_ctx ? "with "+type : hw < 0 ? QString("on the processor, as %1 is unavailable: %2").arg(type,avError(hw)) :
                 QString("on the processor"));
    }
#endif
    void prepare() {
        if (!screen) screen = std::make_unique<weave::ViewerScreen>(size.width(),size.height());
        if (!crew) crew = weave::Crew::shared();
        if (surface) return;
        surface = std::make_shared<Surface>();
        surface->image = QImage(size,QImage::Format_RGB32);
        check(!surface->image.isNull(),"Cannot allocate the viewer picture.");
        surface->image.fill(Qt::black);
    }
    Picture decode(const Packet &packet) {
        Picture pic;
        const auto start = micros();
        pic.sequence = packet.sequence; pic.encodeUs = packet.encodeUs;
        pic.bytes = packet.data.size(); pic.codec = packet.codec;
        pic.whole = packet.whole; pic.inputs = packet.inputs;
        if (packet.codec == Codec::Weave2) {
            if (ctx) reset();
            prepare();
            // Decode first and hold the painter up only for the final copy.
            struct Tile { weave::Box box; const weave::Pixel *pixels; int stride; };
            std::vector<Tile> tiles;
            const auto bytes = packet.data.view();
            screen->decode({reinterpret_cast<const uint8_t *>(bytes.data()),size_t(bytes.size())},&tiles,
                [](void *to,weave::Box b,const weave::Pixel *pixels,int stride){
                    static_cast<std::vector<Tile> *>(to)->push_back({b,pixels,stride});
                });
            {
                std::lock_guard lock(surface->guard);
                auto *base = surface->image.bits();
                const auto line = surface->image.bytesPerLine();
                pic.little=tiles.size()<=48;
                crew->split(tiles.size(),256,[&](size_t from,size_t until){
                    for (auto i=from; i<until; ++i) for (int y=0; y<tiles[i].box.height; ++y)
                        memcpy(base+(tiles[i].box.y+y)*line+4*tiles[i].box.x,
                               tiles[i].pixels+ptrdiff_t(y)*tiles[i].stride,size_t(tiles[i].box.width)*4);
                });
                Patches news;
                QRect all;
                for (const auto &t : tiles) {
                    const QRect one(t.box.x,t.box.y,t.box.width,t.box.height);
                    if (pic.little) news.add(one);
                    else all|=one;
                }
                news.add(all);
                surface->drew(news);
            }
            pic.surface = surface;
            pic.decoder = "Weave 2";
        } else if (packet.codec == Codec::Weave) {
            QByteArray unpacked;
            auto payload=packet.data.view();
            if (packet.packed) {
                check(packet.sequence==1 || weaveDecoder,"Compressed update before initial frame.");
                unpacked=unpackWeave(packet,size);
                payload=unpacked;
            }
            if (ctx) reset();
            if (!weaveDecoder) {
                // This host is older. Give back what was set up for a newer one.
                screen.reset();
                weaveDecoder = std::make_unique<weave::Decoder>();
                if (!surface) surface = std::make_shared<Surface>();
                std::lock_guard lock(surface->guard); // The window may be painting it.
                surface->image = QImage(size,QImage::Format_RGB32);
            }
            std::lock_guard lock(surface->guard);
            QRect news;
            struct Update { weave::Target target; QRect *changed; };
            Update dest{{surface->image.bits(),size.width(),size.height(),int(surface->image.bytesPerLine())},&news};
            weaveDecoder->decode({reinterpret_cast<const uint8_t *>(payload.data()),size_t(payload.size())},
                size.width(),size.height(),&dest,[](void *p,weave::Box b,const weave::Pixel *pixels){
                    auto &d = *static_cast<Update *>(p);
                    weave::blit(&d.target,b,pixels);
                    *d.changed |= QRect(b.x,b.y,b.width,b.height);
                });
            surface->drew(news);
            pic.surface = surface;
            pic.decoder = "Weave";
        } else if (packet.codec == Codec::RGB) {
            if (ctx) reset();
            if (!rgb) rgb=std::make_shared<Surface>();
            patch(*rgb,size,packet.data.view());
            pic.surface = rgb;
            pic.decoder = "LZ4";
        } else {
#ifdef FLUX_PHONE_VIDEO
            check(packet.codec==Codec::AVC420,"This device shows only ordinary video. Choose Motion or Weave for the picture on the other computer.");
            if (!phone) phone=std::make_unique<PhoneVideo>(size);
            pic.video=phone->decode(packet.data.view());
            pic.decoder=phone->name();
            waiting=pic;waiting.video={};waiting.bytes=0;
#elif defined(FLUX_LITE)
            throw std::runtime_error("This viewer requires a lossless stream.");
#else
            check(!(failing>>int(packet.codec)&1), "Failed to decode video.");
            if (ctx && opened != packet.codec) reset(); // The host turned HDR on or off, or changed encoders.
            const bool first = !ctx;
            if (first) init(packet.codec);
            auto f = frame();
            int error = 0;
            auto submit = [&](){
                av_packet_unref(pkt);
                if ((error = av_new_packet(pkt,int(packet.data.size()))) < 0) return false;
                memcpy(pkt->data,packet.data.constData(),packet.data.size());
                return (error = avcodec_send_packet(ctx,pkt))>=0 && (error = avcodec_receive_frame(ctx,f.get()))>=0;
            };
            const auto failed = [&](const char *next){
                qCWarning(lcVideo).noquote()<<QString("Could not decode %1 picture %2 of %3x%4 (%5): %6.%7").arg(codecName(packet.codec))
                    .arg(packet.sequence).arg(size.width()).arg(size.height()).arg(Log::size(packet.data.size()),avError(error),QString::fromLatin1(next));
            };
            if (!submit()) {
                failed(first && ctx->hw_device_ctx ? " Trying again on the processor." : "");
                check(first && ctx->hw_device_ctx, "Failed to decode video.");
                reset(); beyond |= 1<<int(packet.codec); init(packet.codec); av_frame_unref(f.get());
                const bool decoded = submit();
                if (!decoded) failed("");
                check(decoded, packet.codec==Codec::VP9 || packet.codec==Codec::AV1 ? "Failed to decode video." : "Failed to decode H.264.");
            }
            check(QSize(f->width,f->height)==size, "Video dimensions do not match.");
            if (f->format == hwFmt) {
                auto cpu = frame();
                check(av_hwframe_transfer_data(cpu.get(),f.get(),0)>=0, "GPU frame transfer failed.");
                av_frame_copy_props(cpu.get(),f.get());
                f = cpu;
                pic.decoder = QString::fromLatin1(av_hwdevice_get_type_name(hwType));
            } else pic.decoder = "CPU";
            check(packet.codec == Codec::Deep ? (f->format == AV_PIX_FMT_P010 || f->format == AV_PIX_FMT_YUV420P10) :
                  packet.codec == Codec::AVC444 || packet.codec == Codec::HEVC444 ? f->format == AV_PIX_FMT_YUV444P :
                  (f->format==AV_PIX_FMT_YUV420P || f->format==AV_PIX_FMT_NV12), "Unexpected video color format.");
            pic.yuv = f;
#endif
        }
        pic.at = micros();
        pic.decodeUs = quint32(pic.at-start);
        return pic;
    }
};
bool Decoder::supportsAvc() {
#ifdef FLUX_PHONE_VIDEO
    return PhoneVideo::available();
#elif defined(FLUX_LITE)
    return false;
#else
    return avcodec_find_decoder(AV_CODEC_ID_H264)!=nullptr;
#endif
}
bool Decoder::supportsAvc444() {
#ifdef FLUX_LITE
    return false;
#else
    return supportsAvc();
#endif
}
bool Decoder::supportsDeep() {
#ifdef FLUX_LITE
    return false;
#else
    return avcodec_find_decoder(AV_CODEC_ID_HEVC)!=nullptr;
#endif
}
bool Decoder::supportsHevc444() {
#ifdef FLUX_LITE
    return false;
#else
    // Wrappers of graphics drivers may lack 4:4:4.
    static const bool own=[]{
        const auto *codec=avcodec_find_decoder(AV_CODEC_ID_HEVC);
        return codec && !codec->wrapper_name && !(codec->capabilities&AV_CODEC_CAP_HARDWARE);
    }();
    return own;
#endif
}
#ifdef FLUX_LITE
void Decoder::testWithoutCards(bool) {}
void Decoder::testFailing(int) {}
#else
void Decoder::testWithoutCards(bool on) {cardlessViewer=on;}
void Decoder::testFailing(int codecs) {failing=codecs;}
#endif
bool Decoder::supportsVp9() {
#ifdef FLUX_LITE
    return false;
#else
    static const bool known=avcodec_find_decoder(AV_CODEC_ID_VP9)!=nullptr;
    return known && weave::Crew::processors()>=4;
#endif
}
bool Decoder::supportsAv1() {
#ifdef FLUX_LITE
    return false;
#else
    // A graphics card may do it, but only a picture shows that. So there has
    // to be a decoder for the processor, and enough of that.
    static const bool known=avcodec_find_decoder_by_name("libdav1d")!=nullptr;
    return known && weave::Crew::processors()>=6;
#endif
}
Decoder::Decoder(QSize s,bool g) : p(std::make_unique<Impl>(s,g)) {}
Decoder::~Decoder() = default;
Picture Decoder::decode(const Packet &packet) { return p->decode(packet); }
void Decoder::prepare() { p->prepare(); }
#ifdef FLUX_PHONE_VIDEO
bool Decoder::behind() const {return p->phone && p->phone->behind();}
Picture Decoder::late(int waitMs) {
    auto pic=p->waiting;
    if (p->phone) pic.video=p->phone->late(waitMs);
    return pic;
}
#endif
#ifndef FLUX_LITE
namespace {
// An HDR frame in ordinary color. The viewer's shader does the same.
QImage fromDeep(const AVFrame &f) {
    struct Tables {
        std::array<float,4096> light;   // From PQ. 1 is ordinary white.
        std::array<uchar,4097> shown;   // To sRGB.
        Tables() {
            for (size_t i=0;i<light.size();++i) {
                const double e=std::pow(double(i)/(light.size()-1),1/78.84375);
                light[i]=float(std::pow(std::max(e-0.8359375,0.)/(18.8515625-18.6875*e),1/0.1593017578125)*10000/203);
            }
            for (size_t i=0;i<shown.size();++i) {
                const double c=double(i)/(shown.size()-1);
                shown[i]=uchar(std::lround(255*(c<=0.0031308?12.92*c:1.055*std::pow(c,1/2.4)-0.055)));
            }
        }
    };
    static const Tables table;
    const bool packed=f.format==AV_PIX_FMT_P010;
    const int shift=packed?6:0;
    QImage result(f.width,f.height,QImage::Format_RGB32);
    if (result.isNull()) return {};
    auto *pixels=result.bits();
    const auto line=result.bytesPerLine();
    // A recording needs this for every picture, which is too much for one core.
    weave::Crew::shared()->split(size_t(f.height),64,[&](size_t from,size_t until){
    for (int y=int(from);y<int(until);++y) {
        const auto *luma=reinterpret_cast<const quint16 *>(f.data[0]+y*f.linesize[0]);
        const auto *u=reinterpret_cast<const quint16 *>(f.data[1]+(y/2)*f.linesize[1]);
        const auto *v=packed?u+1:reinterpret_cast<const quint16 *>(f.data[2]+(y/2)*f.linesize[2]);
        auto *out=reinterpret_cast<QRgb *>(pixels+y*line);
        for (int x=0;x<f.width;++x) {
            const int at=packed?x/2*2:x/2,next=x&1 && x+1<f.width?at+(packed?2:1):at;
            const float l=(float(luma[x]>>shift)-64)/876;
            const float cb=(float((u[at]>>shift)+(u[next]>>shift))/2-512)/896,cr=(float((v[at]>>shift)+(v[next]>>shift))/2-512)/896;
            const auto light=[&](float c){return table.light[size_t(std::clamp(c,0.f,1.f)*4095+0.5f)];};
            const float r=light(l+1.4746f*cr),g=light(l-0.164553f*cb-0.571353f*cr),b=light(l+1.8814f*cb);
            float c[3]{std::max(0.f,1.660491f*r-0.587641f*g-0.072850f*b),std::max(0.f,-0.124550f*r+1.132900f*g-0.008349f*b),
                       std::max(0.f,-0.018151f*r-0.100579f*g+1.118730f*b)};
            const float peak=std::max({c[0],c[1],c[2]});
            if (peak>1) {
                const float fade=1-1/(1+0.12f*(peak-1));
                for (float &part:c) part=part/peak*(1-fade)+fade;
            }
            const auto shown=[&](float part){return int(table.shown[size_t(std::min(part,1.f)*4096+0.5f)]);};
            out[x]=qRgb(shown(c[0]),shown(c[1]),shown(c[2]));
        }
    }
    });
    return result;
}
}
#endif
bool Picture::empty() const {
#ifndef FLUX_LITE
    if (yuv) return false;
#endif
#ifdef FLUX_PHONE_VIDEO
    if (video) return false;
#endif
    return !surface && rgb.isNull();
}
QImage Picture::image() const {
    if (surface) {
        std::lock_guard lock(surface->guard);
        return surface->image.copy();
    }
#ifdef FLUX_PHONE_VIDEO
    if (video) return video->image();
#endif
#ifdef FLUX_LITE
    return rgb;
#else
    if (!yuv) return rgb;
    const auto &f = *yuv;
    if (codec==Codec::Deep) return fromDeep(f);
    // Without full chroma, swscale gives two neighbouring pixels one color.
    auto *s = av::recolors({f.width,f.height},AVPixelFormat(f.format),AV_PIX_FMT_BGRA,
                           f.format==AV_PIX_FMT_YUV444P ? SWS_POINT|SWS_FULL_CHR_H_INT : SWS_FAST_BILINEAR);
    if (!s) return {};
    // NVENC converts the desktop by the older standard, and says so.
    auto coeff = sws_getCoefficients(f.colorspace==AVCOL_SPC_BT470BG || f.colorspace==AVCOL_SPC_SMPTE170M ? SWS_CS_ITU601 : SWS_CS_ITU709);
    sws_setColorspaceDetails(s,coeff,f.color_range==AVCOL_RANGE_JPEG,coeff,1,0,65536,65536);
    QImage ret(f.width,f.height,QImage::Format_RGB32);
    if (!ret.isNull() && !av::recolor(s,*av::around(ret,AV_PIX_FMT_BGRA,true),f)) ret.fill(Qt::black);
    sws_freeContext(s);
    return ret;
#endif
}
}
