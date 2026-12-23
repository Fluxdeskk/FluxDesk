#pragma once
#include <QImage>
#include <QSize>
#include <cstdint>
#include <functional>
#include <memory>

// HDR from a Mac host. ScreenCaptureKit hands over half floats in linear
// BT.2020 with ordinary white at 1. Viewers get what Windows hosts send:
// 10 bits, BT.2020 and PQ in P010, with ordinary white at 203 nits.
namespace flux {
// The capture of a Mac display. The encoder asks it before every picture.
class DeepSwitch {
public:
    // True while the capture changes over and this picture still has the
    // other kind of color. The encoder skips it.
    virtual bool wantDeep(bool on) = 0;
protected:
    ~DeepSwitch() = default;
};
// Half floats RGBA, `stride` bytes per row, to P010. Even sizes only.
void halfToP010(const void *rgba,qsizetype stride,QSize size,uint8_t *const planes[2],const int strides[2]);
// The same for the picture behind deepTexture() of a Mac capture. False if it
// has another format or size.
bool deepToP010(void *pixelBuffer,QSize size,uint8_t *const planes[2],const int strides[2]);
}
#ifdef __OBJC__
#import <ScreenCaptureKit/ScreenCaptureKit.h>
namespace flux {
// Moves one ScreenCaptureKit stream to HDR while the encoder wants it and the
// display shows it, and back. Stream and display come in as functions, so
// that tests can stand in for them.
class MacDeep {
public:
    // Applies the changed configuration and says whether the stream took it.
    using Update=std::function<void(SCStreamConfiguration *,std::function<void(bool)>)>;
    // The EDR headroom of the display, 1 without HDR. Must not block.
    using Headroom=std::function<float()>;
    MacDeep(SCStreamConfiguration *config,Update update,Headroom headroom);
    ~MacDeep();
    // As DeepSwitch::wantDeep, for the picture at hand.
    bool want(bool on,CVPixelBufferRef current);
    // A picture of the other kind while the stream changes over.
    bool stale(CVPixelBufferRef picture) const;
    static bool deep(CVPixelBufferRef picture);
    // Nominal, as macOS does not say how bright ordinary white is. Zero if
    // this display cannot give HDR now.
    float white() const;
    // Ordinary color for an HDR picture that is not wanted, cut at white.
    static QImage ordinary(CVPixelBufferRef picture);
private:
    struct State;
    std::shared_ptr<State> s;
};
// What macOS says about this display, read on the main thread.
MacDeep::Headroom edrHeadroom(CGDirectDisplayID display);
}
#endif
