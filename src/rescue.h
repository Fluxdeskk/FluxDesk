#pragma once
#include <QRect>
#include <QString>
#include <functional>
#ifdef Q_OS_WIN
#include "hostcontrol.h"
#endif

namespace flux {
// The windows of other programs on a virtual screen that is about to go away.
// The system may leave them where nobody sees them, minimise them, or keep one
// in full screen in a space of its own, until a screen comes back.
namespace Rescue {
// Where a window goes, at about the same place and no larger than its new
// display. Pure, for the tests.
QRect place(const QRect &window,const QRect &leaving,const QRect &home);
// Brings them to a display that stays. Call it while the screen is still
// there. `key` names the screen, see sendBack(). Takes a moment on a Mac if one
// of them is in full screen, so call it from a worker thread. Says how many
// were told to move; other programs do so in their own time.
int bringHome(const QString &key,const QRect &leaving);
// The screen is there again. The windows that came from it return to it,
// unless somebody has moved them since.
void sendBack(const QString &key,const QRect &area);
// The same in a moment, once the new screen has its place among the others.
void welcome(const QString &key,std::function<QRect()> where);
#ifdef Q_OS_WIN
// The window in front, and what Windows keeps input away from. For Link::setReach().
InFront front();
QSet<quintptr> open(); // All that are open, minimised ones aside.
bool barred(quintptr window); // Input from here does not reach it, as its program has more rights.
// Brings this window to a display.
bool fetch(quintptr window,const QRect &display);
#endif
// Runs this on a worker. The program does not end before it is done.
void later(std::function<void()> work);
}
}
