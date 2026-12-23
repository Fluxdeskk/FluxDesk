#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace flux {
// Count logical blocks, including when a block travels compressed. Keep room
// in the 48-packet bulk lane for a simultaneous clipboard image and replies.
class FileWindow {
public:
    static constexpr int chunk=32768, maximum=24;
    int bytes() const {return blocks*chunk;}
    void sent(std::int64_t end,std::int64_t now) {
        times[((end-1)/chunk)%maximum]=now;
    }
    void acknowledged(std::int64_t end,std::int64_t sentEnd,std::int64_t now) {
        // Measure the newest block in the cumulative ACK. The oldest would
        // include the sender's own pacing and the receiver's ACK batching.
        const auto delay=now-times[((end-1)/chunk)%maximum];
        if (delay>=1500000) {
            blocks=2;floor=unknown;adjustAfter=sentEnd;
            return;
        }
        // Refresh the minimum periodically so a change from Wi-Fi to a
        // higher-latency route does not leave the window permanently small.
        if (now-refresh>=3000000) {
            floor=delay;
            refresh=now;
        } else floor=std::min(floor,delay);
        if (end<=adjustAfter) return;
        const auto slack=std::max<std::int64_t>(12000,floor/4);
        if (delay>floor+2*slack) {
            blocks=std::max(2,blocks/2);
            // Ignore remaining samples from before this cut.
            adjustAfter=sentEnd;
        } else if (delay<=floor+slack) {
            blocks=std::min(maximum,blocks+2);
        }
    }
private:
    static constexpr std::int64_t unknown=1500000;
    std::array<std::int64_t,maximum> times{};
    std::int64_t floor=unknown,adjustAfter=0,refresh=0;
    int blocks=4;
};
}
