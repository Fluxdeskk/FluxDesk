#pragma once
// The few places where the codec speaks to the processor directly. Every one
// has a portable version that gives exactly the same result, since the two
// computers of a session may differ.
#include "lanes.h"
#include "weave.h"
#include <bit>
#include <cstdint>
#include <cstring>
// Functions that run for every pixel, and the rare ones kept out of their way.
#if defined(_MSC_VER)
#define WEAVE_HOT __forceinline
#define WEAVE_COLD __declspec(noinline)
#else
#define WEAVE_HOT inline __attribute__((always_inline))
#define WEAVE_COLD __attribute__((noinline))
#endif

namespace weave {
#ifdef WEAVE_NEON
// One bit for each of 32 comparisons, four at a time.
template<class F> WEAVE_HOT std::uint32_t gather(F &&four) {
    const auto eight=[&](int i){return vuzp1q_u16(vreinterpretq_u16_u32(four(i)),vreinterpretq_u16_u32(four(i+4)));};
    const auto sixteen=[&](int i){
        static constexpr std::uint8_t place[16]{1,2,4,8,16,32,64,128,1,2,4,8,16,32,64,128};
        return vandq_u8(vuzp1q_u8(vreinterpretq_u8_u16(eight(i)),vreinterpretq_u8_u16(eight(i+8))),vld1q_u8(place));
    };
    const auto bits=vpaddq_u8(sixteen(0),sixteen(16)),fewer=vpaddq_u8(bits,bits);
    return vgetq_lane_u32(vreinterpretq_u32_u8(vpaddq_u8(fewer,fewer)),0);
}
#endif
// One bit for each of 32 pixels that agree. Nearly all of a screen is settled by
// comparing whole rows this way. Always reads 32, so callers keep that much
// in reach and ignore what lies beyond a narrow tile.
inline std::uint32_t agree(const Pixel *p,const Pixel *q) {
#ifdef WEAVE_SSE2
    const auto four=[&](int i){
        return _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p+i)),
                               _mm_loadu_si128(reinterpret_cast<const __m128i *>(q+i)));
    };
    const auto half=[&](int i){
        return std::uint32_t(_mm_movemask_epi8(_mm_packs_epi16(_mm_packs_epi32(four(i),four(i+4)),
                                                               _mm_packs_epi32(four(i+8),four(i+12)))));
    };
    return half(0)|half(16)<<16;
#elif defined(WEAVE_NEON)
    return gather([&](int i){return vceqq_u32(vld1q_u32(p+i),vld1q_u32(q+i));});
#else
    std::uint32_t same=0;
    for (int i=0;i<32;++i) same|=std::uint32_t(p[i]==q[i])<<i;
    return same;
#endif
}
// Whether every pixel of a row has this color.
inline bool uniform(const Pixel *p,Pixel value,int n) {
    int i=0;
#ifdef WEAVE_SSE2
    const auto all=_mm_set1_epi32(int(value));
    auto same=_mm_set1_epi32(-1);
    for (;i+4<=n;i+=4) same=_mm_and_si128(same,_mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p+i)),all));
    if (_mm_movemask_epi8(same)!=0xffff) return false;
#elif defined(WEAVE_NEON)
    const auto all=vdupq_n_u32(value);
    auto same=vdupq_n_u32(~0u);
    for (;i+4<=n;i+=4) same=vandq_u32(same,vceqq_u32(vld1q_u32(p+i),all));
    if (vminvq_u32(same)!=~0u) return false;
#endif
    for (;i<n;++i) if (p[i]!=value) return false;
    return true;
}
// Write one color over a stretch, at most seven pixels too many.
inline void spread(Pixel *to,Pixel color,int n) {
#ifdef WEAVE_SSE2
    const auto all=_mm_set1_epi32(int(color));
    for (int i=0;i<n;i+=8) {
        _mm_storeu_si128(reinterpret_cast<__m128i *>(to+i),all);
        _mm_storeu_si128(reinterpret_cast<__m128i *>(to+i+4),all);
    }
#elif defined(WEAVE_NEON)
    const auto all=vdupq_n_u32(color);
    for (int i=0;i<n;i+=8) {vst1q_u32(to+i,all);vst1q_u32(to+i+4,all);}
#else
    for (int i=0;i<n;++i) to[i]=color;
#endif
}
// The first n bits set.
inline std::uint32_t leading(int n) {return n>=32?~0u:(1u<<n)-1;}
// The color that continues the slope of the three before it, channel by
// channel and modulo 256. Exact for drawn gradients, never for photographs.
inline Pixel slope(Pixel w,Pixel n,Pixel nw) {
    const std::uint32_t rb=((w&0xff00ffu)+(n&0xff00ffu)+0x1000100u-(nw&0xff00ffu))&0xff00ffu;
    const std::uint32_t g=((w&0xff00u)+(n&0xff00u)+0x10000u-(nw&0xff00u))&0xff00u;
    return 0xff000000u|rb|g;
}
// One bit for each of 32 pixels that does so.
inline std::uint32_t sloped(const Pixel *row,const Pixel *up) {
#ifdef WEAVE_SSE2
    const auto load=[](const Pixel *p){return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));};
    const auto four=[&](int i){
        return _mm_cmpeq_epi32(load(row+i),_mm_add_epi8(_mm_sub_epi8(load(row+i-1),load(up+i-1)),load(up+i)));
    };
    const auto half=[&](int i){
        return std::uint32_t(_mm_movemask_epi8(_mm_packs_epi16(_mm_packs_epi32(four(i),four(i+4)),
                                                               _mm_packs_epi32(four(i+8),four(i+12)))));
    };
    return half(0)|half(16)<<16;
#elif defined(WEAVE_NEON)
    const auto bytes=[](const Pixel *p){return vreinterpretq_u8_u32(vld1q_u32(p));};
    return gather([&](int i){
        return vceqq_u32(vld1q_u32(row+i),vreinterpretq_u32_u8(vaddq_u8(vsubq_u8(bytes(row+i-1),bytes(up+i-1)),bytes(up+i))));
    });
#else
    std::uint32_t same=0;
    for (int i=0;i<32;++i) same|=std::uint32_t(row[i]==slope(row[i-1],up[i],up[i-1]))<<i;
    return same;
#endif
}
// Bring a tile into the processor's cache before it is needed. Its rows sit
// kilobytes apart, out of reach of the hardware's own read-ahead.
inline void soon(const Pixel *at,int stride,int w,int h) {
    for (int y=0;y<h;++y) for (int x=0;x<w;x+=16) {
        const auto *p=reinterpret_cast<const char *>(at+std::ptrdiff_t(y)*stride+x);
#ifdef WEAVE_SSE2
        _mm_prefetch(p,_MM_HINT_T0);
#elif defined(__GNUC__)
        __builtin_prefetch(p);
#else
        (void)p;
#endif
    }
}
inline void carry(Pixel *to,int toStride,const Pixel *from,int fromStride,int w,int h) {
    // A fixed size is copied on the spot. Any other is a function call.
    if (w==edge) for (int y=0;y<h;++y) std::memcpy(to+std::ptrdiff_t(y)*toStride,from+std::ptrdiff_t(y)*fromStride,edge*4);
    else for (int y=0;y<h;++y) std::memcpy(to+std::ptrdiff_t(y)*toStride,from+std::ptrdiff_t(y)*fromStride,std::size_t(w)*4);
}
}
