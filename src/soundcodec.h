#pragma once
#include <QByteArray>
#include <QList>
#include <memory>

namespace flux {
// System sound as 48 kHz stereo, 16 bit. Uncompressed it takes 1.5 Mbit/s,
// which a slow connection needs for the picture. Opus carries it in a tenth of
// that. The Lite edition has no codec library and keeps sending it as it is.
class SoundEncoder {
public:
    explicit SoundEncoder(int kbps);
    ~SoundEncoder();
    static bool available();
    bool ready() const {return p!=nullptr;}
    // Complete packets of ten milliseconds each. The rest waits for more.
    QList<QByteArray> add(const QByteArray &pcm);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
class SoundDecoder {
public:
    SoundDecoder();
    ~SoundDecoder();
    static bool available();
    QByteArray decode(const QByteArray &packet);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
