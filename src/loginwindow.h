#pragma once
#include "unattended.h"
#include "link.h"
#ifdef Q_OS_LINUX
#include "linuxseat.h"
#endif
#include <QObject>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <sys/types.h>

// macOS and Linux: access before anyone signs in. An administrator copies this
// app to a folder only administrators can change and lets the system start it,
// as root and without a window. It answers whom the administrator allowed, as
// the Windows service does before sign-in.
//
// On a Mac a LaunchAgent runs it only while the login window shows. Signing in
// ends it, and the person's own FluxDesk takes over. On Linux a systemd service
// runs it from the start. It leaves a desktop with X11 to the person's own
// FluxDesk, once that runs. With Wayland that would have to ask someone to
// pick a screen each time, so the service goes on there. See loginlinux.cpp.
//
// Three places hold the state:
// - the store, readable only by root, with the host keys, settings and the
//   devices the administrator allowed,
// - a status file anyone can read, so the app can show what is set up, and
// - the list of devices that the person still allows, in their own folder.
//   The agent serves only devices in both lists, each with the permissions
//   that both grant. Removing a device or a permission needs no administrator.
namespace flux {class Halls;class Reception;class SharedInput;class TeamHost;}
namespace flux::LoginWindow {
quint8 flags(const Saved::Device &device);
quint8 more(const Saved::Device &device);
struct Status {
    bool installed=false; // Set up on this computer.
    bool ours=false;      // With the saved access of this person and edition.
    bool current=false;   // The same version as this program.
    bool runs=true;       // Not known to have ended.
    QList<QByteArray> devices;
    QHash<QByteArray,int> grants; // The flags of each.
    QByteArray entrance;  // As Unattended::mark() names the password and accounts.
    QByteArray team;      // As TeamUnattended::mark() names the computer of a workspace.
    QByteArray visitors;  // Who controls this computer through it now, see loopguard.h.
    // Whether this device can do there what it can do here.
    bool knows(const Saved::Device &device) const {
        const auto it=grants.constFind(device.key);
        return devices.contains(device.key) && (it==grants.constEnd() || !(flags(device)&~*it));
    }
    bool serving() const {return installed && ours && runs && (!devices.isEmpty() || !entrance.isEmpty() || !team.isEmpty());}
};
Status status();
// Whether this system can have it at all.
bool available();
using Outcome=Unattended::Outcome;
// The system asks for an administrator. Call these off the main thread.
Outcome setUp(const Unattended::Settings &settings,const QList<Saved::Device> &allowed,bool others=true);
Outcome turnOff();
// Narrows access at the login window to these devices and permissions.
// Without an administrator nothing can be added. Quick when not set up.
bool publish(const QList<Saved::Device> &allowed);
// Who came in by address at the login window since the last time someone
// asked, for the list of the person who set it up.
QList<Saved::Device> arrivals();
// Handles --login-window (the agent), --login-window-request,
// --login-window-setup <request> and --login-window-remove. -1 for anything else.
int run(int argc,char **argv);

// The parts below are for tests and the command line.
enum Flag : quint8 { Control=1, Files=2, Gamepads=4, Privacy=8, Local=16, DisplayChanges=32, PowerControls=64 };
quint8 flags(const Saved::Device &device);
quint8 more(const Saved::Device &device);
struct Store {
    QByteArray local,internet;   // Host keys.
    Unattended::Settings settings;
    QString owner,version;
    QByteArray ways;             // Relays::Carried
    QByteArray doors;            // ShellDoor::keys()
    QByteArray guard;            // Guard::Rules. Those in the person's list count as well.
    QList<Saved::Device> devices;
    Entrance::Settings entrance; // The way in by address, see entrance.h.
    QByteArray teamKey,teamInfo; // See TeamUnattended::Enrolled and teamhost.h.
    bool hold=false;             // Someone wanted it for privacy mode, also if nobody may come. See holdservice.h.
    uid_t uid=0;                 // The person who set it up,
    QString home;                // and their home folder, which holds their list.
};
// Where things live. Tests point the root folder elsewhere.
struct Places {
    QString base;     // /Library/Application Support/<id>/LoginWindow, or /var/lib/<id>
    QString agents;   // /Library/LaunchAgents, or /etc/systemd/system
    QString logs;     // /Library/Logs, or nothing where the system's journal has it.
    static Places system();
    QString store() const {return base+"/access.json";}
    QString status() const {return base+"/status.json";}
    // Who came in by address while the login window showed. Anyone can read it.
    QString arrivals() const {return base+"/arrivals.json";}
};
QString label();
// The list the person keeps, under a home folder.
QString allowedPath(const QString &home);
QString requestPath(const QString &home);
// What the app writes for the administrator's step, and what that step reads.
// Without `others`, nobody may come by address, through a workspace or with a key.
QByteArray request(const Unattended::Settings &settings,const QList<Saved::Device> &allowed,bool others=true);
std::optional<Store> parse(const QByteArray &json,bool store);
// Writes the store, the status and what starts the app at `program`. The
// files belong to `owner` (root outside tests), the store readable only by it.
bool install(const Store &store,const Places &places,const QString &program,uid_t owner,QString *why=nullptr);
// The store when it and its folder belong to `owner` and only it can change them.
std::optional<Store> load(const Places &places,uid_t owner,QString *why=nullptr);
// Devices of the store that the person's list still allows, with the
// permissions both grant. No list, nobody.
QList<Saved::Device> effective(const Store &store);
// Whether the person still lets people in by address, with these very settings.
QByteArray guardOf(const Store &store); // From which addresses this person lets others in by now.
bool entranceHolds(const Store &store);
// Whether this computer still answers that workspace, with this very key.
bool teamHolds(const Store &store);
// Those who came in that way and still may: the settings are the same, and the
// person has not removed them since.
QList<Saved::Device> welcomed(const Store &store,const Places &places,uid_t owner);
bool welcome(const Saved::Device &device,const Store &store,const Places &places,uid_t owner);

// Reads a file that only `owner` may change, without following a link at
// its end, waiting on a pipe or reading more than `limit`.
std::optional<QByteArray> readOwned(const QString &path,uid_t owner,bool secret,qint64 limit,QString *why=nullptr);
// A folder that only `owner` can change, and so are those it is in, up to
// one that the system owns.
bool safeFolder(const QString &path,uid_t owner);
bool makeFolder(const QString &path,uid_t owner);
int runTool(const QString &program,const QStringList &arguments);
// What differs between macOS and Linux.
QString servicePath(const Places &places);
QByteArray serviceText(const Places &places,const QString &program);
// As root: puts this program where only administrators can change it, and
// starts it there or prepares its end.
bool placeProgram(const Places &places,QString *program,QString *why);
bool startService(const Places &places,QString *why);
void endService(const Places &places);
bool serviceRuns(const Places &places);
bool removeProgram(const Places &places);
Outcome elevated(const QStringList &arguments,const QString &prompt);
int agentMain(int argc,char **argv);

// The process at the login window. No window, no sound, and a few visitors at a time.
class Agent final : public QObject {
public:
    Agent(Places places,uid_t owner,CaptureFactory capture,Link::InputSink sink);
    ~Agent() override;
    void listen();
    // Signing in ends the login window. The visitor is told to expect this computer back.
    void leave();
    void tellVersion();
    void tellVisitors();
    // For tests: whether a visit is on, and generated displays.
    int visiting() const {return int(visits.size());}
    void setDisplays(std::function<QVector<Display>()> list) {screens=std::move(list);}
private:
    void reload();
    void follow();
    struct Visit {
        Link *link=nullptr;
        Saved::Device visitor;
        bool begun=false;    // Its access was looked at, and it may see the screen.
        bool live=false,leads=false;
    };
    Visit *visitOf(const Link *l);
    bool full() const;
    void shareOut();
    // A session of its own for someone who comes, on a thread of its own.
    Link *enter(const Saved::Device &device);
    void arrived(int way,quint64 visitor,const QByteArray &peer);
    void begin(Link *l,const Saved::Device &device);
    void show(Link *l,const Saved::Device &device,const Unattended::Settings &stream);
    void lead();
    void offerShells();
    void finished(Link *l,const QString &error);
    void receive();
    void answerWorkspace(const Store &store);
    void findScreens(std::function<void(QVector<Display>)> then);
    class flux::TeamHost *workspace=nullptr;
    bool admit(const Saved::Device &device);
    std::optional<Saved::Device> find(const Store &store,const QByteArray &key,bool local) const;
    Reception *reception;
    Places places;
    uid_t owner;
    CaptureFactory capture;
    Link::InputSink sink;
    std::function<QVector<Display>()> screens;
    Halls *halls;
    QList<Visit> visits;
    std::shared_ptr<SharedInput> input; // One pointer and one keyboard for all of them.
    bool leaving=false;
    bool away=false;     // Linux: the person's own app answers for now.
#ifdef Q_OS_LINUX
    Seat::Session session;
#endif
    qint64 followed=0;
    Unattended::Settings settings;
    QByteArray seen; // The files as last read, to notice changes.
    QByteArray told="?"; // The visitors in the status file. Those of a process before this one are gone.
    std::shared_ptr<void> awake;
};
}
