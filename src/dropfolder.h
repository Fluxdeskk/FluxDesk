#pragma once
#include <QPoint>
#include <QStringList>
class QMimeData;

namespace flux {
// The folder a file dropped at this desktop point would land in: the desktop,
// an open folder window, or a folder icon in either. Empty if there is none,
// or if this system cannot tell. May wait on the file manager, so call it from
// a worker thread.
QString folderAt(QPoint desktop);
// Files that were dropped or copied here, or nothing if one of them is elsewhere
// or if they are more than go at once.
constexpr int mostPaths=96;
QStringList localPaths(const QMimeData *data);
// Where the pointer is, in the coordinates folderAt() takes. `global` is the
// same place as Qt has it.
QPoint desktopPoint(QPoint global);
// Whether a window of this program is on top at this point. Elsewhere Qt can
// tell, but on a Mac it knows only its own windows.
bool ownWindowAt(QPoint desktop);
}
