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
    bool refused=false; // By a person, or nobody was there to agree.
    static VirtualScreen failed(QString reason,bool refused=false) {return {{},{},std::move(reason),refused};}
};
using ScreenFactory = std::function<VirtualScreen(const CancelScreen &)>;
VirtualScreen createVirtualScreen(const CancelScreen &cancelled);
// Turns displays on that sleep, as moving the mouse would. A Mac does not count
// them as displays meanwhile.
void wakeDisplays();
// The size that the viewer wants, for the thread that creates the screen.
inline QSize &wishedScreen() {thread_local QSize size;return size;}
// Sizes that a new virtual screen may have, best first. Without a wish, or if
// it cannot be had, a common one that every system offers.
inline QVector<QSize> virtualSizes() {
    QVector<QSize> all{QSize(1920,1080),QSize(1280,720)};
    if (const auto wish=wishedScreen();supported(wish) && !all.contains(wish)) all.prepend(wish);
    else if (wish==all.last()) std::swap(all.first(),all.last());
    return all;
}
// What to wish for so that the picture fits a monitor pixel by pixel. A fine
// monitor gets one with half its pixels, which it shows exactly twice as large:
// four times the pixels would only make both computers slow.
inline QSize fittingScreen(QSize pixels,double scale) {
    constexpr qint64 most=2560LL*1600;
    if (pixels.isEmpty()) return {};
    auto size=pixels;
    if (scale>=1.75 || qint64(size.width())*size.height()>most*2) size/=2;
    if (qint64(size.width())*size.height()>most) size.scale(2560,1600,Qt::KeepAspectRatio);
    size=QSize(size.width()&~1,size.height()&~1);
    return supported(size) && size.width()>=1024 && size.height()>=640?size:QSize();
}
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
#ifdef Q_OS_WIN
quint64 inputsPassed(); // How often inject() passed something on.
#endif
// Windows needs an administrator to add a monitor. One approval can cover
// later sessions, so a computer can be prepared before nobody is at it.
enum class ScreenApproval { NotNeeded, Missing, Remembered };
ScreenApproval screenApproval();
bool setScreenApproval(bool remember);
#endif
}
