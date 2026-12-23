#pragma once
// The viewer's pen as a tablet that programs on a Mac can read. Proximity
// events say which end of the pen is near. Mouse events of the tablet kind
// carry pressure, tilt and rotation.
#include "model.h"
#include <CoreGraphics/CoreGraphics.h>
#include <mutex>
#include <vector>

namespace flux {
struct TabletStep {
    enum Kind : quint8 { Enter, Leave, Hover, Down, Drag, Up };
    Kind kind=Hover;
    bool eraser=false;
    bool right=false; // A contact that began with the barrel button held is a right click.
    CGPoint at{};
    // As macOS reports them: 0 to 1, -1 to 1 with 1 for 60 degrees, and
    // degrees counterclockwise.
    double pressure=0,tiltX=0,tiltY=0,rotation=0;
    int buttons=0;    // The tip, then the barrel button.
};
// Like Windows Ink, a tip cannot arrive already touching, and one end of the
// pen leaves before the other arrives.
class TabletPen {
public:
    std::vector<TabletStep> move(CGPoint at,const PenState &now);
    std::vector<TabletStep> lift();
private:
    TabletStep step(TabletStep::Kind kind,const PenState &state) const;
    void leave(std::vector<TabletStep> &steps);
    std::mutex guard;
    PenState last;
    CGPoint at{};
    bool right=false;
};
// The event for one step, of which click in a row. The caller posts and releases it.
CGEventRef tabletEvent(const TabletStep &step,int clicks=1);
}
