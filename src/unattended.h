#pragma once
#include "entrance.h"
#include "saveddevices.h"
#include <QHash>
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
    bool awake=true; // Do not let the computer fall asleep while nobody is signed in, see awake.h.
    bool lend=true;  // Viewers may lend programs here a camera and a microphone, see webcam.h.
};
struct Status {
    bool running=false;
    bool ours=false;     // It uses the saved access of this person and edition.
    bool current=false;  // It is the same version.
    QList<QByteArray> devices;
    QHash<QByteArray,int> grants; // What each of them may do there, as flags of the service.
    bool lessened=false; // Someone took a way in away since an administrator set it up.
    QByteArray team;     // With which key and list it answers a workspace, as TeamUnattended::mark() names them.
    QByteArray entrance; // Which password and accounts let someone in, as mark() names them.
    // Without either it only covers the displays for privacy mode.
    bool serving() const {return ours && (!devices.isEmpty() || !entrance.isEmpty());}
    bool answersTeam() const {return ours && !team.isEmpty();}
    // Whether this device can do there what it can do here.
    bool knows(const Saved::Device &device) const;
};
// Asks the service. Quick, also if there is none.
Status status();
// Windows asks for an administrator. Call these off the main thread.
enum class Outcome { Done, Cancelled, Failed };
// `others`: also those who come by address or through a workspace, as they may
// here. Not where someone only asked for a cover over the displays.
Outcome setUp(const Settings &settings,const QList<Saved::Device> &allowed,bool others=true);
Outcome turnOff();
// Without an administrator, access can only be taken away.
bool revoke(const QByteArray &key);
bool restrict(const Saved::Device &device);
bool shut();                        // For everyone who comes by address.
bool leaveTeam();                   // For people of the workspace.
QList<Saved::Device> guests();      // Who came in that way while nobody was here.
QByteArray mark(const Entrance::Settings &settings); // Empty if they let nobody in.
void apply(const Settings &settings);
// What the process that serves the sign-in screen reads.
struct Store {
    QByteArray local, internet;
    Settings settings;
    QString relayUrl;
    QList<Saved::Device> devices;
    Entrance::Settings entrance;
    QByteArray teamKey,teamInfo;    // See TeamUnattended::Enrolled.
    QByteArray digest() const;      // To notice a change.
};
std::optional<Store> store();
// That process keeps who came in by themselves, also how long that lasts.
bool welcome(const Saved::Device &device);
QByteArray request(const QString &text);
}
