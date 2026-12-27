#include "recording.h"
#include "brandinfo.h"
#include "language.h"
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QtEndian>
#include <algorithm>
#include <array>

namespace flux {
namespace {
QByteArray word(quint32 value) {
    QByteArray result(4,0);qToBigEndian(value,result.data());return result;
}
QByteArray half(quint16 value) {
    QByteArray result(2,0);qToBigEndian(value,result.data());return result;
}
quint32 checksum(const QByteArray &bytes) {
    static const auto table=[]{
        std::array<quint32,256> t{};
        for (quint32 i=0;i<t.size();++i) {
            quint32 c=i;
            for (int j=0;j<8;++j) c=(c>>1)^((c&1)?0xedb88320u:0u);
            t[i]=c;
        }
        return t;
    }();
    quint32 crc=0xffffffffu;
    for (char b:bytes) crc=table[(crc^quint8(b))&255]^(crc>>8);
    return crc^0xffffffffu;
}
// Stereo sound alone. The sizes at the start grow with the file.
class WaveFile final : public MovieFile {
    static constexpr qint64 most=0xffffffffLL-65536;
    QFile file;
    qint64 bytes=0,stated=0;
    bool state() {
        QByteArray head="RIFF";
        const auto little=[&](quint32 value,int size){QByteArray part(4,0);qToLittleEndian(value,part.data());head+=part.left(size);};
        little(quint32(bytes+36),4);head+="WAVEfmt ";
        little(16,4);little(1,2);little(2,2);little(48000,4);little(192000,4);little(4,2);little(16,2);
        head+="data";little(quint32(bytes),4);
        stated=bytes;
        if (file.seek(0) && file.write(head)==head.size() && file.seek(head.size()+bytes) && file.flush()) return true;
        problem=file.errorString();return false;
    }
public:
    bool start(const Plan &plan) override {
        coding="PCM";maker="WAV";
        file.setFileName(plan.path);
        if (!file.open(QIODevice::WriteOnly)) {problem=file.errorString();return false;}
        return state();
    }
    bool picture(const QImage &,qint64) override {return true;}
    bool full() const override {return bytes>=most;}
    bool sound(const QByteArray &pcm) override {
        if (pcm.size()%4) {problem="Half a sample arrived.";return false;}
        if (full() || pcm.isEmpty()) return true;
        if (file.write(pcm)!=pcm.size()) {problem=file.errorString();return false;}
        bytes+=pcm.size();empty=false;
        return bytes-stated<192000 || state();
    }
    bool finish(qint64) override {
        const bool done=state();
        file.close();
        return done;
    }
};
// Silent animated PNG, five pictures a second. Qt makes a PNG of each, and its
// parts become a frame here. How long one stays is only known with the next.
class ClipFile final : public MovieFile {
    QFile file;
    quint32 sequence=0,frames=0;
    qint64 counted=0,shownAt=0;
    QList<QByteArray> waiting; // The pixels of the last picture.
    QSize size;
    bool write(const QByteArray &bytes) {
        if (file.write(bytes)==bytes.size()) return true;
        problem=file.errorString();return false;
    }
    static QByteArray chunk(const QByteArray &name,const QByteArray &data) {
        const auto bytes=name+data;
        return word(quint32(data.size()))+bytes+word(checksum(bytes));
    }
    // The number of frames is near the start and grows with them.
    bool count() {
        const auto end=file.pos();
        counted=frames;
        return file.seek(33) && write(chunk("acTL",word(qMax(1u,frames))+word(1))) && file.seek(qMax<qint64>(end,file.pos())) && file.flush();
    }
    bool show(qint64 until) {
        if (waiting.isEmpty()) return true;
        const auto ms=quint16(std::clamp<qint64>((until-shownAt)/1000,10,65535));
        QByteArray part=chunk("fcTL",word(sequence++)+word(quint32(size.width()))+word(quint32(size.height()))+word(0)+word(0)+half(ms)+half(1000)+QByteArray(2,0));
        for (const auto &pixels:std::as_const(waiting)) part+=frames?chunk("fdAT",word(sequence++)+pixels):chunk("IDAT",pixels);
        waiting.clear();
        if (!write(part)) return false;
        ++frames;empty=false;
        return frames-counted<5 || count();
    }
public:
    bool start(const Plan &plan) override {
        coding="APNG";maker="PNG";size=plan.size;
        file.setFileName(plan.path);
        if (file.open(QIODevice::WriteOnly)) return true;
        problem=file.errorString();return false;
    }
    bool picture(const QImage &image,qint64 us) override {
        if (image.isNull()) {
            // As long as one frame can last. Then the same one again.
            if (us-shownAt<60000000 || waiting.isEmpty()) return true;
            const auto same=waiting;
            if (!show(us)) return false;
            waiting=same;shownAt=us;return true;
        }
        QByteArray png;QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !image.convertToFormat(QImage::Format_RGB888).save(&buffer,"PNG",90) || png.size()<45) {
            problem="A picture could not be made into a PNG.";return false;
        }
        QList<QByteArray> pixels;
        for (qsizetype i=33;i+12<=png.size();) {
            const qsizetype length=qFromBigEndian<quint32>(png.constData()+i);
            if (length>png.size()-i-12) break;
            if (png.mid(i+4,4)=="IDAT") pixels.append(png.mid(i+8,length));
            i+=length+12;
        }
        if (pixels.isEmpty()) {problem="A PNG came out without a picture.";return false;}
        if (waiting.isEmpty() && !frames && !(write(png.left(33)) && write(chunk("acTL",word(1)+word(1))))) return false;
        if (!show(us)) return false;
        waiting=pixels;shownAt=us;
        return true;
    }
    bool sound(const QByteArray &) override {return true;}
    bool finish(qint64 us) override {
        const bool done=show(us) && frames && count() && write(chunk("IEND",{})) && file.flush();
        file.close();
        return done;
    }
};
}
std::unique_ptr<MovieFile> MovieFile::make(Kind kind) {
    if (kind==Kind::WAV) return std::make_unique<WaveFile>();
    if (kind==Kind::APNG) return std::make_unique<ClipFile>();
    if (kind==Kind::AVI) return aviFile();
#ifndef FLUX_LITE
    return codecFile(kind);
#elif defined(__APPLE__) || defined(_WIN32)
    return kind==Kind::MP4?systemFile():nullptr;
#else
    return nullptr;
#endif
}
QList<MovieFile::Kind> MovieFile::kinds() {
#ifndef FLUX_LITE
    static const auto known=[]{
        QList<Kind> list;
        for (const auto k:{Kind::MP4,Kind::WebM}) if (codecKnown(k)) list.append(k);
        return list.isEmpty()?QList<Kind>{Kind::AVI}:list;
    }();
    return known;
#elif defined(_WIN32)
    return {systemKnown()?Kind::MP4:Kind::AVI};
#elif defined(__APPLE__)
    return {Kind::MP4};
#else
    return {Kind::AVI}; // Without a video codec of the system or of FFmpeg.
#endif
}
QSize MovieFile::fitting(Kind kind,QSize display) {
    if (display.isEmpty()) return display;
    if (kind==Kind::APNG) return display.width()>1280 || display.height()>720?display.scaled(1280,720,Qt::KeepAspectRatio).expandedTo({1,1}):display;
    if (kind==Kind::AVI) return display;
    // H.264 ends at 4096 pixels a side and at the area of 4096 × 2304.
    if (kind==Kind::MP4) {
        const QSize most=display.width()>=display.height()?QSize(4096,2304):QSize(2304,4096);
        if (display.width()>4096 || display.height()>4096 || qint64(display.width())*display.height()>4096LL*2304) display.scale(most,Qt::KeepAspectRatio);
    }
    // Video has a color for two pixels at a time. An odd one gets a black neighbour.
    return {(display.width()+1)&~1,(display.height()+1)&~1};
}
int MovieFile::pace(Kind kind) {return kind==Kind::APNG?5:60;}
QString MovieFile::suffix(Kind kind) {
    const char *names[]{"mp4","webm","avi","apng","wav"};
    return QString::fromLatin1(names[int(kind)]);
}
QString MovieFile::title(Kind kind) {
    const char *names[]{"MP4","WebM","AVI","APNG","WAV"};
    return QString::fromLatin1(names[int(kind)]);
}
QString MovieFile::title(const QString &path) {
    for (const auto k:{Kind::MP4,Kind::WebM,Kind::AVI,Kind::APNG,Kind::WAV}) if (path.endsWith("."+suffix(k),Qt::CaseInsensitive)) return title(k);
    return {};
}
namespace Recordings {
bool automatic() {return QSettings().value("recordSessions",false).toBool();}
void setAutomatic(bool on) {QSettings().setValue("recordSessions",on);}
QString folder() {
    const auto chosen=QSettings().value("recordingFolder").toString();
    if (!chosen.isEmpty() && QDir::isAbsolutePath(chosen)) return QDir::cleanPath(chosen);
    auto videos=QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (videos.isEmpty()) videos=QDir::homePath();
    return QDir(videos).filePath(QString::fromUtf8(brand::name));
}
bool setFolder(const QString &path) {
    if (path.isEmpty()) {QSettings().remove("recordingFolder");return true;}
    if (!QDir::isAbsolutePath(path) || !QFileInfo(path).isDir()) return false;
    QSettings().setValue("recordingFolder",QDir::cleanPath(path));
    return true;
}
MovieFile::Kind kind() {
    const auto known=MovieFile::kinds();
    const auto chosen=QSettings().value("recordingFormat").toString();
    for (const auto k:known) if (MovieFile::suffix(k)==chosen) return k;
    return known.first();
}
void setKind(MovieFile::Kind kind) {QSettings().setValue("recordingFormat",MovieFile::suffix(kind));}
QString place(const QString &computer,const QDateTime &when,int display,MovieFile::Kind kind) {
    QString name;
    for (const auto c:computer.left(120)) {
        if (name.size()>=60) break;
        if (c.isLetterOrNumber() || (c.isMark() && !name.isEmpty()) || c=='-' || c=='_' || c=='(' || c==')') name+=c;
        else if (!name.isEmpty() && !name.endsWith(' ')) name+=' ';
    }
    name=name.trimmed();
    if (name.isEmpty()) name=tr("Recording");
    name+=when.toString(" yyyy-MM-dd HH.mm");
    if (display>0) name+=" "+tr("Display %1").arg(display+1);
    return numbered(QDir(folder()).filePath(name+"."+MovieFile::suffix(kind)));
}
QString numbered(const QString &path) {
    const QFileInfo file(path);
    auto free=path;
    for (int n=2;QFileInfo::exists(free) || QFileInfo(free).isSymLink();++n)
        free=file.dir().filePath(QString("%1 (%2).%3").arg(file.completeBaseName()).arg(n).arg(file.suffix()));
    return free;
}
}
}
