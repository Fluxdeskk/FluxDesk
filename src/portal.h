#pragma once
#include "model.h"

namespace flux {
bool portalVirtualAvailable();
std::unique_ptr<Capture> portalCapture(QSize output,bool virtualOnly=false);
QImage fitPortalFrame(const QImage &source,QSize output);
}
