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
    // Host, each off until someone here turns it on. A terminal, the files of
    // this account and the ports this computer reaches, without another
    // sign-in, see shelldoor.h. Recording the session. Locking this computer
    // when it leaves. On Windows, the session of whoever is signed in.
    // Viewer: `terminal` means that this computer offers all that by itself.
    bool terminal=false,recording=false,lockAfter=false,everySession=false;
    // Host: it may bring the other devices of its person, which then have
    // `broughtBy` with its key, the same permissions, and go when it goes.
    bool brings=false;
    QByteArray broughtBy;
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
    // Viewer: the door also leads to an SSH server there, which asks for an
    // account. And what it runs, if it told: 1 Windows, 2 macOS, 3 Linux.
    bool sshServer=false;
    int system=0;
    // Viewer: its network cards, as it told them, to wake it when it sleeps. See wake.h.
    QByteArray cards;
    // Viewer, never saved: only this other device of the person has access so far. See circle.h.
    QString via;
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
// Takes files, clipboard and recording away for good, as "Revoke session tools" does.
bool revokeTools(const Device &device);
bool revokeFiles(const Device &device);
// Host: whoever has this key may not record anymore, whichever way they come.
bool endRecording(const QByteArray &key);
bool setClipboard(const Device &device,bool on);
// One of the permissions of a device, such as &Device::terminal.
bool permit(const Device &device,bool Device::*what,bool on);
bool setHostControls(const Device &device,bool displayChanges,bool powerControls);
bool remove(const Device &device,bool incoming);
// Takes a device out that may connect here, and those it brought. Their keys, as
// the service before sign-in has a list of its own. Nothing if that did not work.
QList<QByteArray> takeOut(const Device &device);
// Someone here took it out, so another device must not bring it back. Until someone here allows it again.
bool takenOut(const QByteArray &key);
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
// A short number for this computer that stays, such as 7F3A-92C1. Two computers may have the same name.
// It says nothing about the hardware, and lets nobody in.
QString ownId();
QByteArray ownLabel();                    // The same for the other side, at most 64 bytes.
QString cleaned(const QString &name);     // A name from the other side, for one line of text.
// The name someone gave a computer here, or else its own.
QString nameOf(const Device &device);
void setNickname(const QByteArray &key,const QString &name); // Empty brings its own name back.
// Viewer: keep the way to SSH on a saved computer. An empty key forgets it.
bool setShell(const QByteArray &key,const QByteArray &shell,const QString &account);
// The same for what it offers by itself. An empty key takes only that away.
bool setOwnShell(const QByteArray &key,const QByteArray &shell,const QString &account,int system);
bool setCards(const QByteArray &key,const QByteArray &cards); // Viewer.
}
