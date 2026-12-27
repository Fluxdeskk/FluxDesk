#pragma once
// Privacy mode on macOS, and what it needs from the rest of FluxDesk: input
// that FluxDesk injects passes, and screen capture leaves the cover out.
// Plain C++ on CoreGraphics types, so that tests can drive it with fakes.
#include "privacy.h"
#include <CoreGraphics/CoreGraphics.h>
#include <QSet>
#include <atomic>
#include <mutex>
#include <vector>

namespace flux {
// Marks every event that FluxDesk injects, so that the cover can tell them
// from the keyboard and mouse at this Mac. Random for each run.
quint64 injectionTag();
// Windows of this process that its own screen capture leaves out, such as the
// cover. A cover stays clear until every capture has its windows out.
class HiddenWindows {
public:
    struct List {quint64 version=0;std::vector<uint32_t> windows;};
    struct Capture {
        std::function<void()> refresh; // Any thread. Leaves out now() and then sets `applied`.
        std::atomic<quint64> applied{0};
    };
    static List now();
    static void follow(const std::shared_ptr<Capture> &capture); // While it lives.
    static quint64 publish(const void *owner,std::vector<uint32_t> windows);
    static bool everywhere(quint64 version);
};
// Decides which events reach this Mac while it is covered.
class Gate {
public:
    static constexpr qint64 holdToEnd=3000000; // Escape, in microseconds, as on Windows.
    // What people here hold down as the cover goes up. Letting go of it passes.
    void begin(QSet<int> keys,quint32 buttons,CGEventFlags flags,CGPoint at);
    bool pass(CGEventType type,CGEventRef event,qint64 now);
    qint64 escape=0;  // Since when someone here holds Escape, or zero.
    CGPoint anchor{}; // Where FluxDesk last put the pointer.
private:
    QSet<int> keys;
    quint32 buttons=0;
    CGEventFlags flags=0;
};
// What a cover is made of. Tests replace it, so that nothing needs a display.
struct CurtainParts {
    virtual ~CurtainParts()=default;
    virtual bool allowed()=0;           // Accessibility and Screen Recording.
    virtual bool block(Gate *gate)=0;   // Holds back input here from now on.
    virtual bool blocking()=0;          // Still does, with permission.
    virtual void unblock()=0;
    virtual void show()=0;              // Clear windows over every display, soon.
    virtual std::vector<uint32_t> windows()=0;
    // These windows black, or with their notice. Seconds left while Escape is held, or zero.
    virtual void dark(const std::vector<uint32_t> &windows,int countdown)=0;
    virtual void hide()=0;
    virtual void lock(int attempt)=0;
    virtual bool locked()=0;
};
// One cover from start to end. step() runs on the cover's own thread.
class Curtain {
public:
    Curtain(std::unique_ptr<CurtainParts> parts,std::function<void(Cover::Event)> tell,Cover::Style style=Cover::Dark);
    ~Curtain();
    void lock(); // Any thread. Locks this Mac before the cover lifts.
    void lift(); // Any thread. Nothing is told after this.
    bool step(qint64 now); // False once it is gone.
    Gate gate;
private:
    void say(Cover::Event event);
    bool end(Cover::Event event);
    void takeDown();
    std::unique_ptr<CurtainParts> parts;
    const Cover::Style style;
    std::mutex telling;
    std::function<void(Cover::Event)> tell;
    std::atomic_bool lifting{false},locking{false};
    std::atomic_int attempts{0};
    bool started=false,up=false,clearing=false,ending=false,gone=false;
    std::vector<uint32_t> shown;
    quint64 version=0;
    qint64 deadline=0,checked=0,endBy=0,tried=0,painted=0;
    int countdown=-1;
};
// The name of the viewer as people here see it, without control characters.
QString coverName(const QString &who);
}
