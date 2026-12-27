#include "phone.h"
#ifdef FLUX_PHONE_HOST
#include "hostingphone.h"
#endif
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMimeData>
#include <QStandardPaths>
#include <QSysInfo>

// Where Qt alone has to do: iOS, and the test build on a Mac.
namespace flux::Phone {
namespace {QString testFolder;}
void setDownloads(const QString &folder) {testFolder=folder;}
void start() {}
void session(bool) {}
void waiting(bool) {}
QString name() {return QSysInfo::machineHostName();}
void toBackground() {}
void conceal(bool) {}
void send(const QString &) {}
void bars(bool,const QColor &) {}
void buzz() {}
QString documentName(const QUrl &document) {return document.fileName();}
bool fetch(const QUrl &document,const QString &path,qint64 limit) {
    const auto source=document.isLocalFile()?document.toLocalFile():document.toString();
    if (QFileInfo(source).size()>limit) return false;
    QFile::remove(path);
    return QFile::copy(source,path);
}
QString keep(const QString &path,const QString &folder,const QString &name) {
    const QDir target((testFolder.isEmpty()?QStandardPaths::writableLocation(QStandardPaths::DownloadLocation):testFolder)+"/"+folder);
    if (!target.mkpath(".")) return {};
    const auto dot=name.lastIndexOf('.');
    const auto stem=dot>0?name.left(dot):name,end=dot>0?name.mid(dot):QString();
    for (int i=1;i<1000;++i)
        if (const auto next=target.filePath(i==1?name:QString("%1 (%2)%3").arg(stem).arg(i).arg(end));!QFile::exists(next) && QFile::rename(path,next))
            return "Downloads/"+folder;
    return {};
}
QImage copiedImage(const QMimeData *) {return {};}
bool copyImage(const QImage &) {return false;}
bool copiedSecret() {return false;}
}
#ifdef FLUX_PHONE_HOST
std::unique_ptr<flux::HostPhone> flux::HostPhone::here() {return {};} // Tests bring one of their own.
#endif
