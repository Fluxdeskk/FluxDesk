#pragma once
// The inner loops of net.cpp. kernels.inc has them once, and is compiled for
// what every processor can do (kernels.cpp) and for AVX2 with FMA (wide.cpp).

namespace hand {
struct Kernels {
    int rows;    // Pixels that mix() takes at once.
    int panel;   // Channels that it makes at once. Weights come in panels of this size. 0 is all in one.
    int block;   // The most channels that blur() handles at once.
    // Every output is a bias and the sum of all `depth` inputs with a weight
    // for each: panels of biases, then of the weights of one input each.
    // Results stay between low and high. The last panel may have fewer channels.
    void (*mix)(const float *const *in,int rows,int depth,const float *weights,float *const *out,int channels,float low,float high);
    // A row of pixels, of which each channel comes from the same channel of
    // `kernel` by `kernel` pixels. Weights come in blocks of channels, see blocks().
    void (*blur)(const float *const *in,int kernel,int stride,int width,int channels,const float *weights,float *out,float low,float high);
    void (*add)(const float *a,const float *b,float *out,int count);
    void (*bend)(const float *in,const float *slopes,float *out,int pixels,int channels); // Below zero, times a slope.
};
extern const Kernels plainKernels;
#ifdef __APPLE__
// A Mac has a unit for matrices, which only its own library reaches. mix()
// is ten times as fast there with many pixels that follow each other.
extern const Kernels appleKernels;
#endif
#ifdef HAND_WIDE
extern const Kernels wideKernels; // Only where the processor has AVX2 and FMA.
#endif
const Kernels &kernels(); // The fastest here.
// The size of the next block, with `left` channels to go. Channels are a multiple of eight.
constexpr int nextBlock(int left,int most) {
    int size=most;
    while (size>left) size/=2;
    return size;
}
}
