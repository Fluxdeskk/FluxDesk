#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace flux {
// How much of a file may be on its way at once. Counts logical blocks,
// including when a block travels compressed.
//
// Version 1.0.0 takes 24 of them, which leaves room in its lane of 48 packets
// for a clipboard image and replies. A newer one takes as many as a fast and
// long connection holds. Either way the window follows the delay: it grows
// while files wait nowhere and shrinks once they queue up.
class FileWindow {
public:
    static constexpr int chunk=32768, maximum=24, wideMaximum=512;
    explicit FileWindow(bool wide=false):wide(wide),blocks(wide?8:4) {}
    int bytes() const {return blocks*chunk;}
    void sent(std::int64_t end,std::int64_t now) {
        times[size_t(((end-1)/chunk)%wideMaximum)]=now;
    }
    // Another file begins on the same connection.
    void restart() {
        adjustAfter=seen=0;
        if (resume) blocks=std::max(blocks,std::exchange(resume,0));
    }
    void acknowledged(std::int64_t end,std::int64_t sentEnd,std::int64_t now) {
        // Measure the newest block in the cumulative ACK. The oldest would
        // include the sender's own pacing and the receiver's ACK batching.
        const auto delay=now-times[size_t(((end-1)/chunk)%wideMaximum)];
        if (wide) return follow(delay,end,sentEnd,now);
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
    void follow(std::int64_t delay,std::int64_t end,std::int64_t sentEnd,std::int64_t now) {
        const int came=int(std::max<std::int64_t>(1,(end-seen+chunk-1)/chunk));
        const bool full=sentEnd-seen>=std::int64_t(blocks)*chunk*3/4;
        seen=end;
        // The shortest delay of the last ten seconds is the way without a
        // queue. A route can become longer, so older ones are forgotten.
        if (now-refresh>=5000000) {
            refresh=now;
            floor=lately;lately=delay;
            // Samples taken in our own queue would let it grow without end.
            // Send less for one round trip and see how long the way really is.
            if (!opening) {resume=blocks;blocks=std::max(2,blocks*6/10);adjustAfter=sentEnd;return;}
        } else lately=std::min(lately,delay);
        if (end<=adjustAfter) return;
        if (resume) blocks=std::max(blocks,std::exchange(resume,0));
        // The transport decides what goes into the network and when, see cargo()
        // in tide.rs. It needs a little in reserve here to find out what the
        // line can do, and more would only hold up what comes after a file.
        const auto shortest=std::min(floor,lately),slack=std::max<std::int64_t>(40000,shortest/2);
        if (delay>shortest+2*slack) {
            opening=false;
            blocks=std::max(2,int(double(blocks)*double(shortest+slack)/double(delay)));
            adjustAfter=sentEnd;
        } else if (delay>shortest+slack) opening=false;
        // Twice as much with every round trip at first, then a quarter more.
        // What was not used says nothing about what the connection takes.
        else if (full) {
            credit+=opening?4*came:came;
            blocks=std::min(wideMaximum,blocks+credit/4);
            credit%=4;
        }
    }
    static constexpr std::int64_t unknown=1500000;
    std::array<std::int64_t,wideMaximum> times{};
    std::int64_t floor=unknown,lately=unknown,adjustAfter=0,refresh=0,seen=0;
    bool wide=false,opening=true;
    int blocks=4,resume=0,credit=0;
};
}
