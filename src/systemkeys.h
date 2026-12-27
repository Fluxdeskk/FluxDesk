#pragma once
#include <QOperatingSystemVersion>
#include <QWidget>
#include <functional>

class QKeyEvent;
namespace flux {
// The parts of the keyboard here that Qt leaves to the system: shortcuts such
// as Alt+Tab, the Windows key and Command+Tab, and the state of the lock keys.
namespace SystemKeys {
// A key that did not reach the window by itself: Qt's code, the scan code, and
// whether it went down.
using Sink=std::function<void(int key,quint32 scan,bool down)>;
// While `window` has the focus, shortcuts of the system go to it. Without
// `everything` only those that the app itself would take on a Mac.
void take(QWidget *window,Sink sink,bool everything);
void give(QWidget *window);
// A question holds up this window. Those of other windows do not count.
bool questioned(const QWidget *window);
// The lock keys that are on, as LockKeys bits, and in `have` those that exist.
int locks(int &have);
// The layout here has keys that wait for a letter, such as ´, without Option.
// They need the input method. Only a Mac has to ask.
bool composes();
// The Latin letter or digit at the place of a key, for shortcuts in a layout
// of another script. The key itself otherwise.
int latin(const QKeyEvent *event);
// A character that AltGr wrote, such as € or ę. Windows reports AltGr as Ctrl
// and Alt, and nobody means a shortcut with it.
bool written(const QKeyEvent *event,bool windows=QOperatingSystemVersion::currentType()==QOperatingSystemVersion::Windows);
}
}
