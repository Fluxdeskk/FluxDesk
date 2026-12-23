#pragma once
#include <QJsonArray>
#include <QJsonObject>

namespace flux {
// Local metadata only. The caller must review and confirm expired files.
namespace RecordingIndex {
QJsonArray entries();
bool save(const QJsonArray &entries);
bool remember(const QString &path,const QString &format);
bool unchanged(const QJsonObject &entry);
// Copy a reviewed recording to a local or mounted directory. Returns the
// verified archive path, or an empty string on error or an existing copy.
QString archive(const QJsonObject &entry,const QString &directory);
QJsonArray expired(const QJsonArray &entries,int days,qint64 now);
}
}
