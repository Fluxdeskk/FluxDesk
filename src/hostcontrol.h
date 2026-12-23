#pragma once
#include "model.h"
#include "arrange.h"
#include <array>
#include <atomic>
#include <mutex>
#include <optional>

// What a viewer may ask of the host computer itself: another resolution for a
// display, a restart or shutdown, and coming back after a lost connection.
// The person there agrees to each request. The platform parts sit behind
// these interfaces, so tests use made-up displays and never switch anything.
namespace flux {
struct DisplayMode {
    QSize pixels;      // What capture sees.
    int refresh=0;     // Hundredths of a hertz. Zero if the display doesn't say.
    bool scaled=false; // HiDPI: as large as half the pixels, and sharper.
    bool operator==(const DisplayMode &) const=default;
    bool valid() const {return supported(pixels) && refresh>=0 && refresh<=100000;}
};
QString describe(const DisplayMode &mode);
// "Match my window": the mode that fills `area` best without being cut off,
// keeping HiDPI and the refresh rate of `current` where possible. -1 if none.
int closestMode(const QVector<DisplayMode> &modes,QSize area,const DisplayMode &current);
class Resolutions : public std::enable_shared_from_this<Resolutions> {
public:
    virtual ~Resolutions()=default;
    // What a display can show. `current` is the index of the mode it shows, or
    // -1. Empty if its mode cannot change. Any thread.
    virtual QVector<DisplayMode> modes(const Display &display,int &current)=0;
    // Changes it now. The main thread only.
    virtual bool set(const Display &display,const DisplayMode &mode)=0;
    virtual QVector<Display> displays()=0;
    // Changes it on the main thread, waits until the display reports its new
    // size, then calls `done` with all displays, or with none if it failed.
    virtual void apply(const Display &display,const DisplayMode &mode,std::function<void(QVector<Display>)> done);
};
// This computer's, or null where modes cannot change, as on Wayland.
std::shared_ptr<Resolutions> resolutions();
// A mode is written down before a session changes it, so that the next start
// puts it back if the app ended without doing so.
namespace ModeRecord {
struct Entry {QString display,hardware;DisplayMode mode;};
void remember(const Display &display,const DisplayMode &original);
void forget(const QString &display);
QList<Entry> entries();
// Puts back every recorded mode of a display that is still there. Returns how
// many it put back. Call it on the main thread.
int restore(Resolutions &modes,const QVector<Display> &present);
}
enum PowerAction : quint8 { Restart=1, ShutDown=2, SafeMode=4 };
class Power {
public:
    virtual ~Power()=default;
    // The actions this computer can take now, as PowerAction bits.
    virtual int actions()=0;
    // `done` gets an empty text once it has begun, or why not. Any thread.
    virtual void act(PowerAction action,std::function<void(QString)> done)=0;
};
std::shared_ptr<Power> powerControl();
// Set once this computer begins to restart or shut down, so that the app quits
// when asked instead of waiting in the background.
bool powerStarting();
void setPowerStarting();
QString powerName(int action);

// What it takes to come back to a visit after a lost connection. The viewer
// keeps its own key and the host's. The host keeps its own key, the viewer's
// public key and the session. The secret works once.
struct Resume {
    QByteArray secret,seed,peer; // 32 bytes each. `seed` is this side's key.
    QByteArray routes;           // Host addresses on the local network, 6 bytes each.
    RelayAccess relays=RelayAccess::Disabled;
    qint64 until=0;              // micros()
    int seconds=0;
    Config cfg;                  // Host: the approved session.
    // Host: when the visit began and when the viewer last used it, micros().
    // Coming back keeps both, so that it never extends a time limit.
    qint64 started=0,active=0;
    QString name;                // Host: who the viewer is, for the notice.
    bool valid() const {return secret.size()==32 && seed.size()==32 && peer.size()==32 && until>micros();}
};
// The public key of a 32-byte key seed, as the transport uses it.
QByteArray publicKeyOf(const QByteArray &seed);
quint16 resumePort(const QByteArray &key);
QByteArray randomBytes(int size);

// Messages of the Machine kind (Link::Machine): one op byte, then fixed fields. Everything
// fits in 128 bytes, the limit of the control lane.
namespace HostWire {
enum Op : quint8 {
    // To the viewer.
    Modes=1, ModeResult, PowerOffer, PowerResult, Ticket, Layout, LayoutResult, Shell,
    // To the host.
    AskMode=17, RestoreMode, AskPower, ResumeKey, Proof, AskLayout
};
enum Answer : quint8 { Done, Restored, Declined, Failed, Busy, Unavailable, Asking };
enum ModeFlag : quint8 { Scaled=1, Current=2, Original=4 };
constexpr int modeBytes=7, modesPerPart=17, maxModes=64, maxParts=4;
QByteArray mode(const DisplayMode &m,quint8 flags=0);
std::optional<DisplayMode> readMode(const QByteArray &b,int at,quint8 *flags=nullptr);
// A list in parts: op, display, part, parts, then the modes.
QList<QByteArray> modeList(int display,const QVector<DisplayMode> &modes,int current,int original);
struct Part {int display=-1,part=0,parts=0;QVector<DisplayMode> modes;int current=-1,original=-1;};
std::optional<Part> readPart(const QByteArray &b);
// Keeps the first ones that can be shared, without repeats, at most maxModes.
QVector<DisplayMode> usable(const QVector<DisplayMode> &modes,int &current);
QByteArray ticket(int seconds,const QByteArray &secret,const QByteArray &host,const QByteArray &routes);
bool readTicket(const QByteArray &b,int &seconds,QByteArray &secret,QByteArray &host,QByteArray &routes);
QString answerText(int display,quint8 answer,const DisplayMode &mode);
// Where the displays are, in parts: op, serial, part, parts, then the number,
// position and size of each. Those that are not shared have the number 255.
// The answer names the serial and gives the new position of each, in order.
constexpr int spotBytes=9, spotsPerPart=13, maxSpots=31, layoutParts=3;
QList<QByteArray> layout(quint8 serial,const QVector<Arrange::Spot> &spots);
struct LayoutPart {quint8 serial=0;int part=0,parts=0;QVector<Arrange::Spot> spots;};
std::optional<LayoutPart> readLayout(const QByteArray &b);
QByteArray places(quint8 serial,const QVector<QPoint> &at);
bool readPlaces(const QByteArray &b,quint8 &serial,QVector<QPoint> &at);
QString layoutText(quint8 answer);
}

// Calls back into an object on its own thread, only while it exists.
struct Anchor {
    std::mutex mutex;
    QObject *owner=nullptr;
};
template<class F> void later(const std::shared_ptr<Anchor> &anchor,F f) {
    std::lock_guard lock(anchor->mutex);
    if (anchor->owner) QMetaObject::invokeMethod(anchor->owner,std::move(f),Qt::QueuedConnection);
}
// A question to the person at this computer is open, in any session. Input of
// someone elsewhere that does not pause with its session, as a browser guest's,
// waits meanwhile, so that only the person here can answer. Each question
// raises it once and lowers it once when it closes.
void hostQuestion(bool open);
bool hostQuestionOpen();
// What a Link keeps about these requests. See hostlink.cpp.
struct HostControls {
    HostControls();
    ~HostControls();
    std::shared_ptr<Anchor> anchor=std::make_shared<Anchor>();
    std::shared_ptr<Resolutions> modes;
    std::shared_ptr<Power> power;
    bool modesGranted=false,powerGranted=false; // No question for this device.
    bool withdrawn=false;                       // The host took them back.
    int actions=0;
    struct Screen {
        QVector<DisplayMode> modes;
        int current=-1;
        DisplayMode original;
        Display before;      // As it was approved.
        bool changed=false;
    };
    std::array<Screen,maxDisplays> screens;
    // One question to the person at the host at a time.
    enum class Asking { Nothing, Mode, Power } asking=Asking::Nothing;
    int display=-1,action=0;
    DisplayMode mode;
    qint64 deadline=0,patience=30000000; // Nobody answering means no.
    // Each question in a row that was not allowed doubles the wait before the
    // next one. Allowing one starts over. Read by the window that asks.
    std::atomic<int> refused{0};
    qint64 quietUntil=0;
    bool applying=false,restoreAll=false;
    // Viewer.
    struct Arriving {QVector<DisplayMode> modes;int next=0,current=-1,original=-1;};
    std::array<Arriving,maxDisplays> arriving;
    bool modesOffered=false;
    int going=0;
    // Where the displays are. See arrangelink.cpp. The host looks now and then
    // on another thread, because the system can take some time to answer.
    std::shared_ptr<Arranger> arranger;
    std::function<QVector<Display>()> look;
    bool looking=false,placing=false,recall=false;
    bool calm=false;   // No screen was coming or going at the last look.
    quint32 round=0;                 // What was looked up before a change is old.
    QVector<Display> layout;         // As the viewer was told, or as last seen.
    QVector<Arrange::Spot> spots;    // The same for the viewer. Its own while they arrive.
    quint8 layoutSerial=0;
    int nextSpots=0;
    // Coming back.
    int resumeSeconds=0;
    Resume ticket,awaiting;
    QByteArray viewerSeed,addresses; // Host: IPv4 addresses for the routes, 4 bytes each.
    bool resuming=false,resumeWithdrawn=false;
    // Host: the way to its SSH server, for a saved device. See shelldoor.h.
    QByteArray shellKey;
    QString shellAccount;
};
}
Q_DECLARE_METATYPE(flux::DisplayMode)
