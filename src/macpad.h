#pragma once
#include "gamepad.h"
@class GCExtendedGamepad;

namespace flux {
// One controller as the viewer sends it, in the terms of an Xbox 360 pad.
PadState readPad(GCExtendedGamepad *pad);
}
