#include "log.h"
#include "revive.h"
#include <csignal>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QNetworkInformation>
#include <QScreen>
#include <QStandardPaths>
#include <QSysInfo>
#include <QTimer>
#include <QThread>
#include <QTimeZone>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/log.h>
}
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/syscall.h>
#endif

// One line per message:
//   2026-12-21 14:03:22.415 +05:30 WARN  flux.session   [Session transport] Host session 3f9a2c1b ended …
// Local time with its offset, the level, the category, the thread and the
// message. Further lines of a message are indented. A message that comes again
// right away is counted instead of written again.
namespace flux {
Q_LOGGING_CATEGORY(lcApp,"flux.app",QtInfoMsg)
Q_LOGGING_CATEGORY(lcSession,"flux.session",QtInfoMsg)
Q_LOGGING_CATEGORY(lcNet,"flux.net",QtInfoMsg)
Q_LOGGING_CATEGORY(lcCapture,"flux.capture",QtInfoMsg)
Q_LOGGING_CATEGORY(lcVideo,"flux.video",QtInfoMsg)
Q_LOGGING_CATEGORY(lcAudio,"flux.audio",QtInfoMsg)
Q_LOGGING_CATEGORY(lcInput,"flux.input",QtInfoMsg)
Q_LOGGING_CATEGORY(lcFiles,"flux.files",QtInfoMsg)
Q_LOGGING_CATEGORY(lcPrint,"flux.print",QtInfoMsg)
Q_LOGGING_CATEGORY(lcUsb,"flux.usb",QtInfoMsg)
Q_LOGGING_CATEGORY(lcRecording,"flux.recording",QtInfoMsg)
Q_LOGGING_CATEGORY(lcTeam,"flux.team",QtInfoMsg)
Q_LOGGING_CATEGORY(lcAccess,"flux.access",QtInfoMsg)
Q_LOGGING_CATEGORY(lcRemote,"flux.remote",QtInfoMsg)

namespace {
// A file holds up to 4 MiB, and the four before it stay as name.1.log to
// name.4.log. With failures and milestones only, that lasts a long time.
constexpr qint64 fileLimit=4*1024*1024;
constexpr int keptFiles=4;
// Characters of one message. The rest is cut.
constexpr qsizetype longest=16384;
#ifdef Q_OS_WIN
using Handle=HANDLE;
const Handle none=INVALID_HANDLE_VALUE;
#else
using Handle=int;
constexpr Handle none=-1;
#endif

struct Sink {
    std::mutex lock;
    Log::Role role=Log::Role::App;
    bool console=false; // Lines go to stderr instead of a file.
    QString folder,base,path,marker;
    Handle file=none;
    qint64 size=0,rotateAt=fileLimit;
    qint64 started=0; // When start() ran, in milliseconds since 1970.
    QtMessageHandler previous=nullptr;
    QByteArray last,lastHead;
    int repeats=0;
    qint64 repeatSince=0;
};
// Never destroyed. Qt may still report something while static objects go away.
Sink &sink() {static auto *s=new Sink;return *s;}
std::atomic<Qt::HANDLE> mainThread{nullptr};
// For the crash handlers, which may neither lock nor allocate.
std::atomic<qintptr> crashTarget{-1};
std::atomic<int> zoneOffset{0}; // Seconds east of UTC, as of the last line.

QByteArray stamp(const QDateTime &now) {
    const int offset=now.offsetFromUtc(),minutes=qAbs(offset)/60;
    zoneOffset.store(offset,std::memory_order_relaxed);
    char zone[8];
    std::snprintf(zone,sizeof zone,"%c%02d:%02d",offset<0?'-':'+',minutes/60,minutes%60);
    return now.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")).toLatin1()+' '+zone;
}
const char *severity(QtMsgType type) {
    switch (type) {
    case QtDebugMsg: return "DEBUG";
    case QtInfoMsg: return "INFO ";
    case QtWarningMsg: return "WARN ";
    case QtCriticalMsg: return "ERROR";
    case QtFatalMsg: return "FATAL";
    }
    return "     ";
}
// The name the thread has in the system. Qt names its threads after the
// objectName or the class, and the QUIC transport names its own.
QByteArray threadName() {
    if (QThread::currentThreadId()==mainThread.load(std::memory_order_relaxed)) return "main";
    thread_local QByteArray known;
    if (!known.isEmpty()) return known;
#ifdef Q_OS_WIN
    using Describe=HRESULT (WINAPI *)(HANDLE,PWSTR *);
    static const auto describe=reinterpret_cast<Describe>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"GetThreadDescription"));
    PWSTR text=nullptr;
    if (describe && SUCCEEDED(describe(GetCurrentThread(),&text)) && text) {
        known=QString::fromWCharArray(text).toUtf8();
        LocalFree(text);
    }
    if (known.isEmpty()) known="t"+QByteArray::number(quint64(GetCurrentThreadId()));
#else
    char name[64]{};
    if (!pthread_getname_np(pthread_self(),name,sizeof name)) known=name;
    if (known.isEmpty()) {
#if defined(Q_OS_DARWIN)
        quint64 id=0;
        pthread_threadid_np(nullptr,&id);
        known="t"+QByteArray::number(id);
#elif defined(Q_OS_LINUX)
        known="t"+QByteArray::number(qint64(syscall(SYS_gettid)));
#else
        known="t"+QByteArray::number(quintptr(pthread_self()),16);
#endif
    }
#endif
    return known;
}
QByteArray body(const QString &message) {
    auto text=message.size()>longest ? message.left(longest)+QString(" … (%1 more characters)").arg(message.size()-longest) : message;
    text.remove(QChar('\r'));
    while (text.endsWith(QChar('\n')) || text.endsWith(QChar(' '))) text.chop(1);
    text.replace(QChar('\n'),QStringLiteral("\n    "));
    return text.toUtf8();
}

bool open(Sink &s) {
#ifdef Q_OS_WIN
    // Appends from several processes never overwrite each other, and the file
    // can be renamed while it is open.
    s.file=CreateFileW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(s.path).utf16()),
                       FILE_APPEND_DATA|FILE_READ_ATTRIBUTES|SYNCHRONIZE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                       nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (s.file==INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    s.size=GetFileSizeEx(s.file,&size) ? size.QuadPart : 0;
#else
    s.file=::open(QFile::encodeName(s.path).constData(),O_WRONLY|O_CREAT|O_APPEND|O_CLOEXEC|O_NOFOLLOW,0600);
    if (s.file<0) return false;
    struct stat st{};
    if (fstat(s.file,&st) || !S_ISREG(st.st_mode)) {::close(s.file);s.file=none;return false;}
    s.size=st.st_size;
#endif
    s.rotateAt=fileLimit;
    crashTarget.store(qintptr(s.file));
    return true;
}
void close(Sink &s) {
    if (s.file==none) return;
    crashTarget.store(-1);
#ifdef Q_OS_WIN
    CloseHandle(s.file);
#else
    ::close(s.file);
#endif
    s.file=none;
}
QString numbered(const Sink &s,int n) {
    return n ? QString("%1/%2.%3.log").arg(s.folder,s.base).arg(n) : s.path;
}
void rotate(Sink &s) {
    close(s);
    QFile::remove(numbered(s,keptFiles));
    for (int n=keptFiles-1;n>=0;--n) if (QFileInfo::exists(numbered(s,n))) QFile::rename(numbered(s,n),numbered(s,n+1));
    if (!open(s)) return;
    // Someone keeps the old file open without letting it be renamed. Try again later.
    if (s.size>=fileLimit) s.rotateAt=s.size+fileLimit/4;
}
void write(Sink &s,const QByteArray &line) {
    if (s.console) {
        std::fwrite(line.constData(),1,size_t(line.size()),stderr);
        std::fflush(stderr);
        return;
    }
    if (s.file==none) return;
#ifdef Q_OS_WIN
    DWORD done=0;
    WriteFile(s.file,line.constData(),DWORD(line.size()),&done,nullptr);
#else
    for (qsizetype at=0;at<line.size();) {
        const auto n=::write(s.file,line.constData()+at,size_t(line.size()-at));
        if (n<0 && errno==EINTR) continue;
        if (n<=0) break;
        at+=n;
    }
#endif
    s.size+=line.size();
    if (s.size>=s.rotateAt) rotate(s);
}
// With the lock held.
void repeated(Sink &s,const QByteArray &when,qint64 now) {
    if (!s.repeats) return;
    write(s,when+' '+s.lastHead+"Same message "+QByteArray::number(s.repeats)+(s.repeats==1?" more time in ":" more times in ")+
            Log::duration(now-s.repeatSince).toUtf8()+".\n");
    s.repeats=0;
}
void handle(QtMsgType type,const QMessageLogContext &context,const QString &message) {
    auto &s=sink();
    const QByteArray category=context.category && *context.category ? context.category : "default";
    auto text=body(message);
    // Debug builds know where a message comes from.
    const bool problem=type==QtWarningMsg || type==QtCriticalMsg || type==QtFatalMsg;
    if (problem && context.file && context.line)
        text+=" ("+QFileInfo(QString::fromUtf8(context.file)).fileName().toUtf8()+':'+QByteArray::number(context.line)+')';
    const auto now=QDateTime::currentDateTime();
    const auto head=QByteArray(severity(type))+' '+category.leftJustified(14)+" ["+threadName()+"] ";
    {
        const std::lock_guard guard(s.lock);
        const auto ms=now.toMSecsSinceEpoch();
        const auto key=category+char('0'+int(type))+text;
        if (type!=QtFatalMsg && key==s.last) {
            if (!s.repeats++) s.repeatSince=ms;
            if (ms-s.repeatSince>=60000) repeated(s,stamp(now),ms);
        } else {
            const auto when=stamp(now);
            repeated(s,when,ms);
            s.last=key;s.lastHead=head;
            write(s,when+' '+head+text+'\n');
        }
    }
    if (!s.console && s.previous) s.previous(type,context,message);
}

// A crash gets one last line. Only plain arithmetic and a system call may
// run then, so the time is put together by hand.
struct Line {
    char text[512];
    int size=0;
    void add(const char *s) {while (*s && size<int(sizeof text)-1) text[size++]=*s++;}
    void number(quint64 value,int width,int base=10) {
        char digits[24];
        int n=0;
        do {digits[n++]="0123456789abcdef"[value%base];value/=base;} while (value && n<24);
        while (n<width && n<24) digits[n++]='0';
        while (n && size<int(sizeof text)-1) text[size++]=digits[--n];
    }
};
// Days since 1970-01-01 as a date (Howard Hinnant's days_from_civil, reversed).
void civil(qint64 days,quint64 &year,quint64 &month,quint64 &day) {
    days+=719468;
    const qint64 era=(days>=0?days:days-146096)/146097;
    const auto doe=quint64(days-era*146097);
    const auto yoe=(doe-doe/1460+doe/36524-doe/146096)/365;
    const auto doy=doe-(365*yoe+yoe/4-yoe/100);
    const auto mp=(5*doy+2)/153;
    day=doy-(153*mp+2)/5+1;
    month=mp<10?mp+3:mp-9;
    year=quint64(qint64(yoe)+era*400+(month<=2));
}
// "<what>, <label><code in hex> in <module>+0x<position>."
void crashLine(const char *what,const char *label=nullptr,quint64 code=0,const char *module=nullptr,quint64 position=0) {
    const auto target=crashTarget.load();
    if (target==-1) return;
    qint64 ms=0;
#ifdef Q_OS_WIN
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ms=qint64(((quint64(ft.dwHighDateTime)<<32)|ft.dwLowDateTime)/10000)-11644473600000LL;
#else
    timespec ts{};
    clock_gettime(CLOCK_REALTIME,&ts);
    ms=qint64(ts.tv_sec)*1000+ts.tv_nsec/1000000;
#endif
    const int offset=zoneOffset.load(std::memory_order_relaxed);
    const qint64 local=ms+qint64(offset)*1000;
    qint64 days=local/86400000,rest=local%86400000;
    if (rest<0) {rest+=86400000;--days;}
    quint64 year=0,month=0,day=0;
    civil(days,year,month,day);
    Line line;
    line.number(year,4);line.add("-");line.number(month,2);line.add("-");line.number(day,2);line.add(" ");
    line.number(quint64(rest/3600000),2);line.add(":");line.number(quint64(rest/60000%60),2);line.add(":");
    line.number(quint64(rest/1000%60),2);line.add(".");line.number(quint64(rest%1000),3);
    line.add(offset<0?" -":" +");line.number(quint64(qAbs(offset)/3600),2);line.add(":");line.number(quint64(qAbs(offset)/60%60),2);
    line.add(" FATAL flux.app       [crash] ");
    line.add(what);
    if (label) {line.add(label);line.number(code,8,16);}
    if (module) {line.add(" in ");line.add(module);line.add("+0x");line.number(position,1,16);}
    line.add(".\n");
#ifdef Q_OS_WIN
    DWORD done=0;
    WriteFile(HANDLE(target),line.text,DWORD(line.size),&done,nullptr);
#else
    [[maybe_unused]] const auto n=::write(int(target),line.text,size_t(line.size));
#endif
}
#ifdef Q_OS_WIN
LPTOP_LEVEL_EXCEPTION_FILTER earlierFilter=nullptr;
LONG WINAPI crashed(EXCEPTION_POINTERS *info) {
    // Which program or library it happened in, and where in it.
    const auto address=quintptr(info->ExceptionRecord->ExceptionAddress);
    HMODULE module=nullptr;
    char path[MAX_PATH]{};
    const char *name=nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address),&module) && GetModuleFileNameA(module,path,MAX_PATH)) {
        name=path;
        for (const char *c=path;*c;++c) if (*c=='\\' || *c=='/') name=c+1;
    }
    crashLine("The process crashed",", exception 0x",info->ExceptionRecord->ExceptionCode,name,name?address-quintptr(module):0);
    Revive::now();
    return earlierFilter ? earlierFilter(info) : EXCEPTION_CONTINUE_SEARCH;
}
// Windows ends a program with a broken heap without asking the filter above.
LONG CALLBACK broken(EXCEPTION_POINTERS *info) {
    if (info->ExceptionRecord->ExceptionCode==0xC0000374) {crashLine("The process crashed",", its memory was damaged, exception 0x",0xC0000374);Revive::now();}
    return EXCEPTION_CONTINUE_SEARCH;
}
void aborted(int) {crashLine("The process aborted (SIGABRT)");Revive::now();}
#else
void crashed(int number) {
    const char *name=number==SIGSEGV?"The process crashed with SIGSEGV":number==SIGBUS?"The process crashed with SIGBUS":
                     number==SIGILL?"The process crashed with SIGILL":number==SIGFPE?"The process crashed with SIGFPE":
                     "The process aborted (SIGABRT)";
    crashLine(name);
    Revive::now();
    // SA_RESETHAND made the default action current again. It ends the process
    // as it would have, so that the system still writes its crash report.
    ::raise(number);
}
#endif
std::terminate_handler earlierTerminate=nullptr;
[[noreturn]] void terminated() {
    QString what="without an exception";
    if (const auto e=std::current_exception()) {
        try {std::rethrow_exception(e);}
        catch (const std::exception &error) {what="after an exception nobody caught: "+QString::fromUtf8(error.what());}
        catch (...) {what="after an exception nobody caught";}
    }
    // Not through the log as usual, which this thread may be in the middle of.
    crashLine(("Terminating "+what).toUtf8().constData());
    if (earlierTerminate) earlierTerminate();
    std::abort();
}
#ifndef FLUX_LITE
// FFmpeg reports why a hardware encoder or a decoder could not open only
// through its own log. At most 30 lines a minute: a broken stream can repeat
// an error for every frame.
void codecLog(void *object,int level,const char *format,va_list args) {
    if (level>av_log_get_level()) return;
    static std::atomic<qint64> window{0};
    static std::atomic<int> count{0};
    const auto now=QDateTime::currentMSecsSinceEpoch();
    if (now-window.load()>=60000) {
        window.store(now);
        if (const int skipped=count.exchange(0)-30;skipped>0)
            qCWarning(lcVideo).noquote()<<"FFmpeg reported"<<skipped<<"more problems in a minute that were not logged.";
    }
    if (++count>30) return;
    char text[1024];
    int prefix=1;
    av_log_format_line2(object,level,format,args,text,sizeof text,&prefix);
    const auto message=QString::fromUtf8(text).trimmed();
    if (message.isEmpty()) return;
    if (level<=AV_LOG_ERROR) qCWarning(lcVideo).noquote()<<"FFmpeg:"<<message;
    else qCDebug(lcVideo).noquote()<<"FFmpeg:"<<message;
}
#endif
QString folderFor() {
#if defined(Q_OS_MACOS)
    return QDir::homePath()+"/Library/Logs/"+QCoreApplication::applicationName();
#elif defined(Q_OS_WIN) || defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/logs";
#else
    // The XDG state folder, such as ~/.local/state/FluxDesk/FluxDesk/logs.
    auto state=qEnvironmentVariable("XDG_STATE_HOME");
    if (!QDir::isAbsolutePath(state)) state=QDir::homePath()+"/.local/state";
    const auto organization=QCoreApplication::organizationName(),name=QCoreApplication::applicationName();
    return state+"/"+(organization.isEmpty()?name:organization+"/"+name)+"/logs";
#endif
}
const char *reachability(QNetworkInformation::Reachability value) {
    switch (value) {
    case QNetworkInformation::Reachability::Online: return "online";
    case QNetworkInformation::Reachability::Site: return "connected to a site network without internet";
    case QNetworkInformation::Reachability::Local: return "connected to a local network only";
    case QNetworkInformation::Reachability::Disconnected: return "disconnected";
    case QNetworkInformation::Reachability::Unknown: break;
    }
    return "unknown";
}
const char *medium(QNetworkInformation::TransportMedium value) {
    switch (value) {
    case QNetworkInformation::TransportMedium::Ethernet: return "Ethernet";
    case QNetworkInformation::TransportMedium::WiFi: return "Wi-Fi";
    case QNetworkInformation::TransportMedium::Cellular: return "cellular";
    case QNetworkInformation::TransportMedium::Bluetooth: return "Bluetooth";
    case QNetworkInformation::TransportMedium::Unknown: break;
    }
    return "an unknown medium";
}
QString describe(const QScreen *screen) {
    const auto area=screen->geometry();
    return QString("%1 %2x%3 at %4,%5, scale %6, %7 Hz").arg(screen->name()).arg(area.width()).arg(area.height())
        .arg(area.x()).arg(area.y()).arg(screen->devicePixelRatio()).arg(qRound(screen->refreshRate()));
}
void watch(QScreen *screen) {
    QObject::connect(screen,&QScreen::geometryChanged,screen,[screen]{
        qCInfo(lcApp).noquote()<<"Screen changed:"<<describe(screen);
    });
}
}

namespace Log {
void start(Role role) {
    auto &s=sink();
    if (s.started) return;
    s.started=QDateTime::currentMSecsSinceEpoch();
    s.role=role;
    mainThread.store(QThread::currentThreadId());
    QString problem;
    if (role==Role::LoginWindow) {
        s.console=true;
#ifdef Q_OS_WIN
        crashTarget.store(qintptr(GetStdHandle(STD_ERROR_HANDLE)));
#else
        crashTarget.store(qintptr(STDERR_FILENO));
#endif
    } else {
        s.folder=folderFor();
        const auto name=QCoreApplication::applicationName();
        s.base=role==Role::Companion ? name+"-companion" : role==Role::Agent ? name+"-agent" : name;
        s.path=s.folder+"/"+s.base+".log";
        if (!QDir().mkpath(s.folder)) problem="Could not create the log folder "+QDir::toNativeSeparators(s.folder)+".";
#ifndef Q_OS_WIN
        else ::chmod(QFile::encodeName(s.folder).constData(),0700);
#endif
        if (problem.isEmpty() && !open(s)) {
#ifdef Q_OS_WIN
            problem="Could not open the log file "+QDir::toNativeSeparators(s.path)+": "+systemError(GetLastError());
#else
            problem="Could not open the log file "+s.path+": "+systemError(errno);
#endif
        }
        if (!problem.isEmpty()) {s.folder.clear();s.path.clear();}
    }
    s.previous=qInstallMessageHandler(&handle);
#ifdef Q_OS_WIN
    earlierFilter=SetUnhandledExceptionFilter(&crashed);
    AddVectoredExceptionHandler(0,&broken);
    signal(SIGABRT,&aborted);
    _set_abort_behavior(0,_WRITE_ABORT_MSG|_CALL_REPORTFAULT); // No window that waits for someone.
    ULONG spare=65536;
    SetThreadStackGuarantee(&spare); // For the line in the log when the stack is full.
#else
    // The handler needs a stack of its own when that of the main thread is full.
    alignas(16) static char spare[65536];
    stack_t own{};
    own.ss_sp=spare;own.ss_size=sizeof spare;
    sigaltstack(&own,nullptr);
    struct sigaction action{};
    action.sa_handler=&crashed;
    sigemptyset(&action.sa_mask);
    action.sa_flags=SA_RESETHAND|SA_ONSTACK;
    for (const int number:{SIGSEGV,SIGBUS,SIGILL,SIGFPE,SIGABRT}) sigaction(number,&action,nullptr);
#endif
    earlierTerminate=std::set_terminate(&terminated);
#ifndef FLUX_LITE
    av_log_set_callback(&codecLog);
#endif
    const char *roles[]={"the app","the companion window","the agent for access before sign-in","the agent at the login window"};
#ifdef FLUX_LITE
    const char *edition="Lite";
#else
    const char *edition="Full";
#endif
#ifdef QT_DEBUG
    const char *build="debug";
#else
    const char *build="release";
#endif
    qCInfo(lcApp).noquote()<<QString("===== %1 %2 started as %3, process %4 =====").arg(QCoreApplication::applicationName(),
        QCoreApplication::applicationVersion(),QString::fromLatin1(roles[int(role)])).arg(QCoreApplication::applicationPid());
    qCInfo(lcApp).noquote()<<QString("%1 edition, %2 build for %3 with Qt %4, running Qt %5.").arg(QString::fromLatin1(edition),
        QString::fromLatin1(build),QSysInfo::buildCpuArchitecture(),QStringLiteral(QT_VERSION_STR),QString::fromLatin1(qVersion()));
    qCInfo(lcApp).noquote()<<QString("System: %1, %2 %3, %4, host %5, locale %6, time zone %7.").arg(QSysInfo::prettyProductName(),
        QSysInfo::kernelType(),QSysInfo::kernelVersion(),QSysInfo::currentCpuArchitecture(),QSysInfo::machineHostName(),
        QLocale::system().name(),QString::fromUtf8(QTimeZone::systemTimeZoneId()));
    if (!problem.isEmpty()) qCWarning(lcApp).noquote()<<problem<<"Messages go to the console only.";
    else if (!s.console) qCInfo(lcApp).noquote()<<"Log:"<<QDir::toNativeSeparators(s.path)
        <<"Info and above. QT_LOGGING_RULES=\"flux.*.debug=true\" adds details.";
}
void environment() {
    auto *app=QCoreApplication::instance();
    if (!app) return;
    if (auto *gui=qobject_cast<QGuiApplication *>(app)) {
        QStringList screens;
        for (auto *screen:QGuiApplication::screens()) {screens<<describe(screen);watch(screen);}
        qCInfo(lcApp).noquote()<<QString("Platform %1 with %2 screen(s): %3.").arg(gui->platformName()).arg(screens.size()).arg(screens.join("; "));
        QObject::connect(gui,&QGuiApplication::screenAdded,gui,[](QScreen *screen){
            qCInfo(lcApp).noquote()<<"Screen added:"<<describe(screen);
            watch(screen);
        });
        QObject::connect(gui,&QGuiApplication::screenRemoved,gui,[](QScreen *screen){
            qCInfo(lcApp).noquote()<<"Screen removed:"<<screen->name();
        });
    }
    // A session that drops is often a network that went away here.
    if (!QNetworkInformation::loadDefaultBackend()) {
        qCDebug(lcNet)<<"The network status of this system is unavailable.";
        return;
    }
    auto *net=QNetworkInformation::instance();
    qCInfo(lcNet).noquote()<<"Network is"<<reachability(net->reachability())<<"over"<<medium(net->transportMedium())
                           <<QString("(%1).").arg(net->backendName());
    QObject::connect(net,&QNetworkInformation::reachabilityChanged,app,[](QNetworkInformation::Reachability value){
        qCInfo(lcNet).noquote()<<"Network is now"<<QString::fromLatin1(reachability(value))+".";
    });
    QObject::connect(net,&QNetworkInformation::transportMediumChanged,app,[](QNetworkInformation::TransportMedium value){
        qCInfo(lcNet).noquote()<<"Network now uses"<<QString::fromLatin1(medium(value))+".";
    });
}
namespace {bool hasty=false;}
bool stumbled() {return hasty;}
void claim() {
    auto &s=sink();
    if (s.folder.isEmpty() || !s.marker.isEmpty()) return;
    s.marker=s.folder+"/"+s.base+".running";
    QFile earlier(s.marker);
    if (earlier.open(QIODevice::ReadOnly)) {
        auto what=QString::fromUtf8(earlier.read(256)).trimmed();
        earlier.close();
        hasty=!what.endsWith("settled");
        what=what.section('\n',0,0);
        qCWarning(lcApp).noquote()<<"The previous run ("+what+") did not exit normally. It may have crashed, or the system "
                                    "ended it, for example at sign-out. Its last lines are earlier in this log.";
    }
    QFile mark(s.marker);
    if (mark.open(QIODevice::WriteOnly|QIODevice::Truncate))
        mark.write(QString("process %1, started %2").arg(QCoreApplication::applicationPid())
                   .arg(QDateTime::fromMSecsSinceEpoch(s.started).toString(Qt::ISODate)).toUtf8());
    QTimer::singleShot(60000,qApp,[path=s.marker]{
        QFile mark(path);
        if (mark.open(QIODevice::WriteOnly|QIODevice::Append)) mark.write("\nsettled");
    });
}
int finish(int code) {
    Revive::stop();
    auto &s=sink();
    if (!s.started) return code;
    qCInfo(lcApp).noquote()<<QString("Exiting with code %1 after %2.").arg(code).arg(duration(QDateTime::currentMSecsSinceEpoch()-s.started));
    if (!s.marker.isEmpty()) QFile::remove(std::exchange(s.marker,QString()));
    return code;
}
QString folder() {return sink().folder;}
QString file() {return sink().path;}
QString systemError(qint64 code) {
#ifdef Q_OS_WIN
    const auto value=DWORD(code);
    wchar_t *text=nullptr;
    const auto length=FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER|FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,
                                     nullptr,value,0,reinterpret_cast<wchar_t *>(&text),0,nullptr);
    const auto message=length ? QString::fromWCharArray(text,int(length)).trimmed() : QString();
    LocalFree(text);
    const auto number=value>0xffff ? QString("0x%1").arg(value,8,16,QChar('0')) : QString("error %1").arg(value);
    return message.isEmpty() ? number : message+" ("+number+")";
#else
    return QString::fromLocal8Bit(std::strerror(int(code)))+QString(" (errno %1)").arg(code);
#endif
}
QString duration(qint64 ms) {
    if (ms<0) ms=0;
    if (ms<10000) return QString::number(double(ms)/1000,'f',1)+" s";
    const qint64 s=ms/1000;
    if (s<60) return QString("%1 s").arg(s);
    if (s<3600) return QString("%1m %2s").arg(s/60).arg(s%60,2,10,QChar('0'));
    return QString("%1h %2m %3s").arg(s/3600).arg(s/60%60,2,10,QChar('0')).arg(s%60,2,10,QChar('0'));
}
QString size(qint64 bytes) {
    if (bytes<1024) return QString("%1 bytes").arg(bytes);
    const char *units[]={"KiB","MiB","GiB","TiB"};
    double value=double(bytes);
    int unit=-1;
    while (value>=1024 && unit<3) {value/=1024;++unit;}
    return QString("%1 %2").arg(value,0,'f',value<10?1:0).arg(QString::fromLatin1(units[unit]));
}
QString fingerprint(const QByteArray &publicKey) {
    return publicKey.isEmpty() ? QString("unknown") : QString::fromLatin1(publicKey.left(4).toHex().toUpper());
}
}
}
