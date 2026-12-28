#pragma once
#include <QtGlobal>

namespace flux {
// Whether a capture that says nothing is dead. macOS reports many times a
// second, also that nothing changed, but not for a display on which nothing
// has moved for some seconds, and a virtual one is often like that for hours.
// A single picture of such a display wakes it, and a capture that lives
// reports that. Only one that says nothing even then has to start again, as
// that takes a moment and shows. All times are in microseconds.
class Stillness {
public:
    enum class Step { Nothing, Look, Restart };
    // `heard` is when the capture reported last, with a picture or without.
    Step next(qint64 now,qint64 heard) {
        if (asked && heard>asked) {
            // It lives. A display like this one is asked less and less often.
            asked=0;
            patience=qMin(patience*2,calm);
        }
        if (asked) {
            if (now-asked<answer) return Step::Nothing;
            asked=0;
            restarted=now;
            patience=qMin(patience*2,longest);
            return Step::Restart;
        }
        if (now-heard<patience) return Step::Nothing;
        asked=now;
        return Step::Look;
    }
    // Something moves. That it shows a picture right after it was started
    // again says nothing yet.
    void picture(qint64 now) {
        if (!restarted || now-restarted>10000000) {patience=first;restarted=0;}
    }
private:
    static constexpr qint64 first=4000000,calm=16000000,longest=60000000,answer=2000000;
    qint64 asked=0,restarted=0,patience=first;
};
}
