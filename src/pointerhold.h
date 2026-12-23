#pragma once
#include <QtGlobal>

namespace flux {
// Tells a program that holds the pointer, such as a game that turns the view
// with the mouse, from one that only hides it while someone types or watches a
// film. With the latter, the pointer comes back as soon as the mouse moves.
class PointerHold {
public:
    // `moves` counts the motion passed on so far. True if the answer changed.
    bool update(bool hidden,quint32 moves,qint64 now) {
        if (!hidden) {
            away=false;
            return holding && !(holding=false);
        }
        if (!away) {away=true;seen=moves;since=0;}
        if (holding || moves==seen) return false;
        if (!since) since=now;
        return holding=moves-seen>=3 && now-since>=80000;
    }
    bool held() const {return holding;}
private:
    bool away=false,holding=false;
    quint32 seen=0;
    qint64 since=0;
};
}
