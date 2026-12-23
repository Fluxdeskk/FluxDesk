#pragma once
#include <QByteArray>
#include <QByteArrayView>
#include <QList>

namespace flux {
// One NAL unit of an H.264 stream, without its start code.
struct AvcUnit {
    QByteArrayView data;
    int type() const {return data.isEmpty()?0:uchar(data[0])&31;}
    enum {Picture=5,Sequence=7,Settings=8};
};
QList<AvcUnit> avcUnits(QByteArrayView stream);
// What a phone needs to know from the header of a stream, and the header
// again for a decoder that shows each picture at once. Decoders in phones keep
// pictures back in case a later one belongs before them. FluxDesk's hosts never
// send such pictures, but few of their encoders say so.
struct AvcHeader {
    bool valid=false;
    int width=0,height=0;
    int chroma=1;           // 1 is 4:2:0, 3 is 4:4:4.
    int depth=8;
    bool fullRange=false;
    bool older=false;       // Colors of standard definition.
    QByteArray prompt;      // The same unit with a limit of no reordered pictures.
};
AvcHeader readAvcHeader(QByteArrayView unit);
}
