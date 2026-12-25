#pragma once
// Photographs and film while the connection has no room for every pixel.
//
// A tile is predicted from what the viewer already shows: the pixels around
// it, or the same scene a moment ago, wherever it has moved. Only the
// difference travels, as waves of a cosine transform, rounded as coarsely as
// the connection demands. Sharpening works the same way, with the picture
// itself as the prediction. Once there is room for every pixel, wave.h takes over.
#include "range.h"
#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace weave {
// Counts the bits that something would take with the odds as they are now, and
// learns nothing. Code written for the writer and the reader can be asked for
// its price this way.
class Meter {
public:
    static constexpr bool writing=true;
    WEAVE_HOT int bit(const Bit &model,int value) {
        const auto zero=model.zero();
        total+=prices[(value?65536-zero:zero)>>7];
        return value;
    }
    std::uint32_t raw(std::uint32_t value,int count) {total+=unsigned(count)<<8;return value;}
    // In 1/256 of a bit.
    std::uint32_t bits() const {return total;}
private:
    static constexpr std::array<std::uint16_t,513> prices=[]{
        std::array<std::uint16_t,513> r{};
        for (int i=0;i<=512;++i) {
            // The logarithm, one binary digit after another.
            double v=(i?i:.5)/512;
            int whole=0,part=0;
            while (v<1) {v*=2;++whole;}
            for (int k=0;k<9;++k) {v*=v;part*=2;if (v>=2) {v/=2;++part;}}
            r[std::size_t(i)]=std::uint16_t((whole*512-part+1)/2);
        }
        return r;
    }();
    std::uint32_t total=0;
};
// The same for something that is already worked out.
struct Tally : Meter {};
// Works a tile out without asking for the price.
struct Sketch : Meter {
    int bit(const Bit &,int value) {return value;}
    std::uint32_t raw(std::uint32_t value,int) {return value;}
};
// Light, orange and green of a tile, with what surrounds it: a line above, twice
// as far to the right, and one to the left.
struct Field {
    static constexpr int n=edge,row=2*n+16;
    std::int16_t plane[3][(n+1)*row];
    std::int16_t *at(int p,int x,int y) {return plane[p]+(y+1)*row+x+8;}
    const std::int16_t *at(int p,int x,int y) const {return plane[p]+(y+1)*row+x+8;}
    // Eight pixels at a time.
    void take(const Pixel *from,int x,int y) {
        const auto r=channel(from,16),g=channel(from,8),b=channel(from,0);
        const auto o=r-b,t=b+down<1>(o),c=g-t;
        store(at(0,x,y),t+down<1>(c));store(at(1,x,y),o);store(at(2,x,y),c);
    }
    void give(Pixel *to,int x,int y) const {
        const auto o=load(at(1,x,y)),c=load(at(2,x,y)),t=load(at(0,x,y))-down<1>(c),b=t-down<1>(o);
        mix(to,b+o,c+t,b);
    }
};
namespace cosine {
// Rows of the transform, scaled by 8192. The second half of a row repeats the
// first, mirrored, and in odd rows negated. So half of each is enough.
constexpr double turn(int t) {   // The cosine of t/64 of half a turn.
    t%=128;
    if (t>64) t=128-t;
    const bool minus=t>32;
    if (minus) t=64-t;
    const double x=t*3.14159265358979323846/64;
    double sum=0,term=1;
    for (int i=1;i<24;i+=2) {sum+=term;term*=-x*x/(i*(i+1));}
    return minus?-sum:sum;
}
template<int N> constexpr double scale(bool first) {
    constexpr double half=.70710678118654752440;   // Of one, as a root.
    const double root=N==8?.5:N==16?.5*half:.25;
    return 8192*(first?root*half:root);
}
template<int N> constexpr std::int16_t entry(int k,int i) {
    const double v=scale<N>(!k)*turn((2*i+1)*k*(32/N));
    return std::int16_t(v<0?-int(.5-v):int(v+.5));
}
// By frequency, and by place with every other frequency side by side.
template<int N> inline constexpr auto rows=[]{
    std::array<std::array<std::int16_t,N/2>,16> r{};
    for (int k=0;k<std::min(N,16);++k) for (int i=0;i<N/2;++i) r[std::size_t(k)][std::size_t(i)]=entry<N>(k,i);
    return r;
}();
template<int N> inline constexpr auto places=[]{
    std::array<std::array<std::int16_t,16>,N/2> r{};
    for (int i=0;i<N/2;++i) for (int k=0;k<std::min(N,16);++k) r[std::size_t(i)][std::size_t(k&1?8+k/2:k/2)]=entry<N>(k,i);
    return r;
}();
// Transform columns and put each result on its side, up to `keep` frequencies.
template<int N,int shift> void forward(const std::int16_t *in,int row,std::int16_t *out,int outRow,int width,int keep) {
    for (int x=0;x<width;x+=8) {
        Eight sums[2][2][N/4],done[16];
        for (int i=0;i<N/4;++i) {
            const auto a=load(in+2*i*row+x),b=load(in+(2*i+1)*row+x),c=load(in+(N-1-2*i)*row+x),d=load(in+(N-2-2*i)*row+x);
            sums[0][0][i]=lower(a+c,b+d);sums[0][1][i]=upper(a+c,b+d);
            sums[1][0][i]=lower(a-c,b-d);sums[1][1][i]=upper(a-c,b-d);
        }
        for (int k=0;k<keep;++k) {
            auto a=four(1<<(shift-1)),b=a;
            for (int i=0;i<N/4;++i) {
                const auto by=twos(rows<N>[std::size_t(k)].data()+2*i);
                a=a+pairs(sums[k&1][0][i],by);b=b+pairs(sums[k&1][1][i],by);
            }
            done[k]=narrow(down<shift>(a),down<shift>(b));
        }
        for (int k=0;k<keep;k+=8) {
            Eight block[8];
            std::copy_n(done+k,8,block);
            turn(block);
            for (int j=0;j<8;++j) store(out+(x+j)*outRow+k,block[j]);
        }
    }
}
template<int N,int shift> void inverse(const std::int16_t *in,int row,std::int16_t *out,int outRow,int width,int used) {
    const int quads=(used+3)/4;
    for (int x=0;x<width;x+=8) {
        Eight waves[2][2][4],done[N];
        for (int k=0;k<quads;++k) {
            const auto a=load(in+4*k*row+x),b=load(in+(4*k+1)*row+x),c=load(in+(4*k+2)*row+x),d=load(in+(4*k+3)*row+x);
            waves[0][0][k]=lower(a,c);waves[0][1][k]=upper(a,c);
            waves[1][0][k]=lower(b,d);waves[1][1][k]=upper(b,d);
        }
        for (int i=0;i<N/2;++i) {
            auto a=four(1<<(shift-1)),b=a,c=four(0),d=c;
            const auto *by=places<N>[std::size_t(i)].data();
            for (int k=0;k<quads;++k) {
                const auto even=twos(by+2*k),odd=twos(by+8+2*k);
                a=a+pairs(waves[0][0][k],even);b=b+pairs(waves[0][1][k],even);
                c=c+pairs(waves[1][0][k],odd);d=d+pairs(waves[1][1][k],odd);
            }
            done[i]=narrow(down<shift>(a+c),down<shift>(b+d));
            done[N-1-i]=narrow(down<shift>(a-c),down<shift>(b-d));
        }
        for (int i=0;i<N;i+=8) {
            Eight block[8];
            std::copy_n(done+i,8,block);
            turn(block);
            for (int j=0;j<8;++j) store(out+(x+j)*outRow+i,block[j]);
        }
    }
}
}
class Film {
public:
    static constexpr int n=edge,coarsest=31;
    static constexpr int span=16;                       // Waves kept in each direction.
    enum Mode : std::uint8_t { Mean, Smooth, Angles };  // Then one for each direction.
    static constexpr int modes=16;
    // For the writer. Try more ways to say the same, if the connection is slower
    // than that takes.
    bool careful=false;
    // Or fewer, if the processor is slower than the connection. That takes about
    // a third of the time and a little more of the connection.
    bool brisk=false;
    // The picture before the packet shows the same, only less exactly, or has
    // nothing to do with it.
    bool still=false,anew=false;
    // How far something moved, in quarters of a pixel.
    struct Vector {
        std::int16_t x=0,y=0;
        bool operator==(const Vector &) const=default;
    };
    // Other places this tile may have come from, such as where the text around
    // it did.
    Vector tips[2];
    // What a tile did when it was last drawn. Things keep moving, and together.
    struct Trail {
        Vector at[4];
        bool moves=false;
        std::uint8_t step=0;             // Zero if it was not drawn this way.
        std::uint8_t shape=0;            // Quarters divided again, or 16 for one block.
        std::uint16_t busy=0;            // Eighths where something was added.
    };
    struct Plan {
        bool moves=false;                // Predicted from the picture before this packet,
        bool apart=false;                // where every quarter moved by itself.
        bool rest=true;                  // Something is left after that.
        bool whole=true;                 // One block, or a choice for every quarter:
        std::uint8_t small=0;            // the ones that are divided again.
        std::uint8_t mode[16]{};         // Of each block, by its first eighth.
        std::uint16_t busy=0;            // Eighths where something was added.
        Vector at[4];
        // Rounded waves, and how many of them there are up to the last that counts.
        std::int16_t light[4][span*span],color[2][span*span];
        std::uint16_t lightEnd[16]{},colorEnd[2][4]{};
        Trail trail(int step) const {
            Trail t;
            std::copy_n(at,4,t.at);
            const bool bare=moves && !rest;
            t.moves=moves;t.step=std::uint8_t(step);
            t.shape=bare || whole?16:small;t.busy=bare?std::uint16_t(0):busy;
            return t;
        }
    };
    // The distance between two rounded values, in 1/32. Four steps double it.
    static constexpr int unit(int step) {
        constexpr int part[4]{16,19,23,27};
        return part[step&3]<<(step>>2)<<1;
    }
    // Code one tile. The writer has drawn it when this returns, as the reader
    // will. `old` fetches any part of the picture before this packet, relative
    // to the tile. The trails are what its neighbors did, if they are at hand,
    // and what the tile itself did before.
    template<class C,class F> void code(C &c,Plan &plan,const Field *want,Field &got,int step,F &&old,const Trail *left,const Trail *above,const Trail &last) {
        const Hints hints(left,above,last);
        const int beside=int(left && left->moves)+int(above && above->moves);
        if constexpr (C::writing) brisk?glance(plan,*want,got,step,old,hints):search(plan,*want,got,step,old,hints,beside);
        plan.moves=c.bit(moving[beside],plan.moves);
        if (plan.moves) {
            vectors(c,plan,hints);
            plan.rest=c.bit(resting[wasRest],plan.rest);
            wasRest=plan.rest;
            if constexpr (!C::writing) follow(plan,old,plan.rest?there:got);
            if (!plan.rest) return;
            moved=&there;
        }
        tree(c,plan,want,got,step);
        moved=nullptr;
    }
    // What a tile would take, in 1/256 of a bit. Leaves everything as it was,
    // apart from the inside of `got`.
    template<class F> std::uint32_t price(Plan &plan,const Field &want,Field &got,int step,F &&old,const Trail &last) {
        const auto before=std::array{wasMode,wasSmall,wasRest};
        const bool wasCareful=std::exchange(careful,false);
        Tally bits;
        code(bits,plan,&want,got,step,old,nullptr,nullptr,last);
        wasMode=before[0];wasSmall=before[1];wasRest=before[2];careful=wasCareful;
        return bits.bits();
    }
    // Blocks leave steps where they meet. Soften those that are no larger than
    // the rounding explains, once everything in a packet is drawn. First the
    // lines between left and right, for all tiles, then those between upper
    // and lower. `other` is the tile on that side, if this packet drew it too.
    static void soften(Pixel *to,int stride,const Trail &t,const Trail *other,bool below,int w,int h) {
        const int deep=below?h:w,wide=below?w:h;
        for (int a=other && other->step?0:1;a*8+4<=deep;++a) for (int k=0;k*8<wide;++k) {
            const int x=below?k:a,y=below?a:k,q=x/2+y/2*2;
            const auto busy=[](const Trail &t,int x,int y){return t.busy>>(y*4+x)&1;};
            const Trail &before=a?t:*other;
            // Lines inside a block are not lines at all.
            if (a && (t.shape&16?!t.moves || a!=2 || t.at[q]==t.at[below?q-2:q-1]:(a&1) && !(t.shape>>q&1))) continue;
            const int o=a==2?(below?q-2:q-1):a?q:below?q+2:q+1;
            const int strength=!t.moves || !before.moves?2:
                busy(t,x,y) || busy(before,below?x:(x+3)&3,below?(y+3)&3:y) || !(t.at[q]==before.at[o]);
            if (!strength) continue;
            Pixel *at=to+std::ptrdiff_t(y*8)*stride+x*8;
            const int unit_=(unit(t.step)+unit(before.step))/64;
            if (wide-k*8>=8) lines(at,stride,below,unit_,strength);
            else line(reinterpret_cast<std::uint8_t *>(at),below?std::ptrdiff_t(stride)*4:4,below?4:std::ptrdiff_t(stride)*4,wide-k*8,unit_,strength);
        }
    }
private:
    static constexpr int worth=13;       // Of a bit, in 1/128 of a squared step.
    static int unit(int step,int plane) {
        // Eyes resolve less color than light.
        const int s=unit(step);
        return plane==0?s:plane==1?s*3/2:s*5/4;
    }
    // ------------------------------------------------------------- what moved
    // Places a vector is likely to be, best first.
    struct Hints {
        Vector at[4];
        int count=0;
        Hints(const Trail *left,const Trail *above,const Trail &last) {
            if (left && left->moves) add(left->at[1]);
            if (above && above->moves) add(above->at[2]);
            if (last.moves) add(last.at[0]);
            add({});
        }
        int find(Vector v) const {return int(std::find(at,at+count,v)-at);}
        void add(Vector v) {if (count<4 && find(v)==count) at[count++]=v;}
        void lead(Vector v) {
            if (find(v)<count) return;
            count=std::min(count+1,4);
            for (int i=count-1;i;--i) at[i]=at[i-1];
            at[0]=v;
        }
    };
    template<class C> void vectors(C &c,Plan &plan,Hints hints) {
        plan.apart=c.bit(split,plan.apart);
        for (int q=0;q<(plan.apart?4:1);++q) {
            Vector &v=plan.at[q];
            const int index=C::writing?hints.find(v):0;
            int k=0;
            while (k<hints.count && c.bit(guessed[q>0][k],index!=k)) ++k;
            if (k<hints.count) v=hints.at[k];
            else {
                v.x=std::int16_t(hints.at[0].x+part(c,far[0],v.x-hints.at[0].x));
                v.y=std::int16_t(hints.at[0].y+part(c,far[1],v.y-hints.at[0].y));
            }
            // The other quarters probably go the same way.
            hints.lead(v);
        }
        if (!plan.apart) std::fill_n(plan.at+1,3,plan.at[0]);
    }
    template<class C> static int part(C &c,Number &far,int v) {
        const auto size=far.code(c,std::uint32_t(std::abs(v)));
        // Two vectors of 16 bits are never further apart. Only a damaged packet says so.
        return size && c.raw(v<0,1)?-int(size&131071):int(size&131071);
    }
    template<class F> static void follow(const Plan &plan,F &&old,Field &to) {
        if (!plan.apart) return sample(old,plan.at[0],0,0,n,to);
        for (int q=0;q<4;++q) sample(old,plan.at[q],q%2*16,q/2*16,16,to);
    }
    // The old picture at a vector.
    template<class F> static void sample(F &&old,Vector v,int x,int y,int size,Field &to) {
        constexpr int row=n+8;
        Pixel from[(n+5)*row];
        std::int16_t in[3][(n+5)*row];
        old(x+(v.x>>2)-2,y+(v.y>>2)-2,size+8,size+5,from,row);
        for (int j=0;j<size+5;++j) for (int k=0;k<size+8;k+=8) {
            const int i=j*row+k;
            const auto r=channel(from+i,16),g=channel(from+i,8),b=channel(from+i,0),o=r-b,t=b+down<1>(o),c=g-t;
            store(in[0]+i,t+down<1>(c));store(in[1]+i,o);store(in[2]+i,c);
        }
        for (int p=0;p<3;++p) between(in[p]+2*row+2,row,v.x&3,v.y&3,size,to.at(p,x,y),Field::row);
    }
    // Between pixels, with little blur. The weights are those of VP8 (RFC 6386).
    static constexpr std::int16_t taps[4][6]{{0,0,128,0,0,0},{2,-11,108,36,-8,1},{3,-16,77,77,-16,3},{1,-8,36,108,-11,2}};
    static void between(const std::int16_t *in,int row,int fx,int fy,int size,std::int16_t *to,int toRow) {
        if (!fx && !fy) {for (int j=0;j<size;++j) std::memcpy(to+j*toRow,in+j*row,std::size_t(size)*2);return;}
        std::int16_t mid[(n+5)*n];
        const auto run=[&](auto shift,const std::int16_t *in,std::ptrdiff_t next,const std::int16_t *t){
            const auto a=load(in-2*next),b=load(in-next),c=load(in),d=load(in+next),e=load(in+2*next),f=load(in+3*next);
            const auto one=twos(t),two=twos(t+2),three=twos(t+4);
            const auto half=four(1<<(shift-1));
            return narrow(down<shift>(pairs(lower(a,b),one)+pairs(lower(c,d),two)+pairs(lower(e,f),three)+half),
                          down<shift>(pairs(upper(a,b),one)+pairs(upper(c,d),two)+pairs(upper(e,f),three)+half));
        };
        using Fine=std::integral_constant<int,4>;using Last=std::integral_constant<int,10>;
        for (int j=fy?-2:0;j<(fy?size+3:size);++j) for (int i=0;i<size;i+=8)
            store(mid+(j+2)*size+i,fx?run(Fine{},in+j*row+i,1,taps[fx]):load(in+j*row+i)*eight(8));
        for (int j=0;j<size;++j) for (int i=0;i<size;i+=8) {
            const auto *m=mid+(j+2)*size+i;
            store(to+j*toRow+i,fy?run(Last{},m,size,taps[fy]):down<3>(load(m)+eight(4)));
        }
    }
    // ------------------------------------------------------------ what is left
    template<class C> void tree(C &c,Plan &plan,const Field *want,Field &got,int step) {
        plan.busy=0;
        plan.whole=!c.bit(parted[moved?3:0],!plan.whole);
        if (plan.whole) return leaf(c,plan,0,n,want,got,step);
        int small=0;
        for (int q=0;q<4;++q) {
            const int again=c.bit(parted[(moved?4:1)+wasSmall],plan.small>>q&1);
            wasSmall=again;small|=again<<q;
            again?quarter(c,plan,q,want,got,step):leaf(c,plan,q,16,want,got,step);
        }
        plan.small=std::uint8_t(small);
    }
    template<class C> void leaf(C &c,Plan &plan,int q,int size,const Field *want,Field &got,int step) {
        block(c,plan,q,0,size,want,got,step);
        for (int p=1;p<3;++p) tint(c,plan,p,q,size,want,got,step);
    }
    template<class C> void quarter(C &c,Plan &plan,int q,const Field *want,Field &got,int step) {
        for (int i=0;i<4;++i) block(c,plan,q,i,8,want,got,step);
        for (int p=1;p<3;++p) tint(c,plan,p,q,16,want,got,step);
    }
    // The writer has worked everything out while it was choosing.
    template<class C> static constexpr bool trying=std::is_same_v<C,Meter> || std::is_same_v<C,Sketch>;
    template<class C> static constexpr bool drawing=!C::writing || trying<C>;
    template<class C> void block(C &c,Plan &plan,int q,int i,int size,const Field *want,Field &got,int step) {
        const int x=q%2*16+i%2*8,y=q/2*16+i/2*8;
        auto *levels=plan.light[q]+i*64;
        auto &mode=plan.mode[q*4+i];
        auto &end=plan.lightEnd[q*4+i];
        if (!moved) {
            mode=std::uint8_t(ways[size>8][wasMode].code(c,mode));
            wasMode=mode;
        }
        std::int16_t guess[n*n];
        if constexpr (drawing<C>) moved?copy(moved->at(0,x,y),Field::row,guess,size,size):predict(got,0,x,y,size,mode,guess);
        if constexpr (trying<C>) {
            std::int16_t rest[n*n];
            const auto *w=want->at(0,x,y);
            for (int j=0;j<size;++j) for (int k=0;k<size;k+=8) store(rest+j*size+k,load(w+j*Field::row+k)-load(guess+j*size+k));
            end=std::uint16_t(round(rest,size,levels,unit(step)));
        }
        if constexpr (!std::is_same_v<C,Sketch>) end=std::uint16_t(waves(c,levels,end,std::min(size,span),(size==8?0:size==16?1:2)+(moved?5:0)));
        if (end) plan.busy|=std::uint16_t((size==8?1u:size==16?0x33u:0xffffu)<<(x/8+y/8*4));
        if constexpr (drawing<C>) {
            auto *to=got.at(0,x,y);
            if (!end) return copy(guess,size,to,Field::row,size);
            std::int16_t rest[n*n];
            expand(levels,end,size,rest,unit(step));
            for (int j=0;j<size;++j) for (int k=0;k<size;k+=8) store(to+j*Field::row+k,load(guess+j*size+k)+load(rest+j*size+k));
        }
    }
    // Color, at half the size.
    template<class C> void tint(C &c,Plan &plan,int p,int q,int size,const Field *want,Field &got,int step) {
        const int x=q%2*16,y=q/2*16,half=size/2;
        auto *levels=plan.color[p-1]+q*64;
        auto &end=plan.colorEnd[p-1][q];
        std::int16_t guess[n*n],rest[span*span];
        if constexpr (drawing<C>) moved?copy(moved->at(p,x,y),Field::row,guess,size,size):predict(got,p,x,y,size,plan.mode[q*4],guess);
        if constexpr (trying<C>) {
            const auto *w=want->at(p,x,y);
            const auto one=eight(1);
            for (int j=0;j<half;++j) for (int i=0;i<half;i+=8) {
                const auto two=[&](int k){
                    const int a=(2*j)*Field::row+2*i+k,b=(2*j)*size+2*i+k;
                    return load(w+a)-load(guess+b)+load(w+a+Field::row)-load(guess+b+size);
                };
                store(rest+j*half+i,narrow(down<2>(pairs(two(0),one)+four(2)),down<2>(pairs(two(8),one)+four(2))));
            }
            end=std::uint16_t(round(rest,half,levels,unit(step,p)));
        }
        if constexpr (!std::is_same_v<C,Sketch>) end=std::uint16_t(waves(c,levels,end,half,2+p+(moved?5:0)));
        if constexpr (drawing<C>) {
            auto *to=got.at(p,x,y);
            if (!end) return copy(guess,size,to,Field::row,size);
            expand(levels,end,half,rest,unit(step,p));
            // Between two values lies a mix of them.
            std::int16_t line[span+2];
            for (int j=0;j<size;++j) {
                const auto *near=rest+j/2*half,*next=rest+std::clamp(j/2+(j&1?1:-1),0,half-1)*half;
                for (int i=0;i<half;i+=8) store(line+1+i,load(near+i)*eight(3)+load(next+i));
                line[0]=line[1];line[half+1]=line[half];
                for (int i=0;i<half;i+=8) {
                    const auto here=load(line+1+i)*eight(3)+eight(8),l=down<4>(here+load(line+i)),r=down<4>(here+load(line+2+i));
                    const auto *g=guess+j*size+2*i;
                    store(to+j*Field::row+2*i,load(g)+lower(l,r));store(to+j*Field::row+2*i+8,load(g+8)+upper(l,r));
                }
            }
        }
    }
    static void copy(const std::int16_t *from,int fromRow,std::int16_t *to,int toRow,int size) {
        for (int j=0;j<size;++j) std::memcpy(to+j*toRow,from+j*fromRow,std::size_t(size)*2);
    }
    // Transform and round. Returns the number of waves up to the last that counts.
    static int round(const std::int16_t *rest,int size,std::int16_t *levels,int unit) {
        std::int16_t half[n*span],wave[span*span];
        const int keep=std::min(size,span);
        const auto turn=[&]<int N>(std::integral_constant<int,N>){
            cosine::forward<N,11>(rest,N,half,keep,N,keep);cosine::forward<N,14>(half,keep,wave,keep,keep,keep);
        };
        if (size==8) turn(std::integral_constant<int,8>{});
        else if (size==16) turn(std::integral_constant<int,16>{});
        else turn(std::integral_constant<int,32>{});
        const auto by=eight(std::uint16_t((1<<20)/unit)),bias=eight(unit/56),zero=eight(0);
        auto any=zero;
        for (int i=0;i<keep*keep;i+=8) {
            const auto v=load(wave+i),q=share(weave::size(v)+bias,by);
            any=any|q;
            store(levels+i,choose(below(v,zero),zero-q,q));
        }
        if (none(any)) return 0;
        const auto &scan=keep==8?eighths:sixteenths;
        int end=keep*keep;
        while (!levels[scan[std::size_t(end-1)]]) --end;
        return end;
    }
    static void expand(const std::int16_t *levels,int end,int size,std::int16_t *rest,int unit) {
        std::int16_t half[span*n],wave[span*span]{};
        const int keep=std::min(size,span);
        const auto &scan=keep==8?eighths:sixteenths;
        int right=0,low=0;
        for (int i=0;i<end;++i) if (const int at=scan[std::size_t(i)],q=levels[at];q) {
            wave[at]=std::int16_t(std::clamp((q*unit+8)>>4,-32768,32767));
            right=std::max(right,at%keep);low=std::max(low,at/keep);
        }
        const auto turn=[&]<int N>(std::integral_constant<int,N>){
            const int wide=(right+8)&~7;
            cosine::inverse<N,12>(wave,keep,half,N,wide,low+1);
            // The first pass works on whole quads of rows.
            cosine::inverse<N,15>(half,N,rest,N,N,right+1);
        };
        if (size==8) turn(std::integral_constant<int,8>{});
        else if (size==16) turn(std::integral_constant<int,16>{});
        else turn(std::integral_constant<int,32>{});
    }
    // ------------------------------------------------------------ what is near
    // The pixels around a block continue into it.
    static void predict(const Field &f,int p,int x,int y,int size,int mode,std::int16_t *out) {
        size==8?predict<8>(f,p,x,y,mode,out):size==16?predict<16>(f,p,x,y,mode,out):predict<32>(f,p,x,y,mode,out);
    }
    template<int N> static void predict(const Field &f,int p,int x,int y,int mode,std::int16_t *out) {
        constexpr int log=std::countr_zero(unsigned(N));
        // Both start with the corner. The two extra are never mixed in.
        std::int16_t lines[2][2*N+16],soft[2][2*N+16];
        const auto *at=f.at(p,x,y);
        // What lies further to the right may not be there yet.
        const bool more=!y || (x+N<n && order(x+N,y-1)<order(x,y));
        std::memcpy(lines[0],at-Field::row-1,std::size_t(more?2*N+1:N+1)*2);
        if (!more) std::fill_n(lines[0]+N+1,N,lines[0][N]);
        lines[1][0]=lines[0][0];
        for (int j=0;j<N;++j) lines[1][j+1]=at[j*Field::row-1];
        std::fill_n(lines[1]+N+1,N,lines[1][N]);
        if (mode==Mean) {
            int s=N;
            for (int i=1;i<=N;++i) s+=lines[0][i]+lines[1][i];
            return void(std::fill_n(out,N*N,std::int16_t(s>>(log+1))));
        }
        const std::int16_t *top=lines[0],*side=lines[1];
        if constexpr (N>8) {
            // Noise in one line would become stripes.
            for (int k=0;k<2;++k) {
                auto *l=lines[k];
                l[2*N+1]=l[2*N];
                for (int i=1;i<=2*N;i+=8) store(soft[k]+i,down<2>(load(l+i-1)+load(l+i)*eight(2)+load(l+i+1)+eight(2)));
                soft[k][0]=std::int16_t((lines[1][1]+2*l[0]+lines[0][1]+2)>>2);soft[k][2*N]=l[2*N];
            }
            top=soft[0];side=soft[1];
        }
        if (mode==Smooth) {
            static constexpr std::int16_t rise[32]{1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32};
            const auto right=eight(top[N+1]),all=eight(N);
            for (int j=0;j<N;++j) {
                const auto left=eight(side[j+1]),rest=eight((j+1)*side[N+1]+N),fall=eight(N-1-j);
                for (int i=0;i<N;i+=8) {
                    const auto r=load(rise+i);
                    store(out+j*N+i,down<log+1>((all-r)*left+r*right+fall*load(top+1+i)+rest));
                }
            }
            return;
        }
        // Along a direction, from the line above or, on its side, from the left.
        static constexpr int slant[14]{26,13,5,0,-5,-13,-26,26,13,5,0,-5,-13,-26};
        const int angle=slant[mode-Angles];
        const bool turned=mode-Angles>=7;
        std::int16_t ray[3*N+16];
        std::int16_t *r=ray+N;
        std::memcpy(r,turned?side:top,std::size_t(2*N+1)*2);
        std::fill_n(r+2*N+1,8,r[2*N]);
        if (angle<0) {
            const auto *other=turned?top:side;
            const int back=(8192-angle/2)/-angle,reach=(N*-angle+31)>>5;
            for (int k=1;k<=reach;++k) r[-k]=other[std::min((k*back+128)>>8,2*N)];
        }
        std::int16_t flat[N*N];
        auto *to=turned?flat:out;
        for (int j=0;j<N;++j) {
            const int place=(j+1)*angle,part=place&31;
            const auto *from=r+(place>>5)+1;
            const auto a=eight(32-part),b=eight(part);
            for (int i=0;i<N;i+=8) store(to+j*N+i,down<5>(load(from+i)*a+load(from+i+1)*b+eight(16)));
        }
        if (turned) for (int j=0;j<N;j+=8) for (int i=0;i<N;i+=8) {
            Eight v[8];
            for (int k=0;k<8;++k) v[k]=load(flat+(j+k)*N+i);
            turn(v);
            for (int k=0;k<8;++k) store(out+(i+k)*N+j,v[k]);
        }
    }
    // Turn of an eighth to be drawn.
    static int order(int x,int y) {return (x>>4&1)<<2|(y>>4&1)<<3|(x>>3&1)|(y>>3&1)<<1;}
    // ---------------------------------------------------------- waves as bits
    // Along the diagonals, coarse waves first.
    template<int N> static constexpr auto diagonals=[]{
        std::array<std::uint8_t,N*N> r{};
        std::size_t k=0;
        for (int d=0;d<2*N-1;++d) for (int i=0;i<=d;++i) {
            const int x=d&1?i:d-i,y=d-x;
            if (x<N && y<N) r[k++]=std::uint8_t(y*N+x);
        }
        return r;
    }();
    static constexpr struct Scan {
        const std::uint8_t *at;
        std::uint8_t operator[](std::size_t i) const {return at[i];}
    } eighths{diagonals<8>.data()},sixteenths{diagonals<span>.data()};
    // From the finest wave that counts to the coarsest. How large its finer
    // neighbors are says what to expect of each.
    template<class C> int waves(C &c,std::int16_t *levels,int end,int size,int kind) {
        const auto &scan=size==8?eighths:sixteenths;
        auto &m=sets[kind];
        const int any=c.bit(m.any[m.was],end!=0);
        if constexpr (!std::is_base_of_v<Meter,C>) m.was=any;
        if constexpr (!C::writing) std::memset(levels,0,std::size_t(size*size)*2);
        if (!any) return 0;
        end=m.ends.code(c,end-1)+1;
        if (end>size*size) end=size*size;                 // Only in a damaged packet.
        std::uint8_t near[(span+2)*(span+2)]{};           // Sizes so far, up to 15.
        const int row=size+2,shift=size==8?3:4;
        for (int i=end-1;i>=0;--i) {
            const int at=scan[std::size_t(i)],x=at&(size-1),y=at>>shift,d=x+y;
            auto *s=near+y*row+x;
            const int sum=s[1]+s[2]+s[row]+s[2*row]+s[row+1];
            const int place=d==0?0:d<2?1:d<5?2:d<10?3:4;
            int value=0,q=0,bits=0;
            if constexpr (C::writing) {value=levels[at];q=std::abs(value);bits=std::bit_width(unsigned(q));}
            if (i!=end-1 && !c.bit(m.some[place][std::min(sum,7)],q!=0)) continue;
            auto *more=m.more[place>1][std::min((sum+1)/2,7)];
            int k=1;
            while (k<14 && c.bit(more[k],k<bits)) ++k;
            if (k==1) q=1;
            else {
                int v=2|c.bit(m.second[k],q>>(k-2)&1);
                if (k>2) v=v<<(k-2)|int(c.raw(std::uint32_t(q)&((1u<<(k-2))-1),k-2));
                q=v;
            }
            const int negative=int(c.raw(value<0,1));
            *s=std::uint8_t(std::min(q,15));
            if constexpr (!C::writing) levels[at]=std::int16_t(negative?-q:q);
        }
        return end;
    }
    // ----------------------------------------- choices, which only the writer makes
    // The waves of a simple transform of a difference, added up.
    static int differ(const Field &want,int x,int y,int size,const std::int16_t *guess) {
        const auto *w=want.at(0,x,y);
        const auto one=eight(1);
        int total=0;
        for (int by=0;by<size;by+=8) for (int bx=0;bx<size;bx+=8) {
            Eight d[8];
            for (int j=0;j<8;++j) d[j]=load(w+(by+j)*Field::row+bx)-load(guess+(by+j)*size+bx);
            for (int pass=0;pass<2;++pass) {
                for (int h=4;h;h>>=1) for (int i=0;i<8;++i) if (!(i&h)) {const auto a=d[i],b=d[i+h];d[i]=a+b;d[i+h]=a-b;}
                if (!pass) turn(d);
            }
            auto s=four(0);
            for (const auto &v:d) s=s+pairs(weave::size(v),one);
            total+=sum(s)>>2;
        }
        return total;
    }
    static int distance(const std::int16_t *a,int aRow,const std::int16_t *b,int bRow,int size) {
        auto s=four(0);
        const auto one=eight(1);
        for (int j=0;j<size;++j) for (int i=0;i<size;i+=8) s=s+pairs(weave::size(load(a+j*aRow+i)-load(b+j*bRow+i)),one);
        return sum(s);
    }
    static std::int64_t error(const Field &a,const Field &b,int p,int x,int y,int size) {
        const auto *v=a.at(p,x,y),*w=b.at(p,x,y);
        std::int64_t total=0;
        for (int j=0;j<size;++j) {
            auto s=four(0);
            for (int i=0;i<size;i+=8) {const auto d=load(v+j*Field::row+i)-load(w+j*Field::row+i);s=s+pairs(d,d);}
            total+=sum(s);
        }
        return total;
    }
    // Light counts for all three colors of a pixel, the others for less.
    static std::int64_t error(const Field &a,const Field &b,int x,int y,int size) {
        return 4*error(a,b,0,x,y,size)+(2*error(a,b,1,x,y,size)+3*error(a,b,2,x,y,size))/3;
    }
    // Bits and errors on one scale.
    struct Price {
        std::int64_t bit;
        explicit Price(int unit) : bit(std::int64_t(unit)*unit*worth) {}
        std::int64_t operator()(std::int64_t error,const Meter &m) const {return (error<<23)+std::int64_t(m.bits())*bit;}
    };
    // The direction that says most, and what it leaves.
    int mode(const Field &want,const Field &got,int x,int y,int size,int unit,int *left=nullptr) {
        if (moved) return 0;
        std::int16_t guess[n*n];
        int found=0;
        std::int64_t least=INT64_MAX;
        const auto look=[&](int m){
            predict(got,0,x,y,size,m,guess);
            Meter bits;
            ways[size>8][wasMode].code(bits,m);
            const int rest=differ(want,x,y,size,guess);
            const auto price=std::int64_t(rest)*256+std::int64_t(bits.bits())*unit/16;
            if (price<least) {least=price;found=m;if (left) *left=rest;}
        };
        if (careful) {
            for (int m=0;m<modes;++m) look(m);
            return found;
        }
        // A few directions first, then the ones beside the best.
        for (int m:{int(Mean),int(Smooth),Angles+1,Angles+3,Angles+5,Angles+8,Angles+10,Angles+12}) look(m);
        if (found>=Angles) {const int m=found;look(m-1);if (m+1<modes) look(m+1);}
        return found;
    }
    // Part of a plan and of the tile, to come back to.
    struct Draft {
        std::int16_t pixels[3][n*n],light[4][span*span],color[2][span*span];
        std::uint16_t lightEnd[16],colorEnd[2][4],busy;
        std::uint8_t mode[16];
    };
    static void keep(Draft &d,const Plan &plan,const Field &got,int q,int size) {
        for (int p=0;p<3;++p) copy(got.at(p,q%2*16,q/2*16),Field::row,d.pixels[p],size,size);
        const int parts=size==n?4:1;
        std::memcpy(d.light[q],plan.light[q],sizeof(d.light[0])*std::size_t(parts));
        for (int p=0;p<2;++p) std::memcpy(d.color[p]+q*64,plan.color[p]+q*64,128*std::size_t(parts));
        for (int i=q*4;i<(q+parts)*4;++i) {d.lightEnd[i]=plan.lightEnd[i];d.mode[i]=plan.mode[i];}
        for (int p=0;p<2;++p) for (int i=q;i<q+parts;++i) d.colorEnd[p][i]=plan.colorEnd[p][i];
        d.busy=plan.busy;
    }
    static void restore(const Draft &d,Plan &plan,Field &got,int q,int size) {
        for (int p=0;p<3;++p) copy(d.pixels[p],size,got.at(p,q%2*16,q/2*16),Field::row,size);
        const int parts=size==n?4:1;
        std::memcpy(plan.light[q],d.light[q],sizeof(d.light[0])*std::size_t(parts));
        for (int p=0;p<2;++p) std::memcpy(plan.color[p]+q*64,d.color[p]+q*64,128*std::size_t(parts));
        for (int i=q*4;i<(q+parts)*4;++i) {plan.lightEnd[i]=d.lightEnd[i];plan.mode[i]=d.mode[i];}
        for (int p=0;p<2;++p) for (int i=q;i<q+parts;++i) plan.colorEnd[p][i]=d.colorEnd[p][i];
        plan.busy=d.busy;
    }
    // Divide a tile where that pays off, and draw it. Returns the price.
    std::int64_t divide(Plan &plan,const Field &want,Field &got,int step) {
        const int u=unit(step),begun=wasMode;
        const Price price(u);
        std::int64_t sum=0;
        Draft draft;
        plan.small=0;plan.busy=0;plan.whole=false;
        for (int q=0;q<4;++q) {
            const int x=q%2*16,y=q/2*16,before=wasMode;
            const auto busy=plan.busy;
            Meter one;
            one.bit(parted[moved?4:1],0);
            plan.mode[q*4]=std::uint8_t(mode(want,got,x,y,16,u));
            leaf(one,plan,q,16,&want,got,step);
            const auto large=price(error(want,got,x,y,16),one);
            sum+=large;
            // Nothing was left of it, so there is nothing to divide.
            if (!plan.lightEnd[q*4]) continue;
            const int after=wasMode;
            keep(draft,plan,got,q,16);
            wasMode=before;plan.busy=busy;
            Meter two;
            two.bit(parted[moved?4:1],1);
            for (int i=0;i<4;++i) {
                plan.mode[q*4+i]=std::uint8_t(mode(want,got,x+i%2*8,y+i/2*8,8,u));
                block(two,plan,q,i,8,&want,got,step);
            }
            for (int p=1;p<3;++p) tint(two,plan,p,q,16,&want,got,step);
            const auto small=price(error(want,got,x,y,16),two);
            if (small<large) {sum+=small-large;plan.small|=std::uint8_t(1<<q);}
            else {restore(draft,plan,got,q,16);wasMode=after;}
        }
        if (plan.small && !careful) return sum;
        const int after=wasMode;
        keep(draft,plan,got,0,n);
        wasMode=begun;plan.busy=0;
        Meter one;
        plan.mode[0]=std::uint8_t(mode(want,got,0,0,n,u));
        leaf(one,plan,0,n,&want,got,step);
        const auto whole=price(error(want,got,0,0,n),one);
        if (whole<=sum) {plan.whole=true;return whole;}
        restore(draft,plan,got,0,n);
        wasMode=after;
        return sum;
    }
    // Find what a tile did, and whether that says more than its surroundings.
    template<class F> void search(Plan &plan,const Field &want,Field &got,int step,F &&old,const Hints &hints,int beside) {
        constexpr int reach=20,room=n+2*reach+8;
        const int u=unit(step),begun=wasMode;
        const Price price(u);
        if (anew) {
            plan.moves=false;
            divide(plan,want,got,step);
            wasMode=begun;
            return;
        }
        Pixel pixels[room*room];
        std::int16_t light[room*room];
        const auto bring=[&](int x,int y,int size){
            old(x,y,size,size,pixels,size);
            for (int i=0;i<size*size;i+=8) {
                const auto r=channel(pixels+i,16),g=channel(pixels+i,8),b=channel(pixels+i,0),t=b+down<1>(r-b);
                store(light+i,t+down<1>(g-t));
            }
        };
        // Look around the likeliest place. That is where things went lately, or
        // where the text around this tile came from.
        Vector near=hints.at[0];
        for (int i=0,least=INT_MAX;i<6 && !still;++i) {
            const Vector v=i<4?i<hints.count?hints.at[i]:Vector{}:tips[i-4];
            if (i>=hints.count && v==Vector{}) continue;
            bring(v.x>>2,v.y>>2,n);
            const int d=distance(want.at(0,0,0),Field::row,light,n,n);
            if (d<least) {least=d;near=v;}
        }
        if (still) near={};
        const int left=(near.x>>2)-reach-3,above=(near.y>>2)-reach-3;
        bring(left,above,room);
        const auto at=[&](int x,int y){return light+(y-above)*room+x-left;};
        const auto fits=[&](Vector v){
            const int x=v.x>>2,y=v.y>>2;
            return x-left>=3 && y-above>=3 && x-left+n+5<=room && y-above+n+5<=room;
        };
        const auto long_=[&](Vector v){
            return int(std::bit_width(unsigned(std::abs(v.x-near.x)))+std::bit_width(unsigned(std::abs(v.y-near.y))))*u/6;
        };
        std::int16_t part[n*n];
        const auto differs=[&](Vector v,int x,int y,int size){
            const auto *w=want.at(0,x,y);
            const auto *from=at((v.x>>2)+x,(v.y>>2)+y);
            if (!(v.x&3) && !(v.y&3)) return distance(w,Field::row,from,room,size);
            between(from,room,v.x&3,v.y&3,size,part,size);
            return distance(w,Field::row,part,size,size);
        };
        const auto seek=[&](int x,int y,int size,Vector start,bool wide){
            Vector best=start;
            int least=INT_MAX;
            const auto look=[&](Vector v,int extra){
                if (!fits(v)) return false;
                const int d=differs(v,x,y,size)+extra;
                if (d>=least) return false;
                least=d;best=v;
                return true;
            };
            // Vectors that need no spelling out, then whole pixels from there,
            // always toward the better side, and parts of a pixel at last.
            look(start,0);
            if (wide && !still) for (int i=0;i<hints.count;++i) look(hints.at[i],-u/8);
            if (least<u*4 || still) return std::pair(best,least);
            const Vector guess=best;const int guessed=least;
            best={std::int16_t((best.x+2)&~3),std::int16_t((best.y+2)&~3)};least=INT_MAX;
            look(best,long_(best));
            for (int d=wide?16:4;d>=4;) {
                const Vector c=best;
                bool better=false;
                for (auto [dx,dy]:{std::pair{d,0},{-d,0},{0,d},{0,-d}}) {
                    const Vector v{std::int16_t(c.x+dx),std::int16_t(c.y+dy)};
                    better|=look(v,long_(v));
                }
                if (!better) d/=2;
            }
            for (int d:{2,1}) {
                const Vector c=best;
                int sx=0,sy=0;
                for (auto [dx,dy]:{std::pair{d,0},{-d,0},{0,d},{0,-d}}) {
                    const Vector v{std::int16_t(c.x+dx),std::int16_t(c.y+dy)};
                    if (look(v,long_(v))) (dx?sx:sy)=dx?dx:dy;
                }
                if (sx && sy) {const Vector v{std::int16_t(c.x+sx),std::int16_t(c.y+sy)};look(v,long_(v));}
            }
            return guessed<least?std::pair(guess,guessed):std::pair(best,least);
        };
        const auto [one,cost]=seek(0,0,n,near,true);
        plan.moves=true;plan.apart=false;
        std::fill_n(plan.at,4,one);
        if (cost>u*24 && !still) {
            Vector four[4];
            int sum=u*2;
            for (int q=0;q<4;++q) {
                const auto [v,s]=seek(q%2*16,q/2*16,16,one,false);
                four[q]=v;sum+=s;
            }
            if (sum<cost) {plan.apart=true;std::copy_n(four,4,plan.at);}
        }
        follow(plan,old,there);
        Meter vector;
        vector.bit(moving[beside],1);
        vectors(vector,plan,hints);
        Meter bare=vector;
        bare.bit(resting[wasRest],0);
        const auto nothing=price(error(want,there,0,0,n),bare);
        plan.rest=false;
        // With so little left, every wave would be rounded away.
        const auto stay=[&]{for (int p=0;p<3;++p) copy(there.at(p,0,0),Field::row,got.at(p,0,0),Field::row,n);};
        const auto close=[&](int p){return distance(want.at(p,0,0),Field::row,there.at(p,0,0),Field::row,n)<unit(step,p)*4;};
        if (cost<u*4 && close(1) && close(2)) return stay();
        moved=&there;
        const auto something=divide(plan,want,got,step)+std::int64_t(vector.bits()+256)*price.bit;
        moved=nullptr;
        plan.rest=something<nothing;
        const auto least=std::min(nothing,something);
        // Its surroundings may say more, if it is new or was covered before.
        std::int16_t guess[n*n];
        int around=INT_MAX/2;
        copy(there.at(0,0,0),Field::row,guess,n,n);
        if (!still) mode(want,got,0,0,n,u,&around);
        if (around<differ(want,0,0,n,guess)*3/2) {
            Draft draft;
            const auto whole=plan.whole;const auto small=plan.small;
            if (plan.rest) keep(draft,plan,got,0,n);
            const auto anew=divide(plan,want,got,step)+256*price.bit;
            wasMode=begun;
            if (anew<least) {plan.moves=false;plan.rest=true;return;}
            if (plan.rest) restore(draft,plan,got,0,n);
            plan.whole=whole;plan.small=small;
        }
        if (!plan.rest) stay();
    }
    // ------------------------------------------- the same choices in a hurry
    // Draws a tile once, divided by what the rounding would leave of it.
    void sketch(Plan &plan,const Field &want,Field &got,int step) {
        const int u=unit(step);
        Sketch once;
        plan.small=0;plan.busy=0;
        if (moved) {
            // One block has no fine waves. It is for tiles with little left.
            plan.whole=distance(want.at(0,0,0),Field::row,moved->at(0,0,0),Field::row,n)<u*8;
        } else {
            int left=0;
            plan.mode[0]=std::uint8_t(mode(want,got,0,0,n,u,&left));
            plan.whole=left<u*8;
        }
        if (plan.whole) return leaf(once,plan,0,n,&want,got,step);
        for (int q=0;q<4;++q) {
            plan.mode[q*4]=std::uint8_t(mode(want,got,q%2*16,q/2*16,16,u));
            leaf(once,plan,q,16,&want,got,step);
        }
    }
    // The distance between a tile and a place between pixels, from every other
    // line and with straight lines between pixels. Enough to compare places.
    static int nearly(const std::int16_t *want,const std::int16_t *from,int row,int fx,int fy) {
        auto s=four(0);
        const auto one=eight(1);
        const auto a=eight((4-fx)*(4-fy)),b=eight(fx*(4-fy)),c=eight((4-fx)*fy),d=eight(fx*fy);
        for (int j=0;j<n;j+=2) for (int i=0;i<n;i+=8) {
            const auto *f=from+j*row+i;
            const auto v=!(fx|fy)?load(f):down<4>(load(f)*a+load(f+1)*b+load(f+row)*c+load(f+row+1)*d);
            s=s+pairs(weave::size(load(want+j*Field::row+i)-v),one);
        }
        return 2*sum(s);
    }
    static bool empty(const Plan &plan) {
        return !plan.busy && std::all_of(&plan.colorEnd[0][0],&plan.colorEnd[0][0]+8,[](int end){return !end;});
    }
    template<class F> void glance(Plan &plan,const Field &want,Field &got,int step,F &&old,const Hints &hints) {
        const int u=unit(step),begun=wasMode;
        std::fill_n(&plan.lightEnd[0],16,std::uint16_t(0));std::fill_n(&plan.colorEnd[0][0],8,std::uint16_t(0));
        plan.moves=!anew;plan.rest=true;plan.apart=false;
        if (anew) {sketch(plan,want,got,step);wasMode=begun;return;}
        // What the tiles around did, or this one before. Most often that is it.
        constexpr int reach=8,room=n+2*reach+8;
        Pixel pixels[room*room];
        std::int16_t light[room*room];
        const auto bring=[&](int x,int y,int size){
            old(x,y,size,size,pixels,size);
            for (int i=0;i<size*size;i+=8) {
                const auto r=channel(pixels+i,16),g=channel(pixels+i,8),b=channel(pixels+i,0),t=b+down<1>(r-b);
                store(light+i,t+down<1>(g-t));
            }
        };
        Vector best{};
        int least=INT_MAX;
        for (int i=0;i<7 && !still && least>=u*4;++i) {
            Vector v=i<4?i<hints.count?hints.at[i]:Vector{}:i<6?tips[i-4]:Vector{};
            if (i<6 && (i>=4 || i>=hints.count) && v==Vector{}) continue;
            v={std::int16_t((v.x+2)&~3),std::int16_t((v.y+2)&~3)};
            bring(v.x>>2,v.y>>2,n);
            if (const int d=distance(want.at(0,0,0),Field::row,light,n,n);d<least) {least=d;best=v;}
        }
        const int enough=u*6;
        if (least>=enough && !still) {
            const int left=(best.x>>2)-reach-3,above=(best.y>>2)-reach-3;
            bring(left,above,room);
            const auto look=[&](Vector v){
                const int x=(v.x>>2)-left,y=(v.y>>2)-above;
                if (x<3 || y<3 || x+n+5>room || y+n+5>room) return false;
                const int d=nearly(want.at(0,0,0),light+y*room+x,room,v.x&3,v.y&3);
                if (d>=least) return false;
                least=d;best=v;
                return true;
            };
            look(best);
            for (const auto &v:hints.at) if ((v.x|v.y)&3) look(v);
            const auto around=[&](int d){
                const Vector c=best;
                bool better=false;
                for (auto [dx,dy]:{std::pair{d,0},{-d,0},{0,d},{0,-d}}) better|=look({std::int16_t(c.x+dx),std::int16_t(c.y+dy)});
                return better;
            };
            for (int d=16;d>=4 && least>=enough;) if (!around(d)) d/=2;
            for (int d:{2,1}) if (least>=enough) around(d);
        }
        std::fill_n(plan.at,4,best);
        follow(plan,old,there);
        // A tile that shows something else now is described by what is around it.
        if (least>u*40 && !still) {
            std::int16_t guess[n*n];
            int around=0;
            copy(there.at(0,0,0),Field::row,guess,n,n);
            mode(want,got,0,0,n,u,&around);
            if (around<differ(want,0,0,n,guess)) {
                plan.moves=false;sketch(plan,want,got,step);wasMode=begun;
                return;
            }
        }
        moved=&there;
        sketch(plan,want,got,step);
        moved=nullptr;
        plan.rest=!empty(plan);
        wasMode=begun;
    }
    // ---------------------------------------------------------- where blocks meet
    // `across` steps over the line and `along` follows it.
    static void line(std::uint8_t *at,std::ptrdiff_t across,std::ptrdiff_t along,int length,int unit,int strength) {
        const int wide=unit*5/4,flat=std::min(unit/4+2,18),most=unit*strength/32+1;
        for (int i=0;i<length;++i,at+=along) for (int c=0;c<3;++c) {
            std::uint8_t *q=at+c;
            const int p0=q[-across],p1=q[-2*across],p2=q[-3*across],q0=q[0],q1=q[across],q2=q[2*across];
            // A step that large belongs to the picture.
            if (std::abs(p0-q0)>=wide || std::abs(p1-p0)>=flat || std::abs(q1-q0)>=flat) continue;
            const bool calmP=std::abs(p2-p0)<flat,calmQ=std::abs(q2-q0)<flat;
            if (strength>1 && std::abs(p0-q0)<wide/4+2) {
                const int p3=q[-4*across],q3=q[3*across];
                if (calmP) {
                    q[-across]=std::uint8_t((p2+2*p1+2*p0+2*q0+q1+4)>>3);
                    q[-2*across]=std::uint8_t((p2+p1+p0+q0+2)>>2);
                    q[-3*across]=std::uint8_t((2*p3+3*p2+p1+p0+q0+4)>>3);
                } else q[-across]=std::uint8_t((2*p1+p0+q1+2)>>2);
                if (calmQ) {
                    q[0]=std::uint8_t((q2+2*q1+2*q0+2*p0+p1+4)>>3);
                    q[across]=std::uint8_t((q2+q1+q0+p0+2)>>2);
                    q[2*across]=std::uint8_t((2*q3+3*q2+q1+q0+p0+4)>>3);
                } else q[0]=std::uint8_t((2*q1+q0+p1+2)>>2);
                continue;
            }
            const int limit=most+calmP+calmQ,d=std::clamp(((q0-p0)*4+p1-q1+4)>>3,-limit,limit);
            q[-across]=std::uint8_t(std::clamp(p0+d,0,255));q[0]=std::uint8_t(std::clamp(q0-d,0,255));
            if (calmP) q[-2*across]=std::uint8_t(p1+std::clamp((p2+((p0+q0+1)>>1)-2*p1)>>1,-most,most));
            if (calmQ) q[across]=std::uint8_t(q1+std::clamp((q2+((p0+q0+1)>>1)-2*q1)>>1,-most,most));
        }
    }
    // Eight of those at once, all three colors in one go. The result is the same
    // to the bit, as both sides must agree on it.
    static void lines(Pixel *at,std::ptrdiff_t stride,bool level,int unit,int strength) {
        const int most_=unit*strength/32+1,far_=unit*5/4;
        const auto wide=eight(far_),near=eight(far_/4+2),flat=eight(std::min(unit/4+2,18)),bound=eight(most_),zero=eight(0);
        // From four pixels before the line to the fourth behind it.
        Eight v[3][8];
        const auto shift=[](int c){return 16-8*c;};
        for (int k=0;k<8;++k) for (int c=0;c<3;++c) v[c][k]=channel(level?at+(k-4)*stride:at+k*stride-4,shift(c));
        if (!level) for (auto &one:v) turn(one);
        auto any=zero;
        const auto within=[&](Eight a,Eight by){return most(least(a,by),zero-by);};
        for (auto &one:v) {
            const auto p3=one[0],p2=one[1],p1=one[2],p0=one[3],q0=one[4],q1=one[5],q2=one[6],q3=one[7];
            const auto step=weave::size(p0-q0);
            const auto on=below(step,wide)&below(weave::size(p1-p0),flat)&below(weave::size(q1-q0),flat);
            if (none(on)) continue;
            any=any|on;
            const auto calmP=below(weave::size(p2-p0),flat),calmQ=below(weave::size(q2-q0),flat);
            const auto middle=p0+q0;
            // Masks are -1, so this widens the limit by one for each calm side.
            const auto d=within(down<3>((q0-p0)*eight(4)+p1-q1+eight(4)),bound-calmP-calmQ);
            const auto top=eight(255),half=down<1>(middle+eight(1));
            Eight n[6]{p2,choose(calmP,p1+within(down<1>(p2+half-p1-p1),bound),p1),most(least(p0+d,top),zero),
                       most(least(q0-d,top),zero),choose(calmQ,q1+within(down<1>(q2+half-q1-q1),bound),q1),q2};
            if (const auto strong=strength>1?below(step,near):zero;!none(strong&on)) {
                const auto two=eight(2),four_=eight(4);
                const auto put=[&](int k,Eight value){n[k]=choose(strong,value,n[k]);};
                const auto sumP=p2+p1+middle,sumQ=q2+q1+middle;
                put(0,choose(calmP,down<3>(p3+p3+p2+p2+sumP+four_),p2));
                put(1,choose(calmP,down<2>(sumP+two),p1));
                put(2,choose(calmP,down<3>(sumP+p1+middle+q1+four_),down<2>(p1+p1+p0+q1+two)));
                put(3,choose(calmQ,down<3>(sumQ+q1+middle+p1+four_),down<2>(q1+q1+q0+p1+two)));
                put(4,choose(calmQ,down<2>(sumQ+two),q1));
                put(5,choose(calmQ,down<3>(q3+q3+q2+q2+sumQ+four_),q2));
            }
            for (int k=0;k<6;++k) one[k+1]=choose(on,n[k],one[k+1]);
        }
        if (none(any)) return;
        if (!level) for (auto &one:v) turn(one);
        for (int k=level?1:0;k<(level?7:8);++k) mix(level?at+(k-4)*stride:at+k*stride-4,v[0][k],v[1][k],v[2][k]);
    }
    struct Set {
        Bit any[2],some[5][8],more[2][8][15],second[15];
        Tree<8> ends;
        int was=0;
    };
    Set sets[10];
    Tree<4> ways[2][modes];
    Bit parted[6],moving[3],resting[2],split,guessed[2][4];
    Number far[2];
    Field there;                         // The old picture, moved.
    const Field *moved=nullptr;
    int wasMode=0,wasSmall=0,wasRest=1;
};
}
