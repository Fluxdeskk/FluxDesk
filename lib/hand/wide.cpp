// The same loops with eight numbers at a time. Compiled with AVX2 and FMA, and
// only called where the processor has both.
#include "kernels.h"
#include <immintrin.h>

namespace hand {
namespace {
constexpr int maxKernel=5;
struct V {static constexpr int size=8;__m256 v;};
constexpr int lanes=2,rowsAtOnce=6,blurLanes=2;
inline V load(const float *p) {return {_mm256_loadu_ps(p)};}
inline void store(float *p,V a) {_mm256_storeu_ps(p,a.v);}
inline V all(float x) {return {_mm256_set1_ps(x)};}
inline V plus(V a,V b) {return {_mm256_add_ps(a.v,b.v)};}
inline V sum(V a,V b,V c) {return {_mm256_fmadd_ps(b.v,c.v,a.v)};}
inline V least(V a,V b) {return {_mm256_min_ps(a.v,b.v)};}
inline V most(V a,V b) {return {_mm256_max_ps(a.v,b.v)};}
inline V within(V a,V low,V high) {return least(most(a,low),high);}
}
}
#include "kernels.inc"
namespace hand {
const Kernels wideKernels{rowsAtOnce,lanes*V::size,blurLanes*V::size,mix,blur,addAll,bend};
}
