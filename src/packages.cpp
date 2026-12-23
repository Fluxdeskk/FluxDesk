#include "packages.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#ifdef Q_OS_WIN
#include <windows.h>
#include <shlobj.h>
#else
#include <unistd.h>
#endif

namespace flux::Packages {
namespace {
QRegularExpression exact(const QString &pattern) {return QRegularExpression(QRegularExpression::anchoredPattern(pattern));}
// The same rules as team/jobs.py. Every name starts with a letter or digit.
const QHash<QString,QRegularExpression> names{
    {"winget",exact("[A-Za-z0-9][A-Za-z0-9.+_-]{0,127}")},
    {"brew",exact("(?:[a-z0-9][a-z0-9_-]{0,63}/[a-z0-9][a-z0-9_-]{0,63}/)?[a-z0-9][a-z0-9@._+-]{0,99}")},
    {"apt",exact("[a-z0-9][a-z0-9+.-]{1,99}")},
    {"dnf",exact("[A-Za-z0-9][A-Za-z0-9._+-]{0,99}")},
    {"flatpak",exact("[A-Za-z][A-Za-z0-9_-]{0,63}(?:\\.[A-Za-z0-9_-]{1,63}){2,7}")}};
const QRegularExpression fileName=exact("[A-Za-z0-9][A-Za-z0-9._-]{0,127}"),digest=exact("[0-9a-f]{64}"),
                         remote=exact("[A-Za-z0-9][A-Za-z0-9._-]{0,63}"),jobId=exact("[a-z0-9][a-z0-9._-]{0,63}");
std::function<QString(const QString &)> locator;
bool whole(const QJsonValue &value,int low,int high) {
    return value.isDouble() && value.toDouble()==double(value.toInt()) && value.toInt()>=low && value.toInt()<=high;
}
QJsonObject find(const QJsonValue &list,const QString &id) {
    for (const auto &item:list.toArray()) if (item.toObject()["id"].toString()==id) return item.toObject();
    return {};
}
}

QString platform(const QString &manager) {
    static const QHash<QString,QString> platforms{{"winget","windows"},{"msi","windows"},{"pkg","macos"},{"brew","macos"},
                                                  {"apt","linux"},{"dnf","linux"},{"flatpak","linux"}};
    return platforms.value(manager);
}
bool filed(const QString &manager) {return manager=="msi" || manager=="pkg";}

QString check(const QJsonObject &entry) {
    static const QSet<QString> fields{"id","title","manager","timeout","package","file","sha256","action","cask","source","remote","approval"};
    const QString invalid="The signed package entry is not valid.";
    for (auto it=entry.begin();it!=entry.end();++it) if (!fields.contains(it.key())) return invalid;
    if (entry.contains("action") && !entry["action"].isString()) return invalid;
    const auto manager=entry["manager"].toString(),action=entry["action"].toString("install");
    if (!jobId.match(entry["id"].toString()).hasMatch() || platform(manager).isEmpty() || !whole(entry["timeout"],1,7200)
        || (action!="install" && action!="upgrade") || (action=="upgrade" && filed(manager))) return invalid;
    if (filed(manager)) {
        const auto file=entry["file"].toString();
        if (entry.contains("package") || !fileName.match(file).hasMatch() || !file.toLower().endsWith("."+manager)
            || !digest.match(entry["sha256"].toString()).hasMatch()) return invalid;
    } else if (entry.contains("file") || entry.contains("sha256") || !names[manager].match(entry["package"].toString()).hasMatch()) {
        return invalid;
    }
    if (entry.contains("cask") && !(entry["cask"].isBool() && (!entry["cask"].toBool() || manager=="brew"))) return invalid;
    const auto source=entry["source"].toString();
    if (entry.contains("source") && !(manager=="winget" && (source=="winget" || source=="msstore"))) return invalid;
    if (entry.contains("remote") && !(manager=="flatpak" && remote.match(entry["remote"].toString()).hasMatch())) return invalid;
    if (manager=="flatpak" && action=="install" && !entry.contains("remote")) return invalid;
    return {};
}

QList<Command> commands(const QJsonObject &entry,const QString &file,bool root,QString *problem) {
    const auto manager=entry["manager"].toString(),action=entry["action"].toString("install"),name=entry["package"].toString();
    auto tool=[problem](const QString &program) {
        const auto path=locate(program);
        if (path.isEmpty() && problem->isEmpty()) *problem=program+" is not available on this device.";
        return path;
    };
    // sudo -n fails at once instead of asking for a password, so a user-level FluxDesk installs system
    // packages only where an administrator allowed exactly that in sudoers.
    auto elevated=[&](Command command) {
        if (root) return command;
        command.arguments.prepend(command.program);
        command.arguments.prepend("-n");
        command.program=tool("sudo");
        return command;
    };
    QList<Command> list;
    if (manager=="winget") {
        Command command{tool("winget"),{action,"--id",name,"--exact","--silent","--accept-package-agreements","--accept-source-agreements"},{}};
        if (entry.contains("source")) command.arguments<<"--source"<<entry["source"].toString();
        list<<command;
    } else if (manager=="msi") {
        list<<Command{tool("msiexec"),{"/i",QDir::toNativeSeparators(file),"/qn","/norestart"},{}};
    } else if (manager=="pkg") {
        list<<elevated({tool("installer"),{"-pkg",file,"-target","/"},{}});
    } else if (manager=="brew") {
        if (root) {*problem="Homebrew does not run as root.";return {};}
        Command command{tool("brew"),{action},{{"HOMEBREW_NO_ENV_HINTS","1"},{"NONINTERACTIVE","1"}}};
        if (entry["cask"].toBool()) command.arguments<<"--cask";
        command.arguments<<name;
        list<<command;
    } else if (manager=="apt") {
        const QHash<QString,QString> quiet{{"DEBIAN_FRONTEND","noninteractive"}};
        list<<elevated({tool("apt-get"),{"update","-q"},quiet});
        Command command{tool("apt-get"),{"install","-y","-q"},quiet};
        if (action=="upgrade") command.arguments<<"--only-upgrade";
        command.arguments<<name;
        list<<elevated(command);
    } else if (manager=="dnf") {
        list<<elevated({tool("dnf"),{action,"-y","-q",name},{}});
    } else if (manager=="flatpak") {
        // A system-wide flatpak asks polkit for a password, so a user-level FluxDesk installs for the user.
        const QString scope=root?"--system":"--user";
        list<<(action=="install"?Command{tool("flatpak"),{"install",scope,"-y","--noninteractive",entry["remote"].toString(),name},{}}
                                :Command{tool("flatpak"),{"update",scope,"-y","--noninteractive",name},{}});
    }
    if (list.isEmpty() && problem->isEmpty()) *problem="Unknown package manager.";
    return problem->isEmpty()?list:QList<Command>();
}

QString workflow(const QJsonObject &manifest,const QString &id,const QString &system,Workflow &flow) {
    const QString invalid="The signed workflow is not valid.";
    const auto entry=find(manifest["workflows"],id);
    if (entry.isEmpty()) return "The job does not match the signed library.";
    const auto steps=entry["steps"].toArray();
    if (entry.contains("onFailure") && !entry["onFailure"].isString()) return invalid;
    const auto failure=entry["onFailure"].toString("stop");
    if (steps.isEmpty() || steps.size()>20 || (failure!="stop" && failure!="continue")) return invalid;
    flow=Workflow{};
    flow.proceed=failure=="continue";
    bool maintenance=false;
    for (const auto &value:steps) {
        const auto step=value.toObject();
        Step item;
        item.job=step["job"].toString();item.args=step["args"].toObject();
        for (auto it=step.begin();it!=step.end();++it) if (it.key()!="job" && it.key()!="args") return invalid;
        if (step.contains("args") && !step["args"].isObject()) return invalid;
        if (item.job.startsWith("builtin:")) {
            if (!item.args.isEmpty()) return invalid;
            item.type="builtin";
        } else if (const auto script=find(manifest["entries"],item.job);!script.isEmpty()) {
            const auto kind=script["kind"].toString();
            if ((kind!="diagnostic" && kind!="maintenance") || !whole(script["timeout"],1,3600)) return invalid;
            if (!script["platforms"].toArray().contains(system)) return "A workflow step does not support this platform.";
            item.type="script";item.entry=script;item.timeout=script["timeout"].toInt();
            maintenance|=kind=="maintenance";
        } else if (const auto package=find(manifest["packages"],item.job);!package.isEmpty()) {
            if (const auto problem=check(package);!problem.isEmpty()) return problem;
            if (!item.args.isEmpty()) return invalid;
            if (platform(package["manager"].toString())!=system) return "A workflow step does not support this platform.";
            item.type="package";item.entry=package;item.timeout=package["timeout"].toInt();
            maintenance=true;
        } else {
            return "A workflow step is not in the signed library.";
        }
        flow.steps<<item;
    }
    flow.kind=maintenance?"maintenance":"diagnostic";
    return {};
}

bool administrator() {
#ifdef Q_OS_WIN
    return false;  // Windows installers ask for elevation themselves or fail. Nothing wraps them.
#else
    return ::geteuid()==0;
#endif
}

void setLocator(std::function<QString(const QString &)> find) {locator=std::move(find);}
QString locate(const QString &tool) {
    if (locator) return locator(tool);
#ifdef Q_OS_WIN
    // Folders from Windows, not %SystemRoot% or %LOCALAPPDATA%, which whoever starts FluxDesk
    // chooses. Nothing runs when Windows cannot tell, and PATH is never searched.
    if (tool=="msiexec") {
        wchar_t folder[MAX_PATH]{};
        const auto size=GetSystemDirectoryW(folder,MAX_PATH);
        return size && size<MAX_PATH?QDir(QString::fromWCharArray(folder,int(size))).filePath("msiexec.exe"):QString();
    }
    if (tool=="winget") {
        // App Installer adds winget as a per-user alias.
        PWSTR local=nullptr;
        QString path;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local)))
            path=QDir(QString::fromWCharArray(local)).filePath("Microsoft/WindowsApps/winget.exe");
        CoTaskMemFree(local);
        return QFileInfo::exists(path)?path:QString();
    }
    return {};
#else
    // Fixed system locations only, never a search of PATH.
    static const QHash<QString,QStringList> places{
        {"installer",{"/usr/sbin/installer"}},{"sudo",{"/usr/bin/sudo"}},{"apt-get",{"/usr/bin/apt-get"}},
        {"dnf",{"/usr/bin/dnf"}},{"flatpak",{"/usr/bin/flatpak"}},
        {"brew",{"/opt/homebrew/bin/brew","/usr/local/bin/brew","/home/linuxbrew/.linuxbrew/bin/brew"}}};
    for (const auto &path:places.value(tool)) if (QFileInfo(path).isExecutable()) return path;
    return {};
#endif
}
}
