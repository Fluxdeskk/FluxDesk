#pragma once
#include "virtualscreen.h"
#include <QObject>
#include <QThread>
#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>

namespace flux {
constexpr int maxPads = 4;
// One controller in the terms of an Xbox 360 pad, which every game knows.
struct PadState {
    enum Button : quint16 {
        Up=1, Down=2, Left=4, Right=8, Start=0x10, Back=0x20, LeftStick=0x40, RightStick=0x80,
        LeftShoulder=0x100, RightShoulder=0x200, Guide=0x400, A=0x1000, B=0x2000, X=0x4000, Y=0x8000
    };
    quint16 buttons=0;
    quint8 left=0,right=0;                      // Triggers.
    qint16 leftX=0,leftY=0,rightX=0,rightY=0;   // Up and right are positive.
    bool operator==(const PadState &) const=default;
};
// A message about one controller, and back. Empty or false if it is damaged.
QByteArray packPad(int index,bool connected,const PadState &state);
bool unpackPad(const QByteArray &data,int &index,bool &connected,PadState &state);

// Controllers that programs on this computer see as if they were plugged in.
class VirtualPads {
public:
    using Rumble=std::function<void(int index,quint8 strong,quint8 weak)>;
    virtual ~VirtualPads()=default;
    // Returns at once. The controller appears or disappears in a moment.
    virtual void set(int index,bool connected,const PadState &state)=0;
};
// `rumble` may be called from any thread until the object is gone.
using PadFactory=std::function<std::unique_ptr<VirtualPads>(VirtualPads::Rumble rumble)>;
std::unique_ptr<VirtualPads> createVirtualPads(VirtualPads::Rumble rumble);
bool padsSupported();   // This system can have virtual controllers.
QString padsUnsupported(); // Why it cannot, for the person here. Empty if it can.
bool padsReady();       // It can right now, without setting anything up.
// What virtual controllers plug into. Windows needs a signed driver for it,
// which exists while the lease does. Blocks for some seconds. Without `ask`,
// fails rather than show a prompt.
struct PadBus {
    bool ready=false;
    std::shared_ptr<void> lease;
    QString error;
};
PadBus openPadBus(bool ask,const CancelScreen &cancelled);

// Reads one kind of controller. Runs on the thread of the reader.
class PadSource {
public:
    struct Pad {bool connected=false;PadState state;};
    virtual ~PadSource()=default;
    // Up to four controllers, each in the same place for as long as it stays.
    virtual void poll(std::array<Pad,maxPads> &pads)=0;
    virtual void rumble(int index,quint8 strong,quint8 weak)=0;
};
std::vector<std::unique_ptr<PadSource>> padSources();

// The controllers of the person here. They are only read while `active`, so
// that a game on this computer isn't played along.
class PadReader final : public QThread {
    Q_OBJECT
public:
    explicit PadReader(QObject *parent=nullptr);
    ~PadReader() override;
    void setActive(bool on);
    void rumble(int index,quint8 strong,quint8 weak);
signals:
    void changed(int index,bool connected,flux::PadState state);
private:
    void run() override;
    std::mutex mutex;
    std::condition_variable wake;
    bool active=false,stopping=false;
    struct Motors {quint8 strong=0,weak=0;bool changed=false;};
    using Clock=std::chrono::steady_clock;
    std::array<Motors,maxPads> motors;
};
// The state in a report of a DualShock 4 or DualSense. `wireless` reports have
// other layouts. False if this is another kind of report.
bool parsePlayStation(quint16 product,bool wireless,QByteArrayView report,PadState &state);
}
Q_DECLARE_METATYPE(flux::PadState)
