#include "recording.h"
#include "log.h"
#include <QBuffer>
#include <QDataStream>
#include <QDir>
#include <QFileInfo>
#include <QtEndian>
#include <array>

namespace flux {
namespace {
QByteArray word(quint32 value) {
    QByteArray result(4,0);qToBigEndian(value,result.data());return result;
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
QString shown(const QString &path) {return QDir::toNativeSeparators(path);}
// "2m 03s, 41 MiB" for the line that ends a recording.
QString extent(qint64 ms,const QString &path) {return Log::duration(ms)+", "+Log::size(QFileInfo(path).size());}
}
bool WaveWriter::start(QString path) {
    if (active()) return false;
    auto out=std::make_unique<QSaveFile>(path);
    if (!out->open(QIODevice::WriteOnly) || out->write(QByteArray(44,0))!=44) {
        qCWarning(lcRecording).noquote()<<"Could not start the sound recording"<<shown(path)+":"<<out->errorString();
        return false;
    }
    file=std::move(out);bytes=0;
    qCInfo(lcRecording).noquote()<<"Recording system sound to"<<shown(path)+".";
    return true;
}
bool WaveWriter::append(const QByteArray &pcm) {
    if (!active() || pcm.size()%4 || pcm.size()>65536 || atLimit()) return false;
    int n=qMin(48000*4*600-bytes,int(pcm.size()));
    if (file->write(pcm.constData(),n)!=n) {
        qCWarning(lcRecording).noquote()<<"Discarded the sound recording"<<shown(file->fileName())+":"<<file->errorString();
        file.reset();return false;
    }
    bytes+=n;return true;
}
bool WaveWriter::finish() {
    if (!active()) return false;
    auto out=std::move(file);
    if (!bytes || !out->seek(0)) {
        qCWarning(lcRecording).noquote()<<"Discarded the sound recording"<<shown(out->fileName())+":"<<(bytes?out->errorString():"no sound arrived.");
        return false;
    }
    QDataStream header(out.get());header.setByteOrder(QDataStream::LittleEndian);
    header.writeRawData("RIFF",4);header<<quint32(bytes+36);
    header.writeRawData("WAVEfmt ",8);
    header<<quint32(16)<<quint16(1)<<quint16(2)<<quint32(48000)<<quint32(192000)<<quint16(4)<<quint16(16);
    header.writeRawData("data",4);header<<quint32(bytes);
    const bool saved=header.status()==QDataStream::Ok && out->commit();
    if (saved) qCInfo(lcRecording).noquote()<<"Saved the sound recording"<<shown(out->fileName())+":"<<extent(bytes/192,out->fileName())+".";
    else qCWarning(lcRecording).noquote()<<"Could not save the sound recording"<<shown(out->fileName())+":"<<out->errorString();
    return saved;
}
bool ClipWriter::chunk(QByteArray name,QByteArray data) {
    auto bytes=name+data;
    auto blob=word(quint32(data.size()))+bytes+word(checksum(bytes));
    return file->write(blob)==blob.size();
}
bool ClipWriter::start(QString path) {
    if (file || path.isEmpty()) return false;
    file=std::make_unique<QSaveFile>(path);
    frames=sequence=0;
    if (file->open(QIODevice::WriteOnly)) {
        qCInfo(lcRecording).noquote()<<"Recording a silent clip to"<<shown(path)+".";
        return true;
    }
    qCWarning(lcRecording).noquote()<<"Could not start the clip"<<shown(path)+":"<<file->errorString();
    file.reset();return false;
}
bool ClipWriter::atLimit() const {
    return file && (file->pos()>=512LL*1024*1024 || frames>=3000);
}
bool ClipWriter::append(QImage image) {
    if (!file || atLimit()) return false;
    auto encode=[&]{
        if (image.isNull()) return false;
        if (!frames) {
            size=image.size();
            if (size.width()>1280 || size.height()>720) size.scale(1280,720,Qt::KeepAspectRatio);
        }
        image=image.scaled(size).convertToFormat(QImage::Format_RGB888);
        QByteArray png;QBuffer buffer(&png);
        if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer,"PNG",90) || png.size()<45) return false;
        if (!frames && (file->write(png.constData(),33)!=33 || !chunk("acTL",word(1)+word(1)))) return false;
        if (!chunk("fcTL",word(sequence++)+word(size.width())+word(size.height())+word(0)+word(0)+
                   QByteArray::fromHex("000100050000"))) return false;
        bool wrote=false;
        for (qsizetype i=33;i+12<=png.size();) {
            qsizetype length=qFromBigEndian<quint32>(png.constData()+i);
            if (length>png.size()-i-12) return false;
            if (png.mid(i+4,4)=="IDAT") {
                auto part=png.mid(i+8,length);
                if (frames?!chunk("fdAT",word(sequence++)+part):!chunk("IDAT",part)) return false;
                wrote=true;
            }
            i+=length+12;
        }
        return wrote;
    };
    if (!encode()) {
        qCWarning(lcRecording).noquote()<<"Discarded the clip"<<shown(file->fileName())+":"<<(file->error()!=QFileDevice::NoError?
            file->errorString():image.isNull()?QString("the display had no picture."):QString("a frame could not be encoded as PNG."));
        file.reset();return false;
    }
    ++frames;return true;
}
bool ClipWriter::finish() {
    if (!file) return false;
    const bool ok=frames && chunk("IEND",{}) && file->seek(33) && chunk("acTL",word(frames)+word(1)) && file->commit();
    if (ok) qCInfo(lcRecording).noquote()<<"Saved the clip"<<shown(file->fileName())+":"<<frames<<"frames,"<<extent(qint64(frames)*200,file->fileName())+".";
    else qCWarning(lcRecording).noquote()<<"Could not save the clip"<<shown(file->fileName())+":"<<(frames?file->errorString():"no frames.");
    file.reset();return ok;
}
}
