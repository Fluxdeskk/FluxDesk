#include "macpen.h"
#include <IOKit/hidsystem/IOLLEvent.h>
#include <algorithm>

namespace flux {
namespace {
// Programs match the points to the proximity event by this number. Real
// tablets get small numbers from the system.
constexpr int64_t penDevice=0x464C5558;
// Programs written for Wacom tablets read the type of pen from these. 0x804
// is a stylus that also turns.
constexpr int64_t stylusType=0x804;
constexpr int64_t abilities=NX_TABLET_CAPABILITY_DEVICEIDMASK|NX_TABLET_CAPABILITY_ABSXMASK|NX_TABLET_CAPABILITY_ABSYMASK|
    NX_TABLET_CAPABILITY_BUTTONSMASK|NX_TABLET_CAPABILITY_TILTXMASK|NX_TABLET_CAPABILITY_TILTYMASK|
    NX_TABLET_CAPABILITY_PRESSUREMASK|NX_TABLET_CAPABILITY_ROTATIONMASK;
}
TabletStep TabletPen::step(TabletStep::Kind kind,const PenState &s) const {
    TabletStep t;
    t.kind=kind;t.eraser=s.flags&PenState::Eraser;t.right=right;t.at=at;
    const bool touching=(s.flags&PenState::Near) && (s.flags&PenState::Touching);
    t.pressure=touching?s.pressure/65535.:0;
    // Qt and Chromium read these back with 60 and 90 degrees for 1, and
    // count y up the screen. FluxDesk viewers measure with Qt.
    t.tiltX=std::clamp(s.tiltX/60.,-1.,1.);
    t.tiltY=std::clamp(-s.tiltY/60.,-1.,1.);
    t.rotation=s.rotation%360?360-s.rotation%360:0;
    t.buttons=(touching?NX_TABLET_BUTTON_PENTIPMASK:0)|(s.flags&PenState::Barrel?NX_TABLET_BUTTON_PENLOWERSIDEMASK:0);
    return t;
}
void TabletPen::leave(std::vector<TabletStep> &steps) {
    if (last.flags&PenState::Touching) {
        auto above=last;
        above.flags&=~PenState::Touching;above.pressure=0;
        steps.push_back(step(TabletStep::Up,above));
    }
    steps.push_back(step(TabletStep::Leave,last));
    last={};right=false;
}
std::vector<TabletStep> TabletPen::move(CGPoint point,const PenState &now) {
    std::lock_guard lock(guard);
    std::vector<TabletStep> steps;
    const bool near_=now.flags&PenState::Near;
    if ((last.flags&PenState::Near) && (!near_ || ((last.flags^now.flags)&PenState::Eraser))) leave(steps);
    at=point;
    if (!near_) return steps;
    if (!(last.flags&PenState::Near)) steps.push_back(step(TabletStep::Enter,now));
    const bool touching=now.flags&PenState::Touching,held=last.flags&PenState::Touching;
    if (touching && !held) right=now.flags&PenState::Barrel;
    steps.push_back(step(touching?(held?TabletStep::Drag:TabletStep::Down):held?TabletStep::Up:TabletStep::Hover,now));
    if (!touching) right=false;
    last=now;
    return steps;
}
std::vector<TabletStep> TabletPen::lift() {
    std::lock_guard lock(guard);
    std::vector<TabletStep> steps;
    if (last.flags&PenState::Near) leave(steps);
    return steps;
}
CGEventRef tabletEvent(const TabletStep &s,int clicks) {
    if (s.kind==TabletStep::Enter || s.kind==TabletStep::Leave) {
        auto e=CGEventCreate(nullptr);
        if (!e) return nullptr;
        CGEventSetType(e,kCGEventTabletProximity);
        CGEventSetLocation(e,s.at);
        CGEventSetIntegerValueField(e,kCGTabletProximityEventEnterProximity,s.kind==TabletStep::Enter);
        CGEventSetIntegerValueField(e,kCGTabletProximityEventPointerType,s.eraser?NX_TABLET_POINTER_ERASER:NX_TABLET_POINTER_PEN);
        CGEventSetIntegerValueField(e,kCGTabletProximityEventDeviceID,penDevice);
        CGEventSetIntegerValueField(e,kCGTabletProximityEventVendorPointerType,stylusType);
        CGEventSetIntegerValueField(e,kCGTabletProximityEventVendorUniqueID,stylusType<<32|1);
        CGEventSetIntegerValueField(e,kCGTabletProximityEventCapabilityMask,abilities);
        for (auto field:{kCGTabletProximityEventTabletID,kCGTabletProximityEventPointerID,kCGTabletProximityEventSystemTabletID,
                         kCGTabletProximityEventVendorPointerSerialNumber}) CGEventSetIntegerValueField(e,field,1);
        return e;
    }
    static constexpr CGEventType left[]{kCGEventMouseMoved,kCGEventLeftMouseDown,kCGEventLeftMouseDragged,kCGEventLeftMouseUp};
    static constexpr CGEventType right[]{kCGEventMouseMoved,kCGEventRightMouseDown,kCGEventRightMouseDragged,kCGEventRightMouseUp};
    const int i=s.kind==TabletStep::Down?1:s.kind==TabletStep::Drag?2:s.kind==TabletStep::Up?3:0;
    auto e=CGEventCreateMouseEvent(nullptr,(s.right?right:left)[i],s.at,s.right?kCGMouseButtonRight:kCGMouseButtonLeft);
    if (!e) return nullptr;
    if (i) CGEventSetIntegerValueField(e,kCGMouseEventClickState,clicks);
    CGEventSetDoubleValueField(e,kCGMouseEventPressure,s.pressure);
    // The tablet fields exist only once the subtype says so.
    CGEventSetIntegerValueField(e,kCGMouseEventSubtype,kCGEventMouseSubtypeTabletPoint);
    CGEventSetIntegerValueField(e,kCGTabletEventPointX,int64_t(s.at.x));
    CGEventSetIntegerValueField(e,kCGTabletEventPointY,int64_t(s.at.y));
    CGEventSetIntegerValueField(e,kCGTabletEventPointButtons,s.buttons);
    CGEventSetDoubleValueField(e,kCGTabletEventPointPressure,s.pressure);
    CGEventSetDoubleValueField(e,kCGTabletEventTiltX,s.tiltX);
    CGEventSetDoubleValueField(e,kCGTabletEventTiltY,s.tiltY);
    CGEventSetDoubleValueField(e,kCGTabletEventRotation,s.rotation);
    CGEventSetIntegerValueField(e,kCGTabletEventDeviceID,penDevice);
    return e;
}
}
