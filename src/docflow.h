#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <utility>

namespace flux {
// How much of a large document may be on its way at once: what the line
// carries until the first of it is confirmed, and a little more. So it uses
// the whole line, and keys and pictures behind it wait for some hundredths of
// a second at most. Times are in microseconds, `end` counts bytes from the
// beginning of the connection.
class DocFlow {
public:
    static constexpr int largest=30000,smallest=4096;
    // Smaller pieces on a slow line, as nothing else gets in between of one.
    int piece() const {return int(std::clamp<double>(rate*8000,smallest,largest));}
    std::uint64_t room() const {return std::uint64_t(window);}
    void sent(std::uint64_t end,std::int64_t now) {
        // After a pause there is nothing to measure from but this.
        if (way.empty()) heardAt=now;
        way.push_back({end,now,heard,heardAt});
        gone=end;
    }
    void confirmed(std::uint64_t end,std::int64_t now) {
        Piece last;
        while (!way.empty() && way.front().end<=end) {last=way.front();way.pop_front();}
        const auto before=std::exchange(heard,std::max(heard,end));
        heardAt=now;
        if (!last.end || end<=before) return;
        // The shortest time of the last two periods is the way without a queue. Measured
        // in its own queue it would grow for ever, so each period begins with one round
        // of half as much, after everything that was on its way before.
        if (!opening && now-period>=5000000) {
            period=now;earlier=lately;lately=never;
            drained=gone;little=true;
            window=std::max(window/2,2.*smallest);
            return;
        }
        if (end<=drained) return;
        if (std::exchange(little,false)) half=gone; // Pieces up to here were few because of that.
        const auto took=std::max<std::int64_t>(1,now-last.at);
        lately=std::min(lately,took);
        shortest=std::min(earlier,lately);
        // What came through while this piece was under way. The most of late is what the line can do.
        const double came=double(end-last.heard)/double(std::max<std::int64_t>(1,now-last.heardAt));
        if (came>=rate || (end>half && now-rateAt>1000000+2*shortest)) {rate=came;rateAt=now;}
        const auto spare=std::max(slack,shortest/4);
        const double fits=rate*double(shortest+spare);
        // Twice as much with every round at first, until that brings no more.
        opening=opening && took<=shortest+spare && window<fits*5/2;
        window=std::clamp(opening?window+double(end-before):fits,2.*smallest,double(most));
    }
private:
    struct Piece {std::uint64_t end=0;std::int64_t at=0;std::uint64_t heard=0;std::int64_t heardAt=0;};
    static constexpr std::int64_t slack=25000;
    static constexpr std::int64_t never=INT64_MAX/4;
    static constexpr int most=1024*1024;
    std::deque<Piece> way;
    std::uint64_t heard=0,gone=0,drained=0,half=0;
    std::int64_t heardAt=0,shortest=never,lately=never,earlier=never,period=0,rateAt=0;
    double rate=0,window=16384; // Bytes in a microsecond, and bytes.
    bool opening=true,little=false;
};
}
