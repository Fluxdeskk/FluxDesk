#pragma once
// The keyboard and the pointer that a desktop with Wayland offers by itself,
// through libei, once the person here allowed that in its portal. Compared to
// the portal's own calls, it knows the layout in use and Caps Lock, counts
// places as the desktop does and turns the wheel by whole notches everywhere.
// Desktops with Xwayland have the library, so it is only opened, not linked.
#include "portaldesk.h"
#include <memory>

namespace flux {
// `remote` comes from the portal and belongs to it from now on. Nothing if
// this system has no libei, which `possible` tells before anyone asks.
bool eiPossible();
std::unique_ptr<PortalDevices> eiHands(int remote);
}
