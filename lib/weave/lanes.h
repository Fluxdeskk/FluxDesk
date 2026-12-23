#pragma once
// Eight small numbers at a time.
//
// Everything built on this is written once. The operations exist for Intel and
// AMD, for ARM and in plain C++, and give the same result in all three, since
// the two computers of a session may differ.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(WEAVE_PORTABLE)
#include <emmintrin.h>
#define WEAVE_SSE2
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(WEAVE_PORTABLE)
#include <arm_neon.h>
#define WEAVE_NEON
#endif

namespace weave {
#if defined(WEAVE_SSE2)
struct Eight {__m128i v;};      // 16 bits each
struct Four {__m128i v;};       // 32 bits each
inline Eight load(const std::int16_t *p) {return {_mm_loadu_si128(reinterpret_cast<const __m128i *>(p))};}
inline void store(std::int16_t *p,Eight a) {_mm_storeu_si128(reinterpret_cast<__m128i *>(p),a.v);}
inline Eight eight(int x) {return {_mm_set1_epi16(std::int16_t(x))};}
inline Four four(int x) {return {_mm_set1_epi32(x)};}
// Two numbers over and over.
inline Eight twos(int a,int b) {return {_mm_set1_epi32(int(std::uint32_t(std::uint16_t(a))|std::uint32_t(std::uint16_t(b))<<16))};}
inline Eight twos(const std::int16_t *p) {int v;std::memcpy(&v,p,4);return {_mm_set1_epi32(v)};}
inline Eight operator+(Eight a,Eight b) {return {_mm_add_epi16(a.v,b.v)};}
inline Eight operator-(Eight a,Eight b) {return {_mm_sub_epi16(a.v,b.v)};}
inline Eight operator*(Eight a,Eight b) {return {_mm_mullo_epi16(a.v,b.v)};}
// A sum that stops at the largest there is.
inline Eight join(Eight a,Eight b) {return {_mm_adds_epi16(a.v,b.v)};}
inline Eight operator&(Eight a,Eight b) {return {_mm_and_si128(a.v,b.v)};}
inline Eight operator|(Eight a,Eight b) {return {_mm_or_si128(a.v,b.v)};}
inline Four operator+(Four a,Four b) {return {_mm_add_epi32(a.v,b.v)};}
inline Four operator-(Four a,Four b) {return {_mm_sub_epi32(a.v,b.v)};}
template<int k> inline Eight down(Eight a) {return {_mm_srai_epi16(a.v,k)};}
template<int k> inline Four down(Four a) {return {_mm_srai_epi32(a.v,k)};}
inline Eight least(Eight a,Eight b) {return {_mm_min_epi16(a.v,b.v)};}
inline Eight most(Eight a,Eight b) {return {_mm_max_epi16(a.v,b.v)};}
inline Eight size(Eight a) {return {_mm_max_epi16(a.v,_mm_subs_epi16(_mm_setzero_si128(),a.v))};}
inline Eight below(Eight a,Eight b) {return {_mm_cmplt_epi16(a.v,b.v)};}
inline Eight choose(Eight mask,Eight a,Eight b) {return {_mm_or_si128(_mm_and_si128(mask.v,a.v),_mm_andnot_si128(mask.v,b.v))};}
// The upper half of a product of numbers without a sign.
inline Eight share(Eight a,Eight b) {return {_mm_mulhi_epu16(a.v,b.v)};}
// Products of neighbors, added in pairs.
inline Four pairs(Eight a,Eight b) {return {_mm_madd_epi16(a.v,b.v)};}
inline Eight lower(Eight a,Eight b) {return {_mm_unpacklo_epi16(a.v,b.v)};}
inline Eight upper(Eight a,Eight b) {return {_mm_unpackhi_epi16(a.v,b.v)};}
// Back to 16 bits, stopping at the largest there is.
inline Eight narrow(Four a,Four b) {return {_mm_packs_epi32(a.v,b.v)};}
inline int sum(Four a) {
    auto t=_mm_add_epi32(a.v,_mm_srli_si128(a.v,8));
    return _mm_cvtsi128_si32(_mm_add_epi32(t,_mm_srli_si128(t,4)));
}
inline bool none(Eight a) {return _mm_movemask_epi8(_mm_cmpeq_epi16(a.v,_mm_setzero_si128()))==0xffff;}
// One channel of eight pixels, and three of them put together again.
inline Eight channel(const std::uint32_t *p,int shift) {
    const auto count=_mm_cvtsi32_si128(shift);
    const auto part=[&](int i){return _mm_and_si128(_mm_srl_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p+i)),count),_mm_set1_epi32(255));};
    return {_mm_packs_epi32(part(0),part(4))};
}
inline void mix(std::uint32_t *to,Eight r,Eight g,Eight b) {
    const auto zero=_mm_setzero_si128();
    const auto br=_mm_unpacklo_epi8(_mm_packus_epi16(b.v,zero),_mm_packus_epi16(r.v,zero));
    const auto ga=_mm_unpacklo_epi8(_mm_packus_epi16(g.v,zero),_mm_set1_epi8(-1));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(to),_mm_unpacklo_epi8(br,ga));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(to+4),_mm_unpackhi_epi8(br,ga));
}
#elif defined(WEAVE_NEON)
struct Eight {int16x8_t v;};
struct Four {int32x4_t v;};
inline Eight load(const std::int16_t *p) {return {vld1q_s16(p)};}
inline void store(std::int16_t *p,Eight a) {vst1q_s16(p,a.v);}
inline Eight eight(int x) {return {vdupq_n_s16(std::int16_t(x))};}
inline Four four(int x) {return {vdupq_n_s32(x)};}
inline Eight twos(int a,int b) {return {vreinterpretq_s16_u32(vdupq_n_u32(std::uint32_t(std::uint16_t(a))|std::uint32_t(std::uint16_t(b))<<16))};}
inline Eight twos(const std::int16_t *p) {std::uint32_t v;std::memcpy(&v,p,4);return {vreinterpretq_s16_u32(vdupq_n_u32(v))};}
inline Eight operator+(Eight a,Eight b) {return {vaddq_s16(a.v,b.v)};}
inline Eight operator-(Eight a,Eight b) {return {vsubq_s16(a.v,b.v)};}
inline Eight operator*(Eight a,Eight b) {return {vmulq_s16(a.v,b.v)};}
inline Eight join(Eight a,Eight b) {return {vqaddq_s16(a.v,b.v)};}
inline Eight operator&(Eight a,Eight b) {return {vandq_s16(a.v,b.v)};}
inline Eight operator|(Eight a,Eight b) {return {vorrq_s16(a.v,b.v)};}
inline Four operator+(Four a,Four b) {return {vaddq_s32(a.v,b.v)};}
inline Four operator-(Four a,Four b) {return {vsubq_s32(a.v,b.v)};}
template<int k> inline Eight down(Eight a) {return {vshrq_n_s16(a.v,k)};}
template<int k> inline Four down(Four a) {return {vshrq_n_s32(a.v,k)};}
inline Eight least(Eight a,Eight b) {return {vminq_s16(a.v,b.v)};}
inline Eight most(Eight a,Eight b) {return {vmaxq_s16(a.v,b.v)};}
inline Eight size(Eight a) {return {vqabsq_s16(a.v)};}
inline Eight below(Eight a,Eight b) {return {vreinterpretq_s16_u16(vcltq_s16(a.v,b.v))};}
inline Eight choose(Eight mask,Eight a,Eight b) {return {vbslq_s16(vreinterpretq_u16_s16(mask.v),a.v,b.v)};}
inline Eight share(Eight a,Eight b) {
    const auto x=vreinterpretq_u16_s16(a.v),y=vreinterpretq_u16_s16(b.v);
    return {vreinterpretq_s16_u16(vuzp2q_u16(vreinterpretq_u16_u32(vmull_u16(vget_low_u16(x),vget_low_u16(y))),vreinterpretq_u16_u32(vmull_high_u16(x,y))))};
}
inline Four pairs(Eight a,Eight b) {return {vpaddq_s32(vmull_s16(vget_low_s16(a.v),vget_low_s16(b.v)),vmull_high_s16(a.v,b.v))};}
inline Eight lower(Eight a,Eight b) {return {vzip1q_s16(a.v,b.v)};}
inline Eight upper(Eight a,Eight b) {return {vzip2q_s16(a.v,b.v)};}
inline Eight narrow(Four a,Four b) {return {vqmovn_high_s32(vqmovn_s32(a.v),b.v)};}
inline int sum(Four a) {return vaddvq_s32(a.v);}
inline bool none(Eight a) {return !vmaxvq_u16(vreinterpretq_u16_s16(a.v));}
inline Eight channel(const std::uint32_t *p,int shift) {
    const auto by=vdupq_n_s32(-shift);
    const auto part=[&](int i){return vandq_u32(vshlq_u32(vld1q_u32(p+i),by),vdupq_n_u32(255));};
    return {vreinterpretq_s16_u16(vuzp1q_u16(vreinterpretq_u16_u32(part(0)),vreinterpretq_u16_u32(part(4))))};
}
inline void mix(std::uint32_t *to,Eight r,Eight g,Eight b) {
    const uint8x8x4_t all{{vqmovun_s16(b.v),vqmovun_s16(g.v),vqmovun_s16(r.v),vdup_n_u8(255)}};
    vst4_u8(reinterpret_cast<std::uint8_t *>(to),all);
}
#else
struct Eight {std::int16_t v[8];};
struct Four {std::int32_t v[4];};
namespace plain {
template<class F> inline Eight each(F &&f) {Eight r;for (int i=0;i<8;++i) r.v[i]=std::int16_t(f(i));return r;}
template<class F> inline Four each4(F &&f) {Four r;for (int i=0;i<4;++i) r.v[i]=f(i);return r;}
inline int limit(int v) {return v<-32768?-32768:v>32767?32767:v;}
}
inline Eight load(const std::int16_t *p) {Eight r;std::memcpy(r.v,p,16);return r;}
inline void store(std::int16_t *p,Eight a) {std::memcpy(p,a.v,16);}
inline Eight eight(int x) {return plain::each([&](int){return x;});}
inline Four four(int x) {return plain::each4([&](int){return x;});}
inline Eight twos(int a,int b) {return plain::each([&](int i){return i&1?b:a;});}
inline Eight twos(const std::int16_t *p) {return twos(p[0],p[1]);}
inline Eight operator+(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]+b.v[i];});}
inline Eight operator-(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]-b.v[i];});}
inline Eight operator*(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]*b.v[i];});}
inline Eight join(Eight a,Eight b) {return plain::each([&](int i){return plain::limit(a.v[i]+b.v[i]);});}
inline Eight operator&(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]&b.v[i];});}
inline Eight operator|(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]|b.v[i];});}
inline Four operator+(Four a,Four b) {return plain::each4([&](int i){return std::int32_t(std::uint32_t(a.v[i])+std::uint32_t(b.v[i]));});}
inline Four operator-(Four a,Four b) {return plain::each4([&](int i){return std::int32_t(std::uint32_t(a.v[i])-std::uint32_t(b.v[i]));});}
template<int k> inline Eight down(Eight a) {return plain::each([&](int i){return a.v[i]>>k;});}
template<int k> inline Four down(Four a) {return plain::each4([&](int i){return a.v[i]>>k;});}
inline Eight least(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]<b.v[i]?a.v[i]:b.v[i];});}
inline Eight most(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]>b.v[i]?a.v[i]:b.v[i];});}
inline Eight size(Eight a) {return plain::each([&](int i){return plain::limit(a.v[i]<0?-a.v[i]:a.v[i]);});}
inline Eight below(Eight a,Eight b) {return plain::each([&](int i){return a.v[i]<b.v[i]?-1:0;});}
inline Eight choose(Eight mask,Eight a,Eight b) {return plain::each([&](int i){return mask.v[i]?a.v[i]:b.v[i];});}
inline Eight share(Eight a,Eight b) {return plain::each([&](int i){return int(std::uint32_t(std::uint16_t(a.v[i]))*std::uint16_t(b.v[i])>>16);});}
inline Four pairs(Eight a,Eight b) {
    return plain::each4([&](int i){return std::int32_t(std::uint32_t(a.v[2*i]*b.v[2*i])+std::uint32_t(a.v[2*i+1]*b.v[2*i+1]));});
}
inline Eight lower(Eight a,Eight b) {return plain::each([&](int i){return i&1?b.v[i/2]:a.v[i/2];});}
inline Eight upper(Eight a,Eight b) {return plain::each([&](int i){return i&1?b.v[4+i/2]:a.v[4+i/2];});}
inline Eight narrow(Four a,Four b) {return plain::each([&](int i){return plain::limit(i<4?a.v[i]:b.v[i-4]);});}
inline int sum(Four a) {return a.v[0]+a.v[1]+a.v[2]+a.v[3];}
inline bool none(Eight a) {for (auto v:a.v) if (v) return false;return true;}
inline Eight channel(const std::uint32_t *p,int shift) {return plain::each([&](int i){return int(p[i]>>shift&255);});}
inline void mix(std::uint32_t *to,Eight r,Eight g,Eight b) {
    const auto c=[](int v){return std::uint32_t(v<0?0:v>255?255:v);};
    for (int i=0;i<8;++i) to[i]=0xff000000u|c(r.v[i])<<16|c(g.v[i])<<8|c(b.v[i]);
}
#endif
// Rows become columns.
inline void turn(Eight (&a)[8]) {
    Eight b[8],c[8];
    for (int i=0;i<4;++i) {b[2*i]=lower(a[i],a[i+4]);b[2*i+1]=upper(a[i],a[i+4]);}
    for (int i=0;i<4;++i) {c[2*i]=lower(b[i],b[i+4]);c[2*i+1]=upper(b[i],b[i+4]);}
    for (int i=0;i<4;++i) {a[2*i]=lower(c[i],c[i+4]);a[2*i+1]=upper(c[i],c[i+4]);}
}
}
