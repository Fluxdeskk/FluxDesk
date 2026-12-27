#include "helpers.h"
#include <algorithm>
#include <system_error>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#endif
#ifdef _WIN32
extern "C" __declspec(dllimport) void *__stdcall GetCurrentThread();
extern "C" __declspec(dllimport) int __stdcall SetThreadPriority(void *thread,int priority);
extern "C" __declspec(dllimport) int __stdcall SetThreadInformation(void *thread,int kind,void *what,unsigned long size);
#endif
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif

namespace hand {
namespace {
void pause() {
#if defined(_M_X64) || defined(__x86_64__)
    _mm_pause();
#elif defined(_M_ARM64)
    __yield();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}
}
void Helpers::prompt() {
#ifdef _WIN32
    // The pointer waits for this. Don't queue behind ordinary work.
    SetThreadPriority(GetCurrentThread(),2);
    // Full speed, also while the windows of the app are hidden. Otherwise
    // Windows saves power with the slow cores.
    unsigned long quick[]{1,1,0}; // Version, what to decide, and off.
    SetThreadInformation(GetCurrentThread(),3,quick,sizeof quick);
#elif defined(__APPLE__)
    // A few milliseconds of work for each picture. Without this a Mac lets its
    // processor rest in between and then takes three times as long.
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const double ms=1e6*base.denom/base.numer;
    thread_time_constraint_policy_data_t plan{std::uint32_t(33*ms),std::uint32_t(8*ms),std::uint32_t(10*ms),1};
    thread_policy_set(pthread_mach_thread_np(pthread_self()),THREAD_TIME_CONSTRAINT_POLICY,thread_policy_t(&plan),THREAD_TIME_CONSTRAINT_POLICY_COUNT);
#endif
}
int Helpers::usual() {return std::clamp(int(std::thread::hardware_concurrency())/2,1,most);}
Helpers::Helpers(int wanted) {
    // Fewer do as well, if the system has no more threads.
    try {for (int i=1;i<std::clamp(wanted,1,most);++i) threads.emplace_back([this,i]{help(i);});}
    catch (const std::system_error &) {}
}
Helpers::~Helpers() {
    {std::lock_guard lock(mutex);leaving=true;}
    wake.notify_all();
    for (auto &t:threads) t.join();
}
void Helpers::run(const std::vector<int> &all,const std::function<void(int,int,int)> &what) {
    if (active<2) {
        for (int s=0;s<int(all.size());++s) for (int p=0;p<all[s];++p) what(s,p,0);
        return;
    }
    std::uint32_t round;
    {
        // Who still looks at the run before notices in a moment that it is over.
        std::unique_lock lock(mutex);
        gone.wait(lock,[&]{return !inside;});
        parts=all;work=&what;
        const int count=int(parts.size());
        if (count>room) {room=count;steps=std::make_unique<Step[]>(size_t(room));}
        round=(current.load(std::memory_order_relaxed)+1)&0xffff;
        for (int s=0;s<count;++s) {steps[s].done.store(0,std::memory_order_relaxed);steps[s].next.store(round<<16,std::memory_order_relaxed);}
        current.store(round,std::memory_order_release);
        open=true;
    }
    wake.notify_all();
    follow(round,0);
    current.store((round+1)&0xffff,std::memory_order_release);
    std::lock_guard lock(mutex);
    open=false;
}
void Helpers::follow(std::uint32_t round,int thread) {
    for (size_t s=0;s<parts.size();++s) {
        auto &step=steps[s];
        const int all=parts[s];
        for (;;) {
            auto next=step.next.load(std::memory_order_relaxed);
            if (int(next&0xffff)>=all) break;
            if (!step.next.compare_exchange_weak(next,next+1,std::memory_order_relaxed)) continue;
            (*work)(int(s),int(next&0xffff),thread);
            step.done.fetch_add(1,std::memory_order_release);
        }
        // The others need microseconds. Longer means that the system runs something else.
        for (int tries=0;step.done.load(std::memory_order_acquire)<all;++tries) {
            if (thread && current.load(std::memory_order_relaxed)!=round) return;
            if (tries<600) pause();else std::this_thread::yield();
        }
    }
}
void Helpers::help(int thread) {
    prompt();
    std::uint32_t last=0xffffffff;
    std::unique_lock lock(mutex);
    for (;;) {
        wake.wait(lock,[&]{return leaving || (open && thread<active && current.load(std::memory_order_relaxed)!=last);});
        if (leaving) return;
        last=current.load(std::memory_order_relaxed);
        ++inside;
        lock.unlock();
        follow(last,thread);
        lock.lock();
        if (!--inside) gone.notify_all();
    }
}
}
