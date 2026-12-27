#pragma once
#include <QByteArray>
#include <QString>

// Files that decide something for the whole computer, and files with secrets.
namespace flux::Trusted {
// What someone without administrator rights could change so that another
// program or other settings take its place: the file or folder itself, what is
// in the folder, or a folder above. Nothing if only administrators can.
QString changeable(const QString &path);
// Writes a file that only this person, the system and administrators may
// read, from its first moment on.
bool write(const QString &path,const QByteArray &data,QString *why);
}
