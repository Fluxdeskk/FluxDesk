#include "recordingindex.h"
#include "log.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSettings>
#include <QTemporaryFile>

namespace flux::RecordingIndex {
QJsonArray entries() {
    return QJsonDocument::fromJson(QSettings().value("recordingIndex").toByteArray()).array();
}
bool save(const QJsonArray &rows) {
    QSettings prefs;
    prefs.setValue("recordingIndex",QJsonDocument(rows).toJson(QJsonDocument::Compact));
    prefs.sync();
    if (prefs.status()!=QSettings::NoError)
        qCWarning(lcRecording).noquote()<<"Could not update the recording index in"<<QDir::toNativeSeparators(prefs.fileName())+":"
                                        <<(prefs.status()==QSettings::AccessError?"access denied.":"format error.");
    return prefs.status()==QSettings::NoError;
}
bool remember(const QString &path,const QString &format) {
    if (!QSettings().value("indexRecordings",false).toBool()) return true;
    QFileInfo file(path);
    if (!file.isFile() || file.isSymLink() || file.size()<=0 || file.canonicalFilePath().isEmpty()) {
        qCWarning(lcRecording).noquote()<<"Recording"<<QDir::toNativeSeparators(path)<<"was saved but could not be indexed: it is missing, empty or a link.";
        return false;
    }
    auto rows=entries();
    const auto canonical=file.canonicalFilePath();
    for (int i=int(rows.size())-1;i>=0;--i)
        if (rows.at(i).toObject()["path"].toString()==canonical) rows.removeAt(i);
    rows.prepend(QJsonObject{{"path",canonical},{"format",format},{"bytes",file.size()},
                             {"modified",file.lastModified().toMSecsSinceEpoch()},
                             {"created",file.birthTime().toMSecsSinceEpoch()},
                             {"at",QDateTime::currentSecsSinceEpoch()}});
    while (rows.size()>500) rows.removeLast();
    return save(rows);
}
bool unchanged(const QJsonObject &row) {
    const auto path=row["path"].toString();
    QFileInfo file(path);
    return file.isAbsolute() && !file.isSymLink() && file.isFile() && file.canonicalFilePath()==path &&
           file.size()>0 && file.size()==row["bytes"].toInteger(-1) &&
           file.lastModified().toMSecsSinceEpoch()==row["modified"].toInteger(-1) &&
           file.birthTime().toMSecsSinceEpoch()==row["created"].toInteger(-1);
}
QString archive(const QJsonObject &entry,const QString &directory) {
    const auto format=entry["format"].toString();
    const QFileInfo folder(directory);
    // The Recordings library shows one message for every failure, so the cause goes in the log.
    const auto refuse=[&](const QString &why){
        qCWarning(lcRecording).noquote()<<"Could not archive the recording"<<QDir::toNativeSeparators(entry["path"].toString())
                                       <<"to"<<QDir::toNativeSeparators(directory)+":"<<why;
        return QString();
    };
    if (!QStringList{"MP4","WebM","AVI","APNG","WAV"}.contains(format) || !folder.isAbsolute() ||
        !folder.isDir() || folder.isSymLink() || !unchanged(entry))
        return refuse(!unchanged(entry)?"it changed or moved since it was indexed.":"the folder or the index entry is not usable.");
    const auto root=folder.canonicalFilePath();
    if (root.isEmpty()) return refuse("the folder is not usable.");
    QFile file(entry["path"].toString());
    QTemporaryFile output(QDir(root).filePath(".fluxdesk-XXXXXX.partial"));
    if (!file.open(QIODevice::ReadOnly) || !output.open()) return refuse(file.isOpen()?output.errorString():file.errorString());
    QCryptographicHash content(QCryptographicHash::Sha256);
    auto remaining=entry["bytes"].toInteger();
    while (remaining>0) {
        const auto block=file.read(qMin<qint64>(remaining,1024*1024));
        if (block.isEmpty() || output.write(block)!=block.size())
            return refuse(!block.isEmpty()?output.errorString():file.error()!=QFileDevice::NoError?file.errorString():QString("it is shorter than indexed."));
        remaining-=block.size();
        content.addData(block);
    }
    if (!output.flush() || !output.seek(0) || !file.atEnd() || !unchanged(entry))
        return refuse(output.error()!=QFileDevice::NoError?output.errorString():QString("it changed while it was copied."));
    QCryptographicHash copied(QCryptographicHash::Sha256);
    if (!copied.addData(&output) || copied.result()!=content.result()) return refuse("the copy does not match the recording.");
    // No original pathname, machine name or session metadata in the archive.
    auto stamp=QDateTime::fromSecsSinceEpoch(entry["at"].toInteger(),Qt::UTC).toString("yyyyMMdd-HHmmss");
    auto name=stamp+"-"+QString::fromLatin1(content.result().toHex())+"."+format.toLower();
    const auto target=QDir(root).filePath(name);
    if (QFileInfo::exists(target) || !output.rename(target))
        return refuse(QFileInfo::exists(target)?QString("a copy already exists."):output.errorString());
    output.setAutoRemove(false);
    return target;
}
QJsonArray expired(const QJsonArray &rows,int days,qint64 now) {
    QJsonArray result;
    if (days<1 || days>3650) return result;
    for (auto value:rows) {
        const auto row=value.toObject();
        const auto at=row["at"].toInteger();
        if (at>0 && at<=now-qint64(days)*86400 && !row["keep"].toBool() && unchanged(row)) result.append(row);
    }
    return result;
}
}
