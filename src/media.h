#pragma once
#include "model.h"
#include <mutex>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/frame.h>
}
#endif
namespace flux {
struct PhoneFrame;
struct Surface {
    std::mutex guard;
    QImage image;
    QRect changed;
};
struct Picture {
    QImage rgb;
    std::shared_ptr<Surface> surface;
#ifndef FLUX_LITE
    std::shared_ptr<AVFrame> yuv;
#endif
#ifdef FLUX_PHONE_VIDEO
    std::shared_ptr<PhoneFrame> video; // See mobile/phonevideo.h.
#endif
    QString decoder;
    quint32 decodeUs = 0, encodeUs = 0, sequence = 0;
    qsizetype bytes = 0;
    Codec codec = Codec::RGB;
    bool whole = true;
    quint32 inputs = 0;
    QImage image() const;
};
class Encoder {
public:
    Encoder(QSize, const Config &);
    ~Encoder();
    Packet encode(Capture &source);
    void setTargetKbps(int kbps);
    // The viewer can show more than ordinary color.
    void allowDeep(bool on);
    // The viewer can show Studio as H.265 4:4:4.
    void allowHevc444(bool on);
    // Whether this FFmpeg has an encoder that may make it.
    static bool supportsHevc444();
    // Tests only. libx265 makes it here instead of the graphics card. It is
    // GPL, so FluxDesk never uses it otherwise. Forced sends H.265 4:4:4 even
    // to a viewer that did not ask, as a broken or hostile host would.
    enum class Testing { Off, Software, Forced };
    static void testHevc444(Testing how);
    QString name() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
class Decoder {
public:
    static bool supportsAvc();
    // H.264 with all colors, for Studio. The decoders of phones lack it.
    static bool supportsAvc444();
    static bool supportsDeep();
    // FFmpeg's own H.265 decoder, which reads 4:4:4 on the processor.
    static bool supportsHevc444();
    explicit Decoder(QSize, bool useGpu = true);
    ~Decoder();
    Picture decode(const Packet &);
    // Set up for Weave 2 ahead of its first packet.
    void prepare();
#ifdef FLUX_PHONE_VIDEO
    // Whether pictures of earlier packets are still to come. late() waits for
    // one, and returns it or a picture without video.
    bool behind() const;
    Picture late(int waitMs);
#endif
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
Q_DECLARE_METATYPE(flux::Picture)
