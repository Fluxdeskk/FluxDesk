#pragma once
// A few helpers that share the work of a large update, so that it is ready
// sooner. One crew serves every display and sleeps in between.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#ifdef _WIN32
extern "C" __declspec(dllimport) void *__stdcall GetCurrentThread();
extern "C" __declspec(dllimport) int __stdcall SetThreadPriority(void *thread,int priority);
#endif

namespace weave {
class Crew {
public:
    static constexpr int most=6;
    // FLUXDESK_PROCESSORS makes this computer pass for a smaller one in tests.
    static int processors() {
        static const int count=[]{
            const char *said=std::getenv("FLUXDESK_PROCESSORS");
            const int all=std::max(1,int(std::thread::hardware_concurrency()));
            return said && std::atoi(said)>0?std::min(std::atoi(said),all):all;
        }();
        return count;
    }
    // Half of the processors, so that whatever else runs keeps some.
    static int usual() {return std::clamp(processors()/2,1,most);}
    static std::shared_ptr<Crew> shared() {
        static std::mutex guard;
        static std::weak_ptr<Crew> current;
        std::lock_guard lock(guard);
        auto crew=current.lock();
        if (!crew) current=crew=std::make_shared<Crew>(usual()-1);
        return crew;
    }
    explicit Crew(int helpers) {
        // Fewer do as well, if the system has no more threads.
        try {for (int i=0;i<helpers;++i) threads.emplace_back([this]{help();});}
        catch (const std::system_error &) {}
    }
    ~Crew() {
        {std::lock_guard lock(mutex);leaving=true;}
        wake.notify_all();
        for (auto &t:threads) t.join();
    }
    Crew(const Crew &)=delete;
    Crew &operator=(const Crew &)=delete;
    // How many can work at once, the caller included.
    int size() const {return 1+int(threads.size());}
    // Whether the work of this thread can wait for that of others, because
    // someone waits for theirs.
    static bool &patient() {thread_local bool patient=false;return patient;}
    // Microseconds that helpers worked for this thread, beyond its own time.
    static double &helped() {thread_local double helped=0;return helped;}
    // Call work(0) up to work(count-1), each once, and return when all are
    // done. The caller takes part, so this never waits for a busy helper.
    // The first exception comes back to the caller.
    void run(int count,const std::function<void(int)> &work) {
        Job job{work,count,count};
        const auto begun=Clock::now();
        std::unique_lock lock(mutex);
        if (count>1 && !threads.empty()) {
            jobs.insert(patient()?jobs.end():jobs.begin(),&job);
            // No more than can take part.
            if (count>int(threads.size())) wake.notify_all();
            else for (int i=1;i<count;++i) wake.notify_one();
        }
        while (job.next<job.count) part(job,lock);
        finished.wait(lock,[&]{return !job.open;});
        helped()+=job.spent-since(begun);
        if (job.failure) std::rethrow_exception(job.failure);
    }
    // Call work(from, until) for stretches of `count` things, or for all of
    // them at once if there are fewer than `worth` sharing.
    template<class F> void split(std::size_t count,std::size_t worth,F &&work) {
        const auto parts=std::size_t(count<worth?1:size());
        if (parts==1) work(std::size_t(0),count);
        else run(int(parts),[&](int k){work(count*std::size_t(k)/parts,count*std::size_t(k+1)/parts);});
    }
private:
    using Clock=std::chrono::steady_clock;
    static double since(Clock::time_point t) {return std::chrono::duration<double,std::micro>(Clock::now()-t).count();}
    struct Job {
        const std::function<void(int)> &work;
        int count,open,next=0;
        std::exception_ptr failure={};
        double spent=0;     // By everyone who took part, in microseconds.
    };
    void part(Job &job,std::unique_lock<std::mutex> &lock) {
        const int i=job.next++;
        if (job.next==job.count) std::erase(jobs,&job);
        lock.unlock();
        std::exception_ptr failure;
        const auto begun=Clock::now();
        try {job.work(i);} catch (...) {failure=std::current_exception();}
        const auto took=since(begun);
        lock.lock();
        job.spent+=took;
        if (failure && !job.failure) job.failure=failure;
        if (!--job.open) finished.notify_all();
    }
    void help() {
#ifdef _WIN32
        // Someone waits for every part. Don't queue behind ordinary work.
        SetThreadPriority(GetCurrentThread(),2);
#elif defined(__APPLE__)
        // Or on a core that saves energy instead of time.
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE,0);
#endif
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock,[&]{return leaving || !jobs.empty();});
            if (leaving) return;
            part(*jobs.front(),lock);
        }
    }
    std::mutex mutex;
    std::condition_variable wake,finished;
    std::vector<Job *> jobs;
    std::vector<std::thread> threads;
    bool leaving=false;
};
}
