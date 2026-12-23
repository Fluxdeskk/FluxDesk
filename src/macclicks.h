#pragma once
// Which click in a row a press is. Windows and X11 count for themselves, but a
// Mac leaves it to whoever makes the events. Without the count, two quick
// clicks stay two single ones and Finder opens nothing.
#include <CoreGraphics/CoreGraphics.h>
#include <cmath>
#include <cstdint>

namespace flux {
class ClickCounter {
public:
    // Milliseconds and points. The next click comes `within` this time of the
    // one before and in `reach` of it, with the same button.
    int press(int button,CGPoint at,int64_t now,int64_t within,double reach) {
        const bool next=clicks && button==last && now-when<=within && std::hypot(at.x-where.x,at.y-where.y)<=reach;
        clicks=next?clicks+1:1;
        last=button;where=at;when=now;
        return clicks;
    }
    // Of the last press. Its release and a drag belong to the same click.
    int count() const {return clicks?clicks:1;}
private:
    int clicks=0,last=0;
    CGPoint where{};
    int64_t when=0;
};
// The event for a button from 1 on. The caller posts and releases it.
inline CGEventRef clickEvent(int button,bool down,CGPoint at,int clicks) {
    static constexpr CGEventType types[][2]{{kCGEventLeftMouseUp,kCGEventLeftMouseDown},
        {kCGEventRightMouseUp,kCGEventRightMouseDown},{kCGEventOtherMouseUp,kCGEventOtherMouseDown}};
    auto event=CGEventCreateMouseEvent(nullptr,types[button<3?button-1:2][down],at,CGMouseButton(button-1));
    if (event) CGEventSetIntegerValueField(event,kCGMouseEventClickState,clicks);
    return event;
}
}
