#include "managed.h"
#include "log.h"
#include "secretstore.h"
#include "team.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QScreen>
#include <QSet>
#include <QSettings>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>
#include <QUuid>
#include <QtConcurrentRun>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <mutex>
#include <optional>
#ifdef Q_OS_MACOS
#include <sys/sysctl.h>
#endif
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace flux {
namespace {
constexpr qint64 mib=1024*1024;
constexpr int outputLimit=65536;
const QRegularExpression keyPattern("^[A-Za-z0-9_-]{43}$"),hexDigest("^[0-9a-f]{64}$");
// Profile keys with a local setting. Keys this version does not know are reported as errors.
const QList<std::pair<QString,QString>> localSettings{{"allowInternet","publicRelays"},{"history","saveActivity"},
    {"recordingIndex","indexRecordings"},{"archiveRecordings","archiveRecordings"},{"recordSessions","recordSessions"}};
// Choices a person makes for each share or device. A profile can only take them away, with a locked false.
const QStringList grants{"savedAccess","fileSharing","clipboardSync","personal"};
// This process put the profile's relays into its own environment at startup.
bool relaysStarted=false;
// One HTTPS origin, the only form FLUXDESK_RELAY_URL and the transport accept. Empty if invalid.
QString relayOrigin(const QJsonValue &value) {
    const auto text=value.toString();
    QUrl url(text,QUrl::StrictMode);
    if (text.size()>300 || text!=text.trimmed() || text.contains(',') || !url.isValid() || url.scheme()!="https" || url.host().isEmpty()
        || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() || (!url.path().isEmpty() && url.path()!="/")) return {};
    url.setPath({});
    return url.toString(QUrl::FullyEncoded);
}

QString hex(const QByteArray &data) {return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());}
// The server accepts printable single-line text (Python str.isprintable) and counts code points.
QString clean(const QString &text,int max) {
    QString out;out.reserve(text.size());
    for (qsizetype i=0;i<text.size();++i) {
        char32_t c=text.at(i).unicode();
        if (QChar::isHighSurrogate(c) && i+1<text.size() && text.at(i+1).isLowSurrogate()) {
            c=QChar::surrogateToUcs4(text.at(i),text.at(i+1));
            ++i;
        }
        const auto kind=QChar::category(c);
        const bool printable=c==' ' || !(kind==QChar::Other_Control || kind==QChar::Other_Format || kind==QChar::Other_Surrogate
            || kind==QChar::Other_PrivateUse || kind==QChar::Other_NotAssigned || kind==QChar::Separator_Space
            || kind==QChar::Separator_Line || kind==QChar::Separator_Paragraph);
        if (!printable) out+=' ';
        else if (QChar::requiresSurrogates(c)) {out+=QChar(QChar::highSurrogate(c));out+=QChar(QChar::lowSurrogate(c));}
        else out+=QChar(c);
    }
    out=out.simplified();
    qsizetype end=0;
    for (int points=0;end<out.size() && points<max;++points) end+=out.at(end).isHighSurrogate() && end+1<out.size()?2:1;
    return out.left(end).trimmed();
}
QString capped(const QString &text,int bytes) {
    auto utf8=text.toUtf8();
    if (utf8.size()<=bytes) return text;
    utf8.truncate(bytes);
    while (!utf8.isEmpty() && (uchar(utf8.back())&0xC0)==0x80) utf8.chop(1);
    if (!utf8.isEmpty() && uchar(utf8.back())>=0xC0) utf8.chop(1);
    return QString::fromUtf8(utf8);
}
// Runs a local tool without a shell. Null on start failure, crash or timeout.
std::optional<QByteArray> tool(const QString &program,const QStringList &args,int timeout,int *code=nullptr,const QByteArray &input={}) {
    QProcess process;
    // Inventories repeat every 15 minutes, so each program's failure is logged once.
    const auto failed=[&program](const QString &why){
        static std::mutex lock;
        static QSet<QString> noted;
        const std::lock_guard guard(lock);
        if (!noted.contains(program)) {
            noted.insert(program);
            qCWarning(lcTeam).noquote()<<QString("Could not collect device information with %1: %2.").arg(program,why);
        }
        return std::nullopt;
    };
    if (input.isEmpty()) process.setStandardInputFile(QProcess::nullDevice());
    process.start(program,args,input.isEmpty()?QIODevice::ReadOnly:QIODevice::ReadWrite);
    if (!process.waitForStarted(5000)) return failed(process.errorString());
    if (!input.isEmpty()) {process.write(input);process.closeWriteChannel();}
    if (!process.waitForFinished(timeout)) {process.kill();process.waitForFinished(2000);return failed("no result within "+Log::duration(timeout));}
    if (process.exitStatus()!=QProcess::NormalExit) return failed("it crashed");
    if (code) *code=process.exitCode();
    auto out=process.readAllStandardOutput();
    if (out.size()>32*mib) return std::nullopt;
    return out;
}
QString platformName() {
#if defined(Q_OS_WIN)
    return "windows";
#elif defined(Q_OS_MACOS)
    return "macos";
#else
    return "linux";
#endif
}
void addSoftware(QJsonArray &list,const QString &name,const QString &version,const QString &publisher) {
    const auto title=clean(name,128);
    if (title.isEmpty() || list.size()>=3000) return;
    list.append(QJsonObject{{"name",title},{"version",clean(version,64)},{"publisher",clean(publisher,128)}});
}
#ifdef Q_OS_MACOS
QJsonValue flag(const std::optional<QByteArray> &out,const char *on,const char *off) {
    if (!out) return QJsonValue::Null;
    if (out->contains(on)) return true;
    if (out->contains(off)) return false;
    return QJsonValue::Null;
}
#endif
QJsonArray volumes(bool detail=false) {
    static const QList<QByteArray> virtualTypes{"tmpfs","devtmpfs","devfs","overlay","squashfs","autofs","nullfs","proc","sysfs","ramfs","efivarfs","fuse.portal"};
    QJsonArray list;
    for (const auto &volume:QStorageInfo::mountedVolumes()) {
        if (list.size()>=16 || !volume.isValid() || !volume.isReady() || volume.bytesTotal()<mib || virtualTypes.contains(volume.fileSystemType())) continue;
#ifdef Q_OS_MACOS
        // APFS system and helper volumes repeat the data volume's space.
        if (volume.rootPath()!="/" && !volume.rootPath().startsWith("/Volumes/")) continue;
#endif
        const qint64 total=qMin<qint64>(volume.bytesTotal()/mib,INT_MAX);
        QJsonObject disk{{"name",clean(QDir::toNativeSeparators(volume.rootPath()),64)},{"totalMiB",total},
                         {"freeMiB",qBound<qint64>(0,volume.bytesAvailable()/mib,total)}};
        if (detail) {disk["type"]=QString::fromLatin1(volume.fileSystemType());disk["readOnly"]=volume.isReadOnly();}
        list.append(disk);
    }
    return list;
}
// Keeps job output valid JSON under the result limit by dropping list entries.
QString fit(QJsonObject data,const QString &list) {
    auto rows=data[list].toArray();
    for (;;) {
        data[list]=rows;
        const auto text=QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Compact));
        if (text.toUtf8().size()<=outputLimit-64 || rows.isEmpty()) return text;
        while (rows.size()>qMax<qsizetype>(1,rows.size()*3/4)) rows.removeLast();
        if (rows.size()==1) rows={};
        data["truncated"]=true;
    }
}
#ifdef Q_OS_MACOS
QString sysctlText(const char *name) {
    size_t size=0;
    if (sysctlbyname(name,nullptr,&size,nullptr,0) || !size || size>4096) return {};
    QByteArray buffer(qsizetype(size),'\0');
    if (sysctlbyname(name,buffer.data(),&size,nullptr,0)) return {};
    return QString::fromUtf8(buffer.constData());
}
qint64 sysctlNumber(const char *name) {
    int64_t value=0;size_t size=sizeof value;
    return sysctlbyname(name,&value,&size,nullptr,0)?0:value;
}
void platformInventory(int sections,QJsonObject &hw,QJsonArray &software,QJsonObject &updates,QJsonObject &posture) {
    hw["cpu"]=clean(sysctlText("machdep.cpu.brand_string"),100);
    hw["memoryMiB"]=qBound(qint64(0),sysctlNumber("hw.memsize")/mib,qint64(INT_MAX));
    QStringList types;
    if (sections&Managed::Hardware) types<<"SPDisplaysDataType";
    if (sections&Managed::Updates) types<<"SPInstallHistoryDataType";
    if (sections&Managed::Software) types<<"SPApplicationsDataType";
    if (!types.isEmpty()) if (const auto out=tool("/usr/sbin/system_profiler",QStringList{"-json"}+types,120000)) {
        const auto profile=QJsonDocument::fromJson(*out).object();
        QJsonArray gpus;
        for (const auto &item:profile["SPDisplaysDataType"].toArray()) {
            const auto name=clean(item.toObject()["sppci_model"].toString(),100);
            if (!name.isEmpty() && gpus.size()<8 && !gpus.contains(name)) gpus.append(name);
        }
        if (sections&Managed::Hardware) hw["gpus"]=gpus;
        qint64 last=0;
        for (const auto &item:profile["SPInstallHistoryDataType"].toArray()) {
            const auto entry=item.toObject();
            const auto at=QDateTime::fromString(entry["install_date"].toString(),Qt::ISODate);
            if (entry["package_source"].toString()=="package_source_apple" && at.isValid()) last=qMax(last,at.toSecsSinceEpoch());
        }
        if (sections&Managed::Updates) updates["lastInstalled"]=qBound(qint64(0),last,qint64(INT_MAX));
        for (const auto &item:profile["SPApplicationsDataType"].toArray()) {
            const auto app=item.toObject();
            auto publisher=app["signed_by"].toArray().at(0).toString();
            publisher.remove(QRegularExpression("^(Developer ID Application|Apple Mac OS Application Signing): "));
            addSoftware(software,app["_name"].toString(),app["version"].toString(),publisher);
        }
    }
    if (sections&Managed::Updates) {
        updates["os"]="macOS";
        updates["build"]=clean(sysctlText("kern.osversion"),64);
        const QSettings system("/Library/Preferences/com.apple.SoftwareUpdate.plist",QSettings::NativeFormat);
        if (system.contains("AutomaticallyInstallMacOSUpdates")) updates["automatic"]=system.value("AutomaticallyInstallMacOSUpdates").toBool();
        // Listing pending updates contacts Apple, so only full reports and diagnostics ask for it.
        int code=-1;
        if (sections&Managed::Online)
            if (const auto out=tool("/usr/sbin/softwareupdate",{"--list"},60000,&code);out && !code) updates["pending"]=int(out->count("* Label:"));
    }
    if (sections&Managed::Posture) {
        posture["firewall"]=flag(tool("/usr/libexec/ApplicationFirewall/socketfilterfw",{"--getglobalstate"},10000),"enabled","disabled");
        posture["diskEncryption"]=flag(tool("/usr/bin/fdesetup",{"status"},10000),"FileVault is On","FileVault is Off");
    }
}
#elif defined(Q_OS_WIN)
// Each probe is optional: anything unavailable without elevation reports null.
const char *windowsProbe=R"(
[Console]::OutputEncoding=[Text.Encoding]::UTF8
$ErrorActionPreference='SilentlyContinue'
function Try-Get($block){try{& $block}catch{$null}}
$r=@{}
$cpu=Try-Get{Get-CimInstance Win32_Processor|Select-Object -First 1}
if($cpu){$r.cpu=[string]$cpu.Name}
$r.gpus=@(Try-Get{Get-CimInstance Win32_VideoController}|ForEach-Object{[string]$_.Name})
$r.disks=@(Try-Get{Get-CimInstance Win32_LogicalDisk -Filter 'DriveType=3'}|ForEach-Object{@{name=[string]$_.DeviceID;total=[int64]($_.Size/1MB);free=[int64]($_.FreeSpace/1MB)}})
$keys='HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*','HKLM:\Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*','HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*'
$r.software=@(Get-ItemProperty $keys|Where-Object{$_.DisplayName -and -not $_.SystemComponent}|ForEach-Object{@{name=[string]$_.DisplayName;version=[string]$_.DisplayVersion;publisher=[string]$_.Publisher}})
$fix=Try-Get{Get-HotFix|Where-Object{$_.InstalledOn}|Sort-Object InstalledOn -Descending|Select-Object -First 1}
if($fix){$r.lastInstalled=([DateTimeOffset]$fix.InstalledOn).ToUnixTimeSeconds()}
$au=Try-Get{(Get-ItemProperty 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\WindowsUpdate\AU').NoAutoUpdate}
if($null -ne $au){$r.automatic=($au -eq 0)}
$mp=Try-Get{Get-MpComputerStatus}
if($mp){$r.antivirus=[bool]($mp.AntivirusEnabled -and $mp.RealTimeProtectionEnabled);$r.antivirusName='Microsoft Defender'}
$fw=@(Try-Get{Get-NetFirewallProfile})
if($fw.Count){$r.firewall=(@($fw|Where-Object{$_.Enabled -eq 'False'}).Count -eq 0)}
$bl=Try-Get{Get-BitLockerVolume -MountPoint $env:SystemDrive}
if($bl){$r.encryption=([string]$bl.ProtectionStatus -eq 'On')}
$lock=Try-Get{(Get-ItemProperty 'HKCU:\Control Panel\Desktop').ScreenSaverIsSecure}
if($null -ne $lock){$r.screenLock=([string]$lock -eq '1')}
$r|ConvertTo-Json -Depth 4 -Compress
)";
// From Windows, not %SystemRoot%, which whoever starts FluxDesk chooses. Empty, so nothing runs, when it cannot tell.
QString system32(const QString &file) {
    wchar_t folder[MAX_PATH]{};
    const auto size=GetSystemDirectoryW(folder,MAX_PATH);
    return size && size<MAX_PATH?QDir(QString::fromWCharArray(folder,int(size))).filePath(file):QString();
}
QString powershell() {return system32("WindowsPowerShell/v1.0/powershell.exe");}
void platformInventory(int sections,QJsonObject &hw,QJsonArray &software,QJsonObject &updates,QJsonObject &posture) {
    const QSettings cpu("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",QSettings::NativeFormat);
    hw["cpu"]=clean(cpu.value("ProcessorNameString").toString(),100);
    MEMORYSTATUSEX memory{};memory.dwLength=sizeof memory;
    if (GlobalMemoryStatusEx(&memory)) hw["memoryMiB"]=qBound(qint64(0),qint64(memory.ullTotalPhys/mib),qint64(INT_MAX));
    if (sections&Managed::Updates) {
        updates["os"]="Windows";
        updates["build"]=clean(QSysInfo::kernelVersion().section('.',2),64);
    }
    if (!(sections&(Managed::Hardware|Managed::Software|Managed::Updates|Managed::Posture))) return;
    // Through its input, where security software can read what runs.
    const auto out=tool(powershell(),{"-NoProfile","-NonInteractive","-Command","-"},120000,nullptr,QByteArray(windowsProbe)+"\n\n");
    const auto probe=out?QJsonDocument::fromJson(*out).object():QJsonObject();
    if (sections&Managed::Hardware) {
        if (probe["cpu"].isString()) hw["cpu"]=clean(probe["cpu"].toString(),100);
        QJsonArray gpus,disks;
        for (const auto &gpu:probe["gpus"].toArray()) if (const auto name=clean(gpu.toString(),100);!name.isEmpty() && gpus.size()<8) gpus.append(name);
        for (const auto &item:probe["disks"].toArray()) {
            const auto d=item.toObject();const qint64 total=qBound(qint64(0),d["total"].toInteger(),qint64(INT_MAX));
            if (disks.size()<16 && total>0) disks.append(QJsonObject{{"name",clean(d["name"].toString(),64)},{"totalMiB",total},{"freeMiB",qBound<qint64>(0,d["free"].toInteger(),total)}});
        }
        hw["gpus"]=gpus;
        if (!disks.isEmpty()) hw["disks"]=disks;
    }
    for (const auto &item:probe["software"].toArray()) {
        const auto s=item.toObject();
        if (sections&Managed::Software) addSoftware(software,s["name"].toString(),s["version"].toString(),s["publisher"].toString());
    }
    if (sections&Managed::Updates) {
        updates["lastInstalled"]=qBound(qint64(0),probe["lastInstalled"].toInteger(),qint64(INT_MAX));
        if (probe["automatic"].isBool()) updates["automatic"]=probe["automatic"];
    }
    if (sections&Managed::Posture) {
        for (auto [from,to]:std::initializer_list<std::pair<const char *,const char *>>{{"firewall","firewall"},{"encryption","diskEncryption"},
                                                                                       {"antivirus","antivirus"},{"screenLock","screenLock"}})
            if (probe[from].isBool()) posture[to]=probe[from];
        posture["antivirusName"]=clean(probe["antivirusName"].toString(),64);
    }
}
#else
QString readText(const QString &path) {QFile file(path);return file.open(QIODevice::ReadOnly)?QString::fromUtf8(file.read(mib)):QString();}
QString field(const QString &text,const QString &key,QChar separator) {
    for (const auto &line:text.split('\n')) if (line.section(separator,0,0).trimmed()==key) return line.section(separator,1).trimmed();
    return {};
}
QString unquote(QString value) {
    if (value.size()>=2 && (value.startsWith('"') || value.startsWith('\'')) && value.back()==value.front()) value=value.mid(1,value.size()-2);
    return value;
}
QString program(const QString &name) {
    for (const auto *dir:{"/usr/bin/","/bin/","/usr/sbin/","/sbin/"}) if (QFileInfo(dir+name).isExecutable()) return dir+name;
    return {};
}
void platformInventory(int sections,QJsonObject &hw,QJsonArray &software,QJsonObject &updates,QJsonObject &posture) {
    hw["cpu"]=clean(field(readText("/proc/cpuinfo"),"model name",':'),100);
    hw["memoryMiB"]=qBound(qint64(0),field(readText("/proc/meminfo"),"MemTotal",':').section(' ',0,0).toLongLong()/1024,qint64(INT_MAX));
    if (sections&Managed::Software) {
        if (const auto dpkg=program("dpkg-query");!dpkg.isEmpty()) {
            if (const auto out=tool(dpkg,{"-W","-f=${Package}\t${Version}\t${Maintainer}\n"},60000))
                for (const auto &line:QString::fromUtf8(*out).split('\n')) addSoftware(software,line.section('\t',0,0),line.section('\t',1,1),line.section('\t',2));
        } else if (const auto rpm=program("rpm");!rpm.isEmpty()) {
            if (const auto out=tool(rpm,{"-qa","--qf","%{NAME}\t%{VERSION}-%{RELEASE}\t%{VENDOR}\n"},60000))
                for (const auto &line:QString::fromUtf8(*out).split('\n')) addSoftware(software,line.section('\t',0,0),line.section('\t',1,1),line.section('\t',2));
        }
    }
    if (sections&Managed::Updates) {
        const auto release=readText("/etc/os-release");
        updates["os"]=clean(unquote(field(release,"NAME",'=')),64);
        updates["version"]=clean(unquote(field(release,"VERSION_ID",'=')),32);
        updates["build"]=clean(QSysInfo::kernelVersion(),64);
        qint64 last=0;
        for (const auto *path:{"/var/log/apt/history.log","/var/lib/dpkg/status","/var/lib/rpm/rpmdb.sqlite","/var/lib/rpm/Packages"})
            if (const QFileInfo info(path);info.exists()) {last=info.lastModified().toSecsSinceEpoch();break;}
        updates["lastInstalled"]=qBound(qint64(0),last,qint64(INT_MAX));
        int code=-1;
        if (const auto apt=program("apt-get");!apt.isEmpty())
            if (const auto out=tool(apt,{"-s","-o","Debug::NoLocking=1","upgrade"},60000,&code);out && !code) {
                int pending=0;
                for (const auto &line:out->split('\n')) if (line.startsWith("Inst ")) ++pending;
                updates["pending"]=pending;
            }
    }
    if (sections&Managed::Posture) {
        const auto ufw=readText("/etc/ufw/ufw.conf");
        if (!ufw.isEmpty()) posture["firewall"]=unquote(field(ufw,"ENABLED",'=')).toLower()=="yes";
        else if (const auto firewalld=program("firewall-cmd");!firewalld.isEmpty())
            if (const auto out=tool(firewalld,{"--state"},10000)) posture["firewall"]=!out->contains("not running") && out->contains("running");
        if (const auto lsblk=program("lsblk");!lsblk.isEmpty())
            if (const auto out=tool(lsblk,{"-n","-l","-o","TYPE"},10000)) {
                bool encrypted=false;
                for (const auto &line:out->split('\n')) encrypted|=line.trimmed()=="crypt";
                posture["diskEncryption"]=encrypted;
            }
    }
}
#endif
QString originKey(const QUrl &origin) {return hex(origin.adjusted(QUrl::StripTrailingSlash).toEncoded());}
QString originOf(const QUrl &url) {return url.adjusted(QUrl::RemoveUserInfo|QUrl::RemovePath|QUrl::RemoveQuery|QUrl::RemoveFragment).toString();}
// Why a request failed: the status or network error and any certificate problems. Never the path, body or key.
QString failure(QNetworkReply *reply,int status) {
    QStringList parts;
    if (status) parts<<QString("HTTP %1 %2").arg(status).arg(reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString()).trimmed();
    if (reply->error()!=QNetworkReply::NoError && status<400) parts<<reply->errorString();
    if (const auto tls=reply->property("tlsErrors").toStringList();!tls.isEmpty()) parts<<"TLS: "+tls.join("; ");
    return parts.join(", ");
}
// The last failure logged for each jobs route. The poll repeats every minute, so a
// failure is logged when it starts or changes, and once when it ends.
QHash<QString,QString> failing;
// A profile that could not be used is said once, and again only after one could.
bool profileRejected=false;
// The last two lines a program wrote, for the log.
QString tail(const QString &output) {
    QStringList lines;
    for (const auto &line:output.split('\n')) if (const auto text=line.trimmed().left(200);!text.isEmpty()) lines<<text;
    return lines.mid(qMax<qsizetype>(0,lines.size()-2)).join(" / ");
}
}

ArchiveUpload::ArchiveUpload(Team *client,QString file,QString type,qint64 when,QObject *parent)
    : QObject(parent),team(client),path(std::move(file)),kind(std::move(type)),recorded(when) {
    // Hashing a long recording takes seconds, so it runs off the GUI thread.
    auto *watcher=new QFutureWatcher<std::pair<qint64,QString>>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
        const auto [bytes,digest]=watcher->result();
        watcher->deleteLater();
        if (*stopped) return;
        if (digest.isEmpty()) return fail("Could not read the recording.");
        begin(bytes,digest);
    });
    watcher->setFuture(QtConcurrent::run([source=path,stop=stopped]() -> std::pair<qint64,QString> {
        QFile file(source);QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly)) return {0,{}};
        qint64 total=0;
        while (!file.atEnd()) {
            const auto block=file.read(4*mib);
            if (*stop || (block.isEmpty() && file.error()!=QFile::NoError)) return {0,{}};
            hash.addData(block);total+=block.size();
        }
        return {total,QString::fromLatin1(hash.result().toHex())};
    }));
}
void ArchiveUpload::cancel() {
    *stopped=true;
    fail("Upload cancelled.");
}
void ArchiveUpload::fail(QString error) {
    if (done) return;
    done=true;
    const auto name=QFileInfo(path).fileName();
    if (*stopped) qCInfo(lcRecording).noquote()<<QString("Cancelled the upload of %1 to the workspace archive after %2 of %3.").arg(name,Log::size(offset),Log::size(size));
    else qCWarning(lcRecording).noquote()<<QString("The upload of %1 to the workspace archive stopped after %2 of %3: %4").arg(name,Log::size(offset),Log::size(size),error);
    if (!id.isEmpty() && team) team->call("archive-abort",{{"id",id}},team,[](QJsonObject,QString){});
    emit finished(error,{});
    deleteLater();
}
void ArchiveUpload::begin(qint64 bytes,QString digest) {
    size=bytes;
    if (!team || !team->signedIn()) return fail("Sign in to the workspace.");
    if (size<1 || size>64*1024*mib) return fail("Recordings must be between 1 byte and 64 GiB.");
    auto name=clean(QFileInfo(path).fileName(),120);
    if (name.isEmpty()) name="Recording";
    qCInfo(lcRecording).noquote()<<QString("Uploading %1 (%2) to the workspace archive at %3.").arg(QFileInfo(path).fileName(),Log::size(size),originOf(team->origin()));
    team->call("archive-begin",{{"name",name},{"size",size},{"sha256",digest},{"kind",kind},{"recorded",recorded}},this,
               [this](QJsonObject reply,QString error){
        if (error.isEmpty() && !QRegularExpression("^[0-9a-f]{24}$").match(reply["id"].toString()).hasMatch()) error="Invalid archive response.";
        if (!error.isEmpty()) return fail(error);
        id=reply["id"].toString();
        chunk=qBound(1,reply["chunk"].toInt(int(mib)),int(mib));
        next();
    },30000);
}
void ArchiveUpload::next() {
    if (*stopped || done || !team) return fail("Upload cancelled.");
    if (offset>=size) {
        // The server hashes and syncs the whole file before it answers.
        team->call("archive-finish",{{"id",id}},this,[this](QJsonObject reply,QString error){
            if (error.isEmpty() && reply["item"].toObject()["sha256"].toString().isEmpty()) error="Invalid archive response.";
            if (!error.isEmpty()) return fail(error);
            done=true;
            qCInfo(lcRecording).noquote()<<QString("The workspace archive verified %1 (%2).").arg(QFileInfo(path).fileName(),Log::size(size));
            emit finished({},reply["item"].toObject());
            deleteLater();
        },600000);
        return;
    }
    const qint64 length=qMin<qint64>(chunk,size-offset);
    auto *watcher=new QFutureWatcher<QByteArray>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,length]{
        const auto data=watcher->result();
        watcher->deleteLater();
        if (*stopped || done) return;
        if (data.isEmpty()) return fail("The recording changed or became unavailable.");
        team->call("archive-chunk",{{"id",id},{"offset",offset},{"data",QString::fromLatin1(data)}},this,[this,length](QJsonObject reply,QString error){
            if (error.isEmpty() && reply["received"].toInteger()!=offset+length) error="Invalid archive response.";
            if (!error.isEmpty()) return fail(error);
            offset+=length;
            emit progress(offset,size);
            next();
        },120000);
    });
    watcher->setFuture(QtConcurrent::run([source=path,at=offset,length]{
        QFile file(source);
        if (!file.open(QIODevice::ReadOnly) || !file.seek(at)) return QByteArray();
        const auto data=file.read(length);
        return data.size()==length?data.toBase64():QByteArray();
    }));
}

struct Managed::Run {
    int id=0,timeout=120;
    QString job,kind,type,file,sha256,interpreter;
    QJsonObject args;
    qint64 started=0;
};
Managed::Managed(Team *client) : QObject(client),team(client) {
    // Certificate problems end a request. They are kept with it for its failure message.
    connect(&network,&QNetworkAccessManager::sslErrors,this,[](QNetworkReply *reply,const QList<QSslError> &errors){
        QStringList list;
        for (const auto &error:errors) list<<error.errorString();
        reply->setProperty("tlsErrors",list);
    });
    jobs.setInterval(60000);
    connect(&jobs,&QTimer::timeout,this,&Managed::poll);
    QTimer::singleShot(0,this,&Managed::resume);
}
QString Managed::installation(const QUrl &origin,bool create) {
    if (!origin.isValid() || origin.host().isEmpty()) return {};
    // Same key as earlier releases so existing enrollments keep their installation.
    const auto key="device/"+QString::fromLatin1(QCryptographicHash::hash(origin.toEncoded(),QCryptographicHash::Sha256).toHex());
    QSettings prefs;
    auto id=prefs.value(key).toString();
    if (QRegularExpression("^[0-9a-f]{32}$").match(id).hasMatch()) return id;
    if (!create) return {};
    id=QUuid::createUuid().toString(QUuid::Id128);
    prefs.setValue(key,id);
    return id;
}
QString Managed::scope(const QUrl &origin) const {return "jobs/"+originKey(origin)+"/";}
QString Managed::scope() const {return scope(jobOrigin.isEmpty()?team->origin():jobOrigin);}

QStringList Managed::displays() {
    QStringList list;
    static const QRegularExpression mode(R"(^[1-9][0-9]{0,4}x[1-9][0-9]{0,4}(@[0-9]{1,3}(\.[0-9]{1,3})?)?$)");
    for (auto *screen:QGuiApplication::screens()) {
        const auto size=screen->size()*screen->devicePixelRatio();
        auto text=QString("%1x%2").arg(size.width()).arg(size.height());
        if (const auto rate=screen->refreshRate();rate>=1 && rate<1000) text+="@"+QString::number(std::round(rate*100)/100);
        if (mode.match(text).hasMatch() && list.size()<31) list<<text;
    }
    return list;
}
QJsonObject Managed::inventory(int sections,QStringList screens) {
    QJsonObject hw,updates,posture;QJsonArray software;
    if (sections&Hardware) {
        QJsonArray shown;
        for (const auto &screen:screens) if (shown.size()<31) shown.append(screen);
        hw=QJsonObject{{"cores",qBound(0,QThread::idealThreadCount(),4096)},{"disks",volumes()},{"displays",shown}};
    }
    if (sections&Updates) updates=QJsonObject{{"version",clean(QSysInfo::productVersion(),32)},{"lastInstalled",0},
                                              {"pending",QJsonValue::Null},{"automatic",QJsonValue::Null}};
    if (sections&Posture) posture=QJsonObject{{"firewall",QJsonValue::Null},{"diskEncryption",QJsonValue::Null},{"screenLock",QJsonValue::Null},
                                              {"antivirus",QJsonValue::Null},{"vpn",QJsonValue::Null},{"antivirusName",""}};
#ifdef Q_OS_WIN
    if (sections&Updates) updates["version"]=clean(QSysInfo::kernelVersion(),32);
#endif
    platformInventory(sections,hw,software,updates,posture);
    QJsonObject result;
    if (sections&Hardware) result["hardware"]=hw;
    if (sections&Software) result["software"]=software;
    if (sections&Updates) result["updates"]=updates;
    if (sections&Posture) result["posture"]=posture;
    return result;
}
bool Managed::reporting() const {
    return team->signedIn() && QSettings().value("fleet/"+originKey(team->origin()),false).toBool();
}
void Managed::setReporting(bool on) {
    if (!team->signedIn()) return;
    QSettings().setValue("fleet/"+originKey(team->origin()),on);
    sent.clear();
    if (on) collect();
    emit changed();
}
void Managed::enrolled() {
    sent.clear();collected=refreshed=full=0;
    if (team->reporting()<=0 || !team->signedIn()) return;
    refreshed=QDateTime::currentSecsSinceEpoch();
    applySettings();
    if (reporting()) collect();
}
void Managed::heartbeat() {
    const auto now=QDateTime::currentSecsSinceEpoch();
    if (now-refreshed>=900) {refreshed=now;applySettings();}
    if (reporting() && now-collected>=900) collect();
}
void Managed::collect() {
    if (collecting || team->reporting()<=0) return;
    collecting=true;collected=QDateTime::currentSecsSinceEpoch();
    auto *watcher=new QFutureWatcher<QJsonObject>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,device=team->reporting()]{
        collecting=false;
        const auto result=watcher->result();
        watcher->deleteLater();
        if (device==team->reporting() && reporting()) report(result,{});
    });
    watcher->setFuture(QtConcurrent::run(&Managed::inventory,int(Everything),displays()));
}
void Managed::report(QJsonObject inventory,Result done) {
    const auto id=team->installationId();
    if (id.isEmpty() || team->reporting()<=0) {if (done) done("Enroll this device first.");return;}
    // Unchanged sections are left out; a daily full report keeps each one inside the server's seven-day window.
    const auto now=QDateTime::currentSecsSinceEpoch();
    const bool refresh=now-full>=86400;
    QJsonObject body{{"installation",id}};
    QHash<QString,QByteArray> pending;
    for (auto it=inventory.begin();it!=inventory.end();++it) {
        if (!QStringList{"hardware","software","updates","posture"}.contains(it.key())) continue;
        const auto digest=QCryptographicHash::hash(QJsonDocument(QJsonObject{{it.key(),it.value()}}).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256);
        if (refresh || sent.value(it.key())!=digest) {body[it.key()]=it.value();pending.insert(it.key(),digest);}
    }
    if (pending.isEmpty() && !done) return;
    team->call("fleet-report",body,this,[this,pending,refresh,now,done](QJsonObject reply,QString error){
        if (error.isEmpty() && !reply["compliance"].isObject()) error="Invalid fleet response.";
        if (error.isEmpty()) {
            for (auto it=pending.begin();it!=pending.end();++it) sent.insert(it.key(),it.value());
            if (refresh) full=now;
        }
        if (done) done(error);
    },30000);
}

// Checked as strictly as the server checks a profile, since a workspace may send anything.
QJsonObject Managed::accept(const QJsonObject &settings,QStringList &errors) {
    QJsonObject result;
    for (auto it=settings.begin();it!=settings.end();++it) {
        const auto key=it.key();
        const auto value=it.value();
        if (key=="locked") continue;
        const bool local=std::any_of(localSettings.begin(),localSettings.end(),[&](const auto &pair){return pair.first==key;});
        QJsonValue use=value;
        bool known=true,valid=false;
        if (local || grants.contains(key) || key=="fleetReports") valid=value.isBool();
        else if (key=="jobs") valid=QStringList{"off","diagnostics","maintenance"}.contains(value.toString());
        else if (key=="invitationMinutes") {
            const double minutes=value.toDouble();
            valid=value.isDouble() && minutes>=1 && minutes<=10 && minutes==std::floor(minutes);
        } else if (key=="watermark") {
            valid=value.isString() && value.toString().size()<=96;
            use=clean(value.toString(),48);
        } else if (key=="relays") {
            QStringList list;
            for (const auto &entry:value.toArray()) list<<relayOrigin(entry);
            valid=value.isArray() && list.size()<=8 && !list.contains(QString()) && list.removeDuplicates()==0;
            use=QJsonArray::fromStringList(list);
        } else known=false;
        if (!known) errors<<key+" is not supported by this version of FluxDesk.";
        else if (!valid) errors<<key+" has a value this version of FluxDesk cannot use.";
        else result[key]=use;
    }
    return result;
}
bool Managed::locked(const QString &key) {
    const auto keys=lockedKeys();
    if (keys.contains(key)) return true;
    for (const auto &[profile,local]:localSettings) if (local==key && keys.contains(profile)) return true;
    return false;
}
QStringList Managed::lockedKeys() {return QSettings().value("managed/locked").toStringList();}
QJsonObject Managed::profile() {
    return QJsonDocument::fromJson(QSettings().value("managed/settings").toString().toUtf8()).object();
}
bool Managed::denied(const QString &key) {
    return grants.contains(key) && lockedKeys().contains(key) && profile().value(key)==QJsonValue(false);
}
bool Managed::personalAccess() {return !denied("savedAccess") && !denied("personal") && !Team::policyManaged();}
int Managed::deniedTools() {return (denied("fileSharing")?Files:0)|(denied("clipboardSync")?Clipboard:0);}
ShareOptions Managed::shareDefaults() {
    ShareOptions options;
    // Copied text goes both ways in every session, unless a profile turns it off.
    options.tools=Clipboard&~deniedTools();
    const auto settings=profile();
    if (settings["invitationMinutes"].isDouble()) options.invitationSeconds=qBound(1,settings["invitationMinutes"].toInt(),10)*60;
    options.watermark=settings["watermark"].toString();
    return options;
}
void Managed::enforce(ShareOptions &options) {
    options.tools&=~deniedTools();
    const auto settings=profile();
    const auto keys=lockedKeys();
    if (keys.contains("invitationMinutes") && settings["invitationMinutes"].isDouble())
        options.invitationSeconds=qBound(1,settings["invitationMinutes"].toInt(),10)*60;
    if (keys.contains("watermark") && settings["watermark"].isString()) options.watermark=settings["watermark"].toString();
}
QString Managed::requiredOrigin() {
    if (!denied("personal")) return {};
    const QUrl origin(QSettings().value("managed/origin").toString(),QUrl::StrictMode);
    return Team::trustedOrigin(origin)?origin.toString():QString();
}
void Managed::startRelays() {
    // A relay list of the computer itself always wins.
    if (qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL")) return;
    QStringList list;
    for (const auto &value:profile()["relays"].toArray()) if (const auto url=relayOrigin(value);!url.isEmpty()) list<<url;
    if (!list.isEmpty()) relaysStarted=qputenv("FLUXDESK_RELAY_URL",list.join(',').toUtf8());
}
bool Managed::profileRelays() {return relaysStarted;}
void Managed::forget() {
    QSettings prefs;
    if (prefs.contains("managed/version"))
        qCInfo(lcTeam).noquote()<<"Removed the settings profile from"<<prefs.value("managed/origin").toString()<<"with this device's listing.";
    for (auto key:{"managed/locked","managed/version","managed/reported","managed/profile","managed/jobs","managed/settings","managed/origin"})
        prefs.remove(key);
    emit changed();emit profileChanged();
}
QString Managed::settingsSummary() const {
    QSettings prefs;
    const auto name=prefs.value("managed/profile").toString();
    if (name.isEmpty()) return {};
    const auto keys=lockedKeys();
    QStringList relays;
    for (const auto &value:profile()["relays"].toArray()) relays<<value.toString();
    const bool restart=!relays.isEmpty() && (relaysStarted?qgetenv("FLUXDESK_RELAY_URL")!=relays.join(',').toUtf8():
                                                          !qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL"));
    return "Managed settings: "+name+" · version "+prefs.value("managed/version").toString().left(12)
           +(keys.isEmpty()?QString():" · locked: "+keys.join(", "))+(restart?" · the new relays apply after a restart":"");
}
void Managed::applySettings(Result done) {
    const auto id=team->installationId();
    if (!team->signedIn() || id.isEmpty()) {if (done) done("Enroll this device first.");return;}
    team->call("rollout-settings",{{"installation",id}},this,[this,id,done](QJsonObject reply,QString error){
        const auto version=reply["version"].toString();
        if (error.isEmpty() && (!reply["settings"].isObject() || !hexDigest.match(version).hasMatch())) {
            error="Invalid managed settings.";
            if (!std::exchange(profileRejected,true))
                qCWarning(lcTeam).noquote()<<"Rejected the settings profile from"<<originOf(team->origin())<<"because it has no valid version or settings.";
        }
        if (!error.isEmpty()) {if (done) done(error);return;}
        profileRejected=false;
        const auto raw=reply["settings"].toObject();
        QStringList locks,errors;
        const auto settings=accept(raw,errors);
        for (const auto &value:raw["locked"].toArray()) if (settings.contains(value.toString())) locks<<value.toString();
        QSettings prefs;
        // Unlocked values are defaults: apply them once per profile version so people can change them later.
        const bool fresh=prefs.value("managed/version").toString()!=version;
        for (auto it=settings.begin();it!=settings.end();++it) {
            const bool apply=fresh || locks.contains(it.key());
            for (const auto &[profile,local]:localSettings) if (profile==it.key() && apply) prefs.setValue(local,it->toBool());
            if (it.key()=="fleetReports" && apply && reporting()!=it->toBool()) setReporting(it->toBool());
        }
        if (settings.contains("jobs")) prefs.setValue("managed/jobs",settings["jobs"].toString());
        else prefs.remove("managed/jobs");
        // What this device cannot follow is reported, so an administrator can fix it.
        if (!settings["relays"].toArray().isEmpty() && qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL") && !relaysStarted)
            errors<<"relays: the relay list set on this computer takes precedence.";
        const auto stored=QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact));
        const auto origin=team->origin().toString();
        const bool different=prefs.value("managed/settings").toString()!=stored || prefs.value("managed/locked").toStringList()!=locks
            || prefs.value("managed/origin").toString()!=origin || prefs.value("managed/version").toString()!=version;
        prefs.setValue("managed/settings",stored);prefs.setValue("managed/origin",origin);
        prefs.setValue("managed/locked",locks);prefs.setValue("managed/version",version);
        prefs.setValue("managed/profile",reply["profile"].toString());
        emit changed();
        if (different) {
            const auto name=reply["profile"].toString();
            qCInfo(lcTeam).noquote()<<(name.isEmpty()?QString("The workspace at %1 assigns no settings profile to this device.").arg(originOf(team->origin()))
                :QString("Applied the settings profile \"%1\" version %2 from %3 with %4 locked setting(s).")
                    .arg(name,version.left(12),originOf(team->origin()),QString::number(locks.size())));
            if (!errors.isEmpty()) qCWarning(lcTeam).noquote()<<"This device cannot follow part of the settings profile:"<<errors.join(" ");
            emit profileChanged();
        }
        if (prefs.value("managed/reported").toString()==version) {if (done) done({});return;}
        // rollout-applied accepts 4 KiB, so long error lists are shortened.
        QJsonArray list;qsizetype bytes=0;
        for (const auto &line:errors) {
            const auto text=clean(line,200);bytes+=text.toUtf8().size()+3;
            if (list.size()>=20 || bytes>3000) break;
            list.append(text);
        }
        team->call("rollout-applied",{{"installation",id},{"version",version},{"ok",errors.isEmpty()},{"errors",list}},this,
                   [version,done](QJsonObject,QString error){
            if (error.isEmpty()) QSettings().setValue("managed/reported",version);
            if (done) done(error);
        });
    });
}

namespace {
Managed::Consent consentFrom(const QString &name) {
    return name=="maintenance"?Managed::Maintenance:name=="diagnostics"?Managed::Diagnostics:Managed::Off;
}
const char *consentName(Managed::Consent level) {
    return level==Managed::Maintenance?"maintenance":level==Managed::Diagnostics?"diagnostics":"off";
}
// What the person here chose. An enrollment from before it was kept allowed at least diagnostics.
Managed::Consent chosenAt(const QString &base) {
    const QSettings prefs;
    return prefs.contains(base+"chosen")?consentFrom(prefs.value(base+"chosen").toString()):Managed::Diagnostics;
}
// The workspace answers with a level of its own, which may lower that choice but never raise it.
Managed::Consent consentAt(const QString &base) {
    return qMin(chosenAt(base),consentFrom(QSettings().value(base+"consent").toString()));
}
}
Managed::Consent Managed::consent() const {return consentAt(scope());}
QStringList Managed::history() const {return QSettings().value(scope()+"history").toStringList();}
void Managed::record(const QString &line) {
    QSettings prefs;
    auto lines=prefs.value(scope()+"history").toStringList();
    lines.prepend(QDateTime::currentDateTime().toString("yyyy-MM-dd  HH:mm")+" · "+line);
    while (lines.size()>50) lines.removeLast();
    prefs.setValue(scope()+"history",lines);
    emit changed();
}
void Managed::resume() {
    const QUrl origin(team->managed()?team->managedOrigin():QSettings().value("teamOrigin").toString(),QUrl::StrictMode);
    if (!Team::trustedOrigin(origin) || deviceKey(scope(origin)).isEmpty()) return;
    jobOrigin=origin;
    qCInfo(lcTeam).noquote()<<QString("Background jobs from %1 resume with %2 consent.").arg(originOf(origin),QString::fromLatin1(consentName(consent())));
    network.setProxy(QNetworkProxy(origin.host()=="127.0.0.1"?QNetworkProxy::NoProxy:QNetworkProxy::DefaultProxy));
    jobs.start();poll();
}
void Managed::allowJobs(Consent level,Result done) {
    if (level==Off) return stopJobs(done);
    const auto origin=team->origin();
    const auto id=team->installationId();
    if (!team->signedIn() || id.isEmpty() || team->reporting()<=0) return done("Enroll this device first.");
    // A lower level applies at once, a higher one once the workspace confirmed it, unless the person chose again meanwhile.
    const auto serial=++choosing;
    if (level<chosenAt(scope(origin))) QSettings().setValue(scope(origin)+"chosen",consentName(level));
    team->call("jobs-enroll",{{"installation",id},{"consent",consentName(level)}},this,
               [this,origin,done,level,serial](QJsonObject reply,QString error){
        const auto key=reply["deviceKey"].toString();
        const auto pem=reply["libraryKey"].toString().toLatin1();
        if (error.isEmpty() && (!keyPattern.match(key).hasMatch() || (!pem.isEmpty() && !pem.contains("-----BEGIN PUBLIC KEY-----"))))
            error="Invalid background jobs enrollment.";
        if (!error.isEmpty()) return done(error);
        QSettings prefs;const auto base=scope(origin);
        // Without a safe place for the key the device leaves again, so no key waits in plain settings.
        if (!storeKey(base,key.toLatin1())) {
            qCWarning(lcTeam).noquote()<<"Background jobs from"<<originOf(origin)<<"stay off: the device key could not be kept in"<<Secrets::location()+".";
            team->call("jobs-revoke",{{"device",reply["device"]}},this,[](QJsonObject,QString){});
            return done("Could not keep the device key in "+Secrets::location()+". Background jobs stay off.");
        }
        // The library key is pinned at first enrollment. A different key is never accepted silently.
        const auto pinned=prefs.value(base+"libraryKey").toByteArray();
        if (pinned.isEmpty()) prefs.setValue(base+"libraryKey",pem);
        if (serial==choosing) prefs.setValue(base+"chosen",consentName(level));
        prefs.setValue(base+"consent",reply["consent"].toString());
        jobOrigin=origin;
        network.setProxy(QNetworkProxy(origin.host()=="127.0.0.1"?QNetworkProxy::NoProxy:QNetworkProxy::DefaultProxy));
        record(QString("Allowed %1 jobs").arg(consentName(consentAt(base))));
        qCInfo(lcTeam).noquote()<<QString("Allowed %1 background jobs from %2.").arg(QString::fromLatin1(consentName(consentAt(base))),originOf(origin));
        if (!pinned.isEmpty() && pinned!=pem)
            qCWarning(lcTeam).noquote()<<"The workspace at"<<originOf(origin)<<"sent a script signing key other than the one pinned here. Library jobs stay blocked.";
        jobs.start();poll();
        done(!pinned.isEmpty() && pinned!=pem?"The workspace's script signing key changed. Library jobs stay blocked until you stop allowing jobs and allow them again.":QString());
    });
}
void Managed::stopJobs(Result done) {
    const auto base=scope();
    ++choosing;
    auto forget=[this,base]{
        QSettings prefs;
        for (auto key:{"consent","chosen","libraryKey"}) prefs.remove(base+key);
        forgetKey(base);
        jobs.stop();
        record("Stopped allowing jobs");
        qCInfo(lcTeam).noquote()<<"Stopped allowing background jobs"+(jobOrigin.isEmpty()?QString():" from "+originOf(jobOrigin))+".";
    };
    if (deviceKey(base).isEmpty()) {forget();return done({});}
    fetch("/device/v1/poll",QJsonDocument(QJsonObject{{"consent","off"}}).toJson(QJsonDocument::Compact),64*1024,
          [forget,done](int status,QByteArray,QString error){
        forget();
        done(status==200 || status==401?QString():error);
    });
}
void Managed::fetch(const QString &route,QByteArray body,qint64 limit,std::function<void(int,QByteArray,QString)> done) {
    const auto key=jobOrigin.isEmpty()?QByteArray():deviceKey(scope());
    if (!keyPattern.match(QString::fromLatin1(key)).hasMatch()) return done(0,{},"Background jobs are off.");
    auto url=jobOrigin;
    url.setPath(route.section('?',0,0));
    if (route.contains('?')) url.setQuery(QUrlQuery(route.section('?',1)));
    const int timeout=limit>mib?60000:10000;
    auto request=Team::prepare(url,timeout);
    request.setRawHeader("Authorization","Device "+key);
    if (team->signedIn() && team->origin()==jobOrigin) if (const auto tls=team->tls()) request.setSslConfiguration(*tls);
    auto *reply=body.isNull()?network.get(request):network.post(request,body);
    connect(reply,&QNetworkReply::readyRead,reply,[reply,limit]{if (reply->bytesAvailable()>limit) reply->abort();});
    QTimer::singleShot(timeout+1500,reply,[reply]{if (!reply->isFinished()) reply->abort();});
    connect(reply,&QNetworkReply::finished,reply,&QObject::deleteLater);
    connect(reply,&QNetworkReply::finished,this,[reply,done,route=url.path(),from=originOf(url)]{
        const auto status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto data=reply->isReadable()?reply->readAll():QByteArray();
        if (status==200 && reply->error()==QNetworkReply::NoError) {
            if (failing.remove(route)) qCInfo(lcTeam).noquote()<<QString("Background jobs request %1 to %2 works again.").arg(route,from);
            return done(status,data,{});
        }
        if (const auto why=failure(reply,status);std::exchange(failing[route],why)!=why)
            qCWarning(lcTeam).noquote()<<QString("Background jobs request %1 to %2 failed: %3.").arg(route,from,why);
        const auto error=QJsonDocument::fromJson(data).object()["error"].toString().left(160);
        done(status,{},error.isEmpty()?"Workspace unavailable.":error);
    });
}
void Managed::poll() {
    if (polling || jobOrigin.isEmpty()) return;
    polling=true;
    fetch("/device/v1/poll","{}",256*1024,[this](int status,QByteArray data,QString){
        polling=false;
        const auto reply=QJsonDocument::fromJson(data).object();
        if (status==401 || reply["consent"].toString()=="off") {
            qCWarning(lcTeam).noquote()<<"The workspace at"<<originOf(jobOrigin)
                <<(status==401?"revoked this device's job key.":"turned background jobs off for this device.");
            for (auto key:{"consent","chosen"}) QSettings().remove(scope()+key);
            forgetKey(scope());
            jobs.stop();
            return record(status==401?"The workspace revoked this device's job key":"The workspace turned jobs off");
        }
        if (status!=200 || !reply["runs"].isArray()) return;
        // Bounded by the person's choice in consent(), so a workspace that claims more gains nothing.
        // It asks every minute, and a value that is written again rewrites the whole file on Linux.
        if (const auto consent=reply["consent"].toString();QSettings().value(scope()+"consent").toString()!=consent) QSettings().setValue(scope()+"consent",consent);
        for (const auto &run:reply["runs"].toArray()) if (run.isObject()) execute(run.toObject());
    });
}
void Managed::execute(const QJsonObject &item) {
    Run run;
    run.id=item["id"].toInt();run.job=clean(item["job"].toString(),128);run.kind=item["kind"].toString();run.type=item["type"].toString();
    run.timeout=qBound(1,item["timeout"].toInt(120),14400);run.args=item["args"].toObject();
    run.file=item["file"].toString();run.sha256=item["sha256"].toString();run.interpreter=item["interpreter"].toString();
    run.started=QDateTime::currentSecsSinceEpoch();
    if (run.id<=0) return;
    qCInfo(lcTeam).noquote()<<QString("Received background job #%1 %2 (%3%4).").arg(QString::number(run.id),run.job,clean(run.kind,32),
                                                                                run.type.isEmpty()?QString():", "+clean(run.type,32));
    // The profile can only lower the level further, as it comes from the workspace too.
    const auto level=QSettings().value("managed/jobs","maintenance").toString();
    const int cap=level=="off"?Off:level=="diagnostics"?Diagnostics:Maintenance;
    const int needs=run.kind=="diagnostic"?Diagnostics:run.kind=="maintenance"?Maintenance:INT_MAX;
    if (needs>qMin(int(consent()),cap)) return finish(run,"refused",{},"This device does not allow "+run.kind+" jobs.",0);
    // A package or workflow runs as the signed manifest defines it. The poll only names it.
    if (run.type=="package" || run.type=="workflow") return signedLibrary([this,run](QJsonObject manifest,QString status,QString error){
        if (!error.isEmpty()) return finish(run,status,{},error,0);
        if (run.type=="workflow") return workflow(run,manifest);
        QJsonObject entry;
        for (const auto &value:manifest["packages"].toArray()) if (value.toObject()["id"].toString()==run.job) entry=value.toObject();
        if (entry.isEmpty() || run.kind!="maintenance") return finish(run,"refused",{},"The job does not match the signed library.",0);
        package(entry,[this,run](Outcome result){finish(run,result);});
    });
    if (!run.type.isEmpty()) return finish(run,"refused",{},"This version of FluxDesk cannot run "+clean(run.type,32)+" jobs.",0);
    if (!run.job.startsWith("builtin:")) return library(run);
    if (run.kind!="diagnostic") return finish(run,"refused",{},"Built-in collectors only run diagnostics.",0);
    diagnose(run.job,[this,run](Outcome result){finish(run,result);});
}
void Managed::diagnose(const QString &job,Then then) {
    ++running;
    auto *watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,then]{
        --running;
        const auto output=watcher->result();
        watcher->deleteLater();
        then(output.isNull()?Outcome{"refused",{},"Unknown built-in collector.",0}:Outcome{"done",output,{},0});
    });
    watcher->setFuture(QtConcurrent::run(&Managed::builtin,job));
}
QString Managed::builtin(const QString &job) {
    if (job=="builtin:system") {
        // No sections: only the in-process CPU and memory probes run.
        QJsonObject details,updates,posture;QJsonArray software;
        platformInventory(0,details,software,updates,posture);
        return QString::fromUtf8(QJsonDocument(QJsonObject{
            {"platform",QSysInfo::prettyProductName()},{"kernel",QSysInfo::kernelType()+" "+QSysInfo::kernelVersion()},
            {"arch",QSysInfo::currentCpuArchitecture()},{"host",QSysInfo::machineHostName()},{"cpu",details["cpu"]},
            {"memoryMiB",details["memoryMiB"]},{"cores",QThread::idealThreadCount()},{"qt",QString::fromLatin1(qVersion())}
        }).toJson(QJsonDocument::Compact));
    }
    if (job=="builtin:disks") return fit({{"disks",volumes(true)}},"disks");
    if (job=="builtin:network") {
        QJsonArray list;
        for (const auto &face:QNetworkInterface::allInterfaces()) {
            QJsonArray addresses;
            for (const auto &entry:face.addressEntries()) addresses.append(entry.ip().toString()+"/"+QString::number(entry.prefixLength()));
            list.append(QJsonObject{{"name",face.humanReadableName()},{"up",bool(face.flags()&QNetworkInterface::IsUp)},
                                    {"running",bool(face.flags()&QNetworkInterface::IsRunning)},{"loopback",bool(face.flags()&QNetworkInterface::IsLoopBack)},
                                    {"mac",face.hardwareAddress()},{"addresses",addresses}});
        }
        return fit({{"interfaces",list}},"interfaces");
    }
    if (job=="builtin:software") return fit({{"software",inventory(Software,{}).value("software")}},"software");
    if (job=="builtin:updates") return QString::fromUtf8(QJsonDocument(inventory(Updates|Online,{}).value("updates").toObject()).toJson(QJsonDocument::Compact));
    if (job=="builtin:processes") {
        QJsonArray list;
#ifdef Q_OS_WIN
        if (const auto out=tool(system32("tasklist.exe"),{"/FO","CSV","/NH"},30000))
            for (const auto &line:QString::fromLocal8Bit(*out).split('\n',Qt::SkipEmptyParts)) {
                const auto cells=line.trimmed().mid(1,line.trimmed().size()-2).split("\",\"");
                if (cells.size()>=5) list.append(QJsonObject{{"pid",cells[1].toInt()},{"name",cells[0]},{"memory",cells[4]}});
            }
#else
        if (const auto out=tool("/bin/ps",{"-axo","pid=,rss=,comm="},30000))
            for (const auto &line:QString::fromUtf8(*out).split('\n',Qt::SkipEmptyParts)) {
                const auto cells=line.simplified().split(' ');
                if (cells.size()>=3) list.append(QJsonObject{{"pid",cells[0].toInt()},{"rssKiB",cells[1].toLongLong()},{"name",cells.mid(2).join(' ')}});
            }
#endif
        return fit({{"processes",list}},"processes");
    }
    return {};
}
bool Managed::verify(const QByteArray &pem,const QByteArray &message,const QByteArray &signature) {
    if (pem.isEmpty() || signature.size()!=64) return false;
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.constData(),int(pem.size())),BIO_free);
    if (!bio) return false;
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(PEM_read_bio_PUBKEY(bio.get(),nullptr,nullptr,nullptr),EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    return key && context && EVP_PKEY_id(key.get())==EVP_PKEY_ED25519
        && EVP_DigestVerifyInit(context.get(),nullptr,nullptr,nullptr,key.get())==1
        && EVP_DigestVerify(context.get(),reinterpret_cast<const unsigned char *>(signature.constData()),size_t(signature.size()),
                            reinterpret_cast<const unsigned char *>(message.constData()),size_t(message.size()))==1;
}
// The manifest, verified against the key pinned at enrollment. Every library job starts here.
void Managed::signedLibrary(std::function<void(QJsonObject,QString,QString)> done) {
    const auto pem=QSettings().value(scope()+"libraryKey").toByteArray();
    if (pem.isEmpty()) return done({},"refused","No script signing key is pinned on this device.");
    fetch("/device/v1/library",{},mib,[this,pem,done](int,QByteArray manifest,QString error){
        if (!error.isEmpty()) return done({},"failed",error);
        fetch("/device/v1/library.sig",{},4096,[this,pem,manifest,done](int,QByteArray signature,QString error){
            if (!error.isEmpty()) return done({},"refused","The script library is not signed.");
            // Raw 64-byte Ed25519 signatures, or the same bytes in base64.
            if (signature.size()!=64) signature=QByteArray::fromBase64(signature.trimmed());
            if (!verify(pem,manifest,signature)) {
                qCWarning(lcTeam).noquote()<<QString("The script library from %1 failed its signature check (%2 manifest, %3-byte signature). Library jobs are refused.")
                    .arg(originOf(jobOrigin),Log::size(manifest.size()),QString::number(signature.size()));
                return done({},"refused","The script library signature did not verify.");
            }
            done(QJsonDocument::fromJson(manifest).object(),{},{});
        });
    });
}
void Managed::library(const Run &run) {
    if (!QRegularExpression("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$").match(run.file).hasMatch() || !hexDigest.match(run.sha256).hasMatch())
        return finish(run,"refused",{},"Invalid library job.",0);
    signedLibrary([this,run](QJsonObject manifest,QString status,QString error){
        if (!error.isEmpty()) return finish(run,status,{},error,0);
        QJsonObject entry;
        for (const auto &item:manifest["entries"].toArray()) if (item.toObject()["file"].toString()==run.file) entry=item.toObject();
        if (entry.isEmpty() || entry["sha256"].toString()!=run.sha256 || entry["interpreter"].toString()!=run.interpreter
            || entry["kind"].toString()!=run.kind) return finish(run,"refused",{},"The job does not match the signed library.",0);
        if (!entry["platforms"].toArray().contains(platformName())) return finish(run,"refused",{},"The script does not support this platform.",0);
        script(entry,run.args,[this,run](Outcome result){finish(run,result);});
    });
}
// Fetches a signed script and checks its digest before it runs.
void Managed::script(const QJsonObject &entry,const QJsonObject &args,Then then) {
    const auto file=entry["file"].toString(),digest=entry["sha256"].toString();
    if (!QRegularExpression("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$").match(file).hasMatch() || !hexDigest.match(digest).hasMatch())
        return then({"refused",{},"Invalid library job.",0});
    fetch("/device/v1/file?name="+file,{},16*mib,[this,entry,args,digest,then](int,QByteArray payload,QString error){
        if (!error.isEmpty()) return then({"failed",{},error,0});
        if (hex(payload)!=digest) {
            qCWarning(lcTeam).noquote()<<QString("The script %1 from %2 does not match its signed digest: expected %3, received %4 (%5).")
                .arg(entry["file"].toString(),originOf(jobOrigin),digest,hex(payload),Log::size(payload.size()));
            return then({"refused",{},"The script does not match its signed digest.",0});
        }
        launch(entry,payload,args,then);
    });
}
void Managed::launch(const QJsonObject &entry,QByteArray payload,const QJsonObject &args,Then then) {
    const auto interpreter=entry["interpreter"].toString();
    const auto spec=entry["args"].toObject();
    QString shell;
    QStringList arguments;
#ifdef Q_OS_WIN
    if (interpreter=="powershell") {shell=powershell();arguments={"-NoProfile","-NonInteractive","-ExecutionPolicy","RemoteSigned","-File"};}
#else
    if (QStringList{"sh","bash","zsh"}.contains(interpreter))
        for (const auto *dir:{"/bin/","/usr/bin/"}) if (shell.isEmpty() && QFileInfo(dir+interpreter).isExecutable()) shell=dir+interpreter;
#endif
    if (shell.isEmpty()) return then({"refused",{},interpreter+" is not available on this device.",0});
    // Arguments reach the script only as FLUX_ARG_<NAME> variables, never through a command line.
    QHash<QString,QString> environment;
    for (auto it=args.begin();it!=args.end();++it) {
        const auto rule=spec[it.key()].toObject();
        const auto type=rule["type"].toString("string");
        QString value;
        if (rule.isEmpty() || !QRegularExpression("^[A-Za-z][A-Za-z0-9_]{0,31}$").match(it.key()).hasMatch()) value.clear();
        else if (type=="boolean" && it->isBool()) value=it->toBool()?"1":"0";
        else if (type=="integer" && it->isDouble() && it->toDouble()==double(it->toInteger()) && it->toInteger()>=0
                 && it->toInteger()<=rule["max"].toInteger(INT_MAX)) value=QString::number(it->toInteger());
        else if (type=="string" && it->isString() && clean(it->toString(),rule["max"].toInt(256))==it->toString()
                 && (!rule.contains("choices") || rule["choices"].toArray().contains(it->toString()))) value=it->toString();
        if (value.isNull()) return then({"refused",{},"Invalid argument "+clean(it.key(),32)+".",0});
        environment.insert("FLUX_ARG_"+it.key().toUpper(),value);
    }
    auto folder=std::make_shared<QTemporaryDir>();
    QFile file(folder->filePath(entry["file"].toString()));
    if (!folder->isValid() || !file.open(QIODevice::WriteOnly) || file.write(payload)!=payload.size() || !file.flush())
        return then({"failed",{},"Could not stage the script.",0});
    file.close();
    file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
    spawn(shell,arguments<<file.fileName(),environment,folder,qBound(1,entry["timeout"].toInt(120),3600),then);
}
// Runs a program without a shell, with a time limit and 64 KiB of output. Keeps folder until it ends.
void Managed::spawn(const QString &program,const QStringList &arguments,const QHash<QString,QString> &extra,
                    std::shared_ptr<QTemporaryDir> folder,int timeout,Then then) {
    auto environment=QProcessEnvironment::systemEnvironment();
    for (auto it=extra.begin();it!=extra.end();++it) environment.insert(it.key(),it.value());
    auto *process=new QProcess(this);
    auto output=std::make_shared<QByteArray>();
    process->setProcessEnvironment(environment);
    if (folder) process->setWorkingDirectory(folder->path());
    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setStandardInputFile(QProcess::nullDevice());
    connect(process,&QProcess::readyReadStandardOutput,process,[process,output]{
        const auto data=process->readAllStandardOutput();
        if (output->size()<outputLimit) output->append(data.left(outputLimit-output->size()));
    });
    auto *timer=new QTimer(process);timer->setSingleShot(true);
    connect(timer,&QTimer::timeout,process,[process]{process->setProperty("timedOut",true);process->kill();});
    connect(process,&QProcess::finished,this,[this,process,output,folder,timeout,then](int code,QProcess::ExitStatus exit){
        --running;
        process->deleteLater();
        const auto text=capped(QString::fromUtf8(*output),outputLimit);
        if (process->property("timedOut").toBool()) return then({"failed",text,QString("Stopped after %1 seconds.").arg(timeout),-1});
        then({exit==QProcess::NormalExit && !code?"done":"failed",text,exit==QProcess::NormalExit?QString():"The program crashed.",code});
    });
    connect(process,&QProcess::errorOccurred,this,[this,process,program,then](QProcess::ProcessError error){
        if (error!=QProcess::FailedToStart) return;
        qCWarning(lcTeam).noquote()<<"Could not start"<<program+":"<<process->errorString();
        --running;
        process->deleteLater();
        then({"failed",{},"Could not start "+QFileInfo(program).fileName()+".",-1});
    });
    ++running;
    timer->start(qMax(1,timeout)*1000);
    process->start(program,arguments);
}
// Installs a signed package with its manager. msi and pkg installers come from the library.
void Managed::package(const QJsonObject &entry,Then then) {
    if (const auto problem=Packages::check(entry);!problem.isEmpty()) return then({"refused",{},problem,0});
    const auto manager=entry["manager"].toString();
    if (Packages::platform(manager)!=platformName()) return then({"refused",{},"The package does not support this platform.",0});
    // The time limit covers the download and every command.
    const auto deadline=QDateTime::currentSecsSinceEpoch()+entry["timeout"].toInt();
    auto install=[this,entry,deadline,then](std::shared_ptr<QTemporaryDir> folder,QString file){
        QString problem;
        const auto commands=Packages::commands(entry,file,Packages::administrator(),&problem);
        if (!problem.isEmpty()) return then({"refused",{},problem,0});
        sequence(commands,folder,deadline,{},then);
    };
    if (!Packages::filed(manager)) return install({},{});
    download(entry["file"].toString(),entry["sha256"].toString(),entry["timeout"].toInt(),
             [install,then](std::shared_ptr<QTemporaryDir> folder,QString file,Outcome failure){
        if (!failure.status.isEmpty()) return then(failure);
        install(folder,file);
    });
}
// Streams a library file to a private folder while hashing it, so a large installer never sits in memory.
void Managed::download(const QString &file,const QString &sha256,int timeout,
                       std::function<void(std::shared_ptr<QTemporaryDir>,QString,Outcome)> done) {
    const auto key=jobOrigin.isEmpty()?QByteArray():deviceKey(scope());
    if (!keyPattern.match(QString::fromLatin1(key)).hasMatch()) return done({},{},{"failed",{},"Background jobs are off.",0});
    auto folder=std::make_shared<QTemporaryDir>();
    auto target=std::make_shared<QFile>(folder->filePath(file));
    if (!folder->isValid() || !target->open(QIODevice::WriteOnly)) return done({},{},{"failed",{},"Could not stage the package.",0});
    target->setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
    auto url=jobOrigin;
    url.setPath("/device/v1/file");
    url.setQuery(QUrlQuery{{"name",file}});
    // A transfer that stalls for a minute ends. The package time limit ends a slow one.
    auto request=Team::prepare(url,60000);
    request.setRawHeader("Authorization","Device "+key);
    if (team->signedIn() && team->origin()==jobOrigin) if (const auto tls=team->tls()) request.setSslConfiguration(*tls);
    auto *reply=network.get(request);
    auto hash=std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    auto received=std::make_shared<qint64>(0);
    auto problem=std::make_shared<QString>();
    auto store=[reply,target,hash,received,problem]{
        const auto data=reply->readAll();
        if (!problem->isEmpty()) return;
        *received+=data.size();
        if (*received>2048*mib) {*problem="The package is larger than 2 GiB.";return reply->abort();}
        if (target->write(data)!=data.size()) {*problem="Could not stage the package.";return reply->abort();}
        hash->addData(data);
    };
    connect(reply,&QNetworkReply::readyRead,reply,store);
    QTimer::singleShot(qMax(1,timeout)*1000,reply,[reply,problem]{
        if (reply->isFinished()) return;
        *problem="The package download took longer than its time limit.";
        reply->abort();
    });
    connect(reply,&QNetworkReply::finished,reply,&QObject::deleteLater);
    connect(reply,&QNetworkReply::finished,this,[reply,store,target,hash,problem,folder,sha256,done]{
        const auto status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool refused=problem->isEmpty() && (status!=200 || reply->error()!=QNetworkReply::NoError);
        if (refused) *problem="The package download failed.";
        if (problem->isEmpty()) store();
        target->close();
        const auto name=QFileInfo(target->fileName()).fileName(),from=originOf(reply->url());
        if (!problem->isEmpty()) {
            qCWarning(lcTeam).noquote()<<QString("Could not download the package %1 from %2: %3").arg(name,from,refused?failure(reply,status)+".":
                target->error()!=QFileDevice::NoError?target->errorString()+".":*problem);
            return done({},{},{"failed",{},*problem,0});
        }
        if (const auto received=QString::fromLatin1(hash->result().toHex());received!=sha256) {
            qCWarning(lcTeam).noquote()<<QString("The package %1 from %2 does not match its signed digest: expected %3, received %4 (%5).")
                .arg(name,from,sha256,received,Log::size(target->size()));
            return done({},{},{"refused",{},"The package does not match its signed digest.",0});
        }
        done(folder,target->fileName(),{});
    });
}
void Managed::sequence(QList<Packages::Command> commands,std::shared_ptr<QTemporaryDir> folder,qint64 deadline,QString log,Then then) {
    if (commands.isEmpty()) return then({"done",log,{},0});
    const auto command=commands.takeFirst();
    const auto left=deadline-QDateTime::currentSecsSinceEpoch();
    if (left<1) return then({"failed",log,"Stopped at the package time limit.",-1});
    spawn(command.program,command.arguments,command.environment,folder,int(left),[this,commands,folder,deadline,log,then,command](Outcome result){
        if (result.status!="done") {
            const auto last=tail(result.output);
            qCWarning(lcTeam).noquote()<<QString("Package command %1 failed with exit code %2%3.%4").arg((QStringList{command.program}+command.arguments).join(' '),
                QString::number(result.exit),result.error.isEmpty()?QString():": "+result.error.chopped(result.error.endsWith('.')?1:0),
                last.isEmpty()?QString():" Output ends with: "+last);
        }
        result.output=capped(log+result.output,outputLimit);
        if (result.status!="done") return then(result);
        sequence(commands,folder,deadline,result.output,then);
    });
}
void Managed::workflow(const Run &run,const QJsonObject &manifest) {
    auto flow=std::make_shared<Packages::Workflow>();
    if (const auto problem=Packages::workflow(manifest,run.job,platformName(),*flow);!problem.isEmpty())
        return finish(run,"refused",{},problem,0);
    // The consent check used the kind from the poll, so it must be what the signed steps need.
    if (flow->kind!=run.kind) return finish(run,"refused",{},"The job does not match the signed library.",0);
    proceed(run,flow,std::make_shared<QJsonArray>(),false);
}
// Runs the next step and reports every step's result when the workflow ends.
void Managed::proceed(const Run &run,std::shared_ptr<Packages::Workflow> flow,std::shared_ptr<QJsonArray> results,bool failed) {
    if (results->size()>=flow->steps.size()) {
        int completed=0;
        for (const auto &step:*results) completed+=step.toObject()["status"].toString()=="done";
        return finish(run,{failed?"failed":"done",QString("%1 of %2 steps done.").arg(completed).arg(results->size()),
                           failed?"A step failed.":QString(),failed?1:0},*results);
    }
    const auto step=flow->steps.at(results->size());
    if (failed && !flow->proceed) {
        results->append(QJsonObject{{"job",step.job},{"status","skipped"},{"exit",QJsonValue::Null}});
        return proceed(run,flow,results,failed);
    }
    const auto started=QDateTime::currentSecsSinceEpoch();
    auto next=[this,run,flow,results,failed,started,job=step.job](Outcome result){
        results->append(QJsonObject{{"job",job},{"status",result.status},
                                    {"exit",result.status=="refused"?QJsonValue(QJsonValue::Null):QJsonValue(result.exit)},
                                    {"output",capped(result.output,16384)},{"error",capped(result.error,2048)},
                                    {"started",started},{"finished",qMax(started,QDateTime::currentSecsSinceEpoch())}});
        proceed(run,flow,results,failed || result.status!="done");
    };
    if (step.type=="builtin") diagnose(step.job,next);
    else if (step.type=="script") script(step.entry,step.args,next);
    else package(step.entry,next);
}
void Managed::finish(const Run &run,const Outcome &result,const QJsonArray &steps) {
    finish(run,result.status,result.output,result.error,result.exit,steps);
}
void Managed::finish(const Run &run,QString status,QString output,QString error,int exit,QJsonArray steps) {
    QJsonObject body{{"run",run.id},{"status",status},{"output",capped(output,outputLimit)},{"error",capped(error,2048)},
                     {"started",run.started},{"finished",qMax(run.started,QDateTime::currentSecsSinceEpoch())}};
    body["exit"]=status=="refused"?QJsonValue(QJsonValue::Null):QJsonValue(exit);
    if (!steps.isEmpty()) body["steps"]=steps;
    // The result route takes 512 KiB and escaping can grow output, so output shrinks until the result fits.
    auto data=QJsonDocument(body).toJson(QJsonDocument::Compact);
    for (int cap=8192;data.size()>480*1024 && cap>=128;cap/=2) {
        for (qsizetype i=0;i<steps.size();++i) {
            auto step=steps[i].toObject();
            step["output"]=capped(step["output"].toString(),cap);
            steps[i]=step;
        }
        if (!steps.isEmpty()) body["steps"]=steps;
        body["output"]=capped(output,cap);
        data=QJsonDocument(body).toJson(QJsonDocument::Compact);
    }
    record(run.job+" · "+status+(error.isEmpty()?QString():" · "+error));
    const auto summary=QString("Background job #%1 %2 ended as %3 after %4%5%6").arg(QString::number(run.id),run.job,status,
        Log::duration((QDateTime::currentSecsSinceEpoch()-run.started)*1000),status=="refused"?QString():QString(" with exit code %1").arg(exit),
        error.isEmpty()?QString("."):": "+error);
    if (status=="done") qCInfo(lcTeam).noquote()<<summary;
    else qCWarning(lcTeam).noquote()<<summary;
    fetch("/device/v1/result",data,64*1024,[](int,QByteArray,QString){});
}
QByteArray Managed::storedKey(const QString &account) {
    const auto stored=Secrets::load(account);
    QSettings prefs;
    const auto legacy=prefs.value(account).toByteArray();
    const auto valid=[](const QByteArray &key){return keyPattern.match(QString::fromLatin1(key)).hasMatch();};
    if (stored.state==Secrets::State::Found && valid(stored.value)) {
        if (prefs.contains(account)) prefs.remove(account);
        return stored.value;
    }
    if (!valid(legacy)) return {};
    // Until the store accepts it, for example while the keychain is locked, the old copy stays and keeps working.
    if (stored.state!=Secrets::State::Failed && Secrets::save(account,legacy)) prefs.remove(account);
    return legacy;
}
QByteArray Managed::deviceKey(const QString &base) {
    if (const auto it=keys.constFind(base);it!=keys.cend()) return *it;
    const auto key=storedKey(base+"key");
    if (!key.isEmpty()) keys.insert(base,key);
    return key;
}
bool Managed::storeKey(const QString &base,const QByteArray &key) {
    if (!Secrets::save(base+"key",key)) return false;
    QSettings().remove(base+"key");
    keys.insert(base,key);
    return true;
}
void Managed::forgetKey(const QString &base) {
    Secrets::remove(base+"key");
    QSettings().remove(base+"key");
    keys.remove(base);
}
ArchiveUpload *Managed::archive(QString path,QString kind,qint64 recorded) {
    return new ArchiveUpload(team,std::move(path),std::move(kind),recorded,this);
}
}
