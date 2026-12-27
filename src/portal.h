#pragma once
#include "model.h"
#include <memory>

namespace flux {
// Connects PortalDesk with PipeWire and the keyboard of this desktop. Every way
// in does this first. The window of the app adds what the desktop promised.
void usePortal();
bool portalVirtualAvailable();
std::unique_ptr<Capture> portalCapture(const Display &d);
// Keeps what the desktop shares while nobody looks for a moment, so that it does not ask again.
std::shared_ptr<void> keepPortal(const Display &d);
QImage fitPortalFrame(const QImage &source,QSize output);
}
