#pragma once
#include "model.h"
#include <optional>

// Where the displays of a computer are on its desktop: following them when
// someone arranges them, and arranging them from the viewer. The rules are
// plain geometry, so tests need no displays.
namespace flux {
namespace Arrange {
// A display as the viewer knows it. One that is not shared has no number.
struct Spot {
    int display=-1;
    QRect area;
    bool operator==(const Spot &) const=default;
};
// They meet at an edge or a corner, as systems accept it.
bool touching(const QRect &a,const QRect &b);
// No two overlap, and all hang together.
bool fits(const QVector<QRect> &areas);
// Moves displays as little as it takes until they fit. The one at `moved` was
// just put somewhere and goes to the nearest free edge. Without one, the first
// stays. Those that still hang together stay where they are.
QVector<QRect> settle(QVector<QRect> areas,int moved=-1);
// The same arrangement with this one at 0,0, which makes it the main display.
QVector<QRect> around(QVector<QRect> areas,int main);
// Where another display goes: right of all others, level with the last one.
QPoint beside(const QVector<Display> &displays);
// Where a pointer is that left display `from` while it holds a button. `at` is
// on the desktop, beyond that display. Displays in `open` can be entered. At
// any other edge it stops, as it does there.
struct Landing {int display=-1;QPoint at;};
Landing land(const QVector<Spot> &spots,int from,QPoint at,const QVector<int> &open);

// The display that a pointer gets to beyond an edge of another, and where along
// its own edge, from 0 to 1. `push` says which edge: one step to a side. `part`
// is where along it the pointer left. Displays need not touch: whatever lies
// next in that direction counts. Those in `closed` cannot be entered.
struct Door {int to=-1;double along=0;};
Door beyond(const QVector<QRect> &areas,int from,QPoint push,double part,const QVector<int> &closed={});
// How far to move some displays together, as little as it takes, until they
// touch the others and cover none.
QPoint dock(const QVector<QRect> &some,const QVector<QRect> &others);
// The same displays as a computer accepts them: joined, whatever lay between
// them, and with this one at 0,0.
QVector<QRect> joined(const QVector<QRect> &areas,int main);

// What someone chose for a set of displays with a virtual screen among them.
// The system forgets it with the screen, so it is kept here.
void remember(const QVector<Display> &displays);
// The same displays at the remembered places, or nothing if there are none, if
// they are there already or if the sizes no longer fit.
QVector<Display> recall(const QVector<Display> &displays);
}

// Changes the arrangement of this computer. A platform part, so tests use
// made-up displays and never move any.
class Arranger {
public:
    virtual ~Arranger()=default;
    virtual QVector<Display> displays()=0;
    // Moves each display to its bounds, all at once. Not on the main thread.
    virtual bool place(const QVector<Display> &wanted)=0;
    // Does that and waits until the system shows it. Gives the displays as
    // they are then, or none if the system refused.
    QVector<Display> arrange(const QVector<Display> &wanted);
};
// This computer's, or null where it cannot be changed, as on Linux.
std::shared_ptr<Arranger> arranger();
}
Q_DECLARE_METATYPE(flux::Arrange::Spot)
