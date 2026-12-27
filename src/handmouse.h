#pragma once
#include "pilot.h"
#include <memory>

// Moves the system's pointer for hand control, as if a mouse did. It carries
// no mark of a remote viewer, so the privacy cover treats it like the mouse
// here. Belongs to the thread that made it.
namespace flux {
class HandMouse {
public:
    // Whether this system lets an app move the pointer at all, and this one.
    enum class Access { Yes, Ask, Never }; // Ask: the person allows it in the system's settings.
    static Access access(bool ask=false);
    static void openSettings();
    static std::unique_ptr<HandMouse> make(); // Null where it cannot work.
    virtual ~HandMouse()=default;
    virtual std::vector<hand::Area> screens()=0;
    virtual hand::Point position()=0;
    virtual void move(hand::Point to)=0;
    // Left is 1, right is 2. `again` is the second press of a double click.
    // Fingers are slower than a mouse, so it counts as one however long the
    // first press is ago.
    virtual void button(int number,bool down,bool again=false)=0;
    virtual void wheel(double right,double down)=0; // In notches.
};
}
