#include "takeover.h"
#include "brandinfo.h"
#include "log.h"
#include "update.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLocalSocket>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <csignal>
#include <climits>
#include <unistd.h>
#endif
#ifdef Q_OS_MACOS
#include <libproc.h>
#endif

namespace flux::TakeOver {
namespace {
QString file(const QString &profile) {return QDir(profile).filePath("instance.version");}
QString programOf(qint64 pid) {
#if defined(Q_OS_WIN)
    QString path;
    if (const HANDLE h=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,DWORD(pid))) {
        std::wstring text(32768,L'\0');
        DWORD size=DWORD(text.size());
        if (QueryFullProcessImageNameW(h,0,text.data(),&size)) path=QDir::fromNativeSeparators(QString::fromWCharArray(text.data(),int(size)));
        CloseHandle(h);
    }
    return path;
#elif defined(Q_OS_MACOS)
    char path[PROC_PIDPATHINFO_MAXSIZE]{};
    return proc_pidpath(int(pid),path,sizeof path)>0?QFile::decodeName(path):QString();
#else
    // After an update by the package manager the file is gone, and Linux says so.
    auto path=QFile::symLinkTarget(QString("/proc/%1/exe").arg(pid));
    if (path.endsWith(" (deleted)")) path.chop(10);
    return path;
#endif
}
// Never end a program that only got the number of an earlier one.
bool ours(const Other &other) {
    const auto name=QFileInfo(other.program).completeBaseName();
    return other.pid>0 && other.pid!=QCoreApplication::applicationPid() && !name.isEmpty() &&
        (!name.compare(QFileInfo(QCoreApplication::applicationFilePath()).completeBaseName(),Qt::CaseInsensitive) ||
         !name.compare(QStringLiteral(FLUX_UPDATE_PROGRAM),Qt::CaseInsensitive));
}
#ifdef Q_OS_WIN
// What Windows Installer and other setups send to a program whose files they replace.
BOOL CALLBACK askWindow(HWND window,LPARAM pid) {
    DWORD owner=0;
    GetWindowThreadProcessId(window,&owner);
    if (owner!=DWORD(pid)) return TRUE;
    DWORD_PTR answer=0;
    if (SendMessageTimeoutW(window,WM_QUERYENDSESSION,0,ENDSESSION_CLOSEAPP,SMTO_ABORTIFHUNG,1000,&answer) && answer)
        SendMessageTimeoutW(window,WM_ENDSESSION,TRUE,ENDSESSION_CLOSEAPP,SMTO_ABORTIFHUNG,1000,&answer);
    return TRUE;
}
#endif
void ask(qint64 pid) {
#if defined(Q_OS_WIN)
    EnumWindows(askWindow,LPARAM(pid));
#elif defined(Q_OS_MACOS)
    if (!MacUpdate::askToQuit(pid)) ::kill(pid_t(pid),SIGTERM);
#else
    ::kill(pid_t(pid),SIGTERM);
#endif
}
void force(qint64 pid) {
#ifdef Q_OS_WIN
    if (const HANDLE h=OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE,FALSE,DWORD(pid))) {TerminateProcess(h,1);WaitForSingleObject(h,5000);CloseHandle(h);}
#else
    ::kill(pid_t(pid),SIGKILL);
#endif
}
}
void note(const QString &profile) {
    QSaveFile f(file(profile));
    const auto text=QStringList{QString::number(QCoreApplication::applicationPid()),QCoreApplication::applicationVersion(),QCoreApplication::applicationFilePath()}.join('\n');
    if (!f.open(QIODevice::WriteOnly) || f.write(text.toUtf8())<0 || !f.commit())
        qCWarning(lcApp).noquote()<<"Could not write"<<f.fileName()+":"<<f.errorString();
}
Other running(const QLockFile &lock,const QString &profile) {
    Other other;
    QString host,name;
    if (!lock.getLockInfo(&other.pid,&host,&name)) return {};
    // A profile on a network drive may be in use on another computer.
    if (!host.isEmpty() && host!=QSysInfo::machineHostName()) return {};
    other.program=programOf(other.pid);
    // It may have taken the lock just now.
    for (int i=0;i<5;++i) {
        QFile f(file(profile));
        const auto lines=f.open(QIODevice::ReadOnly)?QString::fromUtf8(f.read(8192)).split('\n'):QStringList();
        if (lines.size()==3 && lines[0].toLongLong()==other.pid) {other.version=lines[1];other.program=lines[2];break;}
        QThread::msleep(60);
    }
    return other;
}
bool due(const Other &other,bool replace) {
    if (!ours(other)) return false;
    const auto here=QCoreApplication::applicationVersion();
    if (other.version.isEmpty() || Update::newer(here,other.version)) return true;
    return replace && !Update::newer(other.version,here) && QFileInfo(other.program)!=QFileInfo(QCoreApplication::applicationFilePath());
}
bool end(QLockFile &lock,const QString &name,const Other &other) {
    qCInfo(lcApp).noquote()<<"Version"<<(other.version.isEmpty()?QString("1.0.2 or earlier"):other.version)<<"still runs as process"<<other.pid
                           <<"from"<<other.program+". It ends, and"<<QCoreApplication::applicationVersion()<<"takes its place.";
    {
        QLocalSocket client;
        client.connectToServer(name+"-quit");
        if (client.waitForConnected(1500) && lock.tryLock(12000)) return true;
    }
    // Versions before 1.0.2 know no such request, and one that hangs does not hear it.
    if (!ours({other.pid,{},programOf(other.pid)})) return lock.tryLock(1000);
    ask(other.pid);
    if (lock.tryLock(6000)) return true;
#ifdef Q_OS_MACOS
    ::kill(pid_t(other.pid),SIGTERM); // A question in a window keeps an app from quitting.
    if (lock.tryLock(3000)) return true;
#endif
    qCWarning(lcApp)<<"It does not end by itself.";
    if (!ours({other.pid,{},programOf(other.pid)})) return lock.tryLock(1000);
    force(other.pid);
    return lock.tryLock(6000);
}
QString loose(const QString &program,const QStringList &folders) {
    const QFileInfo exe(program);
    if (program.isEmpty() || !exe.exists()) return {};
    QString root;
#if defined(Q_OS_MACOS)
    root=QDir::cleanPath(exe.path()+"/../..");
    if (!root.endsWith(".app") || !QFileInfo::exists(root+"/Contents/Resources/LICENSE")) return {};
#elif defined(Q_OS_WIN)
    root=exe.path();
    if (!QFileInfo::exists(root+"/licenses") || !QFileInfo::exists(root+"/qt.conf") || QFileInfo::exists(root+"/unins000.exe")) return {};
#else
    root=QDir::cleanPath(exe.path()+"/..");
    if (exe.dir().dirName()!="bin" || !QFileInfo::exists(root+"/share/licenses/"+QString::fromUtf8(brand::id))) return {};
#endif
    // Only below these folders, and never one of them itself.
    bool there=false;
    for (const auto &folder:folders) there|=!folder.isEmpty() && root.startsWith(QDir::cleanPath(folder)+"/");
    if (!there || QFileInfo(QCoreApplication::applicationFilePath()).filePath().startsWith(root+"/")) return {};
#ifndef Q_OS_MACOS
    // Someone may keep files of their own beside the program. Then it stays.
#ifdef Q_OS_WIN
    // The next version has the same folders and texts. Libraries and programs come and go.
    const QDir here(QCoreApplication::applicationDirPath());
    for (const auto &entry:QDir(root).entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot)) {
        const auto name=entry.fileName();
        const bool part=entry.isFile() && (!entry.suffix().compare("dll",Qt::CaseInsensitive) || (name.startsWith("Flux") && !entry.suffix().compare("exe",Qt::CaseInsensitive)));
        if (!part && !name.startsWith(".fluxdesk-") && !here.exists(name)) return {};
    }
#else
    for (const auto &name:QDir(root).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot))
        if (!name.startsWith(".fluxdesk-") && !QStringList{"FluxDesk","bin","lib","share"}.contains(name)) return {};
#endif
#endif
    return root;
}
bool tidy(const QString &program,QString *where) {
    QStringList folders;
    for (const auto place:{QStandardPaths::DownloadLocation,QStandardPaths::DesktopLocation,QStandardPaths::DocumentsLocation}) folders<<QStandardPaths::writableLocation(place);
    const auto root=loose(program,folders);
    if (root.isEmpty()) return false;
    if (where) *where=root;
    QString to;
    const bool gone=QFile::moveToTrash(root,&to);
    if (gone) qCInfo(lcApp).noquote()<<"The earlier copy in"<<root<<"is in the trash now.";
    else qCInfo(lcApp).noquote()<<"The earlier copy stays in"<<root+".";
    return gone;
}
}
