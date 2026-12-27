#pragma once
// The viewer's camera, for programs on the host.
//
// Pictures travel as Weave, which both editions and phones have, one packet
// for each picture and never more than the connection takes. The host confirms
// each one. The viewer opens its camera only while a program on the host uses
// the virtual one, and closes it again afterwards.
#include "virtualcam.h"
#include <QByteArray>
#include <QObject>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace flux {
struct Config;
// Whoever may use the mouse and keyboard here may also lend programs here a
// camera and a microphone, unless someone turned that off. Neither tells them
// anything about this computer. For computers that come without asking.
namespace lending {
bool wanted();
void setWanted(bool on);
void allow(Config &cfg,bool on=wanted());
}
namespace webcam {
// First byte of a small message. Pictures come in messages of their own kind.
//   Share  viewer to host: 1 or 0
//   Ack    host to viewer: stream (2 bytes), number (4 bytes)
//   State  host to viewer: Status
enum Op : quint8 { Share=1, Ack, State };
enum class Status : quint8 {
    Off,      // Not shared.
    Ready,    // Programs there can choose it. None uses it now.
    InUse,    // A program there wants pictures.
    Asking,   // Someone there has to approve it once.
    Declined, // That did not happen.
    Failed,   // It cannot be made there.
    Revoked,  // The host took the permission back.
};
// A picture: stream, width, height (2 bytes each), number (4), flags (1), Weave.
constexpr int head=11,most=32000;
enum Flag : quint8 { First=1 };
// Largest size within a box that keeps the shape, with even sides.
QSize fit(QSize picture,QSize box);
}

// On the viewer. Every function may be called from any thread.
class WebcamSender final : public QObject {
    Q_OBJECT
public:
    // Works a picture out only when there is room to send it.
    using Frame=std::function<QImage()>;
    WebcamSender();
    ~WebcamSender() override;
    // The newest picture replaces one that still waits.
    void offer(Frame frame);
    void acknowledge(quint16 stream,quint32 number);
    // A packet did not go out, so the host's picture is out of step.
    void lost();
    // Bytes a second it currently aims for.
    int rate() const;
signals:
    void packet(QByteArray message);
private:
    void run();
    bool room() const;
    struct Flight {quint32 number;qint64 at;int bytes;bool full;};
    mutable std::mutex guard;
    std::condition_variable wake;
    Frame waiting;
    std::deque<Flight> flights;
    struct Arrival {qint64 at;int bytes;};
    std::deque<Arrival> arrivals;   // Of the last moment, to see what gets through.
    quint16 stream=0;
    double speed=400000,before=0;   // What it was before it last slowed down.
    int late=0;                     // Answers in a row that took too long.
    qint64 best=0,slowedAt=0,quickenedAt=0,smallSince=0,largeSince=0;
    int bytesOut=0;
    bool stopping=false,restart=true,reduced=false; // Not "small", which Windows' headers replace.
    std::thread worker;
};

// On the host. Its thread owns the virtual camera.
class WebcamReceiver final : public QObject {
    Q_OBJECT
public:
    WebcamReceiver();
    ~WebcamReceiver() override;
    void share(bool on);
    // False for a message that no viewer sends.
    bool receive(QByteArray message);
signals:
    void acknowledge(quint16 stream,quint32 number);
    void status(flux::webcam::Status now);
private:
    void run();
    std::mutex guard;
    std::condition_variable wake;
    std::deque<QByteArray> packets;
    qsizetype held=0;
    bool shared=false,stopping=false;
    std::thread worker;
};
}
Q_DECLARE_METATYPE(flux::webcam::Status)
