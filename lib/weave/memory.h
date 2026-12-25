#pragma once
// What the viewer has seen, held identically by both computers.
//
// The current picture is a page of tile numbers over a store of shared tiles.
// Remembering a screen keeps its page, a few kilobytes, and only the tiles
// that later change take more room. Any rectangle of any remembered screen can
// be drawn again, so a window that comes back or a page scrolled up again
// travels as a reference instead of pixels.
#include "fast.h"
#include <algorithm>
#include <deque>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace weave {
class Memory {
public:
    static constexpr int area=edge*edge,margin=4;
    // Screens that can be named in a packet, besides the current one.
    static constexpr int deepest=63;
    const int width,height,cols,rows,count,stride;
    Memory(int w,int h,int tiles) : width(w),height(h),cols((w+edge-1)/edge),rows((h+edge-1)/edge),count(cols*rows),
        stride((w+2*margin+15)&~15),capacity(std::max(tiles,2*count+1)),
        picture(std::size_t(stride)*(h+2*margin),black),now(std::size_t(count),flat),
        uses(std::size_t(capacity)),chunks(std::size_t(capacity+chunk-1)/chunk) {
        unused.reserve(std::size_t(capacity));
        for (int i=capacity;i--;) unused.push_back(std::uint32_t(i));
        before=now;
    }
    // The viewer's current picture, with a margin on every side.
    Pixel *at(int x,int y) {return picture.data()+std::size_t(y+margin)*stride+x+margin;}
    const Pixel *at(int x,int y) const {return const_cast<Memory *>(this)->at(x,y);}
    Box box(int id) const {
        const int x=id%cols*edge,y=id/cols*edge;
        return {x,y,std::min(edge,width-x),std::min(edge,height-y)};
    }
    int screens() const {return int(past.size());}
    // Tiles that can be stored once the next packet begins.
    int room() const {return int(unused.size()+leaving.size());}
    // Store the current screen, then keep at most `keep` of the stored ones.
    void remember() {
        for (auto v:now) if (!(v&flat)) ++uses[v];
        past.push_front(now);
    }
    void forget(int keep) {
        while (int(past.size())>keep) {
            for (auto v:past.back()) if (!(v&flat)) release(v);
            past.pop_back();
        }
    }
    // References inside one packet see the screen as it was when it began.
    // Tiles dropped during the packet stay readable until the next one.
    void begin() {
        before=now;
        unused.insert(unused.end(),leaving.begin(),leaving.end());
        leaving.clear();
    }
    bool plain(int id) const {return now[std::size_t(id)]&flat;}
    bool plain(int age,int id) const {return past[std::size_t(age-1)][std::size_t(id)]&flat;}
    // Put back a tile from a remembered screen without storing it twice.
    void restore(int age,int id) {
        const auto v=(age?past[std::size_t(age-1)]:before)[std::size_t(id)];
        std::lock_guard lock(guard);
        if (!(v&flat)) ++uses[v];
        replace(id,v);
    }
    // Record the pixels that were just drawn at these tiles. Pens may do so at
    // the same time, each for tiles of its own.
    void store(int id) {store(&id,1);}
    void store(const int *ids,std::size_t count) {
        constexpr std::size_t many=64;
        for (;count>many;ids+=many,count-=many) store(ids,many);
        std::uint32_t slots[many];
        bool filled=false;
        for (std::size_t i=0;i<count;++i) {
            const Box b=box(ids[i]);
            const Pixel *from=at(b.x,b.y);
            bool plain=true;
            for (int y=0;y<b.height && plain;++y) plain=uniform(from+std::ptrdiff_t(y)*stride,*from,b.width);
            slots[i]=plain?flat|(*from&0xffffffu):0;
            filled|=!plain;
        }
        {
            // Once for all of them. Pens would wait for each other at every tile.
            std::lock_guard lock(guard);
            for (std::size_t i=0;i<count;++i) {
                auto &slot=slots[i];
                if (!(slot&flat)) {
                    if (unused.empty()) throw std::runtime_error("Invalid Weave screen history.");
                    slot=unused.back();
                    unused.pop_back();
                    uses[slot]=1;
                    // Memory grows with use, so an idle session stays small.
                    auto &block=chunks[slot/chunk];
                    if (!block) block.reset(new Pixel[std::size_t(chunk)*area]);
                }
                replace(ids[i],slot);
            }
        }
        // Until the packet ends nobody else looks at what is new.
        if (filled) for (std::size_t i=0;i<count;++i) if (!(slots[i]&flat)) {
            const Box b=box(ids[i]);
            carry(tile(slots[i]),edge,at(b.x,b.y),stride,b.width,b.height);
        }
    }
    // Copy a rectangle of the screen `age` steps back. Zero is the screen at
    // the start of this packet. Pixels beyond the display read as black.
    void fetch(int age,int x,int y,int w,int h,Pixel *to,int toStride) const {
        const auto &page=age?past[std::size_t(age-1)]:before;
        for (int j=0;j<h;) {
            const int sy=y+j,run=std::min(h-j,edge-(sy&(edge-1)));
            if (sy<0 || sy>=height) {std::fill_n(to+std::ptrdiff_t(j)*toStride,w,black);++j;continue;}
            const int lines=std::min(run,height-sy);
            for (int i=0;i<w;) {
                const int sx=x+i;
                if (sx<0 || sx>=width) {
                    const int n=sx<0?std::min(w-i,-sx):w-i;
                    for (int k=0;k<lines;++k) std::fill_n(to+std::ptrdiff_t(j+k)*toStride+i,n,black);
                    i+=n;continue;
                }
                const int n=std::min({w-i,edge-(sx&(edge-1)),width-sx});
                const auto v=page[std::size_t(sy/edge)*cols+sx/edge];
                if (v&flat) for (int k=0;k<lines;++k) std::fill_n(to+std::ptrdiff_t(j+k)*toStride+i,n,black|(v&0xffffffu));
                else carry(to+std::ptrdiff_t(j)*toStride+i,toStride,tile(v)+(sy&(edge-1))*edge+(sx&(edge-1)),edge,n,lines);
                i+=n;
            }
            j+=lines;
        }
    }
    // Does that rectangle hold exactly these pixels? Most wrong guesses fail
    // on the first row.
    bool same(int age,int x,int y,const Pixel *want,int wantStride,int w,int h) const {
        if (x<0 || y<0 || x+w>width || y+h>height) return false;
        const auto &page=age?past[std::size_t(age-1)]:before;
        for (int j=0;j<h;++j) {
            const int sy=y+j;
            const auto *row=page.data()+std::size_t(sy/edge)*cols;
            for (int i=0;i<w;) {
                const int sx=x+i,n=std::min(w-i,edge-(sx&(edge-1)));
                const auto v=row[sx/edge];
                const Pixel *a=want+std::ptrdiff_t(j)*wantStride+i;
                if (v&flat) {
                    const Pixel color=black|(v&0xffffffu);
                    for (int k=0;k<n;++k) if (a[k]!=color) return false;
                } else if (std::memcmp(a,tile(v)+(sy&(edge-1))*edge+(sx&(edge-1)),std::size_t(n)*4)) return false;
                i+=n;
            }
        }
        return true;
    }
    // The latest remembered screen that shows these pixels at this very tile, or
    // zero. Most screens share most tiles, so few need to be compared.
    int recurs(int id,const Pixel *want,int wantStride) const {
        const Box b=box(id);
        auto last=before[std::size_t(id)];
        for (int age=1;age<=screens();++age) {
            const auto v=past[std::size_t(age-1)][std::size_t(id)];
            if (v==last) continue;
            last=v;
            if (same(age,b.x,b.y,want,wantStride,b.width,b.height)) return age;
        }
        return 0;
    }
private:
    static constexpr std::uint32_t flat=0x80000000u;
    static constexpr Pixel black=0xff000000u;
    static constexpr int chunk=256;
    using Page=std::vector<std::uint32_t>;
    Pixel *tile(std::uint32_t slot) const {return chunks[slot/chunk].get()+std::size_t(slot%chunk)*area;}
    void replace(int id,std::uint32_t v) {
        const auto old=std::exchange(now[std::size_t(id)],v);
        if (!(old&flat)) release(old);
    }
    void release(std::uint32_t slot) {if (!--uses[slot]) leaving.push_back(slot);}
    const int capacity;
    std::vector<Pixel> picture;
    Page now,before;
    std::deque<Page> past;
    std::vector<std::uint32_t> uses,unused,leaving;
    std::vector<std::unique_ptr<Pixel[]>> chunks;
    std::mutex guard;
};
}
