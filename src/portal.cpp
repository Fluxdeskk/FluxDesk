#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include "portal.h"
#include "eihands.h"
#include "linuxhands.h"
#include "log.h"
#include "portaldesk.h"
#include "wayland.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QPainter>
#include <QRegularExpression>
#include <QScreen>
#include <QSocketNotifier>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <unistd.h>

namespace flux {
// The protocol offers a fixed canvas before the compositor has picked a
// display. Copy the pixels before returning their buffer to PipeWire.
QImage fitPortalFrame(const QImage &source,QSize output) {
    if (source.isNull() || !supported(output)) return {};
    if (source.size()==output && source.format()==QImage::Format_RGB32) return source.copy();
    QImage result(output,QImage::Format_RGB32);
    if (result.isNull()) return {};
    result.fill(Qt::black);
    QPainter painter(&result);
    painter.setRenderHint(QPainter::SmoothPixmapTransform,source.size()!=output);
    painter.drawImage(portalArea(source.size(),output),source);
    return result;
}
namespace {
constexpr int side=16384; // The largest picture that the desktop is asked for.
constexpr int shapeSide=256;
constexpr int shapeBytes(int side) {return int(sizeof(spa_meta_cursor)+sizeof(spa_meta_bitmap))+side*side*4;}
// The pictures of one stream of PipeWire. Its loop runs on the thread of the
// desk, woken by Qt. The newest picture stays in its buffer until someone
// wants it, so nothing is copied for viewers that do not look.
class PipeWireScreen final : public PortalPictures {
    const PortalDesk::Granted what;
    const Events tell;
    pw_loop *loop=nullptr;
    pw_context *context=nullptr;
    pw_core *core=nullptr;
    pw_stream *stream=nullptr;
    spa_hook listener{};
    pw_stream_events events{};
    spa_video_info_raw video{};
    std::unique_ptr<QSocketNotifier> awake;
    bool over=false;
    Pointer last;
    mutable std::mutex mutex; // For what follows. Never held while telling something.
    pw_buffer *held=nullptr;
    bool fresh=false;
    QSize now,on;
    QImage ready;
    QByteArray scratch;

    // Once, as more can follow in the same turn of the loop.
    void broken(const QString &why) {if (!std::exchange(over,true)) tell.ended(why);}
    static QString failed(const char *what,int error) {return QString("PipeWire could not %1: %2.").arg(what,Log::systemError(error));}
    // Whether this buffer has a picture that fits into it.
    bool whole(const spa_buffer *raw) {
        if (!raw || !raw->n_datas) return false;
        const auto &plane=raw->datas[0];
        const auto *chunk=plane.chunk;
        if (!chunk || !chunk->size || chunk->flags) return false; // Only the pointer moved.
        const int w=int(video.size.width),h=int(video.size.height),pitch=chunk->stride;
        const auto length=(qint64(h)-1)*pitch+qint64(w)*4;
        // KDE shares all monitors as one picture, which can be larger than what a
        // session carries. It is made smaller for the canvas.
        if (w>=64 && h>=64 && w<=side && h<=side && pitch>=w*4 && length<=chunk->size && qint64(chunk->offset)+length<=plane.maxsize) return true;
        broken(QString("The screen stream from PipeWire is unusable: a picture of %1x%2 with %3 bytes per row does not fit its buffer of %4 bytes.")
               .arg(w).arg(h).arg(pitch).arg(chunk->size));
        return false;
    }
    void look(const spa_buffer *raw) {
        if (what.cursor!=PortalOffer::Apart || !raw) return;
        const auto *meta=spa_buffer_find_meta(raw,SPA_META_Cursor);
        if (!meta || !meta->data || meta->size<sizeof(spa_meta_cursor)) return;
        const auto *cursor=static_cast<const spa_meta_cursor *>(meta->data);
        Pointer p;
        p.shown=cursor->id!=0;
        p.at={cursor->position.x,cursor->position.y};
        if (p.shown && cursor->bitmap_offset>=sizeof(spa_meta_cursor) && quint64(cursor->bitmap_offset)+sizeof(spa_meta_bitmap)<=meta->size) {
            const auto *bitmap=reinterpret_cast<const spa_meta_bitmap *>(static_cast<const char *>(meta->data)+cursor->bitmap_offset);
            const int w=int(bitmap->size.width),h=int(bitmap->size.height);
            static std::atomic<quint64> serial{0};
            const auto start=quint64(cursor->bitmap_offset)+bitmap->offset;
            const auto format=bitmap->format==SPA_VIDEO_FORMAT_RGBA?QImage::Format_RGBA8888_Premultiplied:
                              bitmap->format==SPA_VIDEO_FORMAT_BGRA?QImage::Format_ARGB32_Premultiplied:QImage::Format_Invalid;
            if (!w || !h || !bitmap->offset) {p.shape.key=++serial;p.shape.system=Qt::BlankCursor;}
            else if (w<=shapeSide*2 && h<=shapeSide*2 && bitmap->stride>=w*4 && format!=QImage::Format_Invalid &&
                     start+quint64(bitmap->stride)*quint64(h-1)+quint64(w)*4<=meta->size) {
                p.shape.key=++serial;
                p.shape.image=QImage(static_cast<const uchar *>(meta->data)+start,w,h,bitmap->stride,format).convertToFormat(QImage::Format_ARGB32);
                p.shape.hot={qBound(0,cursor->hotspot.x,w-1),qBound(0,cursor->hotspot.y,h-1)};
            }
        }
        if (!p.shape.key && p.shown==last.shown && p.at==last.at) return;
        last.shown=p.shown;last.at=p.at;
        tell.pointer(p);
    }
    void process() {
        pw_buffer *newest=nullptr;
        while (auto *next=pw_stream_dequeue_buffer(stream)) {
            look(next->buffer);
            if (over || !whole(next->buffer)) {pw_stream_queue_buffer(stream,next);continue;}
            if (newest) pw_stream_queue_buffer(stream,newest);
            newest=next;
        }
        if (!newest) return;
        pw_buffer *old=nullptr;
        {
            std::lock_guard lock(mutex);
            old=std::exchange(held,newest);
            fresh=true;now=QSize(int(video.size.width),int(video.size.height));
        }
        if (old) pw_stream_queue_buffer(stream,old);
        tell.arrived();
    }
    void formatted(const spa_pod *param) {
        // What came before has another shape.
        {
            std::lock_guard lock(mutex);
            fresh=false;
        }
        if (const int result=spa_format_video_raw_parse(param,&video);result<0) return broken("PipeWire offered a screen format that cannot be read: "+Log::systemError(-result));
        qCInfo(lcCapture).noquote()<<QString("PipeWire sends the screen as %1x%2 in SPA video format %3.")
            .arg(video.size.width).arg(video.size.height).arg(int(video.format));
        uint8_t storage[512];
        spa_pod_builder b=SPA_POD_BUILDER_INIT(storage,sizeof(storage));
        const spa_pod *params[2]{};
        uint32_t count=0;
        // One stays here, so there have to be enough for the next pictures.
        params[count++]=static_cast<const spa_pod *>(spa_pod_builder_add_object(&b,SPA_TYPE_OBJECT_ParamBuffers,SPA_PARAM_Buffers,
            SPA_PARAM_BUFFERS_buffers,SPA_POD_CHOICE_RANGE_Int(6,3,16),
            SPA_PARAM_BUFFERS_dataType,SPA_POD_CHOICE_FLAGS_Int((1<<SPA_DATA_MemFd)|(1<<SPA_DATA_MemPtr))));
        if (what.cursor==PortalOffer::Apart)
            params[count++]=static_cast<const spa_pod *>(spa_pod_builder_add_object(&b,SPA_TYPE_OBJECT_ParamMeta,SPA_PARAM_Meta,
                SPA_PARAM_META_type,SPA_POD_Id(SPA_META_Cursor),
                SPA_PARAM_META_size,SPA_POD_CHOICE_RANGE_Int(shapeBytes(64),shapeBytes(1),shapeBytes(shapeSide*2))));
        pw_stream_update_params(stream,params,count);
    }
    void close() {
        awake.reset();
        if (stream) pw_stream_destroy(std::exchange(stream,nullptr));
        if (core) pw_core_disconnect(std::exchange(core,nullptr));
        if (context) pw_context_destroy(std::exchange(context,nullptr));
        if (loop) {pw_loop_leave(loop);pw_loop_destroy(std::exchange(loop,nullptr));}
        pw_deinit();
    }
public:
    PipeWireScreen(const PortalDesk::Granted &granted,Events to):what(granted),tell(std::move(to)) {
        pw_init(nullptr,nullptr);
        const auto fail=[this](const QString &why){close();throw std::runtime_error(why.toStdString());};
        loop=pw_loop_new(nullptr);
        if (!loop) {const int error=errno;::close(what.remote);fail(failed("make a loop",error));}
        pw_loop_enter(loop);
        context=pw_context_new(loop,nullptr,0);
        if (context) core=pw_context_connect_fd(context,what.remote,nullptr,0);
        else ::close(what.remote);
        if (core) {
            auto *about=pw_properties_new(PW_KEY_MEDIA_TYPE,"Video",PW_KEY_MEDIA_CATEGORY,"Capture",PW_KEY_MEDIA_ROLE,"Screen",nullptr);
            if (what.serial) pw_properties_setf(about,PW_KEY_TARGET_OBJECT,"%llu",static_cast<unsigned long long>(what.serial));
            stream=pw_stream_new(core,"FluxDesk",about);
        }
        if (!stream) fail(failed(!context?"make a context":!core?"connect through the portal":"make a stream",errno));
        events.version=PW_VERSION_STREAM_EVENTS;
        events.state_changed=[](void *data,pw_stream_state,pw_stream_state state,const char *error){
            if (state==PW_STREAM_STATE_ERROR || state==PW_STREAM_STATE_UNCONNECTED)
                static_cast<PipeWireScreen *>(data)->broken(QString(state==PW_STREAM_STATE_ERROR?"PipeWire reported an error on the screen stream: ":
                    "PipeWire disconnected the screen stream: ")+(error?QString::fromUtf8(error):QString("no reason given")));
        };
        events.param_changed=[](void *data,uint32_t id,const spa_pod *param){
            if (id==SPA_PARAM_Format && param) static_cast<PipeWireScreen *>(data)->formatted(param);
        };
        events.remove_buffer=[](void *data,pw_buffer *buffer){
            auto &s=*static_cast<PipeWireScreen *>(data);
            std::lock_guard lock(s.mutex);
            if (s.held==buffer) {s.held=nullptr;s.fresh=false;}
        };
        events.process=[](void *data){static_cast<PipeWireScreen *>(data)->process();};
        pw_stream_add_listener(stream,&listener,&events,this);
        // A virtual monitor has no size of its own. The compositor creates it
        // from what the first consumer prefers. Real screens keep their size.
        const auto wanted=what.wanted.isEmpty()?QSize(1920,1080):what.wanted;
        const auto preferred=SPA_RECTANGLE(uint32_t(wanted.width()),uint32_t(wanted.height()));
        const auto smallest=SPA_RECTANGLE(1,1),largest=SPA_RECTANGLE(uint32_t(side),uint32_t(side));
        uint8_t storage[1024];
        spa_pod_builder b=SPA_POD_BUILDER_INIT(storage,sizeof(storage));
        const auto *format=static_cast<const spa_pod *>(spa_pod_builder_add_object(&b,
            SPA_TYPE_OBJECT_Format,SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType,SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype,SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format,SPA_POD_CHOICE_ENUM_Id(5,SPA_VIDEO_FORMAT_BGRx,
                SPA_VIDEO_FORMAT_BGRx,SPA_VIDEO_FORMAT_BGRA,SPA_VIDEO_FORMAT_RGBx,SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size,SPA_POD_CHOICE_RANGE_Rectangle(&preferred,&smallest,&largest)));
        const auto flags=pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_DONT_RECONNECT);
        if (const int result=pw_stream_connect(stream,PW_DIRECTION_INPUT,what.serial?PW_ID_ANY:what.node,flags,&format,1);result<0)
            fail(failed("connect to the shared screen",-result));
        awake=std::make_unique<QSocketNotifier>(pw_loop_get_fd(loop),QSocketNotifier::Read);
        QObject::connect(awake.get(),&QSocketNotifier::activated,awake.get(),[this]{
            if (const int result=pw_loop_iterate(loop,0);result<0 && result!=-EINTR) broken("The PipeWire loop failed: "+Log::systemError(-result));
        });
    }
    ~PipeWireScreen() override {over=true;close();}
    QSize size() const override {std::lock_guard lock(mutex);return now;}
    QImage take(QSize canvas) override {
        std::lock_guard lock(mutex);
        if (!held || (!fresh && on==canvas)) return ready;
        const auto &plane=held->buffer->datas[0];
        const auto *chunk=plane.chunk;
        const auto length=(qint64(now.height())-1)*chunk->stride+qint64(now.width())*4;
        const uchar *data=nullptr;
        if (plane.data && (plane.flags & SPA_DATA_FLAG_READABLE)) data=static_cast<const uchar *>(plane.data)+chunk->offset;
        else if (plane.type==SPA_DATA_MemFd && plane.fd>=0) {
            // Some compositors provide a mappable fd with a non-readable
            // automatic mapping. Never dereference that pointer.
            scratch.resize(length);
            if (pread(int(plane.fd),scratch.data(),size_t(length),off_t(plane.mapoffset)+chunk->offset)==length)
                data=reinterpret_cast<const uchar *>(scratch.constData());
        }
        fresh=false;on=canvas;
        if (!data) return ready;
        const bool rgb=video.format==SPA_VIDEO_FORMAT_RGBx || video.format==SPA_VIDEO_FORMAT_RGBA;
        ready=fitPortalFrame(QImage(data,now.width(),now.height(),chunk->stride,rgb?QImage::Format_RGBX8888:QImage::Format_RGB32),canvas);
        return ready;
    }
};
// Which locks are on, as the lights of the keyboards here show it. The desktop
// tells only the program that people type into.
struct Lights {
    std::mutex mutex;
    QStringList caps,number;
    qint64 looked=0,read=0;
    int on=0,known=0;
    static bool lit(const QStringList &files,bool &any) {
        for (const auto &path:files) {
            QFile file(path);
            if (!file.open(QIODevice::ReadOnly)) continue;
            any=true;
            if (file.read(8).trimmed()!="0") return true;
        }
        return false;
    }
    void now(PortalBoard &board) {
        std::lock_guard lock(mutex);
        const auto at=micros();
        if (!looked || at-looked>10000000) {
            looked=at;caps.clear();number.clear();
            const QDir all("/sys/class/leds");
            for (const auto &name:all.entryList(QDir::AllEntries|QDir::NoDotAndDotDot)) {
                if (name.endsWith("::capslock")) caps<<all.filePath(name+"/brightness");
                else if (name.endsWith("::numlock")) number<<all.filePath(name+"/brightness");
            }
        }
        if (!read || at-read>60000) {
            read=at;on=known=0;
            for (const auto &[files,bit]:{std::pair{&caps,int(CapsLock)},{&number,int(NumLock)}}) {
                bool any=false;
                if (lit(*files,any)) on|=bit;
                if (any) known|=bit;
            }
        }
        board.locks=on;board.known=known;
    }
};
std::mutex keysLock;
QList<Keyboard::Keys> &layouts() {static auto &all=*new QList<Keyboard::Keys>;return all;}
void lookAtKeys() {
    static QByteArray last;
    const auto text=Wayland::keymap();
    std::lock_guard lock(keysLock);
    if (text.isEmpty() || text==last) return;
    last=text;layouts()=Keyboard::read(text);
    qCInfo(lcInput)<<"The desktop has"<<layouts().size()<<"keyboard layout(s).";
}
PortalBoard board() {
    static Lights lights;
    PortalBoard now;
    {
        std::lock_guard lock(keysLock);
        now.layouts=layouts();
    }
    lights.now(now);
    return now;
}
// The kernel's own keyboard and pointer, where the portal has nothing to offer
// and this person may open /dev/uinput.
std::mutex handsLock;
KernelHands &hands() {static auto &one=*new KernelHands;return one;}
std::mutex placeLock;
QRect wholeDesktop; // As Qt knows it, which only its main thread may ask.
void watchDesktop() {
    const auto note=[]{
        QRect all;
        for (const auto *s:QGuiApplication::screens()) all|=s->geometry();
        std::lock_guard lock(placeLock);
        wholeDesktop=all;
    };
    QMetaObject::invokeMethod(qApp,[note]{
        note();
        for (auto *s:QGuiApplication::screens()) QObject::connect(s,&QScreen::geometryChanged,qApp,note);
        QObject::connect(qGuiApp,&QGuiApplication::screenAdded,qApp,[note](QScreen *s){QObject::connect(s,&QScreen::geometryChanged,qApp,note);note();});
        QObject::connect(qGuiApp,&QGuiApplication::screenRemoved,qApp,note);
    },Qt::QueuedConnection);
}
void act(const Input &e,const PortalBoard &board,const QRectF &screen,const QPointF &at) {
    std::lock_guard lock(handsLock);
    auto &h=hands();
    if (e.action==Action::Release) return h.lift();
    if (!h.open()) return;
    const auto &keys=board.layouts.isEmpty()?Keyboard::american():board.layouts.first();
    h.act(e,keys,[&]{
        QRect all;
        {
            std::lock_guard inside(placeLock);
            all=wholeDesktop;
        }
        if (all.isEmpty()) all=screen.toAlignedRect();
        return QPointF((screen.x()+at.x()-all.x())/all.width(),(screen.y()+at.y()-all.y())/all.height());
    });
}
class PortalCapture final : public Capture {
    std::shared_ptr<PortalDesk> desk;
    const QSize canvas;
    quint64 seen=0;
    QImage image;
public:
    explicit PortalCapture(std::shared_ptr<PortalDesk> d,QSize size):desk(std::move(d)),canvas(size) {}
    bool acquire(int timeout) override {
        if (!desk->wait(seen,timeout)) return false;
        image=desk->picture(canvas);
        return !image.isNull();
    }
    QImage pixels() override {return image;}
    void release() override {image={};}
};
// Up to Plasma 6.8, KDE's portal turns the wheel by a pixel for each step. Only
// the version of KWin tells.
bool steps() {
    const QDBusReply<QString> about=QDBusConnection::sessionBus().call(QDBusMessage::createMethodCall("org.kde.KWin","/KWin","org.kde.KWin","supportInformation"),QDBus::Block,2000);
    static const QRegularExpression version("KWin version: (\\d+)\\.(\\d+)");
    const auto found=version.match(about.value());
    return found.hasMatch() && found.captured(1).toInt()*100+found.captured(2).toInt()>=609;
}
std::shared_ptr<PortalDesk> deskOf(const Display &d) {
    usePortal();
    PortalDesk::Wish wish;
    wish.id=d.id;wish.corner=d.bounds.topLeft();wish.canvas=d.pixels;wish.use=d.control;wish.added=d.virtualScreen;
    return PortalDesk::enter(wish);
}
}
void usePortal() {
    static const bool once=[]{
        auto &parts=PortalDesk::parts();
        parts.pictures=[](const PortalDesk::Granted &granted,PortalPictures::Events events)->std::unique_ptr<PortalPictures>{
            return std::make_unique<PipeWireScreen>(granted,std::move(events));
        };
        parts.board=&board;parts.look=&lookAtKeys;
        if (eiPossible()) parts.devices=&eiHands;
        parts.handsPossible=&KernelHands::possible;parts.hands=&act;
        if (qgetenv("XDG_CURRENT_DESKTOP").toUpper().contains("GNOME")) parts.counts=PortalAim::Counts::Pixels;
        if (!eiPossible() && qgetenv("XDG_CURRENT_DESKTOP").toUpper().contains("KDE") && !steps()) parts.pixels=10;
        parts.handsLift=[]{std::lock_guard lock(handsLock);hands().lift();};
        watchDesktop();
        return true;
    }();
    Q_UNUSED(once);
}
bool portalVirtualAvailable() {usePortal();return PortalDesk::offer(3000).sources&PortalOffer::Virtual;}
std::unique_ptr<Capture> portalCapture(const Display &d) {return std::make_unique<PortalCapture>(deskOf(d),d.pixels);}
std::shared_ptr<void> keepPortal(const Display &d) {return deskOf(d);}
}
