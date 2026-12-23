#pragma once
#include "keymapper.h"
#include "link.h"
#include <QHash>
#include <QSet>
#include <mutex>

namespace flux {
// Each transport runs on its own thread. Serialize changes to the single
// native keyboard and pointer and track who still holds each physical key.
//
// Each display is used by one person at a time, the last one who moved,
// clicked or typed there. Different people can use different displays. The
// computer still has one pointer and one keyboard focus: what is typed goes to
// the display of the last click, and while someone holds a button or a
// modifier key, input on the other displays waits until they let go.
class SharedInput final : public std::enable_shared_from_this<SharedInput> {
public:
    explicit SharedInput(Link::InputSink output=&inject,KeyMapper::Surroundings around=KeyMapper::Surroundings::here())
        :output(std::move(output)),around(std::move(around)) {}
    // `name` is what the others see while this one uses a display. With
    // `others`, the participant can ask who else uses a display (Link::displayUsers).
    Link::InputSink participant(QString name={},std::function<QString(const Display &)> *others=nullptr);
    // Pause only for prompts that grant new access. A controlling viewer has
    // the whole desktop, so pausing for other windows would just lock it out.
    enum class Pause { Viewers, VirtualScreen, Request };
    void pause(bool paused,Pause reason=Pause::Viewers);
    // Who uses a display now, 0 for nobody. Participants count from 1.
    quint64 user(const QString &display) const;
private:
    struct Held {int code;QSet<quint64> owners;};
    void receive(quint64 peer,const Display &screen,Input event);
    void act(quint64 peer,const Display &screen,Input event);
    bool admit(quint64 peer,const Display &screen,const Input &event);
    bool holding(quint64 peer) const;
    void letGo(quint64 peer);
    mutable std::mutex mutex;
    Link::InputSink output;
    const KeyMapper::Surroundings around;
    QHash<quint64,KeyMapper> mappers; // Each person has a keyboard of their own.
    quint64 serial=0;
    QSet<Pause> pauses;
    QHash<int,Held> held;
    Display pointerDisplay;
    quint16 x=0,y=0;
    bool free=false;   // The last pointer action had no position.
    quint64 penOwner=0;
    quint8 penFlags=0;             // What the pen does now, see PenState.
    QHash<QString,quint64> users;  // Display id, and who uses it.
    QHash<quint64,QString> names;
    QString usedBy(quint64 peer,const Display &screen) const;
    // The display of the last click, and who clicked there. Typing goes to
    // that window until someone clicks another one, whoever looks away.
    QString focus;
    quint64 focusOwner=0;
};
}
