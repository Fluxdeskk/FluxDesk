#pragma once
// Threads that share the work of a net. They wake once for each picture, go
// through its steps side by side, and sleep until the next one. A helper that
// comes late finds less to do, so nobody ever waits for one that is asleep.
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace hand {
class Helpers {
public:
    static constexpr int most=6; // Working at once, the caller included.
    explicit Helpers(int threads=usual());
    ~Helpers();
    Helpers(const Helpers &)=delete;
    Helpers &operator=(const Helpers &)=delete;
    // Half of the processors, so that whatever else runs keeps some.
    static int usual();
    // Asks the system to run this thread at once and at full speed when there is work.
    static void prompt();
    int size() const {return 1+int(threads.size());}
    // How many of them take part.
    void use(int count) {active=count<1?1:count>size()?size():count;}
    int used() const {return active;}
    // Calls work(step, part, thread) for every part of every step. A step
    // begins when all parts of the one before are done. `parts` has how many
    // there are in each step.
    void run(const std::vector<int> &parts,const std::function<void(int step,int part,int thread)> &work);
private:
    struct Step {std::atomic<std::uint32_t> next{0};std::atomic<int> done{0};};
    void follow(std::uint32_t round,int thread);
    void help(int thread);
    std::unique_ptr<Step[]> steps;
    int room=0,active=1;
    std::vector<int> parts;
    const std::function<void(int,int,int)> *work=nullptr;
    // Which run this is, in the upper half of `next`. Who still works on an
    // earlier one sees that and stops.
    std::atomic<std::uint32_t> current{0};
    std::mutex mutex;
    std::condition_variable wake,gone;
    int inside=0;            // Helpers that look at the steps.
    bool open=false,leaving=false;
    std::vector<std::thread> threads;
};
}
