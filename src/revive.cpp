#include "revive.h"
#include <QByteArray>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef Q_OS_WIN
#include <windows.h>
#elif !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>
extern char **environ;
#endif

namespace flux::Revive {
namespace {
constexpr const char *mark="--after-crash=";
constexpr int most=5;
constexpr long long hour=3600000;
#if defined(Q_OS_WIN) || (!defined(Q_OS_ANDROID) && !defined(Q_OS_IOS))
// All of it is made in advance. Memory may be broken when it is needed.
std::atomic<bool> ready{false};
long long since=0,settle=0;
int count=0;
#endif
#ifdef Q_OS_WIN
wchar_t program[32768],again[33000],afresh[33000];
long long uptime() {return static_cast<long long>(GetTickCount64());}
#elif !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
char program[4096],again[64],afresh[64],quiet[]="--background";
posix_spawnattr_t attributes;
posix_spawn_file_actions_t actions;
long long uptime() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC,&t);
    return static_cast<long long>(t.tv_sec)*1000+t.tv_nsec/1000000;
}
#endif
}
int arrived(int argc,char **argv) {
    for (int i=1;i<argc;++i) if (!strncmp(argv[i],mark,strlen(mark))) {
        long process=0;
        int times=0;
        if (sscanf(argv[i]+strlen(mark),"%ld:%d",&process,&times)!=2 || process<=0 || times<1) return 0;
        // It still holds the profile and the port while the system writes its report.
#ifdef Q_OS_WIN
        if (const HANDLE h=OpenProcess(SYNCHRONIZE,FALSE,DWORD(process))) {WaitForSingleObject(h,120000);CloseHandle(h);}
#elif !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
        for (int waited=0;waited<1200 && getppid()==pid_t(process);++waited) usleep(100000);
#endif
        return times;
    }
    return 0;
}
void enable(const QString &path,int before,int settleMs) {
#if defined(Q_OS_WIN)
    const auto file=path.toStdWString();
    if (ready.load() || file.empty() || file.size()>=32000 || file.find(L'"')!=std::wstring::npos) return;
    wcscpy_s(program,file.c_str());
    const auto id=GetCurrentProcessId();
    swprintf_s(again,L"\"%ls\" --background --after-crash=%lu:%d",program,id,before+1);
    swprintf_s(afresh,L"\"%ls\" --background --after-crash=%lu:1",program,id);
#elif !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    const auto file=path.toLocal8Bit();
    if (ready.load() || file.isEmpty() || size_t(file.size())>=sizeof program) return;
    memcpy(program,file.constData(),size_t(file.size())+1);
    snprintf(again,sizeof again,"%s%ld:%d",mark,long(getpid()),before+1);
    snprintf(afresh,sizeof afresh,"%s%ld:1",mark,long(getpid()));
    if (posix_spawnattr_init(&attributes) || posix_spawn_file_actions_init(&actions)) return;
    sigset_t none,all;
    sigemptyset(&none);sigfillset(&all);
    posix_spawnattr_setsigmask(&attributes,&none);
    posix_spawnattr_setsigdefault(&attributes,&all);
    short flags=POSIX_SPAWN_SETSIGMASK|POSIX_SPAWN_SETSIGDEF;
    // A session of its own, as what started this one may end all that belongs to it.
#ifdef POSIX_SPAWN_SETSID
    flags|=POSIX_SPAWN_SETSID;
#endif
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
    flags|=POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&attributes,flags);
    for (int fd=0;fd<3;++fd) posix_spawn_file_actions_addopen(&actions,fd,"/dev/null",fd?O_WRONLY:O_RDONLY,0);
#else
    Q_UNUSED(path);Q_UNUSED(before);Q_UNUSED(settleMs);
    return;
#endif
#if defined(Q_OS_WIN) || (!defined(Q_OS_ANDROID) && !defined(Q_OS_IOS))
    count=before;settle=settleMs;since=uptime();
    ready.store(true);
#endif
}
void stop() {
#if defined(Q_OS_WIN) || (!defined(Q_OS_ANDROID) && !defined(Q_OS_IOS))
    ready.store(false);
#endif
}
void now() {
#if defined(Q_OS_WIN) || (!defined(Q_OS_ANDROID) && !defined(Q_OS_IOS))
    if (!ready.exchange(false)) return;
    const auto ran=uptime()-since;
    const bool fresh=ran>hour;
    if (ran<settle || (!fresh && count>=most)) return;
#endif
#if defined(Q_OS_WIN)
    STARTUPINFOW start{};
    start.cb=sizeof start;
    PROCESS_INFORMATION made{};
    if (!CreateProcessW(program,fresh?afresh:again,nullptr,nullptr,FALSE,0,nullptr,nullptr,&start,&made)) return;
    CloseHandle(made.hThread);CloseHandle(made.hProcess);
    // No question about the crash that would keep this one in memory, with
    // the profile and the port, until somebody answers it.
    SetErrorMode(GetErrorMode()|SEM_NOGPFAULTERRORBOX);
#elif !defined(Q_OS_ANDROID) && !defined(Q_OS_IOS)
    // Rather gone than stuck.
    signal(SIGALRM,SIG_DFL);
    alarm(10);
    char *arguments[]={program,quiet,fresh?afresh:again,nullptr};
    pid_t child=0;
    posix_spawn(&child,program,&actions,&attributes,arguments,environ);
    alarm(0);
#endif
}
}
