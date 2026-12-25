#pragma once
#include <QByteArray>
#include <QString>
class QFileInfo;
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
// A name that every system can save, and that nothing hides.
bool portable(const QString &name);
// A way to something else instead of a file or folder of its own.
bool linked(const QFileInfo &info);
// Where a folder grows until it is whole: hidden, and an ordinary one, so that
// it has the rights of the place that it is in. Unless it is kept, it goes with
// everything in it.
class GrowingFolder {
    Q_DISABLE_COPY(GrowingFolder)
    QString place;
public:
    explicit GrowingFolder(const QString &into);
    ~GrowingFolder();
    bool isValid() const {return !place.isEmpty();}
    const QString &path() const {return place;}
    void keep() {place.clear();} // It has another name now.
};
// Keep work in progress out of sight in a folder someone is looking at.
void setHidden(const QString &path,bool hidden);
// A path in this folder that does not exist yet, such as "report (2).pdf".
QString unusedPath(const QString &folder,const QString &name,int attempt);
}
