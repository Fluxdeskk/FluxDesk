#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

// One controller per display. All timing is in microseconds on the sender's
// steady clock except a duration (never a timestamp) reported by the viewer.
namespace flux {
struct Delivery {
    std::int64_t acquired=0, encoded=0, bytes=0;
};
struct Report {
    int median=0, p95=0, mbps=0, count=0;
};
class DelayBudget {
public:
    static constexpr int goal=20000;
    DelayBudget(int hz,int ceiling) : fps(hz), maximum(ceiling*1000), rate(std::min(maximum,24000)) {}
    void setFrameRate(int hz) {
        if (hz>0) fps=hz;
        used=pos=late=good=0;
        lastReport=0;
    }
    void path(int rttUs,bool changed) {
        if (changed) {
            floor=unknown;
            used=pos=late=good=0;
            lastTune=lastReport=0;
            tight=false;
            openingWindow=2;
            rate=std::min(rate,24000);
            slow=0;lowest=unknown;
        }
        if (rttUs<=0) return;
        const int rtt=std::clamp(rttUs,1,2000000);
        floor=std::min(floor,rtt);
        // A route can get longer without a word, and then every picture looks
        // late, however little is sent. At the lowest rates hardly anything
        // waits, so what the round trips are then is what the route takes.
        if (rate>3000) {slow=0;lowest=unknown;return;}
        lowest=std::min(lowest,rtt);
        if (++slow<10) return;
        floor=lowest;
        slow=0;lowest=unknown;
    }
    int window() const {
        if (floor==unknown) return 2;
        // Budget outstanding work for propagation, never for extra backlog.
        // Until the first pictures arrive we have no delivery evidence.
        // Avoid queuing ten stale frames behind the initial decoder startup.
        return std::clamp((floor*fps+999999)/1000000+(tight?0:1),1,openingWindow);
    }
    int kbps() const { return rate; }
    // The existing timing message reports whole Mbps (zero means LAN).
    int mbps() const { return (rate+999)/1000; }
    std::int64_t byteLimit() const {
        int transit=floor==unknown ? 10000 : floor;
        return std::clamp<std::int64_t>(std::int64_t(rate)*(transit+6000)/8000,4096,4194304);
    }
    std::int64_t spacing(std::int64_t bytes) const {
        // Work in kbps so sub-megabit paths can be paced too.
        return std::min<std::int64_t>(rate<3000?500000:250000,bytes*8000/rate);
    }
    void delivered(Delivery d, std::int64_t now, int viewerUs) {
        const int elapsed=int(std::clamp<std::int64_t>(now-d.acquired,1,60000000));
        const int local=int(std::clamp<std::int64_t>(d.encoded-d.acquired,0,elapsed));
        const int remote=std::clamp(viewerUs,0,elapsed-local);
        const int network=elapsed-local-remote;
        history[pos]=elapsed; pos=(pos+1)%capacity; used=std::min(capacity,used+1);
        // A minimum RTT from small control packets separates propagation
        // from serialization and queueing. A route change resets that floor.
        if (floor==unknown) return;
        const int extra=std::max(0,network-floor);
        // A route whose propagation time alone exceeds the display target
        // should still recover quality when its queues empty. Keep reporting
        // the real latency, but bound added network delay to one frame or 9 ms.
        int slack=floor>=goal ? std::min(9000,1000000/fps)
                                    : std::clamp(goal-floor-local-remote,2000,9000);
        // Non-video updates cannot shrink to fit an encoder target. On a
        // narrow path allow serialization of one update, not a queue of them.
        if (rate<=3000) slack=std::max(slack,int(std::min<std::int64_t>(180000,spacing(d.bytes))));
        const bool demand=d.bytes>=std::min(4096,rate*1000/(16*fps));
        const bool congested=elapsed>goal && extra>slack;
        if (congested) {
            good=0;
            late=std::min(late+1,32);
            if (late>=2) tight=true;
            if (extra>std::max(100000,slack*2)) openingWindow=1;
            else if (late>=2) openingWindow=std::min(openingWindow,2);
            if (late>=3 && (demand || (late>=6 && d.bytes>=512)) && now-lastTune>=250000) {
                // Bounded multiplicative decrease with a 25% safety margin.
                const double ratio=std::clamp(0.75*slack/extra,0.50,0.85);
                rate=std::max(256,int(rate*ratio));
                lastTune=now; late=0;
            }
        } else {
            late=0;
            if (rate>3000 || extra*4<slack*3) openingWindow=std::min(10,openingWindow+2);
            if ((elapsed<=goal || floor>=goal || rate<=3000) && extra*4<slack*3) {
                good=std::min(good+1,128);
                if (good>=8) tight=false;
                const bool low=rate<=3000;
                if (good>=(low?8:24) && now-lastTune>=(low?350000:1000000) && demand) {
                    rate=std::min(maximum,rate+(low?std::max(128,rate/3):std::max(1000,rate/12)));
                    lastTune=now;good=0;
                }
            } else good=0;
        }
    }
    Report report() const {
        if (!used) return {};
        auto sorted=history;
        std::sort(sorted.begin(),sorted.begin()+used);
        return {sorted[(used-1)/2],sorted[(used*95+99)/100-1],mbps(),used};
    }
    bool reportDue(std::int64_t now) {
        if (!used || (lastReport && now-lastReport<500000)) return false;
        lastReport=now;
        return true;
    }
private:
    static constexpr int capacity=64,unknown=2000001;
    int fps,maximum,rate,floor=unknown;
    std::array<int,capacity> history{};
    int used=0,pos=0,late=0,good=0;
    int slow=0,lowest=unknown; // Round trips seen at the lowest rates, and the shortest of them.
    int openingWindow=2;
    bool tight=false;
    std::int64_t lastTune=0,lastReport=0;
};
}
