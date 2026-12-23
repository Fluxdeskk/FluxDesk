#include "weave.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <limits>
#if defined(_M_X64) || (defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__)))
#include <tmmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define WEAVE_SSSE3 __declspec(noinline)
#else
#define WEAVE_SSSE3 __attribute__((target("ssse3")))
#endif
#endif

namespace weave {
namespace {
enum Op : Byte { Solid, Recall, Raw, Predict };
constexpr int area = edge*edge;
void require(bool ok) { if (!ok) throw std::runtime_error("Invalid Weave patch stream."); }
void color(Bytes &out,Pixel p) {
    out.push_back(Byte(p)); out.push_back(Byte(p>>8)); out.push_back(Byte(p>>16));
}
struct Reader {
    std::span<const Byte> b;
    Byte next() { require(!b.empty()); Byte v=b.front(); b=b.subspan(1); return v; }
    Pixel pixel() {
        require(b.size()>=3);
        Pixel v=0xff000000u|b[0]|(Pixel(b[1])<<8)|(Pixel(b[2])<<16);
        b=b.subspan(3); return v;
    }
};
int columns(int w) { return (w+edge-1)/edge; }
Box bounds(int id,int w,int h) {
    const int x=id%columns(w)*edge, y=id/columns(w)*edge;
    return {x,y,std::min(edge,w-x),std::min(edge,h-y)};
}
int count(int w,int h) {
    require(w>0 && h>0 && w<=8192 && h<=8192);
    const int n=columns(w)*columns(h); require(n<=65536); return n;
}
// Hash selects a candidate only. Byte-for-byte comparison is mandatory.
unsigned slot(const Tile &t,int n) {
    unsigned h = unsigned(n);
    for (int i=0;i<16;++i) h=(h^t[(n-1)*i/15])*16777619u;
    return (h^(h>>8)^(h>>16)^(h>>24))&255;
}
Pixel extrapolate(Pixel a,Pixel b) {
    // Independent differences per color component, modulo 256.
    unsigned rb = (2*(a&0xff00ffu)+0x1000100u-(b&0xff00ffu))&0xff00ffu;
    unsigned g = (2*(a&0xff00u)+0x10000u-(b&0xff00u))&0xff00u;
    return 0xff000000u|rb|g;
}
void predict(Bytes &out,const Tile &t,int n,int w) {
    // Top two bits select literal, left, above or linear color prediction.
    // The lower six encode 1..64 pixels. Commands may cross scan lines.
    int literals=0; size_t tag=0;
    for (int i=0;i<n;) {
        int end=std::min(n,i+64),j=i,mode=0;
        if (i>=w && t[i]==t[i-w]) {
            mode=2; while (j<end && t[j]==t[j-w]) ++j;
        } else if (i && t[i]==t[i-1]) {
            mode=1; while (j<end && t[j]==t[i-1]) ++j;
        } else if (i>=2 && t[i]==extrapolate(t[i-1],t[i-2])) {
            mode=3; while (j<end && t[j]==extrapolate(t[j-1],t[j-2])) ++j;
        }
        if (mode) {
            out.push_back(Byte((mode<<6)|(j-i-1))); i=j; literals=0;
        } else {
            if (!literals || literals==64) { tag=out.size(); out.push_back(0); literals=0; }
            out[tag]=Byte(literals++); color(out,t[i++]);
        }
    }
}
// Avoid running a branch-heavy predictor on noisy video tiles. Inspect a
// fixed sample across the tile. Both encodings are pixel-exact.
bool predictable(const Tile &t,int n,int w) {
    if (n<128) return true;
    int hits=0;
    for (int j=1;j<=24;++j) {
        int i=w+(n-w-1)*j/24;
        hits += (t[i]==t[i-w] || t[i]==t[i-1] || t[i]==extrapolate(t[i-1],t[i-2]));
        if (hits>=3) return true;
    }
    return false;
}
#ifdef WEAVE_SSSE3
bool hasShuffle() {
#if defined(_MSC_VER)
    int info[4];
    __cpuid(info,1);
    return info[2] & (1<<9);
#else
    return __builtin_cpu_supports("ssse3");
#endif
}
const bool shuffle=hasShuffle();
// Shuffle four pixels per load. Overlapping stores/loads need four bytes
// of headroom, so leave the final group to the bounded scalar loop.
WEAVE_SSSE3 void packGroups(Byte *p,const Pixel *src,int groups) {
    const auto mask=_mm_setr_epi8(0,1,2,4,5,6,8,9,10,12,13,14,-1,-1,-1,-1);
    for (int i=0;i<groups;++i,p+=12,src+=4) {
        auto v=_mm_loadu_si128(reinterpret_cast<const __m128i *>(src));
        _mm_storeu_si128(reinterpret_cast<__m128i *>(p),_mm_shuffle_epi8(v,mask));
    }
}
WEAVE_SSSE3 void unpackGroups(Pixel *dst,const Byte *p,int groups) {
    const auto mask=_mm_setr_epi8(0,1,2,-1,3,4,5,-1,6,7,8,-1,9,10,11,-1);
    for (int i=0;i<groups;++i,p+=12,dst+=4) {
        auto v=_mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        _mm_storeu_si128(reinterpret_cast<__m128i *>(dst),
                         _mm_or_si128(_mm_shuffle_epi8(v,mask),_mm_set1_epi32(-16777216)));
    }
}
#endif
void rawColors(Bytes &out,const Tile &t,int n) {
    auto start=out.size();
    out.resize(start+n*3);
    auto *p=out.data()+start;
    int i=0;
#ifdef WEAVE_SSSE3
    if (shuffle && n>=16) {
        int groups=(n-4)/4;
        packGroups(p,t.data(),groups);
        i=groups*4; p+=groups*12;
    }
#endif
    for (;i<n;++i,p+=3) {
        p[0]=Byte(t[i]); p[1]=Byte(t[i]>>8); p[2]=Byte(t[i]>>16);
    }
}
void readColors(Reader &in,Pixel *dst,int n) {
    require(in.b.size()>=size_t(n*3));
    auto *p=in.b.data();
    in.b=in.b.subspan(n*3);
#ifdef WEAVE_SSSE3
    if (shuffle && n>=16) {
        int groups=(n-4)/4;
        unpackGroups(dst,p,groups);
        dst+=groups*4; n-=groups*4; p+=groups*12;
    }
#endif
    for (int i=0;i<n;++i,p+=3) dst[i]=0xff000000u|p[0]|(Pixel(p[1])<<8)|(Pixel(p[2])<<16);
}
void undo(Reader &in,Tile &t,int n,int w) {
    for (int i=0;i<n;) {
        int tag=in.next(),mode=tag>>6, len=(tag&63)+1;
        require(i+len<=n && (mode==0 || (mode==1 && i>0) || (mode==2 && i>=w) || (mode==3 && i>=2)));
        auto *dst=t.data()+i;
        if (!mode) readColors(in,dst,len);
        else if (mode==1) std::fill_n(dst,len,dst[-1]);
        else if (mode==2) {
            // A run can repeat several rows. Copy one non-overlapping row at a time.
            for (int j=0;j<len;j+=w) std::memcpy(dst+j,dst+j-w,std::min(w,len-j)*4);
        } else for (int j=0;j<len;++j) dst[j]=extrapolate(dst[j-1],dst[j-2]);
        i+=len;
    }
}
}
struct Dictionary {
    std::array<Tile,slotsCount> data;
    std::array<int,slotsCount> lengths{};
    std::array<std::int64_t,slotsCount> generation{};
    std::int64_t serial=0;
    void remember(int s,const Tile &t,int n) {
        std::memcpy(data[s].data(),t.data(),n*4);
        lengths[s]=n;
        if (serial==std::numeric_limits<std::int64_t>::max()) throw std::runtime_error("Restart long-running session.");
        generation[s]=++serial;
    }
};
Encoder::Encoder() : dict(new Dictionary) {}
Encoder::~Encoder()=default;
Decoder::Decoder() : dict(new Dictionary) {}
Decoder::~Decoder()=default;
Bytes Encoder::encode(View f,std::span<const Box> damage,bool nativeDamage) {
    const int w=f.width,h=f.height,cols=columns(w),total=count(w,h);
    const bool first=!width;
    require(f.bits && f.stride>=w*4 && (first || (w==width && h==height)));
    width=w; height=h; last={};
    if (first) location.assign(total,0);
    const bool scan=first || damage.empty() || !nativeDamage;
    touched.assign(total,Byte(scan));
    int beginId=scan ? 0 : total, endId=scan ? total : 0;
    if (!scan) for (auto r:damage) {
        if (r.width<=0 || r.height<=0) continue;
        require(r.x>=0 && r.y>=0 && r.width<=w-r.x && r.height<=h-r.y);
        beginId=std::min(beginId,(r.y/edge)*cols+r.x/edge);
        endId=std::max(endId,((r.y+r.height-1)/edge)*cols+(r.x+r.width-1)/edge+1);
        for (int row=r.y/edge;row<=(r.y+r.height-1)/edge;++row)
            std::fill(touched.begin()+row*cols+r.x/edge,touched.begin()+row*cols+(r.x+r.width-1)/edge+1,1);
    }
    // Adapters without damage metadata get a shadow. Native capture needs just
    // the 1 MiB dictionary, tile ownership table and temporary output.
    const bool shadow=!nativeDamage;
    const bool compare=shadow && !previous.empty() && !first;
    if (shadow && previous.empty()) previous.resize(size_t(w)*h);
    if (!shadow) previous.clear();
    if (compare) {
        // On machines without damage hints, walk RAM linearly. A whole equal
        // row is one optimized memcmp instead of a cache miss for each tile.
        std::fill(touched.begin(),touched.end(),0);
        for (int y=0;y<h;++y) {
            const Byte *src=f.bits+y*f.stride;
            auto *old=previous.data()+y*w;
            if (!std::memcmp(src,old,w*4)) continue;
            auto *flags=touched.data()+(y/edge)*cols;
            for (int x=0;x<w;x+=edge)
                if (!flags[x/edge] && std::memcmp(src+4*x,old+x,std::min(edge,w-x)*4)) flags[x/edge]=1;
        }
    }
    Bytes out;
    // A dense frame can exceed 40 MiB. Avoid repeatedly growing and copying
    // it, without retaining a full-size scratch buffer for idle desktops.
    if (beginId>=endId) return {};
    const auto bound=size_t(endId-beginId)*(area*3+4);
    out.reserve(first ? size_t(w)*h/4 : std::min(bound,std::max(size_t(4096),lastBytes)));
    Tile t;
    for (int id=beginId;id<endId;++id) {
        if (!touched[id]) continue;
        ++last.inspected;
        Box r=bounds(id,w,h);
        const int n=r.width*r.height;
        for (int y=0;y<r.height;++y) {
            auto *row=t.data()+y*r.width;
            const auto *src=f.bits+(r.y+y)*f.stride+r.x*4;
            std::memcpy(row,src,r.width*4);
            if (shadow) std::memcpy(previous.data()+(r.y+y)*w+r.x,src,r.width*4);
            for (int x=0;x<r.width;++x) row[x]|=0xff000000u;
        }
        const bool flat=std::all_of(t.begin()+1,t.begin()+n,[&](Pixel p){return p==t[0];});
        unsigned s=slot(t,n);
        bool hit=!flat && dict->lengths[s]==n && std::memcmp(dict->data[s].data(),t.data(),n*4)==0;
        const auto tag=flat ? -1-int(t[0]&0xffffffu) : dict->generation[s];
        if ((flat || hit) && location[id]==tag) { ++last.unchanged; continue; }
        out.push_back(Byte(id)); out.push_back(Byte(id>>8));
        if (flat) {
            out.push_back(Solid); color(out,t[0]); location[id]=tag; ++last.solid;
        } else if (hit) {
            out.push_back(Recall); out.push_back(Byte(s)); location[id]=tag; ++last.reused;
        } else {
            size_t start=out.size();
            out.push_back(Predict); out.push_back(Byte(s));
            bool tryPredict=predictable(t,n,r.width);
            if (tryPredict) predict(out,t,n,r.width);
            if (!tryPredict || out.size()-start>=size_t(n*3+2)) {
                out.resize(start+2); out[start]=Raw;
                rawColors(out,t,n);
                ++last.raw;
            } else ++last.predicted;
            dict->remember(s,t,n); location[id]=dict->generation[s];
        }
    }
    lastBytes=out.size();
    return out;
}
void Decoder::decode(std::span<const Byte> bytes,int w,int h,void *context,Sink sink) {
    int total=count(w,h),prev=-1,seen=0;
    Reader in{bytes}; Tile t;
    while (!in.b.empty()) {
        int id=in.next(); id+=int(in.next())<<8;
        require(id>prev && id<total); prev=id; ++seen;
        Box r=bounds(id,w,h);
        int n=r.width*r.height;
        int op=in.next();
        if (op==Solid) {
            std::fill_n(t.begin(),n,in.pixel());
        } else {
            int s=in.next();
            if (op==Recall) {
                require(dict->lengths[s]==n);
                sink(context,r,dict->data[s].data()); continue;
            }
            auto &entry=dict->data[s];
            if (op==Raw) readColors(in,entry.data(),n);
            else if (op==Predict) undo(in,entry,n,r.width);
            else require(false);
            dict->lengths[s]=n;
            sink(context,r,entry.data()); continue;
        }
        sink(context,r,t.data());
    }
    require(seen && (!initial || seen==total)); initial=false;
}
void blit(void *context,Box b,const Pixel *p) {
    auto &dst=*static_cast<Target *>(context);
    require(b.x>=0 && b.y>=0 && b.x+b.width<=dst.width && b.y+b.height<=dst.height && dst.stride>=dst.width*4);
    for (int i=0;i<b.height;++i)
        std::memcpy(dst.bits+(b.y+i)*dst.stride+b.x*4,p+i*b.width,b.width*4);
}
}
