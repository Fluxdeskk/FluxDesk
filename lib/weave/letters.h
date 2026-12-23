#pragma once
// Exact colors for text and other interface pixels, in the newer way.
//
// Like pixels.h, this remembers which color followed each small neighborhood.
// It takes tiles side by side line by line, so that a letter is one thing even
// where two tiles meet. Its memories are large enough for the letters of a whole
// session, and one of them knows a letter by what stands above, whatever came
// before it. A color that none of them expected is spelled out with the odds
// of several opinions, each weighed by how often it was right.
#include "pixels.h"
#include <array>
#include <vector>

namespace weave {
class Letters {
public:
    static constexpr int longest=16;     // Tiles that may be coded together.
    static constexpr int wide=longest*edge+16;
    struct Part {
        Guide guides[2];
        int w=edge;
        bool empty=false;
    };
    // The first pen remembers a session. The others only help on connections
    // where a few bytes don't matter, and stay small.
    explicit Letters(bool first) : deepBits(first?19:16),nearBits(first?16:13),tallBits(first?16:13),oddsBits(first?19:15),
        deepSlots(std::size_t(1)<<deepBits),nearSlots(std::size_t(1)<<nearBits),tallSlots(std::size_t(1)<<tallBits),
        odds(std::size_t(1)<<oddsBits,Chance{2048<<4}) {
        for (auto &w:words) for (auto &v:w) v=28400;
        for (auto &w:shades) for (auto &v:w) v=14200;
    }
    // Room to work on tiles side by side, with the pixels around them: two rows
    // above, two columns to the left and four to the right.
    Pixel block[wide*(edge+2)]{};
    Pixel hints[longest][2][(edge+2)*(edge+1)];
    Part parts[longest];
    Pixel *at() {return block+2*wide+8;}
    // Spell colors the short way, for connections that wait for the processors.
    bool quick=false;
    // If everything above a tile is one color, one decision may say that the
    // tile is too. The one before it often was.
    template<class C> bool blank(C &c,Pixel *to,const Pixel *from,int fromStride,int w,int h,bool before) {
        const Pixel color=to[-wide];
        if (!uniform(to-wide,color,w)) return false;
        bool empty=true;
        if constexpr (C::writing) for (int y=0;y<h && empty;++y) empty=uniform(from+std::ptrdiff_t(y)*fromStride,color,w);
        empty=c.bit(empties[before][wasEmpty],empty);
        wasEmpty=empty;
        if (empty) for (int y=0;y<h;++y) std::fill_n(to+std::ptrdiff_t(y)*wide,w,color);
        return empty;
    }
    // Work in place. The writer takes colors from `from` and the reader ignores it.
    template<class C> void code(C &c,const Pixel *from,int fromStride,int count,int h) {
        Pixel *to=at();
        if constexpr (C::writing) for (int i=0;i<count;++i) if (!parts[i].empty)
            carry(to+i*edge,wide,from+i*edge,fromStride,parts[i].w,h);
        for (int y=0;y<h;++y) for (int i=0;i<count;++i) if (!parts[i].empty) row(c,to+y*wide+i*edge,y,parts[i]);
    }
private:
    template<class C> void row(C &c,Pixel *place,int y,const Part &part) {
        const auto &guides=part.guides;
        const int w=part.w;
        const bool guided=guides[0].at || guides[1].at;
        const auto inside=leading(w);
        // The reader builds each row here, where writing past its end is safe.
        Pixel line[2+32+8];
        const Pixel *up=place-wide;
        Pixel *row=place;
        if constexpr (!C::writing) {row=line+2;row[-2]=place[-2];row[-1]=place[-1];}
        // A guide leads for as long as it agrees with what surrounds a pixel
        // above. Next comes plain background. For the writer, `met` says where
        // each of the three then turns out to be right.
        std::uint32_t leads[3]{},met[3]{};
        const Pixel *follow[2]{};
        for (int g=0;g<2;++g) if (guides[g].at) {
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
            const Pixel color=single(c,C::writing?row[x]:0,row+x,up+x,wrong,guided?follow:nullptr,x);
            if constexpr (!C::writing) row[x]=color;
            ++x;
        }
        if constexpr (!C::writing) std::memcpy(place,row,std::size_t(w)*4);
    }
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
    template<class C> WEAVE_HOT Pixel single(C &c,Pixel want,const Pixel *at,const Pixel *up,Pixel wrong,const Pixel *const *follow,int x) {
        const Pixel W=at[-1],N=up[0],NE=up[1];
        const std::uint32_t close=W*0x9e3779b1u+N*0x85ebca77u+NE*0xc2b2ae3du+(wrong?0x27d4eb2fu:0);
        const std::uint32_t far=(close^close>>15)*0x2c1b3c6du+up[-1]*0x297a2d39u+at[-2]*0x1b56c4e9u+up[-wide]*0x7fb5d329u;
        Slot &deep=deepSlots[far>>(32-deepBits)],&near=nearSlots[close>>(32-nearBits)];
        const std::uint32_t deepKey=far*0x9e3779b1u>>18,nearKey=close*0x9e3779b1u>>18;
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
        // What stands above says which letter this is.
        const Pixel *over=up-wide;
        const std::uint32_t mix=up[-1]*0x9e3779b1u+up[0]*0x85ebca77u+up[1]*0xc2b2ae3du+up[2]*0x27d4eb2fu+up[3]*0x165667b1u,
                            all=(mix^mix>>15)*0x2c1b3c6du+over[0]*0x297a2d39u+over[1]*0x1b56c4e9u+over[-1]*0x7fb5d329u+over[2]*0x9e3779b1u;
        Slot &tall=tallSlots[all>>(32-tallBits)];
        const std::uint32_t key=all*0x9e3779b1u>>18;
        const bool high=tall.holds(key);
        const Pixel result=ask(c,want,at,up,wrong,A,B,deep,near,met,follow,x,high?&tall:nullptr);
        tall.learn(result,key,high);
        return result;
    }
    template<class C> Pixel ask(C &c,Pixel want,const Pixel *at,const Pixel *up,Pixel wrong,Pixel A,Pixel B,
                                const Slot &deep,const Slot &near,bool met,const Pixel *const *follow,int x,const Slot *tall) {
        const Pixel W=at[-1],N=up[0],NW=up[-1],NE=up[1];
        Pixel guess=0;
        if (follow) for (int g=0;g<2 && !guess;++g) if (follow[g] && follow[g][x]!=wrong) guess=follow[g][x];
        const int shape=int(W==N)|int(N==NW)<<1|int(N==NE)<<2|int(W==NW)<<3,broken=wrong!=0;
        Pixel tried[13]{wrong,A};
        int count=2;
        const auto attempt=[&](int i,int context,Pixel q){
            if (!q) return false;
            for (int k=0;k<count;++k) if (tried[k]==q) return false;
            tried[count++]=q;
            return c.bit(hits[i][broken][context],want==q)!=0;
        };
        Pixel q;
        const int belief=int(near.trust()),beside=int(B==N)<<1|int(B==W);
        if (attempt(0,belief<<2|beside,q=B)) return q;
        if (tall && attempt(9,int(tall->trust())<<2|beside,q=tall->color())) return q;
        if (attempt(1,int(deep.trust()),q=A?deep.second():0)) return q;
        if (tall && attempt(10,int(tall->trust()),q=tall->second())) return q;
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
        return spell(c,want,at,up,wrong);
    }
    // ------------------------------------------------------- colors nobody expected
    static constexpr int channel(Pixel p,int shift) {return int(p>>shift&255);}
    static constexpr int fold(int v) {return v<0?-2*v-1:2*v;}
    static constexpr int folded(int v) {return v&1?-(v+1)/2:v/2;}
    static constexpr std::uint32_t hash(std::uint32_t a,std::uint32_t b) {
        const std::uint32_t x=a*0x9e3779b1u^(b+0x7f4a7c15u)*0x85ebca77u;
        return (x^x>>15)*0x2c1b3c6du;
    }
    // The chance of a one, in 1/4096, and below it how often it was seen. It
    // learns fast at first and settles later.
    struct Chance {
        std::uint16_t v;
        int one() const {return v>>4;}
        void learn(int value) {
            static constexpr std::array<std::uint16_t,16> rate=[]{
                std::array<std::uint16_t,16> r{};
                for (int i=0;i<16;++i) r[std::size_t(i)]=std::uint16_t(655360/(10*std::min(i,12)+16));
                return r;
            }();
            const int n=v&15,p=v>>4,goal=value?4095:0;
            const int next=p+(((goal-p)*rate[std::size_t(n)]+(value?65535:0))>>16);
            v=std::uint16_t(std::clamp(next,1,4094)<<4|std::min(n+1,12));
        }
    };
    // Between a chance and the same on a scale where opinions can be added up.
    static int squash(int d) {
        // The logistic curve, 4096/(1+e^-x), at every half.
        static constexpr std::array<std::int16_t,33> t=[]{
            std::array<std::int16_t,33> r{};
            double power=2980.9579870417283;            // e to the eighth.
            // The middle is a whole number, which must not depend on the last digit.
            for (auto &v:r) {v=std::int16_t(4096/(1+power)+1e-6);power*=.60653065971263342;}
            return r;
        }();
        if (d>2047) return 4095;
        if (d<-2047) return 1;
        const int w=d&127;d=(d>>7)+16;
        return (t[std::size_t(d)]*(128-w)+t[std::size_t(std::min(d+1,32))]*w+64)>>7;
    }
    static const std::array<std::int16_t,4096> &stretched() {
        static const auto t=[]{
            std::array<std::int16_t,4096> r{};
            int next=0;
            for (int d=-2047;d<=2047;++d) for (const int p=squash(d);next<=p && next<4096;++next) r[std::size_t(next)]=std::int16_t(d);
            for (;next<4096;++next) r[std::size_t(next)]=2047;
            return r;
        }();
        return t;
    }
    template<class C,int K> int weigh(C &c,const std::uint32_t (&places)[K],std::int32_t (&weights)[K],int value) {
        const auto &stretch=stretched();
        Chance *who[K];
        int says[K];
        std::int64_t sum=0;
        for (int i=0;i<K;++i) {
            who[i]=&odds[places[i]>>(32-oddsBits)];
            says[i]=stretch[std::size_t(who[i]->one())];
            sum+=std::int64_t(weights[i])*says[i];
        }
        const int chance=std::clamp(squash(int(std::clamp<std::int64_t>(sum>>16,-2048,2048))),1,4095);
        value=c.guess(chance,value);
        const int error=((value<<12)-chance)*80;
        for (int i=0;i<K;++i) {weights[i]=std::clamp(((says[i]*error+0x8000)>>16)+weights[i],-(1<<20),1<<20);who[i]->learn(value);}
        return value;
    }
    static int distance(Pixel a,Pixel b) {
        int d=0;
        for (int s:{0,8,16}) d+=std::abs(channel(a,s)-channel(b,s));
        return d;
    }
    static int rough(int d) {
        const int m=std::abs(d),k=m<1?0:m<4?1:m<12?2:m<32?3:m<80?4:5;
        return d<0?16-k:k;
    }
    template<class C> Pixel spell(C &c,Pixel want,const Pixel *at,const Pixel *up,Pixel wrong) {
        const Pixel W=at[-1],N=up[0],NE=up[1];
        const bool flat=W==N && N==NE;
        std::size_t index=want*0x9e3779b1u>>(32-colorBits);
        const int known=c.bit(recent[flat][wasRecent],colors[index]==want);
        wasRecent=known;
        if (known) {
            // One of the colors seen before, by what usually follows here.
            const std::uint32_t here=hash(hash(W,N),NE),beside=hash(W,flat);
            int node=1;
            for (int i=colorBits;i--;) {
                const auto n=std::uint32_t(node);
                node=node<<1|weigh(c,{hash(here,n),hash(beside,n+77),hash(7,n+999)},words[colorBits-1-i],int(index>>i&1));
            }
            return colors[std::size_t(node-(1<<colorBits))];
        }
        const Pixel result=quick?shortly(c,want,W,N,up[-1]):slowly(c,want,at,up,wrong);
        colors[result*0x9e3779b1u>>(32-colorBits)]=result;
        return result;
    }
    template<class C> Pixel shortly(C &c,Pixel want,Pixel W,Pixel N,Pixel NW) {
        // Green first. Red and blue usually miss by the same amount.
        Pixel result=0xff000000u;
        int shared=0,level=0;
        for (int i=0;i<3;++i) {
            const int s=i==0?8:i==1?16:0,w=channel(W,s),n=channel(N,s),nw=channel(NW,s);
            if (!i) {
                const int busy=std::abs(w-nw)+std::abs(n-nw);
                level=busy<3?0:busy<12?1:busy<48?2:3;
            }
            const int guess=std::clamp(w+n-nw,std::min(w,n),std::max(w,n))+(i?shared:0);
            const int miss=folded(steps[i][level].code(c,fold(std::int8_t(channel(want,s)-guess))));
            if (!i) shared=miss;
            result|=Pixel(std::uint8_t(guess+miss))<<s;
        }
        return result;
    }
    // Red, green and blue from left to right, as they lie on a display. In gray
    // smoothing all three hold the same share of ink. In colored smoothing each
    // continues the line of the two before it.
    template<class C> Pixel slowly(C &c,Pixel want,const Pixel *at,const Pixel *up,Pixel wrong) {
        const Pixel W=at[-1],N=up[0],NW=up[-1],NE=up[1];
        // The paper is what surrounds a letter, the ink what stands out most.
        const Pixel paper=wrong?wrong:NW==N || NW==W?NW:NE;
        Pixel ink=0;
        int most=0;
        for (const Pixel p:{W,N,NW,NE,at[-2],up[-wide]}) if (const int d=distance(p,paper);d>most) {most=d;ink=p;}
        auto &usual=inks[paper*0x9e3779b1u>>28];
        if (most<24) ink=usual;
        const auto share=[&](int v,int from,int to){
            const int a=channel(paper,from),b=channel(paper,to),da=channel(ink,from)-a,db=channel(ink,to)-b;
            if (std::abs(da)<8 || colored) return std::clamp(v,0,255);
            return std::clamp(b+((v-a)*db+(da>0?da/2:-(da/2)))/da,0,255);
        };
        int one=channel(W,0),two=channel(W,8),from=0,before=8,got[3]{};
        Pixel result=0xff000000u;
        for (int i=0;i<3;++i) {
            const int s=16-8*i,n=channel(N,s),w=channel(W,s),nw=channel(NW,s),ne=channel(NE,s);
            const int a=share(one,from,s),b=share(two,before,s);
            const int guess=colored?std::clamp(a+(a-b)/2,0,255):i?a:std::clamp(w+n-nw,std::min(w,n),std::max(w,n));
            const std::uint32_t kind=std::uint32_t(i)<<28|std::uint32_t(colored)<<27;
            const auto r=[](int d){return std::uint32_t(rough(d));};
            const std::uint32_t views[6]{
                kind|r(a-b)<<8|r(n-guess),
                kind|1u<<24|std::uint32_t(guess)<<8|std::uint32_t(n),
                kind|2u<<24|r(n-nw)<<16|r(ne-n)<<8|r(w-nw),
                kind|3u<<24|std::uint32_t(guess>>3)<<8|r(a-b),
                kind|4u<<24|std::uint32_t(w>>2)<<16|std::uint32_t(n>>2)<<8|std::uint32_t(guess>>3),
                kind|5u<<24};
            const int miss=C::writing?fold(std::int8_t(channel(want,s)-guess)):0;
            int node=1;
            for (int k=8;k--;) {
                std::uint32_t places[6];
                for (int j=0;j<6;++j) places[j]=hash(views[j]+std::uint32_t(j)*0x1000193u,std::uint32_t(node));
                node=node<<1|weigh(c,places,shades[(i*2+int(colored))*8+7-k],miss>>k&1);
            }
            const int v=std::uint8_t(guess+folded(node-256));
            result|=Pixel(v)<<s;
            got[i]=v;two=one;before=from;one=v;from=s;
        }
        const int second=share(got[0],16,8),third=share(got[1],8,0);
        colored=std::abs(second-got[1])>2 || std::abs(third-got[2])>2;
        if (distance(result,paper)>=most) usual=result;
        return result;
    }
    static constexpr int colorBits=12;
    const int deepBits,nearBits,tallBits,oddsBits;
    std::vector<Slot> deepSlots,nearSlots,tallSlots;
    std::vector<Chance> odds;
    Pixel colors[1<<colorBits]{},inks[16]{};
    std::int32_t words[colorBits][3],shades[3*2*8][6];
    Bit full[3][6][2],first[2][4][8],hits[11][2][16],recent[2][2],lengths[3][6][32],empties[2][2];
    Tree<8> steps[3][4];
    int steady[3]{},wasRecent=0,wasEmpty=0,steep=0;
    bool colored=false;
};
}
