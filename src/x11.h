#pragma once
#include <mutex>
struct _XDisplay; // The Display of Xlib, without its macros.

namespace flux {
// A connection to the X server for one thread, or null. Every connection of
// the app comes from here, for the reason in linux.cpp.
_XDisplay *openX11();
// Xlib asks one function of the program about errors, for all threads and all
// connections. Hold this for as long as another one stands in for it.
std::recursive_mutex &x11Errors();
}
