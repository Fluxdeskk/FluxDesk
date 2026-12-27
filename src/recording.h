#pragma once
#include <QDateTime>
#include <QHash>
#include <QImage>
#include <QList>
#include <QString>
#include <memory>
struct AVFrame;

namespace flux {
// A recording on its way to a file. One thread uses it, in order of time. The
// file is complete at any moment but for its last seconds, so that it still
// plays when the program or the computer stops in the middle.
class MovieFile {
public:
    enum class Kind : quint8 { MP4, WebM, AVI, APNG, WAV };
    struct Plan {
        QString path;
        QSize size;       // Of every picture. Empty for sound alone.
        bool sound=false; // Stereo with 16 bits at 48 kHz.
        // How often each encoder failed in this recording. It may have several files.
        QHash<QByteArray,int> *failed=nullptr;
        // One that never worked counts twice. After two nobody takes it again.
        void blame(const QByteArray &encoder,int times) const {if (failed) (*failed)[encoder]+=times;}
        bool given(const QByteArray &encoder) const {return failed && failed->value(encoder)>1;}
    };
    virtual ~MovieFile()=default;
    virtual bool start(const Plan &plan)=0;
    // `us` counts from the start of the recording and always grows. No image
    // means that the one before is still there.
    virtual bool picture(const QImage &image,qint64 us)=0;
    // A decoded picture as it is, with something small on top, such as the
    // pointer. False without `problem` if it has to be an image instead.
    struct Mark {QImage image;QPoint at;};
    virtual bool film(const AVFrame &,qint64,const Mark &) {return false;}
    virtual bool sound(const QByteArray &pcm)=0; // Follows the last one without a gap.
    virtual bool finish(qint64 us)=0;            // The recording is this long.
    // How long it would like to wait for the next picture, in microseconds.
    virtual qint64 patience() const {return 0;}
    virtual bool full() const {return false;}    // The format takes no more.
    bool empty=true;  // Nothing worth keeping is in it yet.
    bool again=false; // The encoder failed and not the disk, so that another file can go on.
    QString coding;   // What it consists of, such as "H.264 and AAC".
    QString maker;    // What makes it, for the log.
    QString problem;  // Why something failed, for the log.
    static std::unique_ptr<MovieFile> make(Kind kind);
    // The formats for a video that this edition writes here, the usual one first.
    static QList<Kind> kinds();
    static QSize fitting(Kind kind,QSize display); // Smaller only if it has to be.
    static int pace(Kind kind);                    // The most pictures a second.
    static QString suffix(Kind kind);
    static QString title(Kind kind);               // As in the list of recordings.
    static QString title(const QString &path);     // By its ending, as the files of one recording can differ.
#ifndef FLUX_LITE
    // Tests: the encoder that is used first fails as soon as a picture is only repeated.
    static void testWeakEncoder(bool on);
#endif
};
std::unique_ptr<MovieFile> aviFile();
#ifndef FLUX_LITE
std::unique_ptr<MovieFile> codecFile(MovieFile::Kind kind);
bool codecKnown(MovieFile::Kind kind); // Whether this FFmpeg could make it on some computer.
#elif defined(__APPLE__) || defined(_WIN32)
std::unique_ptr<MovieFile> systemFile();
#ifdef _WIN32
bool systemKnown(); // Whether this Windows has what it needs.
#endif
#endif
// Where recordings go and what they are, as chosen in Settings.
namespace Recordings {
bool automatic();          // Record every session.
void setAutomatic(bool on);
QString folder();          // An absolute path. The folder may not exist yet.
bool setFolder(const QString &path);
MovieFile::Kind kind();    // One of MovieFile::kinds().
void setKind(MovieFile::Kind kind);
// A path in that folder that is free, such as "Office 2026-12-27 14.05.mp4".
// The name comes from the other computer, so only plain letters of it stay.
QString place(const QString &computer,const QDateTime &when,int display,MovieFile::Kind kind);
QString numbered(const QString &path); // The same with a number if it is taken.
}
}
