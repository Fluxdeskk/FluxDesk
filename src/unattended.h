#pragma once
#include "entrance.h"
#include "guard.h"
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
    bool picture=true; // They may choose the picture within the limits above, see picturelink.cpp.
};
struct Status {
    bool running=false;
    // It is installed and gives no answer, or does not run at the moment. Nobody knows then whom it lets in, so this is
    // not the same as none: what is taken back here does not count there yet. `ours` and `entrance` are from its last answer.
    bool silent=false,asleep=false;
    bool unheard() const {return ours && (silent || asleep);}
    bool ours=false;     // It uses the saved access of this person and edition.
    bool computer=false; // An administrator set it up for the whole computer, see commands.h.
    bool current=false;  // It is the same version.
    QString edition;     // Which program set it up, Full or Lite. Empty from an earlier version.
    QList<QByteArray> devices;
    QHash<QByteArray,int> grants; // What each of them may do there, as flags of the service.
    bool lessened=false; // Someone took a way in away since an administrator set it up.
    QByteArray team;     // With which key and list it answers a workspace, as TeamUnattended::mark() names them.
    QByteArray visitors; // Who controls this computer through it now, as LoopGuard::visitors() tells.
    QByteArray entrance; // Which password and accounts let someone in, as mark() names them.
    // Without either it only covers the displays for privacy mode.
    // One that is silent runs, and may answer in place of this window all the same.
    bool serving() const {return ours && !asleep && (silent || !devices.isEmpty() || !entrance.isEmpty());}
    bool answersTeam() const {return ours && !asleep && (silent || !team.isEmpty());}
    // Whether this device can do there what it can do here.
    bool knows(const Saved::Device &device) const;
    // Whether it can do more there, as something that was taken back did not arrive.
    bool exceeds(const Saved::Device &device) const;
};
// Asks the service. Quick, also if there is none.
Status status();
#ifdef Q_OS_WIN
bool ofComputer(); // Whether it was set up for the whole computer. For an administrator, also if it gives no answer.
#endif
// Windows asks for an administrator. Call these off the main thread.
enum class Outcome { Done, Cancelled, Failed };
// `others`: also those who come by address or through a workspace, as they may
// here. Not where someone only asked for a cover over the displays.
Outcome setUp(const Settings &settings,const QList<Saved::Device> &allowed,bool others=true);
Outcome turnOff();
// Without an administrator, access can only be taken away.
bool revoke(const QByteArray &key);
// The same for several. What the service did not hear stays on a list until it does: `owed` are those of them that
// were not allowed again since.
bool takeOut(const QList<QByteArray> &gone);
QList<QByteArray> owed(const QList<Saved::Device> &allowed);
bool restrict(const Saved::Device &device);
bool endRecording(const QByteArray &key); // The rest of its access stays.
bool shut();                        // For everyone who comes by address.
bool leaveTeam();                   // For people of the workspace.
QList<Saved::Device> guests();      // Who came in that way while nobody was here.
QByteArray mark(const Entrance::Settings &settings); // Empty if they let nobody in.
void apply(const Settings &settings);
// From which addresses visitors may come by now. This comes on top of what an
// administrator approved.
bool guard(const Guard::Rules &rules);
// What the process that serves the sign-in screen reads.
struct Store {
    QByteArray local, internet;
    Settings settings;
    QByteArray ways;                // Relays::Carried
    QByteArray doors;               // ShellDoor::keys()
    QList<QByteArray> guards;       // Guard::Rules, all of which count.
    QList<Saved::Device> devices;
    Entrance::Settings entrance;
    QByteArray teamKey,teamInfo;    // See TeamUnattended::Enrolled.
    QByteArray digest() const;      // To notice a change.
};
std::optional<Store> store();
// That process keeps who came in by themselves, also how long that lasts.
bool welcome(const Saved::Device &device);
// Who controls this computer through the service now, for the person's own app.
void showVisitors(const QByteArray &visitors);
// By which list people of a workspace come in from now on, see TeamUnattended::Enrolled.
bool keepTeam(const QByteArray &info,const QByteArray &mark);
QByteArray request(const QString &text);
}
