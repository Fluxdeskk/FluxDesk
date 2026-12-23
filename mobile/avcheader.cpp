#include "avcheader.h"
#include <algorithm>
#include <stdexcept>

namespace flux {
QList<AvcUnit> avcUnits(QByteArrayView stream) {
    QList<AvcUnit> units;
    qsizetype from=-1;
    const auto end=[&](qsizetype until){
        if (from<0) return;
        while (until>from && !stream[until-1]) --until; // A fourth byte of the next start code, or padding.
        if (until>from) units.append({stream.sliced(from,until-from)});
    };
    for (qsizetype i=0;i+2<stream.size();++i) {
        if (uchar(stream[i+2])>1) {i+=2;continue;}
        if (stream[i] || stream[i+1] || stream[i+2]!=1) continue;
        end(i);from=i+3;i+=2;
    }
    end(stream.size());
    return units;
}
namespace {
class Reader {
    const QByteArray &bytes;
    qsizetype at=0;
public:
    explicit Reader(const QByteArray &b) : bytes(b) {}
    qsizetype position() const {return at;}
    quint32 bits(int count) {
        quint32 value=0;
        while (count--) {
            if (at>=bytes.size()*8) throw std::runtime_error("The header ends early.");
            value=value<<1|((uchar(bytes[at/8])>>(7-at%8))&1);++at;
        }
        return value;
    }
    bool flag() {return bits(1);}
    quint32 number() {
        int zeros=0;
        while (!flag()) if (++zeros>31) throw std::runtime_error("A number in the header is too long.");
        return zeros?(1u<<zeros)-1+bits(zeros):0;
    }
    int signedNumber() {
        const auto n=number();
        return n&1?int(n/2)+1:-int(n/2);
    }
};
class Writer {
    QByteArray bytes;
    int used=0;
public:
    void bits(quint32 value,int count) {
        while (count--) {
            if (!(used%8)) bytes.append('\0');
            if ((value>>count)&1) bytes.back()=char(uchar(bytes.back())|(0x80>>(used%8)));
            ++used;
        }
    }
    void number(quint32 n) {
        int length=1;
        while ((quint64(n)+1)>>length) ++length;
        bits(0,length-1);bits(n+1,length);
    }
    void copy(const QByteArray &from,qsizetype count) {
        for (qsizetype i=0;i<count;++i) bits((uchar(from[i/8])>>(7-i%8))&1,1);
    }
    // Ends the unit, and hides what looks like a start code.
    QByteArray finish() {
        bits(1,1);
        QByteArray out;out.reserve(bytes.size()+8);
        int zeros=0;
        for (const char c:std::as_const(bytes)) {
            if (zeros==2 && uchar(c)<=3) {out.append('\3');zeros=0;}
            out.append(c);
            zeros=c?0:zeros+1;
        }
        return out;
    }
};
void skipScaling(Reader &r,int size) {
    int last=8,next=8;
    for (int i=0;i<size;++i) {
        if (next) next=(last+r.signedNumber()+256)%256;
        if (next) last=next;
    }
}
void skipBuffering(Reader &r) {
    const auto count=r.number();
    if (count>31) throw std::runtime_error("Unexpected buffering description.");
    r.bits(8);
    for (quint32 i=0;i<=count;++i) {r.number();r.number();r.flag();}
    r.bits(20);
}
}
AvcHeader readAvcHeader(QByteArrayView unit) {
    AvcHeader result;
    if (unit.size()<5 || (uchar(unit[0])&31)!=AvcUnit::Sequence) return result;
    QByteArray plain;plain.reserve(unit.size());
    int zeros=0;
    for (const char c:unit) {
        if (zeros>=2 && c==3) {zeros=0;continue;}
        plain.append(c);
        zeros=c?0:zeros+1;
    }
    try {
        Reader r(plain);
        r.bits(8);
        const auto profile=r.bits(8);
        r.bits(16);r.number();
        static constexpr int rich[]{100,110,122,244,44,83,86,118,128,138,139,134,135};
        if (std::find(std::begin(rich),std::end(rich),int(profile))!=std::end(rich)) {
            result.chroma=int(r.number());
            if (result.chroma==3) r.flag();
            result.depth=8+int(std::max(r.number(),r.number()));
            r.flag();
            if (r.flag()) for (int i=0;i<(result.chroma==3?12:8);++i) if (r.flag()) skipScaling(r,i<6?16:64);
        }
        r.number();
        if (const auto order=r.number();!order) r.number();
        else if (order==1) {
            r.flag();r.signedNumber();r.signedNumber();
            const auto cycle=r.number();
            if (cycle>255) throw std::runtime_error("Unexpected picture order.");
            for (quint32 i=0;i<cycle;++i) r.signedNumber();
        }
        const auto references=r.number();
        if (references>16) throw std::runtime_error("Too many reference pictures.");
        r.flag();
        const auto across=r.number()+1,down=r.number()+1;
        if (across>1024 || down>1024) throw std::runtime_error("The picture is too large.");
        const bool frames=r.flag();
        if (!frames) r.flag();
        r.flag();
        quint32 left=0,right=0,top=0,bottom=0;
        if (r.flag()) {left=r.number();right=r.number();top=r.number();bottom=r.number();}
        const int unitX=result.chroma==1 || result.chroma==2?2:1,unitY=(result.chroma==1?2:1)*(frames?1:2);
        const auto wide=qint64(across)*16-qint64(unitX)*(qint64(left)+right);
        const auto high=qint64(down)*16*(frames?1:2)-qint64(unitY)*(qint64(top)+bottom);
        if (wide<=0 || high<=0) throw std::runtime_error("The picture has no size.");
        result.width=int(wide);result.height=int(high);
        Writer w;
        if (const auto here=r.position();!r.flag()) {
            w.copy(plain,here);
            w.bits(1,1);w.bits(0,8); // None of the other parts.
        } else {
            if (r.flag() && r.bits(8)==255) r.bits(32);
            if (r.flag()) r.flag();
            if (r.flag()) {
                r.bits(3);result.fullRange=r.flag();
                if (r.flag()) {r.bits(16);const auto matrix=r.bits(8);result.older=matrix==5 || matrix==6;}
            }
            if (r.flag()) {r.number();r.number();}
            if (r.flag()) {r.bits(32);r.bits(32);r.flag();}
            const bool nal=r.flag();if (nal) skipBuffering(r);
            const bool vcl=r.flag();if (vcl) skipBuffering(r);
            if (nal || vcl) r.flag();
            r.flag();
            w.copy(plain,r.position());
        }
        // No motion beyond the picture's own limits, then the usual limits.
        w.bits(1,1);w.bits(1,1);
        w.number(0);w.number(0);w.number(16);w.number(16);
        w.number(0);w.number(references);
        result.prompt=w.finish();
        result.valid=true;
    } catch (const std::exception &) {return {};}
    return result;
}
}
