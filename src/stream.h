#pragma once
#include "media.h"
#include "delay.h"
#include <QThread>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>

namespace weave { class HostScreen; }
namespace flux {
using CaptureFactory=decltype(&capture);
// A connection as the sender's own thread sees it.
struct Flow {
    qint64 rate=0;    // Bytes per second it carries, or zero if unknown.
    qint64 waiting=0; // Bytes handed over that have not left this computer.
};
class Pipe {
public:
    virtual ~Pipe()=default;
    virtual Flow flow() const=0;
    // Pictures of this display go before those of the others now.
    virtual void prefer(int) {}
    // For the log, once the session is over.
    virtual QString summary() const {return {};}
    std::atomic<qint64> passing{0};   // Emitted, but not yet handed over.
    std::atomic<quint32> inputs{0};   // Key presses handled so far.
    std::atomic<qint64> typedAt{0};   // When the last one was a key.
    std::atomic<int> pointer{-1};     // Display and position of the last other one.
    // The display that is worked on, and since when nobody did. The others
    // share the connection with it, and their pictures can wait a moment.
    std::atomic<int> worked{-1};
    std::atomic<qint64> workedAt{0};
    bool elsewhere(int display) const {
        const int here=worked;
        return here>=0 && here!=display && micros()-workedAt.load()<1500000;
    }
};
std::unique_ptr<Capture> markedCapture(std::unique_ptr<Capture> source,QString text);
class Sender final : public QThread {
    Q_OBJECT
public:
    Sender(Config c,int index,Sound audio,CaptureFactory source,std::shared_ptr<Pipe> pipe={});
    ~Sender() override;
    Report ack(quint32 seq,int viewerUs);
    void path(int rttUs,bool changed);
    void setFrameRate(int fps);
    // Off once the viewer draws the pointer itself. From any thread.
    void drawPointer(bool on) {pointerDrawn=on;}
    void stop();
    // Opens the capture, but waits with the first picture for release(), as it
    // is not known yet what the viewer wants it to be like.
    void hold() {held=true;}
    bool release(const Config &agreed); // False if it had failed by then.
    bool failed();
    // The viewer understands Weave 2.
    void upgrade();
    // Whether the viewer shows HDR, used while the display here does, Studio as
    // H.265 4:4:4, and Weave 2 in the newer way, which has to be known at the
    // start. And what it shows in Motion.
    void deepen(bool on,bool hevc444,bool finer,Encoder::Shows shows={});
signals:
    void packet(flux::Packet data,QString name);
    void failure(QString reason);
private:
    std::atomic_bool pointerDrawn{true};
    void run() override;
    void work();
    void fail(const QString &why);
    void live(Capture &src,weave::HostScreen &screen,QSize size,struct Pacer &pacer);
    Flow measure() const;
    Config cfg;
    int index;
    Sound audio;
    CaptureFactory source;
    std::mutex mutex;
    std::condition_variable wake;
    quint32 sent = 0, confirmed = 0;
    bool internet = false;
    int frameRate;
    qint64 rateChangedAt=0;
    DelayBudget delay;
    qsizetype bytesInFlight = 0;
    std::deque<Delivery> inFlight;
    bool stopping = false;
    bool held = false,broken = false;
    bool upgraded = false;
    bool finer = false;    // The newer way of Weave 2, once the viewer said so.
    bool deep = false, deepKnown = false, hevc444 = false;
    Encoder::Shows shown;
    std::shared_ptr<Pipe> pipe;
    qint64 localRate = 0;
};
class Receiver final : public QThread {
    Q_OBJECT
public:
    explicit Receiver(QSize size,int maxFrames=2,bool weave=false);
    ~Receiver() override;
    bool push(Packet pkt);
    void stop();
signals:
    void picture(flux::Picture data);
    // This computer turned out not to decode it. Pictures of it come out as
    // missing, until the host sends something else.
    void unable(flux::Codec codec);
    void failure(QString reason);
private:
    void run() override;
    QSize size;
    size_t capacity;
    bool weave;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Packet> queue;
    bool stopping = false;
};
}
