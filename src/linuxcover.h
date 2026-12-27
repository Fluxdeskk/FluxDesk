#pragma once
// Privacy mode and the block of the keyboard and mouse on Linux, see privacy.h.
// The displays go dark behind the picture: their lookup tables make every
// color black, so that viewers still see everything. The kernel, or the X
// server, holds back the devices of the people here, and lets go of them by
// itself if this program ends. What stays dark after a crash, a second process
// puts back. See coverparts.h.
#include "privacy.h"
#include <QJsonObject>
#include <atomic>
#include <mutex>
#include <optional>

namespace flux {
constexpr qint64 holdToEnd=3000000; // Escape, in microseconds, as everywhere.
// Keeps the devices of the people here from everything else.
class Hold {
public:
    virtual ~Hold()=default;               // Lets go of them.
    virtual bool pressed() {return false;} // Something is held down right now.
    virtual bool begin(QString *why)=0;
    virtual bool step()=0;                 // Often. Also takes devices that are new. False once one gets through.
    qint64 escape=0;  // Since when someone here holds Escape, or zero.
    qint64 touched=0; // When someone here last pressed something.
    bool ended=false; // Escape was held long enough, and the holder let go already.
};
// Makes the displays dark for the people in front of them.
class Shade {
public:
    virtual ~Shade()=default;              // Lifts it, if nobody did.
    virtual bool lift()=0;                 // Puts everything back. False if something is still dark.
    virtual QJsonObject before()=0;        // How it is before begin(), for whoever puts it back after a crash.
    virtual bool begin(QString *why)=0;
    virtual bool step()=0;                 // Often. Also darkens displays that are new. False once one stays bright.
    virtual void peek(bool on)=0;          // Bright for a moment, while a notice hides everything.
};
// Tells the people here what is going on.
class Sign {
public:
    virtual ~Sign()=default;
    // All of the displays or a small part of them. Seconds left while Escape is held, or zero.
    virtual bool show(bool everything,int countdown)=0; // True once it hides everything on the monitors themselves.
    virtual qint64 reading() const {return 2000000;}    // How long it stays before the displays go dark.
    virtual void hide()=0;
};
// The process that brings the light back if this one cannot. It does so when this
// goes before `done`.
struct Keeper {
    bool done=false; // Everything is bright again.
    virtual ~Keeper()=default;
};
struct CoverParts {
    std::function<bool()> turn; // Whether the cover before this one has let go of everything.
    std::function<bool(CoverParts &parts,QString *why)> prepare; // Finds out what this desktop has, once it is its turn.
    std::function<std::unique_ptr<Hold>()> hold;
    std::function<std::unique_ptr<Shade>()> shade;
    std::function<std::unique_ptr<Sign>()> sign;
    std::function<void()> lock;
    std::function<bool()> locked;
    // Looks after `before` until it is gone. Without it nothing goes dark.
    std::function<std::shared_ptr<Keeper>(const QJsonObject &before)> guard;
};
// One cover from start to end. step() runs on the cover's own thread.
class LinuxCurtain {
public:
    LinuxCurtain(CoverParts parts,std::function<void(Cover::Event)> tell,Cover::Style style);
    ~LinuxCurtain();
    void lock(); // Any thread. Locks this computer before the cover lifts.
    void lift(); // Any thread. Nothing is told after this.
    bool step(qint64 now); // False once it is gone.
private:
    void say(Cover::Event event);
    bool end(Cover::Event event);
    void leave(qint64 now); // Locks this computer first.
    bool down();
    CoverParts parts;
    const Cover::Style style;
    std::mutex telling;
    std::function<void(Cover::Event)> tell;
    std::atomic_bool lifting{false},locking{false};
    std::unique_ptr<Hold> hold;
    std::unique_ptr<Shade> shade;
    std::unique_ptr<Sign> sign;
    std::shared_ptr<Keeper> guard;
    enum { Waiting, Reading, Up, Ending, Gone } stage=Waiting;
    qint64 asked=0,begun=0,until=0,tried=0,endBy=0,shownAt=0,shownUntil=0,again=0;
    int attempts=0,countdown=0;
    bool seen=false; // The sign hides everything now, and the displays are bright.
};
// What this desktop has for it. `why` says what is missing.
bool coverPossible(Cover::Style style,QString *why=nullptr);
bool coverNeedsSetup(Cover::Style style); // Only the service from before sign-in is missing, and this system can have it.
std::optional<CoverParts> coverParts(const QString &who,Cover::Style style,QString *why=nullptr);
}
