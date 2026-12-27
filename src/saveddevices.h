#pragma once
#include "model.h"
#include <QHostAddress>

namespace flux::Saved {
enum class Identity { Viewer, LocalHost, InternetHost, GrantIntegrity, LocalShell, InternetShell };
// Of this computer, for devices on its own networks and for the others.
inline Identity hostRole(bool local) {return local?Identity::LocalHost:Identity::InternetHost;}
struct Device {
    QByteArray key, routes;
    QString name;
    bool local=true, control=false, files=false, gamepads=false, privacy=false;
    bool clipboard=true; // Text and pictures that are copied, both ways.
    // Without a question each time: another display mode, restart or shutdown.
    bool displayChanges=false, powerControls=false;
    QStringList displays;
    // Host: whatever displays there are, as for someone who has all of it.
    bool everyDisplay=false;
    // Host: it came in by itself, with the permanent password or a Tailscale
    // account, while the others were allowed by someone here. See entrance.h.
    bool byItself=false;
    // Both sides: the access ends then, in seconds since 1970. Zero for never.
    qint64 until=0;
    int duration=0, idle=0;
    QString watermark;
    // Viewer: the address or name that someone typed to get there. It is looked
    // up again each time, as addresses change.
    QString place;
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
// Takes both away for good, as "Revoke session tools" does.
bool revokeTools(const Device &device);
bool revokeFiles(const Device &device);
bool setClipboard(const Device &device,bool on);
bool setHostControls(const Device &device,bool displayChanges,bool powerControls);
bool remove(const Device &device,bool incoming);
bool foundAt(const Device &device); // Viewer: another way to a computer in the list, its `place`.
// Host: someone who comes in by themselves. If a person allowed them here
// before, that stays as it is, for more or for less than others get this way.
bool welcome(const Device &device);
// Host: everyone who came in by themselves, for example once the password is
// another one. The number of those who were there, or -1 if it did not work.
int removeByItself();
// They may do what changed for all of them. What someone took from one alone stays away.
bool permitByItself(const Device &like,const Device &before);
// For access that was given for one visit: it lasts while the visit does and a
// little longer, so that the visit can come back after a restart.
constexpr qint64 comeBackSeconds=15*60;
void visitBegins(const Device &device,bool incoming);
void visitEnds(const Device &device,bool incoming);
void settleVisits(); // At the start, when nobody visits.
// A secret of this person on this computer that is no key, protected as those
// are. Nothing if it is missing or others could have changed it.
QByteArray kept(const QString &name);
bool keep(const QString &name,const QByteArray &data); // Empty takes it away.
// This computer, as people know it: "Anas MacBook Air" instead of a host name.
QString ownName();
QByteArray ownLabel();                    // The same for the other side, at most 64 bytes.
QString cleaned(const QString &name);     // A name from the other side, for one line of text.
// The name someone gave a computer here, or else its own.
QString nameOf(const Device &device);
void setNickname(const QByteArray &key,const QString &name); // Empty brings its own name back.
// Viewer: keep the way to SSH on a saved computer. An empty key forgets it.
bool setShell(const QByteArray &key,const QByteArray &shell,const QString &account);
}
