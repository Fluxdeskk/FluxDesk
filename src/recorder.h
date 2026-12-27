#pragma once
#include "media.h"
#include "recording.h"
#include <QPoint>
#include <QThread>
#include <condition_variable>
#include <deque>
#include <functional>

namespace flux {
// Puts sound where it belongs on the clock of the pictures. It arrives in
// pieces: late, in bursts after the network was busy, not at all while nothing
// plays, and by the clock of another computer's sound card. What comes out has
// no gaps and stays with the pictures for hours.
class SoundLine {
public:
    static constexpr int rate=48000;
    static constexpr qint64 delay=400000; // How long it waits for a burst to complete.
    // No call returns much more than this, whatever the clock says. If it was
    // as much, the next one goes on from there.
    static constexpr qint64 most=10*rate;
    // This piece arrived `us` after the start, so it ends about there.
    void add(const QByteArray &pcm,qint64 us);
    // Everything up to `now`, less the delay. Silence stands for what never came.
    QByteArray take(qint64 now) {return settle((now-delay)*rate/1000000,false);}
    // The rest. The sound is as long as the recording then.
    QByteArray end(qint64 us) {return settle(us*rate/1000000,true);}
    qint64 length() const {return written;} // In samples.
private:
    struct Piece {QByteArray pcm;qint64 at;};
    QByteArray settle(qint64 until,bool all);
    void quiet(QByteArray &out,qint64 samples);
    std::deque<Piece> waiting;
    qint64 written=0;
    double drift=0;     // How far the sound is behind its place, over a few seconds.
    bool silent=true;   // It ended with silence, so the next piece can go exactly where it belongs.
};
// Records one display and what the other computer plays, or one of them. The
// pictures are the shared ones of the viewer. Everything else happens on this
// thread, which takes the newest picture when it is ready for one. Pictures
// that come faster are left out, and the time of the others stays right.
class Recorder final : public QThread {
    Q_OBJECT
public:
    struct Plan {
        QString path;          // Its ending may change with the format.
        MovieFile::Kind kind=MovieFile::Kind::MP4;
        bool pictures=true,sound=false;
        qint64 least=512LL<<20,scarce=2LL<<30; // Free space at which it ends, and warns once.
        // The thread looks around at least twice a second. If it did not for so
        // many microseconds, the computer slept or this program stood still.
        qint64 pause=10000000;
        std::function<qint64(const QString &folder)> room; // Free space there. Tests replace it.
    };
    struct Pointer {QPoint at{-1,-1};QImage image;QPoint hot;};
    explicit Recorder(Plan plan);
    ~Recorder() override; // Completes the file first.
    // From any thread. Nothing of these waits for the file.
    void picture(const Picture &picture);
    void sound(const QByteArray &pcm);
    void pointer(const Pointer &pointer); // For pictures that leave it out.
    void end();                           // done() follows once the file is complete.
    // What came of it. Complete once done() arrives or wait() returns.
    struct Result {bool saved=false;QString path;MovieFile::Kind kind=MovieFile::Kind::MP4;QString message;QStringList paths;};
    Result result() const {std::lock_guard lock(mutex);return outcome;}
    QString path() const {std::lock_guard lock(mutex);return outcome.path;}
    qint64 begun() const {std::lock_guard lock(mutex);return zero;} // As micros(). Zero before the first picture.
    bool ending() const {std::lock_guard lock(mutex);return stopping;}
signals:
    void started(const QString &coding,QSize size);
    void notice(const QString &message);
    void done();
private:
    void run() override;
    void work();
    bool open(const Picture &first);
    bool show(const Picture &picture,qint64 us);
    void draw(const Picture &picture);
    void place(const QImage &image,QRect news);
    bool compose(qint64 us);
    bool hear(qint64 us,bool all=false); // The sound up to then, into the file.
    bool cope();             // After a failure: whether another file goes on.
    QString stuck() const;   // Why none does.
    void finish(qint64 us);
    void look();             // At the disk.
    void conclude(const QString &why); // It ends by itself.
    const Plan plan;
    mutable std::mutex mutex;
    std::condition_variable wake;
    // Shared with the threads that feed it.
    Picture next;
    bool fresh=false,moved=false,stopping=false;
    qint64 stoppedAt=0,zero=0;
    Pointer point;
    std::deque<std::pair<QByteArray,qint64>> arrived;
    Result outcome;
    // Its own.
    std::unique_ptr<MovieFile> file;
    MovieFile::Kind kind;
    SoundLine line;
    QImage canvas;
    QImage copied;           // The display, where the canvas is smaller.
    QSize shown;             // Of the display, as it lies on the canvas.
    std::weak_ptr<Surface> surface;
    quint64 seen=0;
    Pointer arrow;           // As drawn last.
    Picture held;            // The last picture,
    bool plain=false;        // and whether it went to the file without the canvas.
    QHash<QByteArray,int> failed; // Encoders. See MovieFile::Plan.
    qint64 lastUs=-1,syncedAt=0,lookedAt=0,fileAt=0;
    int files=0;
    bool warned=false;
};
// A pointer to draw where only the kind of the host's pointer is known.
QImage pointerPicture(int system,QPoint *hot);
}
