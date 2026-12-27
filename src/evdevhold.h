#pragma once
// Holds back the keyboards, mice, touch screens and pens of this computer from
// whatever draws its screen, through the kernel. A desktop with Wayland leaves
// no other way. It takes access to /dev/input, which the service from before
// sign-in has. The kernel lets go of them as soon as the process ends. The
// power button stays with the system.
#include "linuxcover.h"
#include <memory>

namespace flux {
bool evdevPossible(); // This process may read all of them.
// Where the kernel has /dev/input/`event`, such as below the USB port that it is
// plugged into, and whether this program made it or a viewer lends it.
QString placeOf(const QString &event);
bool ofViewers(const QString &event,const char *name);
std::unique_ptr<Hold> evdevHold();
// The same through that service, which only does it for the person who set it
// up while they are at the screen. Escape held for three seconds ends it there
// even if this program hangs.
QString holdSocket(); // Where it listens.
void useHoldSocket(const QString &place); // For tests.
bool servicePossible();
bool serviceInstallable(); // This system could have it.
std::unique_ptr<Hold> serviceHold();
}
