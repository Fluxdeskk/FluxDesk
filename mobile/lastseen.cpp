#include "lastseen.h"
#include "language.h"
#include "log.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QThreadPool>

namespace flux::LastSeen {
namespace {
constexpr QSize largest(640,640);
QString name(const QByteArray &key) {return QString::fromLatin1(QCryptographicHash::hash(key,QCryptographicHash::Sha256).toHex().left(24));}
QString folder() {return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)+"/screens";}
QString file(const QByteArray &key) {return folder()+"/"+name(key)+".jpg";}
// One at a time, so that an older picture never replaces a newer one.
QThreadPool &worker() {
    static QThreadPool pool;
    pool.setMaxThreadCount(1);
    return pool;
}
}
bool wanted() {return QSettings().value("screenPictures",true).toBool();}
void setWanted(bool on) {
    QSettings().setValue("screenPictures",on);
    if (on) return;
    worker().waitForDone();
    QDir(folder()).removeRecursively();
}
Entry of(const QByteArray &key,bool picture) {
    if (key.isEmpty()) return {};
    QSettings s;s.beginGroup("lastSeen/"+name(key));
    Entry e{s.value("used").toDateTime(),s.value("system").toString(),{}};
    if (picture && wanted()) e.picture.load(file(key));
    return e;
}
qint64 stamp(const QByteArray &key) {
    const QFileInfo picture(key.isEmpty() || !wanted()?QString():file(key));
    return picture.isFile()?picture.lastModified().toMSecsSinceEpoch():0;
}
void used(const QByteArray &key,KeyboardHost host) {
    if (key.isEmpty()) return;
    QSettings s;s.beginGroup("lastSeen/"+name(key));
    s.setValue("used",QDateTime::currentDateTimeUtc());
    s.setValue("system",host==KeyboardHost::Apple?"Mac":host==KeyboardHost::Windows?"Windows":host==KeyboardHost::X11?"Linux":"");
}
void keep(const QByteArray &key,std::function<QImage()> take,std::function<void()> done) {
    if (key.isEmpty() || !take || !wanted()) return;
    worker().start([path=file(key),take=std::move(take),done=std::move(done)]{
        auto image=take();
        if (image.isNull()) return;
        if (image.width()>largest.width() || image.height()>largest.height())
            image=image.scaled(largest,Qt::KeepAspectRatio,Qt::SmoothTransformation);
        QSaveFile out(path);
        if (!QDir().mkpath(folder()) || !out.open(QIODevice::WriteOnly) || !image.convertToFormat(QImage::Format_RGB32).save(&out,"JPEG",82) || !out.commit()) {
            qCWarning(lcSession)<<"Could not keep a picture of this computer:"<<out.errorString();
            return;
        }
        if (done) QMetaObject::invokeMethod(qApp,done,Qt::QueuedConnection);
    });
}
void forget(const QByteArray &key) {
    if (key.isEmpty()) return;
    worker().waitForDone();
    QFile::remove(file(key));
    QSettings().remove("lastSeen/"+name(key));
}
void tidy(const QList<Saved::Device> &devices) {
    QStringList known;
    for (const auto &d:devices) if (!d.key.isEmpty()) known.append(name(d.key));
    for (const auto &entry:QDir(folder()).entryList({"*.jpg"},QDir::Files)) if (!known.contains(entry.chopped(4))) QFile::remove(folder()+"/"+entry);
    QSettings s;s.beginGroup("lastSeen");
    for (const auto &entry:s.childGroups()) if (!known.contains(entry)) s.remove(entry);
}
QString when(const QDateTime &used) {
    if (!used.isValid()) return {};
    const auto local=used.toLocalTime(),now=QDateTime::currentDateTime();
    const auto days=local.date().daysTo(now.date());
    const auto passed=local.secsTo(now);
    if (passed<0 || days<0) return {};
    if (passed<120) return tr("Just now");
    if (passed<3600) return tr("%1 min ago").arg(passed/60);
    if (!days) return tr("Today %1").arg(QLocale().toString(local.time(),QLocale::ShortFormat));
    if (days==1) return tr("Yesterday");
    if (days<7) return QLocale().dayName(local.date().dayOfWeek());
    return QLocale().toString(local.date(),QLocale::ShortFormat);
}
}
