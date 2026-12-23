#pragma once
// Exact colors for interface pixels: text, icons, lines and flat areas.
//
// Screens repeat themselves at the scale of a few pixels. The same letters
// come back with the same edges. These tables remember which color followed
// each small neighborhood and keep that for the whole session, so a letter
// costs a few bits once it has been seen anywhere on the display. The writer
// and the reader learn from the same pixels in the same order.
#include "range.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace weave {
// Pixels that probably match, such as the same place before a change or the
// place a scrolled line came from. Readable one pixel beyond the left, top
// and right edges.
struct Guide {
    const Pixel *at=nullptr;
    int stride=0;
};
// The last two colors seen after one neighborhood, newest first, with how
// often the newest one held. Eight bytes, so the table stays in cache.
struct Slot {
    std::uint32_t newer=0,older=0; // Color below. Trust or check bits on top.
    Pixel color() const {return newer|0xff000000u;}
    Pixel second() const {return older|0xff000000u;}
    unsigned trust() const {return newer>>24&3;}
    bool holds(std::uint32_t key) const {return (newer>>26|(older>>24)<<6)==key && trust();}
    WEAVE_HOT void learn(Pixel value,std::uint32_t key,bool held) {
        const auto rgb=value&0xffffffu;
        if (held && (newer&0xffffffu)==rgb) {
            if (trust()<3) newer+=1u<<24;
            return;
        }
        unsigned t=1;
        std::uint32_t a=rgb,b=older&0xffffffu;
        if (!held) b=rgb;
        else if (trust()>2 && b!=rgb) {a=newer&0xffffffu;b=rgb;}
        else b=newer&0xffffffu;
        newer=a|t<<24|(key&63)<<26;
        older=b|key>>6<<24;
    }
};
class Pixels {
public:
    // Most of most screens is empty. If everything around a tile's top and left
    // is one color, a single decision says that the tile is too.
    template<class C> bool blank(C &c,Pixel *to,int stride,const Pixel *from,int fromStride,int w,int h) {
        const Pixel color=to[-1];
        if (!uniform(to-stride-1,color,w+2)) return false;
        for (int y=1;y<h;++y) if (to[std::ptrdiff_t(y)*stride-1]!=color) return false;
        bool empty=true;
        if constexpr (C::writing) for (int y=0;y<h && empty;++y) empty=uniform(from+std::ptrdiff_t(y)*fromStride,color,w);
        empty=c.bit(empties[wasEmpty],empty);
        wasEmpty=empty;
        if (empty) for (int y=0;y<h;++y) std::fill_n(to+std::ptrdiff_t(y)*stride,w,color);
        return empty;
    }
    // Work in place. The writer takes colors from `from` and the reader ignores
    // it. Two rows above, two columns to the left and one to the right of `to`
    // hold earlier pixels, and 32 from anywhere in the tile can be read.
    template<class C>
    void code(C &c,Pixel *to,int stride,const Pixel *from,int fromStride,int w,int h,Guide a,Guide b) {
        const Guide guides[2]{a,b};
        const bool guided=a.at || b.at;
        const auto inside=leading(w);
        // The reader builds each row here, where writing past its end is safe.
        Pixel line[2+32+8];
        if constexpr (C::writing)
            carry(to,stride,from,fromStride,w,h);
        for (int y=0;y<h;++y) {
            Pixel *place=to+std::ptrdiff_t(y)*stride;
            const Pixel *up=place-stride;
            Pixel *row=place;
            if constexpr (!C::writing) {row=line+2;row[-2]=place[-2];row[-1]=place[-1];}
            // A guide leads for as long as it agrees with what surrounds a
            // pixel above. Next comes plain background. For the writer, `met`
            // says where each of the three then turns out to be right.
            std::uint32_t leads[3]{},met[3]{};
            const Pixel *follow[2]{};
            if (guided) for (int g=0;g<2;++g) if (guides[g].at) {
                follow[g]=guides[g].at+std::ptrdiff_t(y)*guides[g].stride;
                const Pixel *above=follow[g]-guides[g].stride;
                const auto same=std::uint64_t(agree(up-1,above-1))|std::uint64_t(up[31]==above[31])<<32|std::uint64_t(up[32]==above[32])<<33;
                leads[g]=std::uint32_t(same&same>>1&same>>2)&inside;
                if constexpr (C::writing) met[g]=agree(row,follow[g]);
            }
            const auto level=std::uint64_t(agree(up-1,up))|std::uint64_t(up[31]==up[32])<<32;
            leads[2]=std::uint32_t(level&level>>1)&inside;
            if constexpr (C::writing) met[2]=agree(row,row-1);
            for (int x=0;x<w;) {
                const Pixel W=row[x-1];
                int kind=3;
                if (guided) kind=(leads[0]>>x&1) && W==follow[0][x-1]?0:(leads[1]>>x&1) && W==follow[1][x-1]?1:3;
                if (kind==3 && (leads[2]>>x&1) && W==up[x]) kind=2;
                Pixel wrong=0;
                if (kind!=3) {
                    const int reach=std::countr_one(leads[kind]>>x);
                    int n=0;
                    if constexpr (C::writing) n=std::min(std::countr_one(met[kind]>>x),reach);
                    n=run(c,kind,reach,n);
                    if constexpr (!C::writing) {
                        if (kind==2) spread(row+x,W,n);
                        else std::memcpy(row+x,follow[kind]+x,std::size_t(n)*4);
                    }
                    x+=n;
                    if (n==reach) continue;
                    wrong=kind==2?W:follow[kind][x];
                }
                const Pixel color=single(c,C::writing?row[x]:0,row+x,up+x,up[x-stride],wrong,guided?follow:nullptr,x);
                if constexpr (!C::writing) row[x]=color;
                ++x;
            }
            if constexpr (!C::writing) std::memcpy(place,row,std::size_t(w)*4);
        }
    }
private:
    template<class C> WEAVE_HOT int run(C &c,int kind,int reach,int n) {
        const int size=std::bit_width(unsigned(reach))-1;
        int &last=steady[kind];
        last=c.bit(full[kind][size][last],n==reach);
        if (last) return reach;
        if (reach==1) return 0;
        // As many bits as the longest broken run needs.
        auto &model=lengths[kind][size];
        const int bits=std::min(size+1,5);
        int node=1;
        for (int i=bits;i--;) node=node<<1|c.bit(model[node],n>>i&1);
        return std::min(node-(1<<bits),reach-1);
    }
    // One pixel that no run explains. The memory for its wider neighborhood is
    // usually right, and everything else is left to `search`.
    template<class C> WEAVE_HOT Pixel single(C &c,Pixel want,const Pixel *at,const Pixel *up,Pixel NN,Pixel wrong,const Pixel *const *follow,int x) {
        const Pixel W=at[-1],N=up[0],NE=up[1];
        const std::uint32_t close=W*0x9e3779b1u+N*0x85ebca77u+NE*0xc2b2ae3du+(wrong?0x27d4eb2fu:0);
        const std::uint32_t wide=(close^close>>15)*0x2c1b3c6du+up[-1]*0x297a2d39u+at[-2]*0x1b56c4e9u+NN*0x7fb5d329u;
        Slot &deep=deepSlots[wide>>(32-deepBits)],&near=nearSlots[close>>(32-nearBits)];
        const std::uint32_t deepKey=wide&0x3fff,nearKey=close&0x3fff;
        const bool known=deep.holds(deepKey),met=near.holds(nearKey);
        const Pixel A=known?deep.color():0,B=met?near.color():0;
        Pixel result=A;
        if (!known || A==wrong || !c.bit(first[wrong!=0][deep.trust()][int(A==B)<<2|int(A==N)<<1|int(A==W)],want==A))
            result=search(c,want,at,up,wrong,A,B,deep,near,met,follow,x);
        deep.learn(result,deepKey,known);near.learn(result,nearKey,met);
        return result;
    }
    // Try the other colors it is likely to be, from the most specific memory to
    // the plain neighbors, then spell it out.
    template<class C> WEAVE_COLD Pixel search(C &c,Pixel want,const Pixel *at,const Pixel *up,Pixel wrong,Pixel A,Pixel B,
                                              const Slot &deep,const Slot &near,bool met,const Pixel *const *follow,int x) {
        const Pixel W=at[-1],N=up[0],NW=up[-1],NE=up[1];
        Pixel guess=0;
        if (follow) for (int g=0;g<2 && !guess;++g) if (follow[g] && follow[g][x]!=wrong) guess=follow[g][x];
        const int shape=int(W==N)|int(N==NW)<<1|int(N==NE)<<2|int(W==NW)<<3,broken=wrong!=0;
        Pixel tried[11]{wrong,A};
        int count=2;
        const auto attempt=[&](int i,int context,Pixel q){
            if (!q) return false;
            for (int k=0;k<count;++k) if (tried[k]==q) return false;
            tried[count++]=q;
            return c.bit(hits[i][broken][context],want==q)!=0;
        };
        Pixel q;
        const int belief=int(near.trust());
        if (attempt(0,belief<<2|int(B==N)<<1|int(B==W),q=B)) return q;
        if (attempt(1,int(deep.trust()),q=A?deep.second():0)) return q;
        if (attempt(2,belief,q=met?near.second():0)) return q;
        if (attempt(3,shape,q=guess)) return q;
        if (attempt(4,shape,q=N)) return q;
        if (attempt(5,shape,q=W)) return q;
        // Gradients come in stretches, and nothing else does this.
        const int before=count;
        const bool even=attempt(6,steep,q=slope(W,N,NW));
        if (count>before) steep=(2*steep+int(even))&15;
        if (even) return q;
        if (attempt(7,shape,q=NE)) return q;
        if (attempt(8,shape,q=NW)) return q;
        return spell(c,want,W,N,NW);
    }
    template<class C> Pixel spell(C &c,Pixel want,Pixel W,Pixel N,Pixel NW) {
        int index=int(want*0x9e3779b1u>>24);
        const int known=c.bit(recent[wasRecent],colors[index]==want);
        wasRecent=known;
        if (known) return colors[names[W*0x9e3779b1u>>28].code(c,index)];
        auto part=[](Pixel p,int shift){return int(p>>shift&255);};
        // Green first. Red and blue usually miss by the same amount.
        Pixel result=0xff000000u;
        int shared=0,level=0;
        for (int i=0;i<3;++i) {
            const int shift=i==0?8:i==1?16:0;
            const int w=part(W,shift),n=part(N,shift),nw=part(NW,shift);
            if (!i) {
                const int busy=std::abs(w-nw)+std::abs(n-nw);
                level=busy<3?0:busy<12?1:busy<48?2:3;
            }
            const int guess=std::clamp(w+n-nw,std::min(w,n),std::max(w,n))+(i?shared:0);
            int miss=std::int8_t(part(want,shift)-guess);
            miss=folded(steps[i][level].code(c,fold(miss)));
            if (!i) shared=miss;
            result|=Pixel(std::uint8_t(guess+miss))<<shift;
        }
        colors[result*0x9e3779b1u>>24]=result;
        return result;
    }
    static int fold(int v) {return v<0?-2*v-1:2*v;}
    static int folded(int v) {return v&1?-(v+1)/2:v/2;}
    static constexpr int deepBits=16,nearBits=13;
    Slot deepSlots[1<<deepBits],nearSlots[1<<nearBits];
    Bit full[3][6][2],first[2][4][8],hits[9][2][16],recent[2];
    Bit lengths[3][6][32];
    Tree<8> names[16],steps[3][4];
    Pixel colors[256]{};
    Bit empties[2];
    int steady[3]{},wasRecent=0,wasEmpty=0,steep=0;
};
}
