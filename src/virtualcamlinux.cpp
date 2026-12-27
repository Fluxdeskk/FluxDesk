#include "virtualcam.h"
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "log.h"
#include "model.h"
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <linux/videodev2.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <vector>
#ifndef FLUX_X11_ONLY
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#endif

// Two ways to have a camera on Linux. Every program sees one of the kernel
// module v4l2loopback, which an administrator loads once. Without it, FluxDesk
// offers a camera through PipeWire, which programs find that ask PipeWire or
// the desktop for cameras: Firefox where it is turned on, GNOME's apps and OBS.
namespace flux {
namespace {
QString cardName() {return VirtualCamera::label();}
int control(int fd,unsigned long request,void *data) {
    int result=0;
    do result=::ioctl(fd,request,data); while (result<0 && errno==EINTR);
    return result;
}
// The device that the module made for FluxDesk, or nothing.
QString loopback() {
    QDir list("/sys/class/video4linux");
    for (const auto &name:list.entryList({"video*"},QDir::Dirs|QDir::NoDotAndDotDot)) {
        QFile card(list.filePath(name)+"/name");
        if (card.open(QIODevice::ReadOnly) && QString::fromUtf8(card.readAll()).trimmed()==cardName()) return "/dev/"+name;
    }
    return {};
}
// v4l2loopback tells its writer when someone starts or stops taking pictures.
constexpr quint32 usageEvent=V4L2_EVENT_PRIVATE_START+0x08e00000+1;
class LoopbackCamera final : public VirtualCamera {
public:
    ~LoopbackCamera() override {if (fd>=0) ::close(fd);}
    bool begin(const QString &device,QString *why) {
        path=device;
        fd=::open(QFile::encodeName(device).constData(),O_RDWR|O_NONBLOCK|O_CLOEXEC);
        if (fd<0) {
            *why=errno==EACCES?QString("%1 cannot be opened by this account").arg(device):QString("%1: %2").arg(device,Log::systemError(errno));
            return false;
        }
        v4l2_format format{};
        format.type=V4L2_BUF_TYPE_VIDEO_OUTPUT;
        auto &p=format.fmt.pix;
        p.width=width;p.height=height;p.pixelformat=V4L2_PIX_FMT_YUYV;p.field=V4L2_FIELD_NONE;
        p.bytesperline=width*2;p.sizeimage=width*height*2;p.colorspace=V4L2_COLORSPACE_SMPTE170M;
        if (control(fd,VIDIOC_S_FMT,&format)<0 || int(p.width)!=width || int(p.height)!=height || p.pixelformat!=V4L2_PIX_FMT_YUYV) {
            *why=QString("%1 does not take pictures of %2x%3: %4").arg(device).arg(width).arg(height).arg(Log::systemError(errno));
            return false;
        }
        v4l2_streamparm timing{};
        timing.type=V4L2_BUF_TYPE_VIDEO_OUTPUT;
        timing.parm.output.timeperframe={1,rate};
        control(fd,VIDIOC_S_PARM,&timing);
        v4l2_event_subscription usage{};
        usage.type=usageEvent;usage.flags=V4L2_EVENT_SUB_FL_SEND_INITIAL;
        tells=control(fd,VIDIOC_SUBSCRIBE_EVENT,&usage)==0;
        row.resize(std::size_t(width)*height*2);
        return true;
    }
    bool inUse() override {
        if (!tells) return opened();
        // What waits here is news. The last one says how it is now.
        for (;;) {
            pollfd ready{fd,POLLPRI,0};
            v4l2_event event{};
            if (::poll(&ready,1,0)<=0 || !(ready.revents&POLLPRI) || control(fd,VIDIOC_DQEVENT,&event)<0) break;
            if (event.type==usageEvent) {
                quint32 count=0;
                std::memcpy(&count,event.u.data,sizeof(count));
                used=count>0;
            }
        }
        return used;
    }
    void show(const QImage &picture) override {
        if (picture.size()!=QSize(width,height)) return;
        camerapixels::yuyv(picture,row.data());
        const auto wrote=::write(fd,row.data(),row.size());
        // Nobody has to take every picture. Only a device that is gone matters.
        if (wrote<0 && errno!=EAGAIN && errno!=EINTR && errno!=EBUSY && !std::exchange(failed,true))
            qCWarning(lcVideo).noquote()<<"The camera device"<<path<<"takes no more pictures:"<<Log::systemError(errno);
    }
    bool broken() const override {return failed;}
private:
    // Older versions of the module don't tell. Look which programs have it open.
    bool opened() const {
        const auto target=QFile::encodeName(path);
        const auto own=QByteArray::number(qint64(::getpid()));
        for (const auto &process:QDir("/proc").entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
            if (!process.at(0).isDigit() || process.toLatin1()==own) continue;
            QDir open("/proc/"+process+"/fd");
            for (const auto &entry:open.entryList(QDir::System|QDir::Files|QDir::NoDotAndDotDot)) {
                char link[64];
                const auto n=::readlink(QFile::encodeName(open.filePath(entry)).constData(),link,sizeof(link));
                if (n>0 && QByteArrayView(link,n)==target) return true;
            }
        }
        return false;
    }
    QString path;
    int fd=-1;
    bool tells=false,used=false,failed=false;
    std::vector<uchar> row;
};
#ifndef FLUX_X11_ONLY
class PipeWireCamera final : public VirtualCamera {
public:
    ~PipeWireCamera() override {
        if (loop) pw_thread_loop_stop(loop);
        if (stream) pw_stream_destroy(stream);
        if (core) pw_core_disconnect(core);
        if (context) pw_context_destroy(context);
        if (loop) pw_thread_loop_destroy(loop);
        if (begun) pw_deinit();
    }
    bool begin(QString *why) {
        pw_init(nullptr,nullptr);
        begun=true;
        picture.resize(std::size_t(width)*height*2);
        loop=pw_thread_loop_new("camera",nullptr);
        if (loop) context=pw_context_new(pw_thread_loop_get_loop(loop),nullptr,0);
        if (context) core=pw_context_connect(context,nullptr,0);
        if (!core) {*why="PipeWire does not run here: "+Log::systemError(errno);return false;}
        const auto name=cardName().toUtf8();
        stream=pw_stream_new(core,name.constData(),pw_properties_new(PW_KEY_MEDIA_CLASS,"Video/Source",PW_KEY_MEDIA_ROLE,"Camera",
            PW_KEY_NODE_NAME,"fluxdesk-camera",PW_KEY_NODE_DESCRIPTION,name.constData(),nullptr));
        if (!stream) {*why=Log::systemError(errno);return false;}
        events.version=PW_VERSION_STREAM_EVENTS;
        events.state_changed=[](void *data,pw_stream_state,pw_stream_state state,const char *error){
            auto *self=static_cast<PipeWireCamera *>(data);
            self->used=state==PW_STREAM_STATE_STREAMING;
            if (state==PW_STREAM_STATE_ERROR || state==PW_STREAM_STATE_UNCONNECTED) {
                if (!self->failed.exchange(true))
                    qCWarning(lcVideo).noquote()<<"PipeWire ended the camera:"<<(error?QString::fromUtf8(error):QString("no reason given"));
            }
        };
        events.param_changed=[](void *data,uint32_t id,const spa_pod *param){
            if (id!=SPA_PARAM_Format || !param) return;
            auto *self=static_cast<PipeWireCamera *>(data);
            uint8_t storage[512];
            spa_pod_builder b=SPA_POD_BUILDER_INIT(storage,sizeof(storage));
            const auto *buffers=static_cast<const spa_pod *>(spa_pod_builder_add_object(&b,
                SPA_TYPE_OBJECT_ParamBuffers,SPA_PARAM_Buffers,
                SPA_PARAM_BUFFERS_buffers,SPA_POD_CHOICE_RANGE_Int(4,2,8),
                SPA_PARAM_BUFFERS_blocks,SPA_POD_Int(1),
                SPA_PARAM_BUFFERS_size,SPA_POD_Int(width*height*2),
                SPA_PARAM_BUFFERS_stride,SPA_POD_Int(width*2)));
            pw_stream_update_params(self->stream,&buffers,1);
        };
        events.process=[](void *data){static_cast<PipeWireCamera *>(data)->fill();};
        pw_stream_add_listener(stream,&listener,&events,this);
        const auto size=SPA_RECTANGLE(uint32_t(width),uint32_t(height));
        const auto pace=SPA_FRACTION(uint32_t(rate),1u);
        uint8_t storage[512];
        spa_pod_builder b=SPA_POD_BUILDER_INIT(storage,sizeof(storage));
        const auto *format=static_cast<const spa_pod *>(spa_pod_builder_add_object(&b,
            SPA_TYPE_OBJECT_Format,SPA_PARAM_EnumFormat,
            SPA_FORMAT_mediaType,SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype,SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
            SPA_FORMAT_VIDEO_format,SPA_POD_Id(SPA_VIDEO_FORMAT_YUY2),
            SPA_FORMAT_VIDEO_size,SPA_POD_Rectangle(&size),
            SPA_FORMAT_VIDEO_framerate,SPA_POD_Fraction(&pace)));
        // It drives: a camera sets the pace for whoever watches it.
        const auto flags=pw_stream_flags(PW_STREAM_FLAG_MAP_BUFFERS|PW_STREAM_FLAG_DRIVER);
        if (const int result=pw_stream_connect(stream,PW_DIRECTION_OUTPUT,PW_ID_ANY,flags,&format,1);result<0) {
            *why=Log::systemError(-result);return false;
        }
        if (const int result=pw_thread_loop_start(loop);result<0) {*why=Log::systemError(-result);return false;}
        return true;
    }
    bool inUse() override {return used;}
    bool broken() const override {return failed;}
    void show(const QImage &image) override {
        if (image.size()!=QSize(width,height)) return;
        {std::lock_guard lock(guard);camerapixels::yuyv(image,picture.data());}
        if (!used) return;
        pw_thread_loop_lock(loop);
        pw_stream_trigger_process(stream);
        pw_thread_loop_unlock(loop);
    }
private:
    void fill() {
        auto *buffer=pw_stream_dequeue_buffer(stream);
        if (!buffer) return;
        auto &plane=buffer->buffer->datas[0];
        if (plane.data && plane.maxsize>=picture.size()) {
            std::lock_guard lock(guard);
            std::memcpy(plane.data,picture.data(),picture.size());
            plane.chunk->offset=0;plane.chunk->stride=width*2;plane.chunk->size=uint32_t(picture.size());
        }
        pw_stream_queue_buffer(stream,buffer);
    }
    pw_thread_loop *loop=nullptr;
    pw_context *context=nullptr;
    pw_core *core=nullptr;
    pw_stream *stream=nullptr;
    pw_stream_events events{};
    spa_hook listener{};
    std::mutex guard;
    std::vector<uchar> picture;
    std::atomic_bool used{false},failed{false};
    bool begun=false;
};
#endif
// A sandbox has neither the module nor a way to ask for an administrator.
bool confined() {return QFile::exists("/.flatpak-info");}
bool pipewire() {
#ifdef FLUX_X11_ONLY
    return false;
#else
    const auto run=qEnvironmentVariable("PIPEWIRE_RUNTIME_DIR",qEnvironmentVariable("XDG_RUNTIME_DIR"));
    return !run.isEmpty() && QFile::exists(run+"/"+qEnvironmentVariable("PIPEWIRE_REMOTE","pipewire-0"));
#endif
}
}
namespace systemcamera {
bool possible() {return true;}
// PipeWire works at once, so a session never has to wait for an administrator.
VirtualCamera::Setup setup(QString *why) {
    if (!loopback().isEmpty() || pipewire()) return VirtualCamera::Setup::Done;
    if (!confined()) return VirtualCamera::Setup::Needed;
    if (why) *why="PipeWire does not run here";
    return VirtualCamera::Setup::Impossible;
}
bool complete() {return !loopback().isEmpty();}
// Loads the module now and at every start, and gives this account the device.
// The values are arguments of the script, never part of it.
bool setUp(QString *why) {
    QString reason;
    if (confined()) reason="a sandboxed app cannot load a kernel module";
    else {
        static const char script[]=R"sh(PATH=/usr/sbin:/usr/bin:/sbin:/bin
name=$0; user=$1
if ! modinfo v4l2loopback >/dev/null 2>&1; then
  if command -v apt-get >/dev/null; then
    DEBIAN_FRONTEND=noninteractive apt-get install -y v4l2loopback-dkms "linux-headers-$(uname -r)" >&2
  elif command -v pacman >/dev/null; then pacman -S --noconfirm --needed v4l2loopback-dkms >&2
  elif command -v zypper >/dev/null; then zypper -n install v4l2loopback-kmp-default >&2
  elif command -v dnf >/dev/null; then dnf -y install akmod-v4l2loopback >&2 || dnf -y install v4l2loopback >&2
  fi
fi
modinfo v4l2loopback >/dev/null 2>&1 || exit 3
printf 'v4l2loopback\n' > /etc/modules-load.d/fluxdesk-camera.conf
printf 'options v4l2loopback devices=1 exclusive_caps=1 card_label="%s"\n' "$name" > /etc/modprobe.d/fluxdesk-camera.conf
printf 'SUBSYSTEM=="video4linux", ATTR{name}=="%s", OWNER="%s", TAG+="uaccess"\n' "$name" "$user" > /etc/udev/rules.d/70-fluxdesk-camera.rules
udevadm control --reload 2>/dev/null
if [ -d /sys/module/v4l2loopback ]; then
  # It runs already, for another program. Add a camera to it.
  v4l2loopback-ctl add -x 1 -n "$name" >&2 || { modprobe -r v4l2loopback && modprobe v4l2loopback; } || exit 4
else modprobe v4l2loopback || exit 5
fi
udevadm settle 2>/dev/null
for card in /sys/class/video4linux/video*; do
  [ "$(cat "$card/name" 2>/dev/null)" = "$name" ] && chown "$user" "/dev/${card##*/}" && exit 0
done
exit 6
)sh";
        const QStringList arguments{"-c",QString::fromLatin1(script),cardName(),QString::number(::getuid())};
        QProcess p;
        p.setProcessChannelMode(QProcess::MergedChannels);
        const auto pkexec=::geteuid()?QStandardPaths::findExecutable("pkexec",{"/usr/bin","/bin"}):QString("/bin/sh");
        if (pkexec.isEmpty()) reason="pkexec is not installed";
        else {
            if (::geteuid()) p.start(pkexec,QStringList{"/bin/sh"}+arguments);
            else p.start(pkexec,arguments);
            // It may download and build the module.
            if (!p.waitForFinished(600000)) {reason=p.errorString();p.kill();p.waitForFinished(1000);}
            else if (p.exitStatus()==QProcess::NormalExit && !p.exitCode() && !loopback().isEmpty()) {
                qCInfo(lcVideo).noquote()<<"The camera for programs here is"<<loopback()+".";
                return true;
            } else {
                const int code=p.exitCode();
                reason=code==126 || code==127?QString("the administrator prompt was declined"):
                       code==3?QString("this Linux has no v4l2loopback module. Install the package v4l2loopback"):
                       code==5?QString("the kernel refused the v4l2loopback module, perhaps because of Secure Boot"):
                       QString("the setup ended with code %1").arg(code);
                qCWarning(lcVideo).noquote()<<"Setting up v4l2loopback printed:"<<QString::fromUtf8(p.readAll()).right(1500).trimmed();
            }
        }
    }
    if (why) *why=reason;
    return false;
}
bool tearDown(QString *why) {
    QProcess p;
    const auto pkexec=QStandardPaths::findExecutable("pkexec",{"/usr/bin","/bin"});
    const QStringList arguments{"-c","PATH=/usr/sbin:/usr/bin:/sbin:/bin; rm -f /etc/modules-load.d/fluxdesk-camera.conf "
                                "/etc/modprobe.d/fluxdesk-camera.conf /etc/udev/rules.d/70-fluxdesk-camera.rules; "
                                "modprobe -r v4l2loopback || exit 4"};
    if (::geteuid()) p.start(pkexec,QStringList{"/bin/sh"}+arguments);
    else p.start("/bin/sh",arguments);
    if (p.waitForFinished(120000) && p.exitStatus()==QProcess::NormalExit && !p.exitCode()) return true;
    if (why) *why=p.exitCode()==4?QString("a program still uses the camera. It is gone after a restart"):QString("the administrator prompt was declined");
    return false;
}
std::unique_ptr<VirtualCamera> open(QString *why) {
    QString reason;
    if (const auto device=loopback();!device.isEmpty()) {
        auto camera=std::make_unique<LoopbackCamera>();
        if (camera->begin(device,&reason)) return camera;
        qCWarning(lcVideo).noquote()<<"The v4l2loopback camera cannot be used:"<<reason;
    }
#ifndef FLUX_X11_ONLY
    auto camera=std::make_unique<PipeWireCamera>();
    if (camera->begin(&reason)) return camera;
#endif
    if (why) *why=reason;
    return {};
}
}
}
#endif
