#pragma once
#include <QByteArray>
#include <QByteArrayView>
#include <QImage>
#include <QSize>
#include <memory>

namespace flux {
// A picture of 8 bit 4:2:0 video as the phone's decoder gave it.
struct PhoneFrame {
    QByteArray data;
    int width=0,height=0;
    int lineY=0,lineC=0;        // Bytes from one row to the next.
    qsizetype atU=0,atV=0;      // Where the colors start.
    bool paired=false;          // Both colors take turns, from atU.
    bool fullRange=false;
    bool older=false;           // Colors of standard definition.
    bool valid() const;
    QImage image() const;
};
// H.264 through the decoder of the phone. Used by Decoder in src/media.cpp,
// from the thread of one display.
class PhoneVideo {
public:
    static bool available();
    explicit PhoneVideo(QSize size);
    ~PhoneVideo();
    // The newest picture that is ready. It can be an earlier one while the
    // decoder still works on this one. late() gives the rest.
    std::shared_ptr<PhoneFrame> decode(QByteArrayView data);
    bool behind() const;
    std::shared_ptr<PhoneFrame> late(int waitMs);
    QString name() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
// The other way, for those who see this phone. Used by Encoder in
// src/media.cpp, from the thread that sends the picture.
class PhoneEncoder {
public:
    static bool available();
    PhoneEncoder(QSize size,int fps);
    ~PhoneEncoder();
    // Nothing if the encoder keeps this one for now. Throws once it no longer works.
    QByteArray encode(const QImage &picture,int kbps);
    QString name() const;
    // This thread should give the same picture once more: the encoder still
    // holds a part of it, or can make it sharper now that it rests.
    static bool unfinished();
    struct Impl;
private:
    std::unique_ptr<Impl> p;
};
}
