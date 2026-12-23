#pragma once
#include <QByteArray>
#include <QString>
class QIODevice;
namespace flux {
struct FolderArchive {
    QByteArray zip;
    QString name,error;
    int count=0;
};
constexpr int maxFolderBytes=128*1024*1024;
FolderArchive packFolder(QString path);
// Restore an archive made by packFolder as a new folder. Returns its path, or
// an empty string if the archive is malformed or cannot be written.
QString unpackFolder(QIODevice &zip,const QString &into,const QString &name);
// Keep work in progress out of sight in a folder someone is looking at.
void setHidden(const QString &path,bool hidden);
// A path in this folder that does not exist yet, such as "report (2).pdf".
QString unusedPath(const QString &folder,const QString &name,int attempt);
}
