#include "linuxscreen.h"
#include "log.h"
#include <QDir>
#include <QFile>
#include <QHash>
#include <QRectF>
#include <QSet>
#include <QThread>
#include <QTransform>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <dlfcn.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/uinput.h>
#include <mutex>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

#ifndef DRM_IOCTL_MODE_GETFB2
#define DRM_IOCTL_MODE_GETFB2 DRM_IOWR(0xCE,struct drm_mode_fb_cmd2)
#endif
#ifndef DRM_CLIENT_CAP_CURSOR_PLANE_HOTSPOT
#define DRM_CLIENT_CAP_CURSOR_PLANE_HOTSPOT 6
#endif

namespace flux::Kernel {
namespace {
int control(int fd,unsigned long request,void *data) {
    int result;
    do result=::ioctl(fd,request,data); while (result<0 && (errno==EINTR || errno==EAGAIN));
    return result;
}
template<class T> quint64 at(std::vector<T> &list) {return quint64(reinterpret_cast<uintptr_t>(list.data()));}

// ---------------------------------------------------------------- the picture
// What one monitor shows: a part of a buffer that a plane of the card scans out.
struct Output {
    quint32 crtc=0,plane=0,cursor=0,buffer=0;
    QString name;
    QRect part;
    int turn=0; // Clockwise degrees from the buffer to the picture.
    QSize size() const {return turn%180?part.size().transposed():part.size();}
};
class Card {
public:
    const int fd;
    const QByteArray path;
    bool gone=false;
    bool simple=false; // Its pictures are always in rows, as in most virtual machines and servers.
    explicit Card(const QByteArray &file):fd(::open(file.constData(),O_RDWR|O_CLOEXEC|O_NONBLOCK)),path(file) {
        if (fd<0) return;
        // Whoever opens it while nobody draws would be the one who may. That is for the desktop.
        control(fd,DRM_IOCTL_DROP_MASTER,nullptr);
        for (const quint64 wish:{quint64(DRM_CLIENT_CAP_UNIVERSAL_PLANES),quint64(DRM_CLIENT_CAP_ATOMIC),quint64(DRM_CLIENT_CAP_CURSOR_PLANE_HOTSPOT)}) {
            drm_set_client_cap cap{wish,1};
            control(fd,DRM_IOCTL_SET_CLIENT_CAP,&cap);
        }
        char driver[32]{};
        drm_version about{};
        about.name=driver;about.name_len=sizeof(driver)-1;
        if (control(fd,DRM_IOCTL_VERSION,&about)<0) return;
        for (const char *known:{"vkms","simpledrm","ofdrm","efidrm","vesadrm","ast","mgag200","bochs-drm","cirrus","udl","hyperv_drm","gud","qxl"})
            simple=simple || !qstrcmp(driver,known);
    }
    ~Card() {if (fd>=0) ::close(fd);}
    Card(const Card &)=delete;
    Card &operator=(const Card &)=delete;
    // The monitors that show something now. `asleep` counts those that are connected and off.
    std::vector<Output> outputs(int *asleep=nullptr) {
        std::vector<Output> result;
        drm_mode_card_res res{};
        if (control(fd,DRM_IOCTL_MODE_GETRESOURCES,&res)<0) {gone=errno==ENODEV;return result;}
        std::vector<quint32> connectors(res.count_connectors+4),crtcs(res.count_crtcs+4),encoders(res.count_encoders+4);
        res.count_fbs=0;res.fb_id_ptr=0;
        res.connector_id_ptr=at(connectors);res.count_connectors=quint32(connectors.size());
        res.crtc_id_ptr=at(crtcs);res.count_crtcs=quint32(crtcs.size());
        res.encoder_id_ptr=at(encoders);res.count_encoders=quint32(encoders.size());
        if (control(fd,DRM_IOCTL_MODE_GETRESOURCES,&res)<0) return result;
        connectors.resize(std::min<size_t>(connectors.size(),res.count_connectors));
        const auto planes=allPlanes();
        for (const auto id:connectors) {
            // One mode is enough. Asking for all of them makes the card talk to every monitor again.
            drm_mode_modeinfo one{};
            drm_mode_get_connector c{};
            c.connector_id=id;c.count_modes=1;c.modes_ptr=quint64(reinterpret_cast<uintptr_t>(&one));
            if (control(fd,DRM_IOCTL_MODE_GETCONNECTOR,&c)<0 || c.connection!=1) continue;
            drm_mode_get_encoder e{};
            e.encoder_id=c.encoder_id;
            if (!c.encoder_id || control(fd,DRM_IOCTL_MODE_GETENCODER,&e)<0 || !e.crtc_id) {if (asleep) ++*asleep;continue;}
            drm_mode_crtc crtc{};
            crtc.crtc_id=e.crtc_id;
            if (control(fd,DRM_IOCTL_MODE_GETCRTC,&crtc)<0 || !crtc.mode_valid) {if (asleep) ++*asleep;continue;}
            Output out;
            out.crtc=e.crtc_id;out.name=connectorName(c.connector_type)+"-"+QString::number(c.connector_type_id);
            out.buffer=crtc.fb_id;out.part={int(crtc.x),int(crtc.y),crtc.mode.hdisplay,crtc.mode.vdisplay};
            for (const auto &p:planes) if (p.crtc==out.crtc) {
                if (p.type==1) {
                    out.plane=p.id;out.buffer=p.buffer;
                    if (p.part.isValid()) out.part=p.part;
                    out.turn=p.turn;
                } else if (p.type==2) out.cursor=p.id;
            }
            if (!out.buffer) {if (asleep) ++*asleep;continue;}
            // The pointer may have no plane while it is hidden.
            if (!out.cursor) for (const auto &p:planes) if (p.type==2 && (p.crtcs&bit(crtcs,out.crtc)) && !p.crtc) {out.cursor=p.id;break;}
            result.push_back(out);
        }
        return result;
    }
    quint32 shown(const Output &out) const {
        if (!out.plane) {
            drm_mode_crtc crtc{};crtc.crtc_id=out.crtc;
            return control(fd,DRM_IOCTL_MODE_GETCRTC,&crtc)<0 || !crtc.mode_valid?0:crtc.fb_id;
        }
        drm_mode_get_plane plane{};plane.plane_id=out.plane;
        return control(fd,DRM_IOCTL_MODE_GETPLANE,&plane)<0 || plane.crtc_id!=out.crtc?0:plane.fb_id;
    }
    // Where the picture of the pointer is on that monitor, if it is there and the card draws it.
    std::optional<QPoint> pointer(const Output &out) {
        if (!out.cursor) return {};
        const auto now=properties(out.cursor);
        if (now.value("CRTC_ID")!=out.crtc || !now.value("FB_ID")) return {};
        const QPoint hot(int(qint32(now.value("HOTSPOT_X"))),int(qint32(now.value("HOTSPOT_Y"))));
        return QPoint(int(qint32(now.value("CRTC_X"))),int(qint32(now.value("CRTC_Y"))))+hot;
    }
private:
    struct Plane {quint32 id=0,crtc=0,crtcs=0,buffer=0;int type=-1;QRect part;int turn=0;};
    QHash<quint32,QByteArray> names; // Of properties. They stay as they are.
    static quint32 bit(const std::vector<quint32> &crtcs,quint32 crtc) {
        const auto found=std::find(crtcs.begin(),crtcs.end(),crtc);
        return found==crtcs.end()?0:1u<<(found-crtcs.begin());
    }
    static QString connectorName(quint32 type) {
        static const char *const known[]{"Unknown","VGA","DVI-I","DVI-D","DVI-A","Composite","SVIDEO","LVDS","Component","DIN","DP","HDMI-A",
                                         "HDMI-B","TV","eDP","Virtual","DSI","DPI","Writeback","SPI","USB"};
        return type<std::size(known)?known[type]:"Unknown";
    }
    QHash<QByteArray,quint64> properties(quint32 object) {
        QHash<QByteArray,quint64> result;
        drm_mode_obj_get_properties ask{};
        ask.obj_id=object;ask.obj_type=DRM_MODE_OBJECT_PLANE;
        if (control(fd,DRM_IOCTL_MODE_OBJ_GETPROPERTIES,&ask)<0 || !ask.count_props) return result;
        std::vector<quint32> ids(ask.count_props);
        std::vector<quint64> values(ask.count_props);
        ask.props_ptr=at(ids);ask.prop_values_ptr=at(values);
        if (control(fd,DRM_IOCTL_MODE_OBJ_GETPROPERTIES,&ask)<0) return result;
        for (size_t i=0;i<std::min<size_t>(ids.size(),ask.count_props);++i) {
            auto &name=names[ids[i]];
            if (name.isEmpty()) {
                drm_mode_get_property about{};
                about.prop_id=ids[i];
                if (control(fd,DRM_IOCTL_MODE_GETPROPERTY,&about)<0) continue;
                name=QByteArray(about.name,qstrnlen(about.name,sizeof(about.name)));
            }
            result.insert(name,values[i]);
        }
        return result;
    }
    std::vector<Plane> allPlanes() {
        std::vector<Plane> result;
        drm_mode_get_plane_res res{};
        if (control(fd,DRM_IOCTL_MODE_GETPLANERESOURCES,&res)<0) return result;
        std::vector<quint32> ids(res.count_planes+4);
        res.plane_id_ptr=at(ids);res.count_planes=quint32(ids.size());
        if (control(fd,DRM_IOCTL_MODE_GETPLANERESOURCES,&res)<0) return result;
        ids.resize(std::min<size_t>(ids.size(),res.count_planes));
        for (const auto id:ids) {
            drm_mode_get_plane plane{};plane.plane_id=id;
            if (control(fd,DRM_IOCTL_MODE_GETPLANE,&plane)<0) continue;
            const auto now=properties(id);
            Plane p{id,plane.crtc_id,plane.possible_crtcs,plane.fb_id,int(now.value("type",quint64(-1)))};
            if (now.contains("SRC_W")) p.part={int(now["SRC_X"]>>16),int(now["SRC_Y"]>>16),int(now["SRC_W"]>>16),int(now["SRC_H"]>>16)};
            // The plane turns the buffer counterclockwise.
            const auto turned=now.value("rotation",DRM_MODE_ROTATE_0)&DRM_MODE_ROTATE_MASK;
            p.turn=turned==DRM_MODE_ROTATE_90?270:turned==DRM_MODE_ROTATE_180?180:turned==DRM_MODE_ROTATE_270?90:0;
            result.push_back(p);
        }
        return result;
    }
};
// A buffer of the card, held for as long as it takes to read it.
class Buffer {
public:
    drm_mode_fb_cmd2 about{};
    int files[4]{-1,-1,-1,-1};
    int planes=0;
    Buffer(const Card &card,quint32 id):fd(card.fd) {
        about.fb_id=id;
        if (control(fd,DRM_IOCTL_MODE_GETFB2,&about)<0) {why="it is gone: "+Log::systemError(errno);return;}
        if (!about.handles[0]) {why="the kernel keeps it from this process";return;}
        for (int i=0;i<4 && about.handles[i];++i,++planes) {
            drm_prime_handle prime{about.handles[i],DRM_CLOEXEC|DRM_RDWR,-1};
            if (control(fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&prime)<0) {
                prime.flags=DRM_CLOEXEC;
                if (control(fd,DRM_IOCTL_PRIME_HANDLE_TO_FD,&prime)<0) {why="the card does not share it: "+Log::systemError(errno);return;}
            }
            files[i]=prime.fd;
        }
    }
    ~Buffer() {
        for (const int file:files) if (file>=0) ::close(file);
        for (int i=0;i<4;++i) if (about.handles[i] && std::find(about.handles,about.handles+i,about.handles[i])==about.handles+i) {
            drm_gem_close close{about.handles[i],0};
            control(fd,DRM_IOCTL_GEM_CLOSE,&close);
        }
    }
    Buffer(const Buffer &)=delete;
    Buffer &operator=(const Buffer &)=delete;
    bool ok() const {return why.isEmpty();}
    bool rows() const {return planes==1 && (!told() || about.modifier[0]==DRM_FORMAT_MOD_LINEAR);}
    // Older graphics cards don't say how their pictures are laid out, although
    // they are seldom in rows. Their own drivers know.
    bool told() const {return about.flags&DRM_MODE_FB_MODIFIERS;}
    QString why;
private:
    int fd;
};
QImage::Format formatOf(quint32 fourcc) {
    switch (fourcc) {
    case DRM_FORMAT_XRGB8888:case DRM_FORMAT_ARGB8888:return QImage::Format_RGB32;
    case DRM_FORMAT_XBGR8888:case DRM_FORMAT_ABGR8888:return QImage::Format_RGBX8888;
    case DRM_FORMAT_XRGB2101010:case DRM_FORMAT_ARGB2101010:return QImage::Format_RGB30;
    case DRM_FORMAT_XBGR2101010:case DRM_FORMAT_ABGR2101010:return QImage::Format_BGR30;
    case DRM_FORMAT_RGB565:return QImage::Format_RGB16;
    case DRM_FORMAT_RGB888:return QImage::Format_BGR888; // Named from the other end.
    case DRM_FORMAT_BGR888:return QImage::Format_RGB888;
    default:return QImage::Format_Invalid;
    }
}
// The rows of a buffer in memory, which is how virtual machines, simple cards
// and programs that draw without a graphics card have them.
QImage readRows(const Buffer &buffer,const QRect &part) {
    const auto format=formatOf(buffer.about.pixel_format);
    if (!buffer.rows() || format==QImage::Format_Invalid) return {};
    const size_t size=size_t(buffer.about.offsets[0])+size_t(buffer.about.pitches[0])*buffer.about.height;
    auto *data=::mmap(nullptr,size,PROT_READ,MAP_SHARED,buffer.files[0],0);
    if (data==MAP_FAILED) return {};
    dma_buf_sync sync{DMA_BUF_SYNC_START|DMA_BUF_SYNC_READ};
    control(buffer.files[0],DMA_BUF_IOCTL_SYNC,&sync);
    const QImage all(static_cast<const uchar *>(data)+buffer.about.offsets[0],int(buffer.about.width),int(buffer.about.height),
                     qsizetype(buffer.about.pitches[0]),format);
    auto result=all.copy(part.intersected(all.rect()));
    sync.flags=DMA_BUF_SYNC_END|DMA_BUF_SYNC_READ;
    control(buffer.files[0],DMA_BUF_IOCTL_SYNC,&sync);
    ::munmap(data,size);
    return result.size()==part.size()?result:QImage();
}
// Most graphics cards arrange a picture in a way only they understand. Their
// own driver turns it into rows. It comes as two libraries, which every
// desktop has, so they are looked up when they are needed.
class Gpu {
    using Handle=void *;
    using Number=unsigned int;
    void *egl=nullptr,*gles=nullptr;
    Handle display=nullptr,context=nullptr;
    Number texture=0,target=0,frame=0,program=0;
    QSize size;
    int corner=-1,span=-1;
    Handle (*proc)(const char *)=nullptr;
    template<class F> F get(const char *name) {
        auto *found=proc?proc(name):nullptr;
        if (!found && gles) found=dlsym(gles,name);
        if (!found) found=dlsym(egl,name);
        if (!found) throw std::runtime_error(std::string("The graphics driver has no ")+name+".");
        return reinterpret_cast<F>(found);
    }
    Handle (*createImage)(Handle,Handle,Number,Handle,const int *)=nullptr;
    unsigned (*destroyImage)(Handle,Handle)=nullptr;
    unsigned (*current)(Handle,Handle,Handle,Handle)=nullptr;
    void (*imageTexture)(Number,Handle)=nullptr;
    void (*bindTexture)(Number,Number)=nullptr;
    void (*bindFrame)(Number,Number)=nullptr;
    void (*uniform)(int,float,float)=nullptr;
    void (*viewport)(int,int,int,int)=nullptr;
    void (*draw)(Number,int,int)=nullptr;
    void (*read)(int,int,int,int,Number,Number,void *)=nullptr;
    void (*storage)(Number,int,int,int,int,int,Number,Number,const void *)=nullptr;
    Number (*error)()=nullptr;
    static constexpr Number external=0x8D65,plain=0x0DE1,rgba=0x1908,bytes=0x1401,framebuffer=0x8D40;
public:
    explicit Gpu(const QByteArray &card) {
        egl=dlopen("libEGL.so.1",RTLD_NOW|RTLD_LOCAL);gles=dlopen("libGLESv2.so.2",RTLD_NOW|RTLD_LOCAL);
        if (!egl || !gles) throw std::runtime_error("This system has no EGL and OpenGL ES libraries.");
        proc=reinterpret_cast<Handle(*)(const char *)>(dlsym(egl,"eglGetProcAddress"));
        const auto platform=get<Handle(*)(Number,void *,const int *)>("eglGetPlatformDisplayEXT");
        const auto start=get<unsigned(*)(Handle,int *,int *)>("eglInitialize");
        // The driver of the card that shows the picture, as there may be more than one.
        const auto list=get<unsigned(*)(int,Handle *,int *)>("eglQueryDevicesEXT");
        const auto fileOf=get<const char *(*)(Handle,int)>("eglQueryDeviceStringEXT");
        Handle devices[16]{};int count=0;
        list(16,devices,&count);
        for (int i=0;i<count && !display;++i) if (const char *file=fileOf(devices[i],0x3233);file && card==file)
            if (auto *d=platform(0x313F,devices[i],nullptr);d && start(d,nullptr,nullptr)) display=d;
        if (!display) if (auto *d=platform(0x31DD,nullptr,nullptr);d && start(d,nullptr,nullptr)) display=d;
        if (!display) throw std::runtime_error("The graphics driver of this card did not start.");
        get<unsigned(*)(Number)>("eglBindAPI")(0x30A0);
        const int version[]{0x3098,2,0x3038};
        context=get<Handle(*)(Handle,Handle,Handle,const int *)>("eglCreateContext")(display,nullptr,nullptr,version);
        current=get<unsigned(*)(Handle,Handle,Handle,Handle)>("eglMakeCurrent");
        if (!context || !current(display,nullptr,nullptr,context)) throw std::runtime_error("The graphics driver gave no context.");
        createImage=get<Handle(*)(Handle,Handle,Number,Handle,const int *)>("eglCreateImageKHR");
        destroyImage=get<unsigned(*)(Handle,Handle)>("eglDestroyImageKHR");
        imageTexture=get<void(*)(Number,Handle)>("glEGLImageTargetTexture2DOES");
        bindTexture=get<void(*)(Number,Number)>("glBindTexture");bindFrame=get<void(*)(Number,Number)>("glBindFramebuffer");
        uniform=get<void(*)(int,float,float)>("glUniform2f");viewport=get<void(*)(int,int,int,int)>("glViewport");
        draw=get<void(*)(Number,int,int)>("glDrawArrays");read=get<void(*)(int,int,int,int,Number,Number,void *)>("glReadPixels");
        storage=get<void(*)(Number,int,int,int,int,int,Number,Number,const void *)>("glTexImage2D");
        error=get<Number(*)()>("glGetError");
        const auto shader=[&](Number kind,const char *text){
            const auto id=get<Number(*)(Number)>("glCreateShader")(kind);
            get<void(*)(Number,int,const char *const *,const int *)>("glShaderSource")(id,1,&text,nullptr);
            get<void(*)(Number)>("glCompileShader")(id);
            get<void(*)(Number,Number)>("glAttachShader")(program,id);
        };
        program=get<Number(*)()>("glCreateProgram")();
        shader(0x8B31,"attribute vec2 place;varying vec2 spot;uniform vec2 corner,span;"
                      "void main(){spot=corner+place*span;gl_Position=vec4(place*2.0-1.0,0.0,1.0);}");
        shader(0x8B30,"#extension GL_OES_EGL_image_external : require\nprecision mediump float;varying highp vec2 spot;"
                      "uniform samplerExternalOES picture;void main(){gl_FragColor=vec4(texture2D(picture,spot).bgr,1.0);}");
        get<void(*)(Number,Number,const char *)>("glBindAttribLocation")(program,0,"place");
        get<void(*)(Number)>("glLinkProgram")(program);
        int linked=0;get<void(*)(Number,Number,int *)>("glGetProgramiv")(program,0x8B82,&linked);
        if (!linked) throw std::runtime_error("The graphics driver cannot read pictures of other programs.");
        get<void(*)(Number)>("glUseProgram")(program);
        const auto place=get<int(*)(Number,const char *)>("glGetUniformLocation");
        corner=place(program,"corner");span=place(program,"span");
        static const float square[]{0,0,1,0,0,1,1,1};
        get<void(*)(Number,int,Number,unsigned char,int,const void *)>("glVertexAttribPointer")(0,2,0x1406,0,0,square);
        get<void(*)(Number)>("glEnableVertexAttribArray")(0);
        const auto textures=get<void(*)(int,Number *)>("glGenTextures");
        textures(1,&texture);textures(1,&target);
        get<void(*)(int,Number *)>("glGenFramebuffers")(1,&frame);
        const auto parameter=get<void(*)(Number,Number,int)>("glTexParameteri");
        bindTexture(external,texture);
        for (const Number name:{0x2801u,0x2800u}) parameter(external,name,0x2600);
        for (const Number name:{0x2802u,0x2803u}) parameter(external,name,0x812F);
        bindTexture(plain,target);
        for (const Number name:{0x2801u,0x2800u}) parameter(plain,name,0x2600);
    }
    ~Gpu() {
        if (display && current) current(display,nullptr,nullptr,nullptr);
        if (display && context) if (auto *end=reinterpret_cast<unsigned(*)(Handle,Handle)>(dlsym(egl,"eglDestroyContext"))) end(display,context);
        // The driver may keep threads of its own, so its libraries stay loaded.
    }
    Gpu(const Gpu &)=delete;
    Gpu &operator=(const Gpu &)=delete;
    QImage picture(const Buffer &buffer,const QRect &part) {
        const auto &b=buffer.about;
        std::vector<int> wish{0x3057,int(b.width),0x3056,int(b.height),0x3271,int(b.pixel_format)};
        static constexpr int file[]{0x3272,0x3275,0x3278,0x3440},offset[]{0x3273,0x3276,0x3279,0x3441},pitch[]{0x3274,0x3277,0x327A,0x3442},
                             low[]{0x3443,0x3445,0x3447,0x3449},high[]{0x3444,0x3446,0x3448,0x344A};
        for (int i=0;i<buffer.planes;++i) {
            wish.insert(wish.end(),{file[i],buffer.files[i],offset[i],int(b.offsets[i]),pitch[i],int(b.pitches[i])});
            if (b.flags&DRM_MODE_FB_MODIFIERS)
                wish.insert(wish.end(),{low[i],int(quint32(b.modifier[0])),high[i],int(quint32(b.modifier[0]>>32))});
        }
        wish.push_back(0x3038);
        auto *image=createImage(display,nullptr,0x3270,nullptr,wish.data());
        if (!image) return {};
        while (error()) {}
        bindTexture(external,texture);imageTexture(external,image);
        bindFrame(framebuffer,frame);
        if (size!=part.size()) {
            size=part.size();
            bindTexture(plain,target);storage(plain,0,int(rgba),size.width(),size.height(),0,rgba,bytes,nullptr);
            get<void(*)(Number,Number,Number,Number,int)>("glFramebufferTexture2D")(framebuffer,0x8CE0,plain,target,0);
            bindTexture(external,texture);
        }
        viewport(0,0,size.width(),size.height());
        uniform(corner,float(part.x())/float(b.width),float(part.y())/float(b.height));
        uniform(span,float(part.width())/float(b.width),float(part.height())/float(b.height));
        draw(5,0,4);
        // The shader swapped red and blue, so this is the order that Qt has.
        QImage result(size,QImage::Format_RGB32);
        read(0,0,size.width(),size.height(),rgba,bytes,result.bits());
        const bool failed=error();
        destroyImage(display,image);
        return failed?QImage():result;
    }
};
std::mutex guard; // For the list of cards and what it says about the monitors.
struct Shown {std::shared_ptr<Card> card;Output out;Display display;QRectF reach;};
std::vector<std::shared_ptr<Card>> cards;
QHash<QString,QRectF> learned; // Which part of the desktop a monitor covers, see arrange().
QByteArray arrangement;        // For which monitors that is.
std::atomic<qint64> due{1};    // When to find that out, or zero.
std::atomic_int tries{0};
void unlearn() {learned.clear();tries=0;due=1;} // Call with the guard.
// Call with the guard.
std::vector<Shown> look(int *asleep=nullptr) {
    std::erase_if(cards,[](const auto &c){return c->gone;});
    for (const auto &name:QDir("/dev/dri").entryList({"card*"},QDir::System)) {
        const auto path="/dev/dri/"+name.toLatin1();
        if (std::any_of(cards.begin(),cards.end(),[&](const auto &c){return c->path==path;})) continue;
        auto card=std::make_shared<Card>(path);
        if (card->fd>=0) cards.push_back(std::move(card));
    }
    std::vector<Shown> list;
    for (const auto &card:cards) for (const auto &out:card->outputs(asleep)) list.push_back({card,out,{},{}});
    // X11 has one picture for all monitors, and each shows its part of it. Elsewhere every
    // monitor has a picture of its own, and nothing here says how they are arranged.
    const bool one=list.size()>1 && std::all_of(list.begin(),list.end(),[&](const Shown &s){return s.card==list[0].card && s.out.buffer==list[0].out.buffer;});
    int right=0;
    QRect all;
    QByteArray now;
    for (auto &s:list) {
        const auto size=s.out.size();
        const auto id=(cards.size()>1?QString::fromLatin1(s.card->path.mid(9))+"-":QString())+s.out.name;
        s.display=Display{id,s.out.name,one?QRect(s.out.part.topLeft(),size):QRect(QPoint(right,0),size),size};
        right+=size.width();all|=s.display.bounds;
        now+=id.toUtf8()+' '+QByteArray::number(size.width())+'x'+QByteArray::number(size.height())+'\n';
    }
    if (now!=arrangement) {arrangement=now;unlearn();}
    for (auto &s:list) {
        const auto &b=s.display.bounds;
        s.reach=learned.value(s.display.id,QRectF(double(b.x()-all.x())/all.width(),double(b.y()-all.y())/all.height(),
                                                  double(b.width())/all.width(),double(b.height())/all.height()));
    }
    return list;
}
class Screen final : public Capture {
    const Display screen;
    std::shared_ptr<Card> card;
    Output out;
    std::unique_ptr<Gpu> gpu;
    bool rowsOnly=false; // The graphics driver could not help.
    QImage picture,fresh;
    quint32 last=0;
    qint64 checked=0,read=0,flipped=0,changed=0,begun=micros(),missing=0;
    bool inPlace=false; // Someone draws into the picture that is on the screen.
    // A screen that is off, or changes hands between two desktops, shows nothing for a moment.
    bool present(qint64 now) {
        if (now-checked<250000) return out.buffer;
        checked=now;
        std::lock_guard lock(guard);
        const auto list=look();
        const auto it=std::find_if(list.begin(),list.end(),[&](const Shown &s){return s.display.id==screen.id;});
        if (it==list.end()) {
            out.buffer=0;
            if (!missing) missing=now;
            return false;
        }
        missing=0;
        if (it->out.size()!=screen.pixels) {
            qCWarning(lcCapture).noquote()<<"Stopped capturing"<<screen.name<<"through the kernel: its size changed.";
            throw std::runtime_error("Display configuration changed. Create a new invitation.");
        }
        card=it->card;out=it->out;
        return true;
    }
    QImage grab(quint32 buffer) {
        const Buffer held(*card,buffer);
        // It went between two looks. The next one is there already.
        if (!held.ok()) {
            if (card->shown(out)!=buffer) return {};
            throw std::runtime_error(("Cannot read the picture on "+screen.name+": "+held.why+".").toStdString());
        }
        static const bool always=qEnvironmentVariableIntValue("FLUXDESK_KERNEL_GPU");
        // Without a word about the layout, the graphics driver goes first, unless the card can only have rows.
        const bool ask=always || (!held.told() && !card->simple && !rowsOnly);
        auto image=ask?QImage():readRows(held,out.part);
        if (image.isNull()) {
            try {
                if (!gpu) gpu=std::make_unique<Gpu>(card->path);
                image=gpu->picture(held,out.part);
                if (image.isNull() && ask && !always && card->shown(out)==buffer) throw std::runtime_error("The graphics driver does not take this picture.");
            } catch (const std::exception &e) {
                if (!ask || always) throw;
                qCInfo(lcCapture).noquote()<<"Reads"<<screen.name<<"row by row:"<<e.what();
                rowsOnly=true;gpu.reset();
                image=readRows(held,out.part);
            }
        }
        if (image.isNull()) {
            if (card->shown(out)!=buffer) return {};
            throw std::runtime_error(("The graphics driver cannot read the picture on "+screen.name+".").toStdString());
        }
        if (out.turn) image=image.transformed(QTransform().rotate(out.turn));
        return image.format()==QImage::Format_RGB32?image:image.convertToFormat(QImage::Format_RGB32);
    }
    bool step() {
        const auto now=micros();
        if (!present(now)) return false;
        const auto buffer=card->shown(out);
        if (!buffer) {out.buffer=0;return false;}
        const bool flip=buffer!=last;
        // Most desktops show another buffer with every change, and then there is nothing to read
        // while the same one stays. Others draw into it. Look closely at first and find out which.
        const auto pause=inPlace?(now-changed<2000000?30000:100000):now-begun<5000000?100000:1000000;
        if (!flip && now-read<pause) return false;
        read=now;
        auto image=grab(buffer);
        if (image.isNull()) return false;
        last=buffer;
        if (flip) flipped=now;
        const bool same=image.size()==picture.size() && !std::memcmp(image.constBits(),picture.constBits(),size_t(image.sizeInBytes()));
        if (same) return false;
        if (!flip && !picture.isNull() && now-flipped>200000) inPlace=true;
        changed=now;picture=std::move(image);
        return true;
    }
public:
    explicit Screen(const Display &d):screen(d) {
        if (!present(micros())) throw std::runtime_error("This display is off or gone.");
    }
    bool acquire(int timeout) override {
        const auto until=micros()+qint64(timeout)*1000;
        do {
            if (step()) return true;
            QThread::usleep(ulong(std::clamp<qint64>(until-micros(),500,out.buffer?4000:50000)));
        } while (micros()<until);
        return false;
    }
    QImage pixels() override {return picture;}
    void release() override {}
};

// ----------------------------------------------------------------- the keyboard
// Keys by what they do. They are at the same place in every layout.
int special(int key) {
    if (key&keypadFlag) {
        key&=~keypadFlag;
        static constexpr int digits[]{KEY_KP0,KEY_KP1,KEY_KP2,KEY_KP3,KEY_KP4,KEY_KP5,KEY_KP6,KEY_KP7,KEY_KP8,KEY_KP9};
        if (key>=Qt::Key_0 && key<=Qt::Key_9) return digits[key-Qt::Key_0];
        switch (key) {
        case '+':return KEY_KPPLUS;case '-':return KEY_KPMINUS;case '*':return KEY_KPASTERISK;case '/':return KEY_KPSLASH;
        case '.':case ',':return KEY_KPDOT;case '=':return KEY_KPEQUAL;
        case Qt::Key_Return:case Qt::Key_Enter:return KEY_KPENTER;
        }
    }
    if (key>=Qt::Key_F1 && key<=Qt::Key_F10) return KEY_F1+key-Qt::Key_F1;
    if (key==Qt::Key_F11 || key==Qt::Key_F12) return KEY_F11+key-Qt::Key_F11;
    if (key>=Qt::Key_F13 && key<=Qt::Key_F24) return KEY_F13+key-Qt::Key_F13;
    switch (key) {
    case Qt::Key_Control:return KEY_LEFTCTRL;case Qt::Key_Meta:return KEY_LEFTMETA;case Qt::Key_Alt:return KEY_LEFTALT;
    case Qt::Key_Shift:return KEY_LEFTSHIFT;case Qt::Key_AltGr:return KEY_RIGHTALT;
    case Qt::Key_Return:return KEY_ENTER;case Qt::Key_Enter:return KEY_KPENTER;case Qt::Key_Insert:return KEY_INSERT;
    case Qt::Key_NumLock:return KEY_NUMLOCK;case Qt::Key_ScrollLock:return KEY_SCROLLLOCK;case Qt::Key_CapsLock:return KEY_CAPSLOCK;
    case Qt::Key_Print:return KEY_SYSRQ;case Qt::Key_Pause:return KEY_PAUSE;case Qt::Key_Menu:return KEY_COMPOSE;
    case Qt::Key_Escape:return KEY_ESC;case Qt::Key_Delete:return KEY_DELETE;case Qt::Key_Backspace:return KEY_BACKSPACE;
    case Qt::Key_Tab:case Qt::Key_Backtab:return KEY_TAB;case Qt::Key_Home:return KEY_HOME;case Qt::Key_End:return KEY_END;
    case Qt::Key_PageUp:return KEY_PAGEUP;case Qt::Key_PageDown:return KEY_PAGEDOWN;
    case Qt::Key_Left:return KEY_LEFT;case Qt::Key_Right:return KEY_RIGHT;case Qt::Key_Up:return KEY_UP;case Qt::Key_Down:return KEY_DOWN;
    case Qt::Key_Space:return KEY_SPACE;
    default:return 0;
    }
}
// Which character each key makes: alone, with Shift, with AltGr and with both.
struct Keys {
    QHash<int,std::array<char32_t,4>> makes;
    QHash<char32_t,Stroke> letters,accents; // An accent waits for its letter.
    void put(int key,int level,char32_t letter,bool accent=false) {
        if (!letter || level>3) return;
        auto &to=accent?accents:letters;
        const Stroke stroke{key,bool(level&1),bool(level&2)};
        // The simplest way to type it, and the main row before the numeric keypad.
        const auto cost=[](const Stroke &s){return int(s.shift)+2*int(s.third);};
        if (const auto old=to.constFind(letter);old==to.constEnd() || cost(stroke)<cost(*old)) to.insert(letter,stroke);
        if (!accent) makes[key][size_t(level)]=letter;
    }
};
Keys american() {
    Keys keys;
    static const std::pair<int,std::pair<const char *,const char *>> rows[]{
        {KEY_1,{"1234567890-=","!@#$%^&*()_+"}},{KEY_Q,{"qwertyuiop[]","QWERTYUIOP{}"}},
        {KEY_A,{"asdfghjkl;'`","ASDFGHJKL:\"~"}},{KEY_BACKSLASH,{"\\zxcvbnm,./","|ZXCVBNM<>?"}}};
    for (const auto &[first,row]:rows) for (int i=0;row.first[i];++i) {
        keys.put(first+i,0,char32_t(row.first[i]));keys.put(first+i,1,char32_t(row.second[i]));
    }
    keys.put(KEY_SPACE,0,U' ');keys.put(KEY_SPACE,1,U' ');
    return keys;
}
const Keys &physical() {static const auto keys=american();return keys;}
QString setting(const QString &path,const QByteArray &name) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    for (auto line:file.read(65536).split('\n')) {
        line=line.trimmed();
        if (!line.startsWith(name+"=")) continue;
        line=line.mid(name.size()+1).trimmed();
        if (line.size()>1 && (line[0]=='"' || line[0]=='\'') && line.endsWith(line[0])) line=line.mid(1,line.size()-2);
        return QString::fromUtf8(line);
    }
    return {};
}
// What the system uses before anyone signs in: Debian's file, that of localectl, or that of the console.
Layout systemLayout() {
    for (const char *path:{"/etc/default/keyboard","/etc/vconsole.conf"})
        if (const auto layout=setting(path,"XKBLAYOUT");!layout.isEmpty()) return {layout,setting(path,"XKBVARIANT")};
    QFile file("/etc/X11/xorg.conf.d/00-keyboard.conf");
    Layout found;
    if (file.open(QIODevice::ReadOnly)) for (const auto &line:QString::fromUtf8(file.read(65536)).split('\n')) {
        const auto value=line.section('"',3,3);
        if (line.contains("\"XkbLayout\"")) found.layout=value;
        if (line.contains("\"XkbVariant\"")) found.variant=value;
    }
    return found;
}
// Asks libxkbcommon, which every desktop has.
std::optional<Keys> compile(const Layout &layout) {
    static auto *library=dlopen("libxkbcommon.so.0",RTLD_NOW|RTLD_LOCAL);
    if (!library) return {};
    struct Names {const char *rules,*model,*layout,*variant,*options;};
    using Handle=void *;
    const auto get=[&](const char *name){return dlsym(library,name);};
    const auto context=reinterpret_cast<Handle(*)(int)>(get("xkb_context_new"));
    const auto drop=reinterpret_cast<void(*)(Handle)>(get("xkb_context_unref"));
    const auto map=reinterpret_cast<Handle(*)(Handle,const Names *,int)>(get("xkb_keymap_new_from_names"));
    const auto unmap=reinterpret_cast<void(*)(Handle)>(get("xkb_keymap_unref"));
    const auto levels=reinterpret_cast<quint32(*)(Handle,quint32,quint32)>(get("xkb_keymap_num_levels_for_key"));
    const auto syms=reinterpret_cast<int(*)(Handle,quint32,quint32,quint32,const quint32 **)>(get("xkb_keymap_key_get_syms_by_level"));
    const auto letter=reinterpret_cast<quint32(*)(quint32)>(get("xkb_keysym_to_utf32"));
    if (!context || !drop || !map || !unmap || !levels || !syms || !letter) return {};
    auto *c=context(0);
    if (!c) return {};
    // The first layout is the one that a sign-in screen starts with.
    const auto name=layout.layout.section(',',0,0).toUtf8(),variant=layout.variant.section(',',0,0).toUtf8();
    const Names names{nullptr,nullptr,name.constData(),variant.constData(),nullptr};
    auto *m=map(c,&names,0);
    std::optional<Keys> result;
    if (m) {
        result.emplace();
        // Dead keys, by the mark that they put on the next letter.
        static const QHash<quint32,char32_t> marks{{0xfe50,0x300},{0xfe51,0x301},{0xfe52,0x302},{0xfe53,0x303},{0xfe54,0x304},{0xfe55,0x306},
            {0xfe56,0x307},{0xfe57,0x308},{0xfe58,0x30a},{0xfe59,0x30b},{0xfe5a,0x30c},{0xfe5b,0x327},{0xfe5c,0x328}};
        for (int key=KEY_1;key<=KEY_RO;++key) {
            if (key>=KEY_F1 && key<=KEY_KPDOT) continue; // Not for writing.
            const auto count=std::min<quint32>(4,levels(m,quint32(key+8),0));
            for (quint32 level=0;level<count;++level) {
                const quint32 *list=nullptr;
                if (syms(m,quint32(key+8),0,level,&list)!=1) continue;
                if (const auto mark=marks.value(list[0])) result->put(key,int(level),mark,true);
                else if (const auto c=letter(list[0]);c>=0x20 && c!=0x7f) result->put(key,int(level),char32_t(c));
            }
        }
        unmap(m);
    }
    drop(c);
    if (result && result->letters.isEmpty()) return {};
    return result;
}
std::mutex typing; // For everything below: the layout and the devices.
Layout wished;
std::optional<Keys> current;
const Keys &keys() {
    if (!current) {
        const auto use=wished.layout.isEmpty()?systemLayout():wished;
        if (!use.layout.isEmpty()) current=compile(use);
        if (!current) current=american();
        qCInfo(lcInput).noquote()<<"Keys at the screen follow the layout"<<(use.layout.isEmpty()?QString("us"):use.layout+(use.variant.isEmpty()?QString():" ("+use.variant+")"))+".";
    }
    return *current;
}
int keyFor(int code) {
    if (const int key=special(code)) return key;
    if (code<=32 || code>126) return 0;
    const auto letter=char32_t(code>='A' && code<='Z'?code+32:code);
    // Where another script is in use, a shortcut still means the key at that place.
    for (const auto *from:{&keys(),&physical()}) if (const auto s=from->letters.constFind(letter);s!=from->letters.constEnd()) return s->key;
    return 0;
}
QList<Stroke> strokesFor(char32_t letter) {
    const auto &now=keys();
    if (letter=='\n' || letter=='\r') return {{KEY_ENTER}};
    if (letter=='\t') return {{KEY_TAB}};
    if (const auto s=now.letters.constFind(letter);s!=now.letters.constEnd()) return {*s};
    // An accent on its own key first, and then the letter.
    const auto parts=QString::fromUcs4(&letter,1).normalized(QString::NormalizationForm_D).toUcs4();
    if (parts.size()==2) {
        const auto mark=now.accents.constFind(char32_t(parts[1])),base=now.letters.constFind(char32_t(parts[0]));
        if (mark!=now.accents.constEnd() && base!=now.letters.constEnd()) return {*mark,*base};
    }
    return {};
}

// ------------------------------------------------------------------- the hands
constexpr int span=65535;
struct Hands {
    int keyboard=-1,pointer=-1,mouse=-1;
    qint64 ready=0;
    QSet<int> held,buttons;
    int wheel[2]{};
    bool failed=false;
    static bool put(int fd,int type,int code,int value) {
        input_event e{};
        e.type=__u16(type);e.code=__u16(code);e.value=value;
        return ::write(fd,&e,sizeof(e))==sizeof(e);
    }
    static void flush(int fd) {put(fd,EV_SYN,SYN_REPORT,0);}
    static int make(const char *name,const std::function<void(int)> &abilities) {
        const int fd=::open("/dev/uinput",O_RDWR|O_NONBLOCK|O_CLOEXEC);
        if (fd<0) return -1;
        abilities(fd);
        uinput_setup setup{};
        setup.id={BUS_VIRTUAL,0x464c,0x5558,1};
        qstrncpy(setup.name,name,sizeof(setup.name));
        if (ioctl(fd,UI_DEV_SETUP,&setup)<0 || ioctl(fd,UI_DEV_CREATE)<0) {::close(fd);return -1;}
        return fd;
    }
    // Devices of its own, so that keys that someone holds here are not mixed up with these.
    bool open() {
        if (keyboard>=0) {
            // Whatever draws the screen has to notice them first.
            if (const auto wait=ready-micros();wait>0) QThread::usleep(ulong(wait));
            return true;
        }
        if (failed) return false;
        keyboard=make("FluxDesk keyboard",[](int fd){
            for (const int type:{EV_KEY,EV_REP,EV_LED}) ioctl(fd,UI_SET_EVBIT,type);
            for (int key=KEY_ESC;key<=KEY_MICMUTE;++key) ioctl(fd,UI_SET_KEYBIT,key);
            for (const int led:{LED_NUML,LED_CAPSL,LED_SCROLLL}) ioctl(fd,UI_SET_LEDBIT,led);
        });
        const auto wheels=[](int fd){
            for (const int type:{EV_KEY,EV_REL}) ioctl(fd,UI_SET_EVBIT,type);
            for (const int button:{BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA}) ioctl(fd,UI_SET_KEYBIT,button);
            for (const int axis:{REL_WHEEL,REL_HWHEEL,REL_WHEEL_HI_RES,REL_HWHEEL_HI_RES}) ioctl(fd,UI_SET_RELBIT,axis);
        };
        pointer=make("FluxDesk pointer",[&](int fd){
            wheels(fd);
            ioctl(fd,UI_SET_EVBIT,EV_ABS);
            for (const int axis:{ABS_X,ABS_Y}) {
                uinput_abs_setup setup{};
                setup.code=__u16(axis);setup.absinfo.maximum=span;
                ioctl(fd,UI_SET_ABSBIT,axis);ioctl(fd,UI_ABS_SETUP,&setup);
            }
        });
        mouse=make("FluxDesk mouse",[&](int fd){
            wheels(fd);
            for (const int axis:{REL_X,REL_Y}) ioctl(fd,UI_SET_RELBIT,axis);
        });
        if (keyboard<0 || pointer<0 || mouse<0) {
            const int error=errno;
            for (int *fd:{&keyboard,&pointer,&mouse}) if (*fd>=0) ::close(std::exchange(*fd,-1));
            failed=true;
            qCWarning(lcInput).noquote()<<"No keyboard and mouse for the visitor, as /dev/uinput is not available:"<<Log::systemError(error);
            return false;
        }
        ready=micros()+600000;
        QThread::usleep(600000);
        return true;
    }
    void press(int key,bool down) {
        if (down) held.insert(key);else held.remove(key);
        put(keyboard,EV_KEY,key,down);flush(keyboard);
    }
    void tap(const Stroke &s) {
        // Shift and AltGr as this letter needs them, whatever is held.
        const std::pair<int,bool> with[]{{KEY_LEFTSHIFT,s.shift},{KEY_RIGHTALT,s.third}};
        const auto before=held;
        for (const auto &[key,on]:with) if (held.contains(key)!=on) press(key,on);
        press(s.key,true);press(s.key,false);
        for (const auto &[key,on]:with) if (held.contains(key)!=before.contains(key)) press(key,before.contains(key));
    }
    // Which locks are on. The screen's owner tells every keyboard, also this one.
    int locks() {
        input_event e{};
        while (::read(keyboard,&e,sizeof(e))==sizeof(e)) if (e.type==EV_LED) {
            const int bit=e.code==LED_CAPSL?int(CapsLock):e.code==LED_NUML?int(NumLock):0;
            lit=e.value?lit|bit:lit&~bit;
        }
        return lit;
    }
    int lit=0;
    void lift() {
        if (keyboard<0) return;
        const auto keysDown=held,buttonsDown=buttons;
        for (const int key:keysDown) press(key,false);
        for (const int button:buttonsDown) for (const int fd:{pointer,mouse}) {put(fd,EV_KEY,button,0);flush(fd);}
        held.clear();buttons.clear();wheel[0]=wheel[1]=0;
    }
    void go(const QPointF &share) {
        // A position means the middle of its pixel, which the width of the desktop decides.
        put(pointer,EV_ABS,ABS_X,qBound(0,qRound(share.x()*(span+1)),span));
        put(pointer,EV_ABS,ABS_Y,qBound(0,qRound(share.y()*(span+1)),span));
        flush(pointer);
    }
};
Hands &hands() {static auto &one=*new Hands;return one;}

// A desktop with Wayland tells nobody how its monitors are arranged. The
// pointer shows it: move it across everything and see on which monitor it
// appears, and where. Works where the card draws the pointer, which is usual.
void arrange() {
    std::vector<Shown> list;
    {
        std::lock_guard lock(guard);
        list=look();
        if (list.size()<2 || !learned.isEmpty()) return;
        if (std::all_of(list.begin(),list.end(),[&](const Shown &s){return s.card==list[0].card && s.out.buffer==list[0].out.buffer;})) return;
    }
    struct Seen {QPointF share;QPoint spot;};
    std::vector<std::vector<Seen>> seen(list.size());
    QPoint hot;
    constexpr int across=16,down=6;
    for (int i=0;i<across*down;++i) {
        // There and back, so that no step is a long one.
        const int row=i/across,column=row%2?across-1-i%across:i%across;
        const QPointF share(column/double(across-1),row/double(down-1));
        hands().go(share);
        QThread::msleep(25);
        for (size_t n=0;n<list.size();++n) if (const auto spot=list[n].card->pointer(list[n].out)) {
            seen[n].push_back({share,*spot});
            // At the very corner, the picture begins as far outside as its tip is inside.
            if (!i) hot=-*spot;
        }
    }
    QHash<QString,QRectF> found;
    for (size_t n=0;n<list.size();++n) {
        const auto fit=[&](auto share,auto spot,double size)->std::optional<std::pair<double,double>> {
            const auto [low,high]=std::minmax_element(seen[n].begin(),seen[n].end(),[&](const Seen &a,const Seen &b){return share(a)<share(b);});
            if (low==seen[n].end() || spot(*high)==spot(*low)) return {};
            const double each=(share(*high)-share(*low))/(spot(*high)-spot(*low));
            return each>0?std::optional(std::pair(share(*low)-spot(*low)*each,size*each)):std::nullopt;
        };
        const auto size=list[n].display.pixels;
        const auto x=fit([](const Seen &s){return s.share.x();},[&](const Seen &s){return s.spot.x()+hot.x();},size.width());
        const auto y=fit([](const Seen &s){return s.share.y();},[&](const Seen &s){return s.spot.y()+hot.y();},size.height());
        if (x && y) found.insert(list[n].display.id,{x->first,y->first,x->second,y->second});
    }
    if (size_t(found.size())!=list.size()) {
        // A desktop that is just starting shows no pointer yet.
        if (tries++<2) due=micros()+8000000;
        else qCInfo(lcInput)<<"Could not see how the monitors are arranged, so they count from left to right.";
        return;
    }
    std::lock_guard lock(guard);
    learned=found;
    qCInfo(lcInput)<<"Saw how the monitors are arranged.";
}
std::atomic_bool active{false};
}

void serve() {active=true;}
bool serving() {return active;}
QVector<Display> displays() {
    std::lock_guard lock(guard);
    QVector<Display> result;
    for (const auto &s:look()) result.append(s.display);
    return result;
}
std::unique_ptr<Capture> capture(const Display &display) {return std::make_unique<Screen>(display);}
bool wake(int timeout) {
    const auto on=[]{std::lock_guard lock(guard);return !look().empty();};
    if (on()) return true;
    const auto until=micros()+qint64(timeout)*1000;
    do {
        {
            std::lock_guard lock(typing);
            if (hands().open()) for (const int step:{3,-3}) {Hands::put(hands().mouse,EV_REL,REL_X,step);Hands::flush(hands().mouse);}
        }
        QThread::msleep(200);
        if (on()) return true;
    } while (micros()<until);
    return false;
}
void newDesktop() {
    std::lock_guard lock(guard);
    unlearn();
}
void useLayout(const Layout &layout) {
    std::lock_guard lock(typing);
    if (std::exchange(wished,layout)!=layout) current.reset();
}
int nativeKey(int code) {
    std::lock_guard lock(typing);
    const int key=keyFor(code);
    return key?key:-1;
}
std::optional<char32_t> keyMakes(int code,bool shift) {
    std::lock_guard lock(typing);
    const int key=keyFor(code);
    if (!key) return {};
    const auto made=keys().makes.constFind(key);
    if (made==keys().makes.constEnd()) return char32_t(0);
    // Caps Lock turns letters only.
    const auto plain=(*made)[0],large=(*made)[1];
    const bool turned=hands().keyboard>=0 && (hands().locks()&CapsLock) && plain!=large && QChar::toUpper(plain)==large;
    return shift!=turned?large:plain;
}
QList<Stroke> strokes(char32_t letter) {
    std::lock_guard lock(typing);
    return strokesFor(letter);
}
void releaseInput() {
    std::lock_guard lock(typing);
    hands().lift();
}
void inject(const Display &display,Input e) {
    if (e.action==Action::WindowsSecurity || e.action==Action::Pen) return;
    std::lock_guard lock(typing);
    auto &h=hands();
    if (e.action==Action::Release) return h.lift();
    if (!h.open()) return;
    if (const auto when=due.load();when && micros()>=when && h.buttons.isEmpty()) {due=0;arrange();}
    if (e.action==Action::Text) {
        const auto letter=char32_t(e.code);
        const auto list=strokesFor(letter);
        static bool told=false;
        if (list.isEmpty() && !std::exchange(told,true)) qCInfo(lcInput)<<"A character that the layout at the screen does not have was left out.";
        for (const auto &s:list) h.tap(s);
        return;
    }
    if (e.action==Action::Locks) {
        const int now=h.locks();
        for (const auto &[bit,key]:{std::pair{int(CapsLock),KEY_CAPSLOCK},{int(NumLock),KEY_NUMLOCK}})
            if ((e.code>>8&bit) && bool(e.code&bit)!=bool(now&bit)) {h.press(key,true);h.press(key,false);}
        return;
    }
    if (e.action==Action::KeyDown || e.action==Action::KeyUp) {
        const bool down=e.action==Action::KeyDown;
        // A key goes up as it went down, also when the layout changed meanwhile.
        static QHash<int,int> pressed;
        int key=down?0:pressed.take(e.code);
        if (!key) key=keyFor(e.code);
        if (!key || (!down && !h.held.contains(key))) return;
        if (down) pressed.insert(e.code,key);
        return h.press(key,down);
    }
    if (!e.free) {
        QRectF reach(0,0,1,1);
        {
            // Looked up at most twice a second, as this is asked for every motion.
            static std::vector<Shown> list;
            static qint64 at=0;
            if (micros()-at>500000 || std::none_of(list.begin(),list.end(),[&](const Shown &s){return s.display.id==display.id;})) {
                std::lock_guard look_(guard);
                list=look();at=micros();
            }
            for (const auto &s:list) if (s.display.id==display.id) reach=s.reach;
        }
        const auto spot=spotOn({{},display.pixels},e.x,e.y);
        h.go({reach.x()+(spot.x()+.5)/display.pixels.width()*reach.width(),reach.y()+(spot.y()+.5)/display.pixels.height()*reach.height()});
    } else if (e.action==Action::Move) {
        const auto by=e.distance();
        Hands::put(h.mouse,EV_REL,REL_X,by.x());Hands::put(h.mouse,EV_REL,REL_Y,by.y());Hands::flush(h.mouse);
    }
    const int fd=e.free?h.mouse:h.pointer;
    if ((e.action==Action::Scroll || e.action==Action::Pan) && e.code) {
        const bool side=e.action==Action::Pan;
        const int amount=(side?-1:1)*qBound(-2400,e.code,2400);
        // Whole notches for programs that know nothing finer.
        auto &rest=h.wheel[side];
        rest+=amount;
        const int notches=rest/120;
        rest-=notches*120;
        Hands::put(fd,EV_REL,side?REL_HWHEEL_HI_RES:REL_WHEEL_HI_RES,amount);
        if (notches) Hands::put(fd,EV_REL,side?REL_HWHEEL:REL_WHEEL,notches);
        Hands::flush(fd);
    }
    if ((e.action==Action::Down || e.action==Action::Up) && e.code>=1 && e.code<=mouseButtons) {
        static constexpr int codes[]{0,BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA};
        const bool down=e.action==Action::Down;
        const int button=codes[e.code];
        if (down) h.buttons.insert(button);else if (!h.buttons.remove(button)) return;
        Hands::put(fd,EV_KEY,button,down);Hands::flush(fd);
    }
}
}
