#pragma once
#include "model.h"
#include <memory>
#include <optional>

// The screen and its input as the kernel has them, whatever draws there: the
// sign-in screen of any display manager, a desktop with X11 or Wayland, or a
// text console. Only root may look at it this way, so only the system service
// does, see loginlinux.cpp. FluxDesk's window uses X11 or a portal instead.
namespace flux::Kernel {
// What this process shows and controls from now on, see linux.cpp.
void serve();
bool serving();
QVector<Display> displays();
std::unique_ptr<Capture> capture(const Display &display);
void inject(const Display &display,Input event);
void releaseInput();
int nativeKey(int code);
std::optional<char32_t> keyMakes(int code,bool shift);
// Turns the screen on, as a touch of the mouse does. Says whether one is on then.
bool wake(int timeoutMs);
// The keyboard layout in front of the screen, in the words of XKB. Empty for that of the system.
struct Layout {
    QString layout,variant;
    bool operator==(const Layout &) const=default;
};
void useLayout(const Layout &layout);
void newDesktop(); // Someone else is at the screen, who may have the monitors arranged in another way.
// Where the parts of a character are on that keyboard, for tests.
struct Stroke {int key=0;bool shift=false,third=false;};
QList<Stroke> strokes(char32_t letter);
}
