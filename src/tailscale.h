#pragma once
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QString>
#include <functional>

// What Tailscale on this computer knows: the other computers of this person,
// and to whom a computer that connects belongs. It is asked with its own
// command line program, on this computer only. FluxDesk works without it, and
// with Tailscale's addresses even if this program is not there.
namespace flux::Tailscale {
struct Computer {
    QString name;               // As its owner knows it.
    QString place;              // What to dial: its address on Tailscale.
    QList<QHostAddress> addresses;
    QString system;             // windows, macOS or linux.
    bool online=false;
};
struct Network {
    bool running=false;
    QString account;            // Of this person, in lower case. Empty for a tagged computer.
    QList<QHostAddress> own;
    QList<Computer> computers;  // Of this person, those that are there first.
};
// Where the program is. `trusted`: only if nobody but the system could have
// changed it, which matters to a process with more rights than a person has.
QString program(bool trusted=false);
Network readNetwork(const QByteArray &json);
// The account behind a connection, in lower case. Empty for nobody, for a
// tagged computer and for anything that is not a clear answer.
QString readAccount(const QByteArray &json,const QHostAddress &from);
// Both answer once, on the thread of `context`, unless it is gone by then.
void look(QObject *context,std::function<void(Network)> then);
void whois(QObject *context,const QHostAddress &from,quint16 port,bool trusted,std::function<void(QString account)> then);
// Tests put another program in its place.
void setProgram(const QString &path);
}
