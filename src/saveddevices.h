#pragma once
#include "model.h"
#include <QHostAddress>

namespace flux::Saved {
enum class Identity { Viewer, LocalHost, InternetHost, GrantIntegrity, LocalShell, InternetShell };
struct Device {
    QByteArray key, routes;
    QString name;
    bool local=true, control=false, files=false, gamepads=false, privacy=false;
    // Without a question each time: another display mode, restart or shutdown.
    bool displayChanges=false, powerControls=false;
    QStringList displays;
    int duration=0, idle=0;
    QString watermark;
    // The way to SSH on a computer we visit, as its desktop told us: the key
    // of its door and the name of the account there. See shelldoor.h.
    QByteArray shell;
    QString account;
    bool restore(Config &cfg,const QVector<Display> &available) const;
    // The same when the displays it was allowed to see are not all there, such
    // as with the lid closed or the monitor off. Only a device that may control
    // this computer gets others in their place, as it has all of it anyway.
    bool settle(Config &cfg,const QVector<Display> &available) const;
};
QByteArray seed(Identity role,bool create=false);
QByteArray viewerSecret(const QByteArray &root,const QByteArray &hostKey);
QByteArray publicKey(const QByteArray &secret);
quint16 port(const QByteArray &key);
QByteArray viewerInfo(const QByteArray &secret,const QByteArray &invitation);
QByteArray hostInfo(const QByteArray &key={},bool local=true,const QList<QHostAddress> &addresses={});
Device fromViewer(const QByteArray &info,const QByteArray &invitation,bool local,const Config &cfg);
Device fromHost(const QByteArray &info);
QList<Device> devices(bool incoming);
bool save(const Device &device,bool incoming);
bool revokeFiles(const Device &device);
bool setHostControls(const Device &device,bool displayChanges,bool powerControls);
bool remove(const Device &device,bool incoming);
// This computer, as people know it: "Anas MacBook Air" instead of a host name.
QString ownName();
// The name someone gave a computer here, or else its own.
QString nameOf(const Device &device);
void setNickname(const QByteArray &key,const QString &name); // Empty brings its own name back.
// Viewer: keep the way to SSH on a saved computer. An empty key forgets it.
bool setShell(const QByteArray &key,const QByteArray &shell,const QString &account);
}
