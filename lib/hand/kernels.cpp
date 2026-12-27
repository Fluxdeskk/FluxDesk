#include "kernels.h"
#include <algorithm>
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#ifdef _MSC_VER
#include <immintrin.h>
#include <intrin.h>
#endif
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif
#ifdef __APPLE__
#include <Accelerate/Accelerate.h>
#endif

namespace hand {
namespace {
constexpr int maxKernel=5;
#if defined(_M_X64) || defined(__x86_64__)
struct V {static constexpr int size=4;__m128 v;};
constexpr int lanes=2,rowsAtOnce=6,blurLanes=2;
inline V load(const float *p) {return {_mm_loadu_ps(p)};}
inline void store(float *p,V a) {_mm_storeu_ps(p,a.v);}
inline V all(float x) {return {_mm_set1_ps(x)};}
inline V plus(V a,V b) {return {_mm_add_ps(a.v,b.v)};}
inline V sum(V a,V b,V c) {return {_mm_add_ps(a.v,_mm_mul_ps(b.v,c.v))};}
inline V least(V a,V b) {return {_mm_min_ps(a.v,b.v)};}
inline V most(V a,V b) {return {_mm_max_ps(a.v,b.v)};}
#elif defined(__aarch64__) || defined(_M_ARM64)
struct V {static constexpr int size=4;float32x4_t v;};
constexpr int lanes=4,rowsAtOnce=4,blurLanes=4;
inline V load(const float *p) {return {vld1q_f32(p)};}
inline void store(float *p,V a) {vst1q_f32(p,a.v);}
inline V all(float x) {return {vdupq_n_f32(x)};}
inline V plus(V a,V b) {return {vaddq_f32(a.v,b.v)};}
inline V sum(V a,V b,V c) {return {vfmaq_f32(a.v,b.v,c.v)};}
inline V least(V a,V b) {return {vminq_f32(a.v,b.v)};}
inline V most(V a,V b) {return {vmaxq_f32(a.v,b.v)};}
#else
struct V {static constexpr int size=4;float v[4];};
constexpr int lanes=2,rowsAtOnce=4,blurLanes=2;
template<class F> inline V each(F &&f) {V r;for (int i=0;i<4;++i) r.v[i]=f(i);return r;}
inline V load(const float *p) {return each([&](int i){return p[i];});}
inline void store(float *p,V a) {for (int i=0;i<4;++i) p[i]=a.v[i];}
inline V all(float x) {return each([&](int){return x;});}
inline V plus(V a,V b) {return each([&](int i){return a.v[i]+b.v[i];});}
inline V sum(V a,V b,V c) {return each([&](int i){return a.v[i]+b.v[i]*c.v[i];});}
inline V least(V a,V b) {return each([&](int i){return a.v[i]<b.v[i]?a.v[i]:b.v[i];});}
inline V most(V a,V b) {return each([&](int i){return a.v[i]>b.v[i]?a.v[i]:b.v[i];});}
#endif
inline V within(V a,V low,V high) {return least(most(a,low),high);}
}
}
#include "kernels.inc"
namespace hand {
const Kernels plainKernels{rowsAtOnce,lanes*V::size,blurLanes*V::size,mix,blur,addAll,bend};
#ifdef HAND_WIDE
namespace {
bool hasWide() {
#ifdef _MSC_VER
    int info[4];
    __cpuid(info,0);
    if (info[0]<7) return false;
    __cpuid(info,1);
    constexpr int needed=1<<12|1<<27|1<<28; // FMA, a system that keeps the wide registers, and AVX.
    if ((info[2]&needed)!=needed || (_xgetbv(0)&6)!=6) return false;
    __cpuidex(info,7,0);
    return info[1]&1<<5;
#else
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#endif
}
}
#endif
#ifdef __APPLE__
namespace {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // The newer interface needs macOS 13.3.
void multiply(const float *const *in,int rows,int depth,const float *weights,float *const *out,int channels,float low,float high) {
    for (int r=0;r<rows;++r) std::copy_n(weights,channels,out[r]);
    cblas_sgemm(CblasRowMajor,CblasNoTrans,CblasNoTrans,rows,channels,depth,1,in[0],depth,weights+channels,channels,1,out[0],channels);
    vDSP_vclip(out[0],1,&low,&high,out[0],1,vDSP_Length(rows)*vDSP_Length(channels));
}
#pragma clang diagnostic pop
}
const Kernels appleKernels{256,0,blurLanes*V::size,multiply,blur,addAll,bend};
#endif
const Kernels &kernels() {
#ifdef __APPLE__
    return appleKernels;
#elif defined(HAND_WIDE)
    static const bool wide=hasWide();
    return wide?wideKernels:plainKernels;
#else
    return plainKernels;
#endif
}
}
