#pragma once
#include "model.h"
#include <QByteArray>
#include <QObject>
#include <array>

namespace flux {
// SSH for saved devices: they reach the SSH server of this computer the way
// they reach its desktop, without an open port. Only devices that may control
// this computer get in, and the SSH server still asks who they are. It runs
// beside desktop sessions and does not end with them. See net/src/ssh/door.rs.
class ShellDoor final : public QObject {
    Q_OBJECT
public:
    explicit ShellDoor(QObject *parent=nullptr);
    ~ShellDoor() override;
    // Follow the allowed devices and the setting. `personal`: no team rules.
    void update(bool personal,RelayAccess relays);
    // What a device needs to come: empty while it may not.
    QByteArray keyFor(bool local) const;
    static bool permitted(); // By a settings profile of the workspace.
    static bool wanted();
    static void setWanted(bool on);
    static quint16 serverPort(); // As the SSH server here is set up.
    static bool serverRuns();
    static QString account();
private:
    void close(int index);
    struct Door {void *open=nullptr;QByteArray key,allowed;RelayAccess relays=RelayAccess::Disabled;quint16 server=0;};
    std::array<Door,2> doors; // Local network only, and the internet.
};
}
