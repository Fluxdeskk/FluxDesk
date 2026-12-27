#include "linuxseat.h"
#include "loginwindow.h"
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <algorithm>
#include <cstdlib>
#include <dlfcn.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace flux::Seat {
namespace {
// The library of the login manager. It is there on every system that has one.
void *library() {
    static auto *found=[]{
        auto *lib=dlopen("libsystemd.so.0",RTLD_NOW|RTLD_LOCAL);
        return lib?lib:dlopen("libelogind.so.0",RTLD_NOW|RTLD_LOCAL);
    }();
    return found;
}
QByteArray text(const char *name,const char *session) {
    const auto ask=reinterpret_cast<int(*)(const char *,char **)>(library()?dlsym(library(),name):nullptr);
    char *value=nullptr;
    if (!ask || ask(session,&value)<0 || !value) return {};
    const QByteArray result(value);
    std::free(value);
    return result;
}
// Nothing for what the person's own service manager started.
QByteArray sessionOf(pid_t process) {
    const auto ask=reinterpret_cast<int(*)(pid_t,char **)>(library()?dlsym(library(),"sd_pid_get_session"):nullptr);
    char *id=nullptr;
    if (!ask || ask(process,&id)<0 || !id) return {};
    const QByteArray result(id);
    std::free(id);
    return result;
}
}
Session now() {
    Session result;
    if (!library()) return result;
    const auto active=reinterpret_cast<int(*)(const char *,char **,uid_t *)>(dlsym(library(),"sd_seat_get_active"));
    char *id=nullptr;
    uid_t person=0;
    if (!active || active("seat0",&id,&person)<0 || !id) return result;
    result.id=id;std::free(id);
    result.person=person;
    result.type=text("sd_session_get_type",result.id.constData());
    result.kind=text("sd_session_get_class",result.id.constData());
    return result;
}
bool appRuns(uid_t person,const QStringList &programs,const QByteArray &session) {
    const auto own=::getpid();
    for (const auto &entry:QDir("/proc").entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        bool number=false;
        const auto pid=entry.toInt(&number);
        if (!number || pid==own) continue;
        struct stat st{};
        if (::stat(("/proc/"+entry).toLatin1().constData(),&st) || st.st_uid!=person) continue;
        // Its file is a secret between that person and root with more rights than the
        // service has. The name is not, and Linux keeps the first 15 characters of it.
        QFile name("/proc/"+entry+"/comm");
        if (!name.open(QIODevice::ReadOnly)) continue;
        const auto short_=QString::fromLocal8Bit(name.read(64)).trimmed();
        if (std::none_of(programs.begin(),programs.end(),[&](const QString &p){return p.left(15)==short_;})) continue;
        // The same program also serves AI agents and SSH, without a window and for as long as those run.
        QFile line("/proc/"+entry+"/cmdline");
        const auto first=line.open(QIODevice::ReadOnly)?line.read(8192).split('\0').value(1):QByteArray();
        if (first=="--mcp" || first=="--ssh-proxy" || first.startsWith("--login-window")) continue;
        if (session.isEmpty() || sessionOf(pid)==session) return true;
    }
    return false;
}
bool atScreen() {
    const auto active=reinterpret_cast<int(*)(const char *)>(library()?dlsym(library(),"sd_session_is_active"):nullptr);
    auto mine=sessionOf(0);
    if (mine.isEmpty()) {
        // Started by the desktop through the person's service manager, which
        // belongs to no session. Then it is that of their desktop.
        const auto display=reinterpret_cast<int(*)(uid_t,char **)>(library()?dlsym(library(),"sd_uid_get_display"):nullptr);
        char *id=nullptr;
        if (display && display(getuid(),&id)>=0 && id) mine=id;
        std::free(id);
    }
    return !active || mine.isEmpty() || active(mine.constData())!=0;
}
Kernel::Layout layout(const Session &session) {
    if (!session.desktop()) return {};
    // The first one is a file of whoever sits there. Root must neither wait for
    // it nor follow it elsewhere, and takes only what can be the name of a layout.
    const auto value=[](const QString &path,uid_t owner,const QByteArray &group,const QByteArray &key)->QString {
        const auto data=LoginWindow::readOwned(path,owner,false,65536);
        if (!data) return {};
        bool inside=group.isEmpty();
        for (auto line:data->split('\n')) {
            line=line.trimmed();
            if (line.startsWith('[')) inside=group.isEmpty() || line=="["+group+"]";
            else if (inside && line.startsWith(key+"=")) return QString::fromUtf8(line.mid(key.size()+1));
        }
        return {};
    };
    const auto *person=getpwuid(session.person);
    if (!person) return {};
    // KDE keeps it with the person's settings, GNOME tells the sign-in screen.
    const auto home=QString::fromLocal8Bit(person->pw_dir);
    const auto named=[](const QString &layout,const QString &variant)->Kernel::Layout {
        static const QRegularExpression name("\\A[A-Za-z0-9_-]{1,32}\\z");
        if (!name.match(layout).hasMatch() || (!variant.isEmpty() && !name.match(variant).hasMatch())) return {};
        return {layout,variant};
    };
    const auto kde=[&](const char *key){return value(home+"/.config/kxkbrc",session.person,"Layout",key);};
    if (const auto list=kde("LayoutList");!list.isEmpty() && kde("Use")!="false") return named(list.section(',',0,0),kde("VariantList").section(',',0,0));
    const auto xkb=value("/var/lib/AccountsService/users/"+QString::fromLocal8Bit(person->pw_name),0,"InputSource0","xkb");
    return named(xkb.section('+',0,0),xkb.section('+',1));
}
}
