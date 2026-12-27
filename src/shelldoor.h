#pragma once
#include "model.h"
#include <QByteArray>
#include <QObject>
#include <QTimer>
#include <array>

namespace flux {
// SSH for saved devices: they come in the way they reach the desktop, without
// an open port. Behind the door is the SSH server of this computer, which
// still asks who they are, for all that may control the desktop. And FluxDesk
// itself with a terminal, the files and the ports of this account, without
// another question, for those that someone here allowed that. It runs beside
// desktop sessions and does not end with them, but it needs someone signed in
// and this app: nothing here answers before sign-in, as a service or as root.
// See net/src/ssh/door.rs and host.rs.
class ShellDoor final : public QObject {
    Q_OBJECT
public:
    explicit ShellDoor(QObject *parent=nullptr);
    ~ShellDoor() override;
    // Follow the allowed devices and the setting. `personal`: no team rules.
    void update(bool personal,RelayAccess relays);
    // What a device needs to come: empty while nobody may.
    QByteArray keyFor(bool local) const;
    static bool answers(); // By itself, for devices with `terminal`. Not as administrator.
    // For who answers before sign-in, to tell visitors the way once this person
    // is signed in: the public keys of both doors, or nothing.
    static QByteArray keys();
    static bool permitted(); // By a settings profile of the workspace.
    static bool wanted();
    static void setWanted(bool on);
    static quint16 serverPort(); // As the SSH server here is set up.
    static bool serverRuns();
    static QString account();
private:
    void close(int index);
    struct Door {void *open=nullptr;QByteArray key,allowed;RelayAccess relays=RelayAccess::Disabled;quint16 server=0;int ways=0,kinds=0;};
    std::array<Door,2> doors; // Local network only, and the internet.
    QTimer expiry{this}; // Access that was given until a time ends then, not at the next change.
    bool personal=false;
    RelayAccess relays=RelayAccess::Disabled;
};
}
