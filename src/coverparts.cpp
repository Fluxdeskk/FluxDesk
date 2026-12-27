#include "coverparts.h"
#include "brandinfo.h"
#include "endlock.h"
#include "evdevhold.h"
#include "language.h"
#include "log.h"
#include "model.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <cerrno>
#include <csignal>
#include <poll.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef FLUX_X11_ONLY
#include <QDBusConnection>
#include <QDBusMessage>
#endif
extern char **environ;

namespace flux {
namespace {
QString shown(const QString &who) {
    QString name;
    int count=0;
    for (const char32_t c:who.toUcs4()) {
        const auto kind=QChar::category(c);
        if (!QChar::isPrint(c) || kind==QChar::Separator_Line || kind==QChar::Separator_Paragraph) continue;
        name+=QString::fromUcs4(&c,1);
        if (++count==60) break;
    }
    return name.trimmed();
}
}
QStringList coverLines(const QString &who,bool everything,int countdown) {
    const auto name=shown(who);
    const auto first=name.isEmpty()?tr("This computer is in use from another device."):tr("%1 uses this computer from another device.").arg(name);
    if (everything) return {first,countdown?tr("Keep holding. The session ends in %1.").arg(countdown):tr("To end the session and lock this computer, hold Esc for three seconds.")};
    return {first,countdown?tr("Keep holding. They work again in %1.").arg(countdown):
        tr("The keyboard and mouse here are blocked. Hold Esc for three seconds to use them again.")};
}
QImage coverSign(const QStringList &lines,QSize area,bool everything) {
    const int unit=qBound(12,qMin(area.width(),area.height())/54,40);
    const QSize size=everything?area:QSize(qMin(area.width()*9/10,unit*56),unit*5);
    QImage image(size.expandedTo({1,1}),QImage::Format_RGB32);
    image.fill(everything?Qt::black:QColor(17,19,23));
    if (lines.isEmpty()) return image;
    QPainter p(&image);
    p.setRenderHint(QPainter::TextAntialiasing);
    // Move a little every minute, so that nothing burns into the panel.
    const int drift=everything?int(QDateTime::currentSecsSinceEpoch()/60%5-2)*unit:0;
    int y=everything?(image.height()-unit*4)/2-drift:unit*4/5;
    for (int i=0;i<lines.size();++i) {
        QFont font=QGuiApplication::font();
        font.setPixelSize(unit);font.setWeight(i?QFont::Normal:QFont::DemiBold);
        p.setFont(font);p.setPen(everything?QColor(i?96:150,i?100:154,i?108:160):QColor(i?178:255,i?185:255,i?196:255));
        const QRect row(unit+drift,y,image.width()-2*unit,unit*3/2);
        p.drawText(row,Qt::AlignCenter|Qt::TextSingleLine,QFontMetrics(font).elidedText(lines[i],Qt::ElideRight,row.width()));
        y+=unit*(everything?5:4)/2-unit/2;
    }
    return image;
}
namespace {
struct Way {
    std::function<std::unique_ptr<Hold>()> hold;
    std::function<std::unique_ptr<Shade>()> shade;
    std::function<std::unique_ptr<Sign>(const QString &)> sign;
};
// What this computer has for it now. `setup` tells that only the service is missing.
std::optional<Way> way(Cover::Style style,QString *why,bool *setup=nullptr) {
    Way w;
#ifndef FLUX_X11_ONLY
    // The service before sign-in shows the screen itself, and nothing there makes it dark.
    const bool bare=!qobject_cast<QGuiApplication *>(QCoreApplication::instance()) || QGuiApplication::platformName()=="offscreen";
    if (bare || waylandDesktop()) {
        if (style==Cover::Dark) {
            QString first;
            if (bare) {if (why) *why="nobody is signed in.";return {};}
            if (gnomeShadePossible(&first)) {w.shade=&gnomeShade;w.sign=&noteSign;}
            else if (wlrShadePossible()) {w.shade=&wlrShade;w.sign=layerSignPossible()?&layerSign:&noteSign;}
            else {
                // Plasma can leave black windows out of what it shares. But its
                // Overview, the list for Alt+Tab and some menus come above them,
                // and then people in front of it see what the viewer sees.
                if (why) *why=!first.isEmpty()?first:qgetenv("XDG_CURRENT_DESKTOP").toUpper().contains("KDE")?
                    "on Wayland, KDE Plasma can show windows above anything that would cover them.":
                    "this desktop has no way to darken a monitor without viewers seeing it.";
                return {};
            }
        } else if (!bare) w.sign=layerSignPossible()?&layerSign:&noteSign;
        if (evdevPossible()) w.hold=&evdevHold;
        else if (servicePossible()) w.hold=&serviceHold;
        else {
            if (setup) *setup=true;
            if (why) *why="only the system can block a keyboard on Wayland. The service from before sign-in does it once it is set up.";
            return {};
        }
        return w;
    }
#endif
    if (!x11HoldPossible(why) || (style==Cover::Dark && !x11ShadePossible(why))) return {};
    w.hold=&x11Hold;w.shade=&x11Shade;w.sign=&x11Sign;
    return w;
}
bool screenLocked() {
#ifndef FLUX_X11_ONLY
    for (const auto &[name,path]:{std::pair{"org.freedesktop.ScreenSaver","/org/freedesktop/ScreenSaver"},std::pair{"org.freedesktop.ScreenSaver","/ScreenSaver"},std::pair{"org.gnome.ScreenSaver","/org/gnome/ScreenSaver"}}) {
        const auto answer=QDBusConnection::sessionBus().call(QDBusMessage::createMethodCall(name,path,name,"GetActive"),QDBus::Block,500);
        if (answer.type()==QDBusMessage::ReplyMessage && answer.arguments().value(0).toBool()) return true;
    }
#endif
    // Others lock with a program of their own, which tells the login manager.
    QProcess ask;
    ask.start("loginctl",{"show-session","auto","-p","LockedHint","--value"});
    return ask.waitForFinished(1000) && ask.readAllStandardOutput().trimmed()=="yes";
}
}
bool coverPossible(Cover::Style style,QString *why) {return way(style,why).has_value();}
bool coverNeedsSetup(Cover::Style style) {
    bool only=false;
    return !way(style,nullptr,&only) && only && serviceInstallable();
}
std::optional<CoverParts> coverParts(const QString &who,Cover::Style style,QString *why) {
    const auto w=way(style,why);
    if (!w) return {};
    CoverParts parts;
    parts.hold=w->hold;parts.shade=w->shade;
    if (w->sign) parts.sign=[make=w->sign,who]{return make(who);};
    parts.lock=[]{EndLock::lock();};
    // Asking takes a few milliseconds, and nothing waits for it.
    parts.locked=[last=qint64(0),is=false]() mutable {
        if (micros()-last>200000) {is=screenLocked();last=micros();}
        return is;
    };
    parts.guard=&guardLight;
    return parts;
}
namespace {
// Beside the other files of this session, and gone with it, as the tables are.
QString keptPath() {
    auto name=QCoreApplication::applicationName().toLower();
    name.removeIf([](QChar c){return !(c.isLetterOrNumber() && c.unicode()<128);});
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)+"/"+name+"-cover.json";
}
bool putBack(const QJsonObject &before) {
    const auto kind=before.value("kind").toString();
    if (kind=="x11") return x11PutBack(before);
#ifndef FLUX_X11_ONLY
    if (kind=="gnome") return gnomePutBack(before);
#endif
    return false;
}
struct Guard final : Keeper { // The app's end of it.
    int fd=-1;
    pid_t process=0;
    bool started=false;
    ~Guard() override {
        // Without that word it brings the light back itself.
        if (fd>=0) {
            if (done || !started) {[[maybe_unused]] const auto told=::send(fd,"done\n",5,MSG_NOSIGNAL);}
            ::shutdown(fd,SHUT_WR);
        }
        // It ends right away, or soon.
        for (int i=0;process>0 && i<100;++i) {
            if (::waitpid(process,nullptr,WNOHANG)) break;
            ::usleep(10000);
        }
        if (fd>=0) ::close(fd);
        if (done || !started) QFile::remove(keptPath());
    }
};
}
// Starts it with this command line. Nothing if it does not answer.
static std::shared_ptr<Guard> startGuard(QList<QByteArray> words,const QByteArray &line) {
    auto guard=std::make_shared<Guard>();
    int ends[2];
    if (::socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,ends)) return {};
    guard->fd=ends[0];
    words<<"--cover-guard";
    QList<char *> arguments;
    for (auto &w:words) arguments.append(w.data());
    arguments.append(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawnattr_t about;
    posix_spawn_file_actions_init(&files);posix_spawnattr_init(&about);
    posix_spawn_file_actions_adddup2(&files,ends[1],0);posix_spawn_file_actions_adddup2(&files,ends[1],1);
    // What ends the app from a terminal does not reach it.
    posix_spawnattr_setflags(&about,POSIX_SPAWN_SETSID);
    const int error=::posix_spawnp(&guard->process,arguments[0],&files,&about,arguments.data(),environ);
    posix_spawn_file_actions_destroy(&files);posix_spawnattr_destroy(&about);
    ::close(ends[1]);
    if (error) {
        guard->process=0;
        qCInfo(lcInput).noquote()<<"Could not start"<<words.first()<<"for the process that looks after the displays:"<<Log::systemError(error);
        return {};
    }
    bool well=true;
    for (qsizetype at=0;well && at<line.size();) {
        const auto sent=::send(guard->fd,line.constData()+at,size_t(line.size()-at),MSG_NOSIGNAL);
        well=sent>0;at+=qMax<ssize_t>(sent,0);
    }
    pollfd wait{guard->fd,POLLIN,0};
    char ready[8]{};
    if (well && ::poll(&wait,1,6000)>0 && ::read(guard->fd,ready,sizeof ready)>=5 && !strncmp(ready,"ready",5)) {guard->started=true;return guard;}
    ::kill(guard->process,SIGKILL);
    return {};
}
std::shared_ptr<Keeper> guardLight(const QJsonObject &before) {
    if (before.isEmpty()) return std::make_shared<Keeper>(); // It comes back by itself.
    auto text=before;
    text["pid"]=int(::getpid());
    const auto line=QJsonDocument(text).toJson(QJsonDocument::Compact)+"\n";
    const auto keep=[&line]{
        QSaveFile file(keptPath());
        const bool well=file.open(QIODevice::WriteOnly) && file.setPermissions(QFile::ReadOwner|QFile::WriteOwner) && file.write(line)==line.size() && file.commit();
        if (!well) qCWarning(lcInput).noquote()<<"Could not write how the displays were:"<<file.errorString();
        return well;
    };
    const auto image=qgetenv("APPIMAGE");
    const auto own=QFile::encodeName(QFile::symLinkTarget("/proc/self/exe"));
    QList<QList<QByteArray>> ways;
    // Programs in a Flatpak end together. This starts another one beside them.
    if (QFile::exists("/.flatpak-info")) ways<<QList<QByteArray>{"flatpak-spawn",own};
    else {
        // When memory runs out, systemd ends everything that belongs to a
        // program at once. In a group of its own the guard is not a part of it.
        const auto program=image.isEmpty()?own:image;
        if (QFile::exists(QFile::decodeName(program)) && !QStandardPaths::findExecutable("systemd-run").isEmpty())
            ways<<QList<QByteArray>{"systemd-run","--user","--scope","--quiet","--collect",program};
        ways<<QList<QByteArray>{image.isEmpty()?QByteArray("/proc/self/exe"):image};
    }
    for (const auto &words:std::as_const(ways)) {
        // One that does not start removes the file as well.
        if (!keep()) return {};
        if (auto guard=startGuard(words,line)) return guard;
    }
    qCWarning(lcInput)<<"The process that looks after the displays does not answer.";
    return {};
}
int guardCover() {
    // Whoever ends every process of that name wants the light back, too.
    ::prctl(PR_SET_NAME,"light-guard");
    for (const int s:{SIGINT,SIGHUP,SIGTERM,SIGPIPE}) ::signal(s,SIG_IGN);
    QByteArray text;
    char part[4096];
    bool told=false;
    QJsonObject before;
    for (;;) {
        const auto size=::read(0,part,sizeof part);
        if (size<0 && errno==EINTR) continue;
        if (size<=0) break;
        text.append(part,size);
        if (text.size()>4*1024*1024) return 1;
        if (!told && text.contains('\n')) {
            const auto at=text.indexOf('\n');
            before=QJsonDocument::fromJson(text.left(at)).object();
            text.remove(0,at+1);told=true;
            if (before.isEmpty() || ::write(1,"ready\n",6)!=6) return 1;
        }
        if (told && text.contains("done")) return 0;
    }
    if (!told) return 1;
    // The desktop may be busy with its monitors just now.
    bool well=putBack(before);
    for (int i=0;i<20 && !well;++i) {::usleep(500000);well=putBack(before);}
    if (well) QFile::remove(keptPath());
    return well?0:1;
}
void repairCover() {
    QFile file(keptPath());
    if (!file.open(QIODevice::ReadOnly)) return;
    const auto before=QJsonDocument::fromJson(file.read(4*1024*1024)).object();
    file.close();
    // Its program may still run, such as one of another version.
    const auto pid=before.value("pid").toInt();
    if (pid>0 && pid!=int(::getpid()) && !::kill(pid,0) && QFile::symLinkTarget(QString("/proc/%1/exe").arg(pid))==QFile::symLinkTarget("/proc/self/exe")) return;
    const auto shows=qgetenv("DISPLAY");
    qCWarning(lcInput)<<"An earlier run ended while the displays were dark for privacy mode."<<(putBack(before)?"They are bright again.":"They could not be made bright.");
    qputenv("DISPLAY",shows);
    file.remove();
}
}
