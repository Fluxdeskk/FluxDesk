#pragma once
#include "model.h"
#include <array>
#include <mutex>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/frame.h>
}
#endif
namespace flux {
struct PhoneFrame;
// Areas that changed, as long as they are apart from each other. A letter and
// the clock in a far corner are not everything between them.
class Patches {
public:
    Patches()=default;
    Patches(QRect area) {add(area);}
    void add(QRect area) {
        if (area.isEmpty()) return;
        // Joined where that adds little to paint, or where there is no more room.
        int best=-1;
        qint64 least=0;
        for (int i=0;i<count;++i) {
            const auto more=size(all[i]|area)-size(all[i])-size(area);
            if (best<0 || more<least) {best=i;least=more;}
        }
        if (best>=0 && (least<=20000 || count==int(all.size()))) all[best]|=area;
        else all[count++]=area;
    }
    bool isEmpty() const {return !count;}
    QRect bounds() const {QRect r;for (const auto &one:*this) r|=one;return r;}
    const QRect *begin() const {return all.data();}
    const QRect *end() const {return all.data()+count;}
private:
    static qint64 size(const QRect &r) {return qint64(r.width())*r.height();}
    std::array<QRect,6> all;
    int count=0;
};
struct Surface {
    std::mutex guard;
    QImage image;
    Patches changed;
    // Each packet once more, for someone who looks now and then, such as a
    // recording. The window that shows the picture empties `changed`.
    void drew(const Patches &areas) {
        for (const auto &one:areas) changed.add(one);
        recent[drawn++%recent.size()]=areas.bounds();
    }
    // What changed since the last call with the same `seen`, or everything.
    QRect since(quint64 &seen) const {
        QRect area;
        if (!seen || drawn-seen>recent.size()) area=image.rect();
        else for (auto i=seen;i<drawn;++i) area|=recent[i%recent.size()];
        seen=drawn;
        return area;
    }
private:
    std::array<QRect,64> recent;
    quint64 drawn=0;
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
    bool little = false; // Hardly more than some letters.
    bool missing = false; // It could not be decoded here. The host still gets its answer.
    quint32 inputs = 0;
    qint64 at = 0; // When it was ready, as micros().
    bool empty() const;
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
    // What the viewer shows in Motion. AV1 only comes from a graphics card,
    // and VP9 only from the processor, once no card makes anything else.
    struct Shows {bool avc=true,vp9=false,av1=false;bool operator==(const Shows &) const=default;};
    void allowVideo(Shows what);
    static bool supportsVp9();
    static bool supportsAv1();
    static void testWithoutCards(bool on); // Tests only: no graphics card makes video for Motion.
    // The last picture was coarse, as the connection is slow. While nothing
    // moves, refine() sends it again in more detail.
    bool coarse() const;
    Packet refine();
    // How long from one picture to the next at least, for an encoder on the processor.
    qint64 spacingUs() const;
    // Tests only. libx265 makes it here instead of the graphics card. It is
    // GPL, so FluxDesk never uses it otherwise. Forced sends H.265 4:4:4 even
    // to a viewer that did not ask, as a broken or hostile host would.
    enum class Testing { Off, Software, Forced };
    static void testHevc444(Testing how);
    QString name() const;
    // Whether this device can make video at all. A phone does it in its own chip.
    static bool makesVideo();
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
    // Whether this computer decodes them fast enough, by itself or with help.
    static bool supportsVp9();
    static bool supportsAv1();
    // Tests only: no graphics card helps to decode, and pictures of these
    // codecs fail, a bit for each by its number.
    static void testWithoutCards(bool on);
    static void testFailing(int codecs);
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
