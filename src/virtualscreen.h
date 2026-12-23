#pragma once
#include "model.h"
#include <atomic>

namespace flux {
// The platform owns the monitor until the last lease is released. Creation
// runs off the GUI and transport threads and may involve an OS permission UI.
using CancelScreen = std::shared_ptr<std::atomic_bool>;
struct VirtualScreen {
    Display display;
    std::shared_ptr<void> lease;
    QString error;
    static VirtualScreen failed(QString reason) {return {{},{},std::move(reason)};}
};
using ScreenFactory = std::function<VirtualScreen(const CancelScreen &)>;
VirtualScreen createVirtualScreen(const CancelScreen &cancelled);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
// True while the system rearranges the desktop for a virtual screen.
bool changingVirtualScreen();
#endif
#ifdef Q_OS_MACOS
// The CoreGraphics display behind a display id, or 0. A Mac without a monitor
// has a placeholder display that macOS replaces whenever another display
// arrives, and that comes back under a new number. Whatever stands in its
// place keeps the id it had first. `hold` keeps a stand-in that FluxDesk put
// there for as long as a capture needs it.
quint32 macDisplay(const QString &id,std::shared_ptr<void> *hold=nullptr);
#endif
#ifdef Q_OS_WIN
// Before sign-in, only a thread on the desktop that Windows shows may change
// the displays. Does nothing in an ordinary window.
void joinInputDesktop();
// Windows needs an administrator to add a monitor. One approval can cover
// later sessions, so a computer can be prepared before nobody is at it.
enum class ScreenApproval { NotNeeded, Missing, Remembered };
ScreenApproval screenApproval();
bool setScreenApproval(bool remember);
#endif
}
