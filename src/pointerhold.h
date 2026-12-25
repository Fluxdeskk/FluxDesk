#pragma once
#include <QtGlobal>

namespace flux {
// What a program does with the pointer of a computer.
enum class PointerState { Shown, Hidden, Held };
// Tells a program that holds the pointer, such as a game that turns the view
// with the mouse, from one that only hides it while someone types or watches a
// film. With the latter, the pointer comes back as soon as the mouse moves, but
// on a busy computer that can take a while. Taking the mouse of the viewer away
// too early would leave a person without any pointer, so without other signs of
// holding it, a program has to keep it hidden through a long movement.
class PointerHold {
public:
    // `moves` counts the motion passed on so far. True if the answer changed.
    bool update(PointerState state,quint32 moves,qint64 now) {
        if (state==PointerState::Shown) {
            away=false;
            return holding && !(holding=false);
        }
        if (!away) {away=true;seen=moves;since=0;}
        if (holding || moves==seen) return false;
        if (!since) since=now;
        const bool sure=state==PointerState::Held;
        return holding=moves-seen>=(sure?3u:40u) && now-since>=(sure?80000:900000);
    }
    bool held() const {return holding;}
private:
    bool away=false,holding=false;
    quint32 seen=0;
    qint64 since=0;
};
// Programs also hide the pointer while someone types, so that it does not cover
// the text. A visitor only notices that it is gone. For them it stays, unless
// the program still hides it once the mouse has moved, as a game does.
class TypingPointer {
public:
    // Whether a pointer that is hidden there now counts as shown. `typed` is
    // when the viewer last used a key, and `moves` counts its motions so far.
    bool keep(bool hidden,qint64 typed,quint32 moves,qint64 now) {
        if (!hidden) {away=false;return false;}
        if (!away) {away=true;typing=typed && now-typed<1200000;seen=moves;since=0;}
        if (typing && moves!=seen) {
            if (!since) since=now;
            // It comes back with the mouse, but a busy computer takes a while.
            else if (now-since>600000) typing=false;
        }
        return typing;
    }
private:
    bool away=false,typing=false;
    quint32 seen=0;
    qint64 since=0;
};
}
