#pragma once
#include <QPoint>
#include <QString>

namespace flux {
// The folder a file dropped at this desktop point would land in: the desktop,
// an open folder window, or a folder icon in either. Empty if there is none,
// or if this system cannot tell. May wait on the file manager, so call it from
// a worker thread.
QString folderAt(QPoint desktop);
}
