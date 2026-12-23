#include "recording.h"
#include "log.h"
#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <algorithm>
#include <QtEndian>

namespace flux {
namespace {
constexpr int fps=10, samples=48000/fps, slice=4*samples;
QByteArray le(quint32 n) {
    QByteArray bytes(4,0);qToLittleEndian(n,bytes.data());return bytes;
}
QByteArray half(quint16 n) {
    QByteArray bytes(2,0);qToLittleEndian(n,bytes.data());return bytes;
}
QByteArray chunk(QByteArray name,const QByteArray &data) {
    return name+le(quint32(data.size()))+data+QByteArray(data.size()%2,0);
}
QByteArray header(QSize size,int frames,int payload,int indexSize) {
    const int w=size.width(),h=size.height();
    const QByteArray reserved(16,0);
    const auto main=le(1000000/fps)+le(0)+le(0)+le(0x110)+le(frames)+le(0)+le(2)+le(w*h*3)+le(w)+le(h)+reserved;
    const auto video=QByteArray("vidsMJPG")+QByteArray(12,0)+le(1)+le(fps)+le(0)+le(frames)+le(w*h*3)+
        le(0xffffffff)+le(0)+le(0)+half(w)+half(h);
    const auto bitmap=le(40)+le(w)+le(h)+half(1)+half(24)+"MJPG"+le(w*h*3)+reserved;
    const auto audio=QByteArray("auds")+reserved+le(4)+le(192000)+le(0)+le(frames*samples)+le(slice)+
        le(0xffffffff)+le(4)+QByteArray(8,0);
    const auto pcm=half(1)+half(2)+le(48000)+le(192000)+half(4)+half(16);
    auto hdrl=chunk("LIST","hdrl"+chunk("avih",main)+
        chunk("LIST","strl"+chunk("strh",video)+chunk("strf",bitmap))+
        chunk("LIST","strl"+chunk("strh",audio)+chunk("strf",pcm)));
    auto body="AVI "+hdrl+"LIST"+le(payload+4)+"movi";
    return "RIFF"+le(quint32(body.size())+payload+indexSize)+body;
}
}
bool MovieWriter::start(const QString &path,QSize input) {
    if (active() || input.isEmpty() || path.isEmpty()) return false;
    size=input;
    if (size.width()>1280 || size.height()>720) size.scale(1280,720,Qt::KeepAspectRatio);
    if (size.isEmpty()) return false;
    auto out=std::make_unique<QSaveFile>(path);
    out->setDirectWriteFallback(false);
    auto initial=header(size,0,0,0);
    if (!out->open(QIODevice::WriteOnly) || out->write(initial)!=initial.size()) {
        qCWarning(lcRecording).noquote()<<"Could not start the video"<<QDir::toNativeSeparators(path)+":"<<out->errorString();
        return false;
    }
    file=std::move(out);samplesIn.clear();index.clear();frames=payload=0;
    qCInfo(lcRecording).noquote()<<"Recording video with sound to"<<QDir::toNativeSeparators(path)
                                 <<QString("at %1x%2, Motion JPEG at %3 fps.").arg(size.width()).arg(size.height()).arg(fps);
    return true;
}
bool MovieWriter::atLimit() const {
    return frames>=600*fps || payload>=512*1024*1024;
}
void MovieWriter::audio(const QByteArray &pcm,qint64 ms) {
    if (!file || ms<0 || ms>600000 || pcm.isEmpty() || pcm.size()>65536 || pcm.size()%4) return;
    // Align playback to the viewer clock. Never compress a mute or a gap.
    const auto position=std::clamp<qint64>(ms*192-qint64(frames)*slice-pcm.size(),0,slice*5);
    if (position>samplesIn.size()+3840) samplesIn.append(QByteArray(position-samplesIn.size(),0));
    samplesIn+=pcm;
    if (samplesIn.size()>slice*5) samplesIn.remove(0,samplesIn.size()-slice*5);
}
bool MovieWriter::append(QImage image,qint64 ms) {
    if (!file || image.isNull() || ms<0 || atLimit()) return false;
    int count=int(qMin<qint64>(6000,ms/100))-frames;
    if (count<=0) return true;
    // Don't try to catch up a suspended computer on the UI thread.
    if (count>20) {
        qCWarning(lcRecording).noquote()<<"Stopped the video"<<QDir::toNativeSeparators(path())<<"because it fell"<<count<<"frames behind.";
        return false;
    }
    QByteArray jpeg;QBuffer buffer(&jpeg);
    if (!buffer.open(QIODevice::WriteOnly) || !image.scaled(size).save(&buffer,"JPEG",78)) {
        qCWarning(lcRecording).noquote()<<"Stopped the video"<<QDir::toNativeSeparators(path())<<"because a frame could not be encoded as JPEG.";
        return false;
    }
    auto write=[this](const QByteArray &tag,const QByteArray &data){
        auto part=chunk(tag,data);
        if (file->write(part)!=part.size()) {
            qCWarning(lcRecording).noquote()<<"Discarded the video"<<QDir::toNativeSeparators(file->fileName())+":"<<file->errorString();
            file.reset();return false;
        }
        index+=tag+le(16)+le(4+payload)+le(quint32(data.size()));
        payload+=int(part.size());return true;
    };
    while (count-- && !atLimit()) {
        QByteArray sound=samplesIn.left(slice);samplesIn.remove(0,sound.size());
        sound.append(QByteArray(slice-sound.size(),0));
        if (!write("00dc",jpeg) || !write("01wb",sound)) return false;
        ++frames;
    }
    return true;
}
bool MovieWriter::finish() {
    if (!file) return false;
    auto out=std::move(file);
    auto tail=chunk("idx1",index);
    auto prefix=header(size,frames,payload,int(tail.size()));
    index.clear();samplesIn.clear();
    const bool saved=frames && out->write(tail)==tail.size() && out->seek(0) &&
        out->write(prefix)==prefix.size() && out->commit();
    const auto where=QDir::toNativeSeparators(out->fileName());
    if (saved) qCInfo(lcRecording).noquote()<<"Saved the video"<<where+":"<<Log::duration(qint64(frames)*1000/fps)+","
                                            <<Log::size(QFileInfo(out->fileName()).size())+".";
    else qCWarning(lcRecording).noquote()<<"Could not save the video"<<where+":"<<(frames?out->errorString():"no frames.");
    return saved;
}
}
