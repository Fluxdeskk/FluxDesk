#include "evdevhold.h"
#include "brandinfo.h"
#include "linuxhands.h"
#include "log.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <unistd.h>

namespace flux {
namespace {
constexpr char folder[]="/dev/input";
// Another seat has a screen, a keyboard and a person of its own. udev knows which.
bool ofOtherSeat(const QString &event) {
    static const QByteArray ours="E:ID_SEAT="+qEnvironmentVariable("XDG_SEAT","seat0").toUtf8();
    struct stat st{};
    if (::stat(QFile::encodeName(QString(folder)+"/"+event).constData(),&st) || !S_ISCHR(st.st_mode)) return false;
    QFile about(QString("/run/udev/data/c%1:%2").arg(major(st.st_rdev)).arg(minor(st.st_rdev)));
    if (!about.open(QIODevice::ReadOnly)) return false;
    for (const auto &line:about.read(65536).split('\n')) if (line.startsWith("E:ID_SEAT=")) return line!=ours;
    return false;
}
QStringList events() {return QDir(folder).entryList({"event*"},QDir::System);}
bool has(const quint8 *bits,int n) {return bits[n/8]>>(n%8)&1;}
// Something that a person at this seat types, points or draws with. Not a power
// button, the keys of a headset or a gamepad, and nothing of the viewer.
bool person(int fd,const QString &event) {
    quint8 kinds[EV_MAX/8+1]{},keys[KEY_MAX/8+1]{};
    char name[80]{};
    input_id id{};
    if (::ioctl(fd,EVIOCGBIT(0,sizeof kinds),kinds)<0 || !has(kinds,EV_KEY) || ::ioctl(fd,EVIOCGBIT(EV_KEY,sizeof keys),keys)<0) return false;
    ::ioctl(fd,EVIOCGNAME(sizeof name-1),name);::ioctl(fd,EVIOCGID,&id);
    if (ofViewers(event,id.vendor==KernelHands::vendor && id.product==KernelHands::product?"FluxDesk ":name) || ofOtherSeat(event)) return false;
    for (const auto &[from,to]:{std::pair{KEY_ESC,KEY_SPACE},{BTN_MOUSE,BTN_TASK},{BTN_TOOL_PEN,BTN_TOOL_LENS},{BTN_TOUCH,BTN_STYLUS2}})
        for (int key=from;key<=to;++key) if (has(keys,key)) return true;
    return false;
}
class EvdevHold final : public Hold {
    struct One {int fd;bool escape=false;};
    QHash<QString,One> devices;
    QSet<QString> others; // Nothing for us.
    int watch=-1;
    // Lets the desktop know that a key went up which is down now, as it hears nothing from here on.
    static void lift(int fd) {
        quint8 down[KEY_MAX/8+1]{};
        if (::ioctl(fd,EVIOCGKEY(sizeof down),down)<0) return;
        bool any=false;
        const auto put=[fd](int type,int code){
            input_event e{};
            e.type=__u16(type);e.code=__u16(code);
            return ::write(fd,&e,sizeof e)==ssize_t(sizeof e);
        };
        for (int key=0;key<KEY_MAX;++key) if (has(down,key)) any|=put(EV_KEY,key);
        if (any) put(EV_SYN,SYN_REPORT);
    }
    bool take(QString *why) {
        bool all=true;
        for (const auto &name:events()) {
            if (devices.contains(name) || others.contains(name)) continue;
            const auto path=QFile::encodeName(QString(folder)+"/"+name);
            const int fd=::open(path.constData(),O_RDWR|O_NONBLOCK|O_CLOEXEC);
            if (fd<0) {
                if (errno==ENOENT || errno==ENODEV) continue;
                all=false;
                if (why) *why="no access to "+QString::fromLocal8Bit(path)+": "+Log::systemError(errno);
                continue;
            }
            if (!person(fd,name)) {others.insert(name);::close(fd);continue;}
            lift(fd);
            if (::ioctl(fd,EVIOCGRAB,1)<0) {
                const int error=errno;
                ::close(fd);
                if (error==ENODEV) continue;
                all=false;
                if (why) *why=QString::fromLocal8Bit(path)+" belongs to another program: "+Log::systemError(error);
                continue;
            }
            devices.insert(name,{fd});
        }
        return all;
    }
public:
    ~EvdevHold() override {
        for (const auto &d:std::as_const(devices)) {::ioctl(d.fd,EVIOCGRAB,0);::close(d.fd);}
        if (watch>=0) ::close(watch);
    }
    bool pressed() override {
        // Opening them tells. Nothing is taken yet.
        for (const auto &name:events()) {
            const int fd=::open(QFile::encodeName(QString(folder)+"/"+name).constData(),O_RDONLY|O_NONBLOCK|O_CLOEXEC);
            if (fd<0) continue;
            quint8 down[KEY_MAX/8+1]{};
            const bool any=person(fd,name) && ::ioctl(fd,EVIOCGKEY(sizeof down),down)>=0 && std::any_of(std::begin(down),std::end(down),[](quint8 b){return b!=0;});
            ::close(fd);
            if (any) return true;
        }
        return false;
    }
    bool begin(QString *why) override {
        watch=::inotify_init1(IN_NONBLOCK|IN_CLOEXEC);
        if (watch>=0) ::inotify_add_watch(watch,folder,IN_CREATE|IN_ATTRIB|IN_DELETE);
        return take(why);
    }
    bool step() override {
        input_event events[32];
        for (auto it=devices.begin();it!=devices.end();) {
            ssize_t size=0;
            while ((size=::read(it->fd,events,sizeof events))>0) for (size_t i=0;i<size_t(size)/sizeof *events;++i) {
                const auto &e=events[i];
                if (e.type!=EV_KEY || e.value==2) continue;
                if (e.value) touched=micros();
                if (e.code==KEY_ESC) it->escape=e.value;
            }
            if (size<0 && errno==ENODEV) {::close(it->fd);it=devices.erase(it);}
            else ++it;
        }
        const bool down=std::any_of(devices.cbegin(),devices.cend(),[](const One &d){return d.escape;});
        escape=!down?0:escape?escape:micros();
        // Devices that come and go. Their numbers are used again.
        alignas(inotify_event) char news[4096];
        bool changed=watch<0;
        while (watch>=0) {
            const auto size=::read(watch,news,sizeof news);
            if (size<=0) break;
            changed=true;
            for (ssize_t at=0;at<size;) {
                const auto *n=reinterpret_cast<const inotify_event *>(news+at);
                if (n->len && (n->mask&IN_DELETE)) others.remove(QString::fromLocal8Bit(n->name));
                at+=ssize_t(sizeof(inotify_event))+n->len;
            }
        }
        if (!changed) return true;
        // Which seat a device belongs to is known a moment after it is there.
        for (auto it=devices.begin();it!=devices.end();) {
            if (!ofOtherSeat(it.key())) {++it;continue;}
            ::ioctl(it->fd,EVIOCGRAB,0);::close(it->fd);
            others.insert(it.key());it=devices.erase(it);
        }
        // So is who may read it.
        QString why;
        for (int i=0;i<15;++i) {if (take(&why)) return true;usleep(20000);}
        qCWarning(lcInput).noquote()<<"A new device is not blocked:"<<why;
        return false;
    }
};
// One letter at a time. r greets whoever may have them. h asks for them, and y is
// yes, b that someone has them already and n no. Then a state comes every 100 ms:
// a for nothing, e while Escape is held and t after another key. o is over by Escape.
class ServiceHold final : public Hold {
    int fd=-1;
    qint64 heard=0;
    static char hear(int fd,int timeout) {
        pollfd wait{fd,POLLIN,0};
        char letter=0;
        return ::poll(&wait,1,timeout)>0 && ::read(fd,&letter,1)==1?letter:0;
    }
    static int open() {
        sockaddr_un at{};
        at.sun_family=AF_UNIX;
        const auto path=QFile::encodeName(holdSocket());
        if (path.size()>=qsizetype(sizeof at.sun_path)) return -1;
        memcpy(at.sun_path,path.constData(),size_t(path.size()));
        const int fd=::socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
        if (fd>=0 && (::connect(fd,reinterpret_cast<sockaddr *>(&at),sizeof at)<0 || hear(fd,1500)!='r')) {::close(fd);return -1;}
        return fd;
    }
public:
    ~ServiceHold() override {if (fd>=0) ::close(fd);}
    static bool there() {
        const int fd=open();
        if (fd>=0) ::close(fd);
        return fd>=0;
    }
    bool begin(QString *why) override {
        char answer=0;
        // The cover before this one may only just have let go of them.
        for (const auto end=micros()+2000000;;::usleep(50000)) {
            fd=open();
            // It waits for keys to go up first.
            answer=fd>=0 && ::send(fd,"h",1,MSG_NOSIGNAL)==1?hear(fd,5000):0;
            if (answer=='y') {
                ::fcntl(fd,F_SETFL,O_NONBLOCK);
                heard=micros();
                return true;
            }
            if (answer!='b' || micros()>end) break;
            ::close(std::exchange(fd,-1));
        }
        if (why) *why=fd<0?"the service from before sign-in does not run, or does not serve the person at the screen now. Set it up under Settings, Startup and sign-in.":
                      answer=='b'?"another program has the devices already.":answer=='n'?"the service from before sign-in could not take the devices. Its journal says why.":
                      "the service from before sign-in did not answer.";
        return false;
    }
    bool step() override {
        char state[64];
        ssize_t size=0;
        while ((size=::read(fd,state,sizeof state))>0) {
            heard=micros();
            for (ssize_t i=0;i<size;++i) {
                if (state[i]=='o') {ended=true;return true;}
                if (state[i]=='t') touched=heard;
                if (state[i]=='e') {if (!escape) escape=touched=heard;}
                else escape=0;
            }
        }
        if (size==0) return false; // It ended, and everything works again.
        return micros()-heard<3000000;
    }
};
}
QString placeOf(const QString &event) {return QFileInfo("/sys/class/input/"+event).canonicalFilePath();}
bool ofViewers(const QString &event,const char *name) {
    // A keyboard can call itself what it likes, but not where the kernel has it.
    const auto at=placeOf(event);
    return at.contains("/vhci_hcd") || (!qstrncmp(name,"FluxDesk ",9) && at.contains("/devices/virtual/input/"));
}
bool evdevPossible() {
    const auto names=events();
    return !names.isEmpty() && std::all_of(names.begin(),names.end(),[](const QString &name){
        return ofOtherSeat(name) || ::access(QFile::encodeName(QString(folder)+"/"+name).constData(),R_OK|W_OK)==0;
    });
}
std::unique_ptr<Hold> evdevHold() {return std::make_unique<EvdevHold>();}
static QString elsewhere;
void useHoldSocket(const QString &place) {elsewhere=place;}
QString holdSocket() {
    if (!elsewhere.isEmpty()) return elsewhere;
    // Beside the store of that service, see Places in loginwindow.h.
    auto name=QString::fromUtf8(brand::name).toLower();
    name.removeIf([](QChar c){return !(c.isLetterOrNumber() && c.unicode()<128);});
#ifdef FLUX_LITE
    name+="-lite";
#endif
    return "/var/lib/"+(name.isEmpty()?QString("remote-desktop"):name)+"/hold";
}
bool servicePossible() {return ServiceHold::there();}
bool serviceInstallable() {
    // See available() in loginlinux.cpp.
    return QFile::exists("/run/systemd/system") && !QFile::exists("/.flatpak-info") && qEnvironmentVariableIsEmpty("APPIMAGE");
}
std::unique_ptr<Hold> serviceHold() {return std::make_unique<ServiceHold>();}
}
