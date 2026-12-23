#pragma once
// Finds where pixels have been seen before, at any distance and on any
// remembered screen.
//
// Corners of letters and icons are picked out by a hash of the pixels around
// them, so the same content yields the same marks wherever it is drawn. One
// table lookup then replaces a search in every direction.
#include "fast.h"
#include <algorithm>
#include <bit>
#include <vector>

namespace weave {
class Finder {
public:
    struct Place {int x,y;std::uint32_t era;};
    Finder() : table(std::size_t(1)<<bits) {}
    // Visit the marks inside an area up to one tile wide. Each covers 8 by 4
    // pixels from its corner, which must lie within the picture.
    template<class F> static void marks(const Pixel *picture,int stride,int width,int height,Box area,F &&visit) {
        const int right=std::min(area.x+area.width,width-7),bottom=std::min(area.y+area.height,height-3);
        if (right<=area.x) return;
        const auto inside=leading(right-area.x);
        for (int y=area.y;y<bottom;++y) {
            const Pixel *p=picture+std::ptrdiff_t(y)*stride+area.x;
            // Pixels unlike both their left and their upper neighbor.
            for (auto corners=~(agree(p,p-1)|agree(p,p-stride))&inside;corners;corners&=corners-1) {
                const int x=std::countr_zero(corners);
                const Pixel *q=p+x;
                if ((q[0]*0x9e3779b1u^q[-1]*0x85ebca77u^q[1]*0xc2b2ae3du)*0x27d4eb2fu>>29) continue;
                std::uint64_t h=0x9e3779b97f4a7c15ull;
                for (int j=0;j<4;++j) for (int i=0;i<8;i+=2) {
                    std::uint64_t v;
                    std::memcpy(&v,q+std::ptrdiff_t(j)*stride+i,8);
                    h=(h^v)*0xd6e8feb86659fd93ull;
                    h^=h>>32;
                }
                if (!visit(area.x+x,y,h)) return;
            }
        }
    }
    void learn(int x,int y,std::uint64_t h,std::uint32_t era) {
        table[h>>(64-bits)]={std::uint32_t(h),era,std::uint16_t(x),std::uint16_t(y)};
    }
    bool look(std::uint64_t h,Place &place) const {
        const auto &e=table[h>>(64-bits)];
        if (e.check!=std::uint32_t(h) || !e.check) return false;
        place={e.x,e.y,e.era};
        return true;
    }
private:
    static constexpr int bits=17;
    struct Entry {std::uint32_t check=0,era=0;std::uint16_t x=0,y=0;};
    std::vector<Entry> table;
};
}
