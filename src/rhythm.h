#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace flux {
// When to look at a display again. Whoever comes a moment before its next
// picture waits for it and has it fresh. Counting a whole interval from the
// last look instead makes every delay last: from then on each picture is older
// by that much when it is taken, up to a whole interval.
class Rhythm {
public:
    using Clock=std::chrono::steady_clock;
    Clock::time_point due=Clock::now();
    // A picture was asked for at `asked` and came at `now`. One each `step` is wanted.
    void took(Clock::time_point asked,Clock::time_point now,std::chrono::nanoseconds step) {
        const bool waited=now-asked>std::chrono::microseconds(300);
        // It was there already, so go back towards the moment it appeared.
        due=waited?now+step*7/8:std::max(due+step*15/16,now+step/2);
    }
};
// macOS lets a wait end late, by up to an eighth of its length. The last part
// is therefore a wait of its own. Returns early once `done` says so.
template<class Done> void waitPrecisely(std::condition_variable &wake,std::unique_lock<std::mutex> &lock,
                                        std::chrono::steady_clock::time_point until,Done done) {
#ifdef __APPLE__
    for (auto left=until-std::chrono::steady_clock::now();left>std::chrono::microseconds(300);left=until-std::chrono::steady_clock::now())
        if (wake.wait_for(lock,left*7/8,done)) return;
#endif
    wake.wait_until(lock,until,done);
}
}
