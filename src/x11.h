#pragma once
struct _XDisplay; // The Display of Xlib, without its macros.

namespace flux {
// A connection to the X server for one thread, or null. Every connection of
// the app comes from here, for the reason in linux.cpp.
_XDisplay *openX11();
}
