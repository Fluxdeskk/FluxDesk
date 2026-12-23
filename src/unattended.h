#pragma once
#include "saveddevices.h"
#include <optional>

// Access before anyone signs in. A Windows service keeps one FluxDesk process
// on the screen that people would see here and serves the devices that an
// administrator let in. Until it is turned off, this window leaves saved
// devices to it.
namespace flux::Unattended {
struct Settings {
    Mode mode=Mode::Weave;
    int fps=60, mbps=80, resolution=0;
    RelayAccess relays=RelayAccess::Automatic;
};
struct Status {
    bool running=false;
    bool ours=false;     // It uses the saved access of this person and edition.
    bool current=false;  // It is the same version.
    QList<QByteArray> devices;
    // Without devices it only covers the displays for privacy mode.
    bool serving() const {return ours && !devices.isEmpty();}
};
// Asks the service. Quick, also if there is none.
Status status();
// Windows asks for an administrator. Call these off the main thread.
enum class Outcome { Done, Cancelled, Failed };
Outcome setUp(const Settings &settings,const QList<Saved::Device> &allowed);
Outcome turnOff();
// Without an administrator, access can only be taken away.
bool revoke(const QByteArray &key);
bool restrict(const Saved::Device &device);
void apply(const Settings &settings);
// What the process that serves the sign-in screen reads.
struct Store {
    QByteArray local, internet;
    Settings settings;
    QString relayUrl;
    QList<Saved::Device> devices;
};
std::optional<Store> store();
QByteArray request(const QString &text);
}
