#pragma once
// A connection of its own to a Wayland desktop, for what Qt keeps to itself.
// Every desktop with Wayland has the library, so it is only opened, not linked.
#include <QByteArray>

namespace flux::Wayland {
// The keyboard of the desktop with all its layouts, in the words of XKB. It
// tells every program that, also one without a window. Empty if it does not.
QByteArray keymap();
}
