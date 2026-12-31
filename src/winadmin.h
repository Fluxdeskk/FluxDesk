#pragma once
#include <windows.h>

// While administrator access is on, injected input goes to the helper that
// runs at high integrity. These return false while it is off, once the helper
// is gone, or once an ElevationBar ends it, and the caller then injects the
// input the ordinary way.
// Any thread. See winadmin.cpp.
namespace flux {
bool elevatedInput(const INPUT *events,UINT count);
bool elevatedRoute(); // Whether it is on, for whichever session.
bool elevatedPen(const POINTER_TYPE_INFO &info);
}
