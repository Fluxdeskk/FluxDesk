#include "recording.h"
#include <QBuffer>
#include <QFile>
#include <QtEndian>
#include <deque>
#include <vector>

namespace flux {
namespace {
// Motion JPEG and plain stereo sound in an AVI, for the edition that has no
// video codec to use. The file has a place for a picture every sixtieth of a
// second. One that has not changed takes eight bytes there. After each
// gigabyte another part follows, as OpenDML describes it, so there is no limit
// of two. What is in the file so far is stated at its start every second.
constexpr int fps=60,samples=48000/fps,group=6; // Pictures beside one piece of sound.
constexpr qsizetype piece=4*samples*group;
constexpr qint64 partBytes=1000000000;
constexpr int maxParts=256;
QByteArray le(quint32 n) {
    QByteArray bytes(4,0);qToLittleEndian(n,bytes.data());return bytes;
}
QByteArray le64(quint64 n) {
    QByteArray bytes(8,0);qToLittleEndian(n,bytes.data());return bytes;
}
QByteArray half(quint16 n) {
    QByteArray bytes(2,0);qToLittleEndian(n,bytes.data());return bytes;
}
QByteArray chunk(QByteArray name,const QByteArray &data) {
    return name+le(quint32(data.size()))+data+QByteArray(data.size()%2,0);
}
class AviFile final : public MovieFile {
    struct Entry {quint32 at,size;};              // Of the data, from the start of the part.
    struct Part {qint64 at=0;quint32 size=0,ticks=0;}; // An index, as the start of the file lists it.
    struct Stream {QByteArray tag;std::vector<Entry> entries;std::vector<Part> parts;quint32 ticks=0;};
    QFile file;
    QSize size;
    bool sounds=false;
    Stream film{"00dc",{},{},0},voice{"01wb",{},{},0};
    qint64 partAt=0,listAt=0;   // Where this part starts, and its list of pictures.
    quint32 firstFrames=0;      // In the first part. Old programs know only that one.
    quint32 largest=0;
    bool first=true;
    qint64 filled=0,stated=0,waitUs=0;
    std::deque<QByteArray> waiting; // Pictures until the sound beside them is there. Empty ones repeat.
    QByteArray heard;
    bool write(const QByteArray &bytes) {
        if (file.write(bytes)==bytes.size()) return true;
        problem=file.errorString();return false;
    }
    QByteArray superIndex(const Stream &s) const {
        QByteArray data=half(4)+QByteArray(2,0)+le(quint32(s.parts.size()))+s.tag+QByteArray(12,0);
        for (const auto &p:s.parts) data+=le64(quint64(p.at))+le(p.size)+le(p.ticks);
        data.append(QByteArray((maxParts-int(s.parts.size()))*16,0));
        return chunk("indx",data);
    }
    // Always as long as before, as only numbers in it change.
    QByteArray header(quint32 riff,quint32 list) const {
        const quint32 w=quint32(size.width()),h=quint32(size.height()),pixels=w*h*3;
        const QByteArray reserved(16,0);
        const auto main=le(1000000/fps)+le(0)+le(0)+le(0x910)+le(first?film.ticks:firstFrames)+le(0)+le(sounds?2:1)+le(largest)+le(w)+le(h)+reserved;
        const auto video=QByteArray("vidsMJPG")+QByteArray(12,0)+le(1)+le(fps)+le(0)+le(film.ticks)+le(largest)+le(0xffffffff)+le(0)+le(0)+
            half(quint16(qMin(w,65535u)))+half(quint16(qMin(h,65535u)));
        const auto bitmap=le(40)+le(w)+le(h)+half(1)+half(24)+"MJPG"+le(pixels)+reserved;
        QByteArray streams=chunk("LIST","strl"+chunk("strh",video)+chunk("strf",bitmap)+superIndex(film));
        if (sounds) {
            const auto audio=QByteArray("auds")+reserved+le(4)+le(192000)+le(0)+le(voice.ticks)+le(quint32(piece))+le(0xffffffff)+le(4)+QByteArray(8,0);
            const auto pcm=half(1)+half(2)+le(48000)+le(192000)+half(4)+half(16);
            streams+=chunk("LIST","strl"+chunk("strh",audio)+chunk("strf",pcm)+superIndex(voice));
        }
        const auto lists=chunk("LIST","hdrl"+chunk("avih",main)+streams+chunk("LIST","odml"+chunk("dmlh",le(film.ticks)+QByteArray(244,0))));
        return "RIFF"+le(riff)+"AVI "+lists+"LIST"+le(list)+"movi";
    }
    // Say what is there by now. Whatever ends the program, players find that much.
    bool state() {
        const auto end=file.pos();
        const auto list=quint32(end-listAt-8),riff=quint32(end-partAt-8);
        bool done;
        if (first) done=file.seek(0) && write(header(riff,list));
        else {
            const auto start=header(firstRiff,firstList);
            done=file.seek(0) && write(start) && file.seek(partAt+4) && write(le(riff)) && file.seek(listAt+4) && write(le(list));
        }
        stated=filled;
        if (done && file.seek(end) && file.flush()) return true;
        if (problem.isEmpty()) problem=file.errorString();
        return false;
    }
    quint32 firstRiff=0,firstList=0;
    bool put(Stream &s,const QByteArray &data,quint32 ticks) {
        s.entries.push_back({quint32(file.pos()+8-partAt),quint32(data.size())});
        s.ticks+=ticks;largest=qMax(largest,quint32(data.size()));
        return write(chunk(s.tag,data));
    }
    bool index(Stream &s,quint32 before) {
        QByteArray data;
        data.reserve(24+qsizetype(s.entries.size())*8);
        data=half(2)+QByteArray("\0\1",2)+le(quint32(s.entries.size()))+s.tag+le64(quint64(partAt))+le(0);
        for (const auto &e:s.entries) data+=le(e.at)+le(e.size);
        const auto at=file.pos();
        const auto bytes=chunk("ix"+s.tag.left(2),data);
        if (!write(bytes)) return false;
        s.parts.push_back({at,quint32(bytes.size()),s.ticks-before});
        return true;
    }
    // The end of a part: where each piece is, twice in the first one, for old
    // programs and for new ones.
    bool closePart() {
        const auto shown=film.ticks,played=voice.ticks;
        if (!index(film,filmBefore) || (sounds && !index(voice,voiceBefore))) return false;
        filmBefore=shown;voiceBefore=played;
        const auto list=quint32(file.pos()-listAt-8);
        if (first) {
            QByteArray old;
            size_t f=0,v=0;
            const auto start=quint32(listAt+8-partAt);
            while (f<film.entries.size() || v<voice.entries.size()) {
                const bool picture=v>=voice.entries.size() || (f<film.entries.size() && film.entries[f].at<voice.entries[v].at);
                const auto &e=picture?film.entries[f++]:voice.entries[v++];
                old+=(picture?film.tag:voice.tag)+le(e.size?16:0)+le(e.at-8-start)+le(e.size);
            }
            if (!write(chunk("idx1",old))) return false;
            firstFrames=film.ticks;
        }
        const auto end=file.pos();
        const auto riff=quint32(end-partAt-8);
        if (first) {firstRiff=riff;firstList=list;first=false;}
        film.entries.clear();voice.entries.clear();
        return file.seek(0) && write(header(firstRiff,firstList)) && (partAt==0 ||
            (file.seek(partAt+4) && write(le(riff)) && file.seek(listAt+4) && write(le(list)))) && file.seek(end) && file.flush();
    }
    quint32 filmBefore=0,voiceBefore=0;
    bool drain(bool all) {
        while (waiting.size()>=size_t(all?1:group) && (!sounds || heard.size()>=piece || all)) {
            if (file.pos()-partAt>partBytes && film.parts.size()+1<maxParts) {
                if (!closePart()) return false;
                partAt=file.pos();listAt=partAt+12;
                if (!write("RIFF"+le(0)+"AVIX"+"LIST"+le(4)+"movi")) return false;
            }
            const auto pictures=qMin<size_t>(waiting.size(),group);
            if (sounds) {
                auto part=heard.left(qMin<qsizetype>(piece,qsizetype(pictures)*4*samples));
                heard.remove(0,part.size());
                part.append(QByteArray(qsizetype(pictures)*4*samples-part.size(),0));
                if (!put(voice,part,quint32(part.size()/4))) return false;
            }
            for (size_t i=0;i<pictures;++i) {
                if (!put(film,waiting.front(),1)) return false;
                waiting.pop_front();
            }
            empty=false;
        }
        return filled-stated<fps || state();
    }
    void hold(qint64 until) {
        for (;filled<until;++filled) waiting.push_back({});
    }
public:
    bool start(const Plan &plan) override {
        size=plan.size;sounds=plan.sound;
        coding=sounds?"Motion JPEG and PCM":"Motion JPEG";maker="AVI";
        file.setFileName(plan.path);
        if (!file.open(QIODevice::WriteOnly)) {problem=file.errorString();return false;}
        const auto head=header(0,4);
        listAt=head.size()-12;
        return write(head) && state();
    }
    qint64 patience() const override {return waitUs;}
    bool full() const override {return film.parts.size()+1>=maxParts && file.pos()-partAt>partBytes;}
    bool picture(const QImage &image,qint64 us) override {
        const auto spot=qMax(filled,(us*fps+500000)/1000000);
        if (image.isNull()) {hold(spot);return drain(false);}
        QByteArray jpeg;QBuffer buffer(&jpeg);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer,"JPEG",80)) {problem="A picture could not be made into a JPEG.";return false;}
        // The first one must have a picture that others can repeat.
        if (filled) hold(spot);
        waiting.push_back(jpeg);++filled;
        // Each picture is a whole one, so moving ones take a lot. Ten megabytes
        // a second are enough for a disk and for whoever keeps the file.
        waitUs=jpeg.size()/10;
        return drain(false);
    }
    bool sound(const QByteArray &pcm) override {
        heard+=pcm;
        return drain(false);
    }
    bool finish(qint64 us) override {
        hold((us*fps+500000)/1000000);
        const bool done=drain(true) && filled && closePart();
        if (!done && problem.isEmpty()) problem=filled?file.errorString():QString("It has no picture.");
        file.close();
        return done;
    }
};
}
std::unique_ptr<MovieFile> aviFile() {return std::make_unique<AviFile>();}
}
