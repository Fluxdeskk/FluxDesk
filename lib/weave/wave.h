#pragma once
// Photographs, gradients and video, at any quality up to exact.
//
// A tile is coded as its difference from pixels both computers already hold,
// split into five scales with the reversible 5/3 wavelet. A coarse step shows
// the picture early. Coding the remaining difference again with a finer step
// sharpens it, and step zero leaves every pixel exact. Because the difference
// is always taken from what the viewer really has, the same path also carries
// refinement and moving video.
#include "fast.h"
#include "range.h"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>

namespace weave {
// Differences in luma, orange and green, 32 by 32 each, padded at the edges.
struct Waves {
    static constexpr int n=edge;
    std::int16_t plane[3][n*n];
};
namespace wavelet {
constexpr int n=edge,levels=5;
// The two halves of the transform, for a whole line of columns at a time.
// Sums wrap at 16 bits the same way everywhere, so it always reverses.
//
// `fine` takes the mean of two neighbors away from what lies between them, or
// with `back` adds it again. `broad` does the same for a share of the detail.
template<bool back> inline void fine(std::int16_t *to,const std::int16_t *v,const std::int16_t *a,const std::int16_t *c,int count) {
    int i=0;
    for (;i+8<=count;i+=8) {
        const auto mean=down<1>(load(a+i)+load(c+i));
        store(to+i,back?load(v+i)+mean:load(v+i)-mean);
    }
    for (;i<count;++i) {
        const int mean=std::int16_t(a[i]+c[i])>>1;
        to[i]=std::int16_t(back?v[i]+mean:v[i]-mean);
    }
}
template<bool back> inline void broad(std::int16_t *to,const std::int16_t *v,const std::int16_t *a,const std::int16_t *c,int count) {
    int i=0;
    for (;i+8<=count;i+=8) {
        const auto share=down<2>(load(a+i)+load(c+i)+eight(2));
        store(to+i,back?load(v+i)-share:load(v+i)+share);
    }
    for (;i<count;++i) {
        const int share=std::int16_t(a[i]+c[i]+2)>>2;
        to[i]=std::int16_t(back?v[i]-share:v[i]+share);
    }
}
// Split `size` rows into a broad half on top and a fine half below.
inline void split(std::int16_t *v,int size) {
    std::int16_t half[n/2][n];
    const int m=size/2;
    for (int i=0;i<m;++i) fine<false>(half[i],v+(2*i+1)*n,v+2*i*n,v+(i+1<m?2*i+2:2*i)*n,size);
    // Writing in order never overtakes a read.
    for (int i=0;i<m;++i) broad<false>(v+i*n,v+2*i*n,half[i?i-1:0],half[i],size);
    for (int i=0;i<m;++i) std::memcpy(v+(m+i)*n,half[i],std::size_t(size)*2);
}
inline void join(std::int16_t *v,int size) {
    std::int16_t even[n/2][n],half[n/2][n];
    const int m=size/2;
    for (int i=0;i<m;++i) std::memcpy(half[i],v+(m+i)*n,std::size_t(size)*2);
    for (int i=0;i<m;++i) broad<true>(even[i],v+i*n,half[i?i-1:0],half[i],size);
    for (int i=0;i<m;++i) {
        std::memcpy(v+2*i*n,even[i],std::size_t(size)*2);
        fine<true>(v+(2*i+1)*n,half[i],even[i],even[i+1<m?i+1:i],size);
    }
}
// Turn the corner of `size` rows and columns on its side.
inline void turn(std::int16_t *v,int size) {
    if (size<8) {
        for (int y=0;y<size;++y) for (int x=y+1;x<size;++x) std::swap(v[y*n+x],v[x*n+y]);
        return;
    }
    for (int y=0;y<size;y+=8) for (int x=y;x<size;x+=8) {
        Eight a[8],b[8];
        for (int i=0;i<8;++i) {a[i]=load(v+(y+i)*n+x);b[i]=load(v+(x+i)*n+y);}
        weave::turn(a);
        if (x!=y) weave::turn(b);
        for (int i=0;i<8;++i) {
            store(v+(x+i)*n+y,a[i]);
            if (x!=y) store(v+(y+i)*n+x,b[i]);
        }
    }
}
// Each scale leaves the next one on its side. The two directions are coded
// alike, so turning back would be wasted work.
inline void forward(std::int16_t *v) {
    for (int size=n;size>1;size/=2) {split(v,size);turn(v,size);split(v,size);}
}
inline void inverse(std::int16_t *v) {
    for (int size=2;size<=n;size*=2) {join(v,size);turn(v,size);join(v,size);}
}
// Bits to drop from a band. An error in a coarse band spreads over more of
// the picture, so coarse bands keep more. Eyes resolve less color than light.
inline int drop(int step,int level,bool diagonal,bool color) {
    if (!step) return 0;
    constexpr int keep[levels+1]{0,0,1,2,3,5};
    return std::max(0,step-keep[level]+int(diagonal)+int(color));
}
}
class Wave {
public:
    // Differences between what a tile should show and `base`.
    static void measure(Waves &out,const Pixel *want,int wantStride,const Pixel *base,int baseStride,int w,int h) {
        constexpr int n=Waves::n;
        for (int y=0;y<h;++y) {
            const Pixel *a=want+std::ptrdiff_t(y)*wantStride,*b=base+std::ptrdiff_t(y)*baseStride;
            auto *l=out.plane[0]+y*n,*o=out.plane[1]+y*n,*g=out.plane[2]+y*n;
            int x=0;
            for (;x+8<=w;x+=8) {
                const auto r=channel(a+x,16)-channel(b+x,16),blue=channel(a+x,0)-channel(b+x,0),co=r-blue,t=blue+down<1>(co);
                const auto cg=channel(a+x,8)-channel(b+x,8)-t;
                store(l+x,t+down<1>(cg));store(o+x,co);store(g+x,cg);
            }
            for (;x<w;++x) {
                const int dr=int(a[x]>>16&255)-int(b[x]>>16&255),dg=int(a[x]>>8&255)-int(b[x]>>8&255),db=int(a[x]&255)-int(b[x]&255);
                const int co=dr-db,t=db+(co>>1),cg=dg-t;
                l[x]=std::int16_t(t+(cg>>1));o[x]=std::int16_t(co);g[x]=std::int16_t(cg);
            }
            for (;x<n;++x) {l[x]=l[w-1];o[x]=o[w-1];g[x]=g[w-1];}
        }
        for (int y=h;y<n;++y) for (auto &p:out.plane) std::memcpy(p+y*n,p+(h-1)*n,n*2);
        for (auto &p:out.plane) wavelet::forward(p);
    }
    static constexpr int coarsest=8;
    // Roughly how many bits each step would take, added to `bits`.
    static void cost(const Waves &in,std::int64_t (&bits)[coarsest+1]) {
        int count[9][17]{};
        walk([&](int plane,int x,int y,int size,int level,int band){
            // Bands that always drop the same number of bits share a row.
            auto *row=count[8-wavelet::drop(8,level,band==3,plane>0)+2];
            for (int j=y;j<y+size;++j) for (int i=x;i<x+size;++i)
                ++row[std::bit_width(unsigned(std::abs(in.plane[plane][j*Waves::n+i])))];
        });
        for (int step=0;step<=coarsest;++step) {
            bits[step]+=24;
            for (int kept=0;kept<9;++kept) for (int width=1;width<17;++width) {
                const int left=width-(step?std::max(0,step-(kept-2)):0);
                if (left>0) bits[step]+=std::int64_t(count[kept][width])*(2*left+3);
            }
        }
    }
    // Code the differences. `out` receives what the viewer will decode.
    template<class C> void code(C &c,const Waves &in,Waves &out,int step) {
        std::memset(&out,0,sizeof(out));
        std::uint16_t peaks[3][blocks*blocks];
        if constexpr (C::writing) for (int plane=0;plane<3;++plane) survey(in.plane[plane],peaks[plane]);
        walk([&](int plane,int x,int y,int size,int level,int band){
            const int s=wavelet::drop(step,level,band==3,plane>0);
            band_(c,in.plane[plane],out.plane[plane],peaks[plane],x,y,size,s,level,band,plane>0);
        });
    }
    // Add decoded differences to `base`.
    static void apply(Waves &data,Pixel *to,int stride,const Pixel *base,int baseStride,int w,int h) {
        constexpr int n=Waves::n;
        for (auto &p:data.plane) wavelet::inverse(p);
        for (int y=0;y<h;++y) {
            Pixel *out=to+std::ptrdiff_t(y)*stride;
            const Pixel *b=base+std::ptrdiff_t(y)*baseStride;
            const auto *l=data.plane[0]+y*n,*o=data.plane[1]+y*n,*g=data.plane[2]+y*n;
            int x=0;
            for (;x+8<=w;x+=8) {
                // Out of range colors stop at the nearest one that exists.
                const auto co=load(o+x),cg=load(g+x),t=load(l+x)-down<1>(cg),blue=t-down<1>(co);
                mix(out+x,join(channel(b+x,16),blue+co),join(channel(b+x,8),cg+t),join(channel(b+x,0),blue));
            }
            for (;x<w;++x) {
                const int t=std::int16_t(l[x]-(g[x]>>1)),dg=std::int16_t(g[x]+t),db=std::int16_t(t-(o[x]>>1)),dr=std::int16_t(db+o[x]);
                auto sum=[](unsigned v,int d){return Pixel(std::clamp(int(v)+d,0,255));};
                out[x]=0xff000000u|sum(b[x]>>16&255,dr)<<16|sum(b[x]>>8&255,dg)<<8|sum(b[x]&255,db);
            }
        }
    }
private:
    template<class F> static void walk(F &&visit) {
        for (int plane=0;plane<3;++plane) {
            visit(plane,0,0,1,wavelet::levels,0);
            for (int level=wavelet::levels;level>0;--level) {
                const int size=Waves::n>>level;
                visit(plane,size,0,size,level,1);
                visit(plane,0,size,size,level,2);
                visit(plane,size,size,size,level,3);
            }
        }
    }
    static constexpr int block=4,blocks=Waves::n/block;
    // The largest value in each small square.
    static void survey(const std::int16_t *v,std::uint16_t *peaks) {
        constexpr int n=Waves::n;
        for (int by=0;by<blocks;++by) {
            for (int x=0;x<n;x+=8) {
                auto peak=eight(0);
                for (int y=0;y<block;++y) peak=most(peak,size(load(v+(by*block+y)*n+x)));
                std::int16_t each[8];
                store(each,peak);
                for (int k=0;k<2;++k) peaks[by*blocks+x/block+k]=std::uint16_t(*std::max_element(each+k*4,each+k*4+4));
            }
        }
    }
    template<class C>
    void band_(C &c,const std::int16_t *in,std::int16_t *out,const std::uint16_t *peaks,int left,int top,int size,int s,int level,int band,bool color) {
        constexpr int n=Waves::n;
        const int kind=band==3?2:band?1:0;
        auto &busyOdds=filled[color][level][kind];
        auto &odds=sizes[color][level][kind];
        std::uint8_t busy[6]{},above[Waves::n/2+4]{};
        for (int by=0;by<size;by+=block) {
            const int rows=std::min(block,size-by),wide=std::min(block,size);
            int before=0,used=0;
            // First say which small squares hold anything at all.
            for (int bx=0,i=0;bx<size;bx+=block,++i) {
                int any=0;
                if constexpr (C::writing) {
                    if (size>=block) any=peaks[(top+by)/block*blocks+(left+bx)/block]>>s;
                    else for (int y=0;y<size;++y) for (int x=0;x<size;++x) any|=std::abs(int(in[(top+y)*n+left+x]))>>s;
                    any=any!=0;
                }
                any=c.bit(busyOdds[before+busy[i]],any);
                before=any;busy[i]=std::uint8_t(any);used|=any<<i;
            }
            if (!used) {std::memset(above,0,sizeof(above));continue;}
            for (int y=by;y<by+rows;++y) {
                const std::int16_t *from=in+(top+y)*n+left;
                std::int16_t *to=out+(top+y)*n+left;
                // Widths in bits of the values to the left and above.
                int west=0;
                for (int i=0;i*block<size;++i) {
                    if (!(used>>i&1)) {
                        above[i*block]=std::uint8_t(west);west=0;
                        std::memset(above+i*block+1,0,std::size_t(wide-1));
                        continue;
                    }
                    for (int x=i*block;x<i*block+wide;++x) {
                        // Sizes nearby predict the size here.
                        const int near=2*west+2*above[x+1]+above[x]+above[x+2];
                        auto *model=odds[std::min(near,17)];
                        int width=0,value=0,full=0;
                        if constexpr (C::writing) {value=from[x];full=std::abs(value)>>s;width=std::bit_width(unsigned(full));}
                        int k=0;
                        while (k<13 && c.bit(model[k],k<width)) ++k;
                        if (k) {
                            int q=1,negative=value<0;
                            if (k>1) {
                                q=2|c.bit(second[k],full>>(k-2)&1);
                                // The rest is as good as random, and so is the sign.
                                const int rest=k-2;
                                const auto tail=c.raw((std::uint32_t(full)&((1u<<rest)-1))<<1|std::uint32_t(negative),rest+1);
                                q=q<<rest|int(tail>>1);negative=int(tail&1);
                            } else negative=int(c.raw(std::uint32_t(negative),1));
                            // Small values bunch toward zero within their step.
                            q=(q<<s)+(q==1?(3<<s)>>3:q<4?(7<<s)>>4:(1<<s)>>1);
                            to[x]=std::int16_t(negative?-q:q);
                        }
                        above[x]=std::uint8_t(west);west=k;
                    }
                }
                above[size]=std::uint8_t(west);
            }
        }
    }
    Bit filled[2][6][3][3],sizes[2][6][3][18][14],second[14];
};
}
