#pragma once
#include <QImage>
#include <QSaveFile>
#include <memory>

namespace flux {
// Interleaved Motion JPEG and 48 kHz stereo PCM, with an AVI seek index.
class MovieWriter {
public:
    bool start(const QString &path,QSize input);
    bool append(QImage image,qint64 elapsedMs);
    void audio(const QByteArray &pcm,qint64 elapsedMs);
    bool finish();
    QString path() const {return file?file->fileName():QString();}
    bool active() const {return bool(file);}
    bool atLimit() const;
private:
    std::unique_ptr<QSaveFile> file;
    QByteArray samplesIn,index;
    int frames=0,payload=0;
    QSize size;
};
class WaveWriter {
public:
    bool start(QString path);
    bool append(const QByteArray &stereo);
    bool finish();
    QString path() const {return file?file->fileName():QString();}
    bool active() const {return bool(file);}
    bool atLimit() const {return bytes>=48000*4*600;}
private:
    std::unique_ptr<QSaveFile> file;
    int bytes=0;
};
// Silent APNG clips. Reuse Qt's PNG encoder for each independent frame.
class ClipWriter {
public:
    bool start(QString path);
    bool append(QImage image);
    bool finish();
    QString path() const {return file?file->fileName():QString();}
    bool active() const {return bool(file);}
    bool atLimit() const;
private:
    bool chunk(QByteArray name,QByteArray bytes);
    std::unique_ptr<QSaveFile> file;
    quint32 sequence=0,frames=0;
    QSize size;
};
}
