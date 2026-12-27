#pragma once
#include "pake.h"
#include "saveddevices.h"
#include <QHash>
#include <QHostAddress>
#include <QStringList>

// How others come in when nobody here lets them in: with the permanent
// password of this computer, or from a computer of a chosen Tailscale account.
// Both are off until someone turns them on here, and both have permissions of
// their own. Whoever came in once is a saved device from then on, see
// Saved::Device::byItself, until the password changes or is turned off.
namespace flux::Entrance {
constexpr int shortest=8;      // Characters in a password.
constexpr int mostAccounts=16;
struct Settings {
    Pake::Record password;
    QByteArray second;         // The key of an authenticator app whose code goes with the password. See totp.h.
    QStringList accounts;      // As Tailscale names them, in lower case.
    bool control=true,clipboard=true,files=true,gamepads=false,privacy=false,displayChanges=true,powerControls=true;
    bool terminal=false,recording=false,lockAfter=false; // See Saved::Device.
    // Random, and new with each change. Unattended::mark() names these settings
    // where other accounts of this computer can read it. Without something
    // that only the settings have, the password could be guessed from there.
    QByteArray salt;
    bool open() const {return password.valid() || !accounts.isEmpty();}
    // What a device may do that comes in this way.
    Saved::Device device() const;
    QByteArray pack() const;
    static Settings unpack(const QByteArray &data);
};
Settings settings();           // Of this person. Everything off if there are none.
// Turns away who came in with what no longer holds.
bool save(const Settings &settings);
bool account(const QString &name);         // Whether it can be one of Tailscale.
QString weakness(const QString &password); // Why it is not good enough, or nothing.
QString suggestion();                      // One that is, for people who would rather not think of one.

// Counts wrong passwords. A few in a row are a person who mistypes. After that
// everyone waits longer and longer, and there is a limit for all of them
// together, as an attacker can have many addresses. Those on Tailscale have a
// limit of their own, so nobody on the local network can lock them out. Saved
// devices don't use the password, so nobody can lock those out either.
class Tries {
public:
    static constexpr int free=5,hourly=30;
    // Seconds until this address may try again. Zero for now.
    int wait(const QHostAddress &from,qint64 now) const;
    void begin(const QHostAddress &from,qint64 now); // It counts as wrong until it was right.
    void right(const QHostAddress &from);
    static QString place(const QHostAddress &from); // What one computer can have many addresses of counts as one.
private:
    struct Record {int wrong=0;qint64 last=0;};
    QHash<QString,Record> places;
    QList<qint64> all[2];                           // Here, and on Tailscale.
};
}
