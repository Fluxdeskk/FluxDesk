#pragma once
#include "unattended.h"
#include "link.h"
#include <QObject>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <sys/types.h>

// macOS: access at the login window. An administrator copies this app to a
// folder only administrators can change and adds a LaunchAgent that macOS
// starts, as root and without a window, only while the login window shows.
// It answers the saved devices that the administrator allowed, as the Windows
// service does before sign-in. Signing in ends it, and the person's own
// FluxDesk takes over their saved devices.
//
// Three places hold the state:
// - the store, readable only by root, with the host keys, settings and the
//   devices the administrator allowed,
// - a status file anyone can read, so the app can show what is set up, and
// - the list of devices that the person still allows, in their own folder.
//   The agent serves only devices in both lists, each with the permissions
//   that both grant. Removing a device or a permission needs no administrator.
namespace flux::LoginWindow {
struct Status {
    bool installed=false; // Set up on this Mac.
    bool ours=false;      // With the saved access of this person and edition.
    bool current=false;   // The same version as this program.
    QList<QByteArray> devices;
    bool serving() const {return installed && ours && !devices.isEmpty();}
};
Status status();
using Outcome=Unattended::Outcome;
// macOS asks for an administrator. Call these off the main thread.
Outcome setUp(const Unattended::Settings &settings,const QList<Saved::Device> &allowed);
Outcome turnOff();
// Narrows access at the login window to these devices and permissions.
// Without an administrator nothing can be added. Quick when not set up.
bool publish(const QList<Saved::Device> &allowed);
// Handles --login-window (the agent), --login-window-request,
// --login-window-setup <request> and --login-window-remove. -1 for anything else.
int run(int argc,char **argv);

// The parts below are for tests and the command line.
enum Flag : quint8 { Control=1, Files=2, Gamepads=4, Privacy=8, Local=16, DisplayChanges=32, PowerControls=64 };
quint8 flags(const Saved::Device &device);
struct Store {
    QByteArray local,internet;   // Host keys.
    Unattended::Settings settings;
    QString relayUrl,owner,version;
    QList<Saved::Device> devices;
    uid_t uid=0;                 // The person who set it up,
    QString home;                // and their home folder, which holds their list.
};
// Where things live. Tests point the root folder elsewhere.
struct Places {
    QString base;     // /Library/Application Support/<id>/LoginWindow
    QString agents;   // /Library/LaunchAgents
    QString logs;     // /Library/Logs
    static Places system();
    QString store() const {return base+"/access.json";}
    QString status() const {return base+"/status.json";}
};
QString label();
// The list the person keeps, under a home folder.
QString allowedPath(const QString &home);
QString requestPath(const QString &home);
// What the app writes for the administrator's step, and what that step reads.
QByteArray request(const Unattended::Settings &settings,const QList<Saved::Device> &allowed);
std::optional<Store> parse(const QByteArray &json,bool store);
// Writes the store, status and LaunchAgent for an app at `program`. The
// files belong to `owner` (root outside tests), the store readable only by it.
bool install(const Store &store,const Places &places,const QString &program,uid_t owner,QString *why=nullptr);
// The store when it and its folder belong to `owner` and only it can change them.
std::optional<Store> load(const Places &places,uid_t owner,QString *why=nullptr);
// Devices of the store that the person's list still allows, with the
// permissions both grant. No list, nobody.
QList<Saved::Device> effective(const Store &store);

// The process at the login window. No window, no sound, one visitor at a time.
class Agent final : public QObject {
public:
    Agent(Places places,uid_t owner,CaptureFactory capture,Link::InputSink sink);
    ~Agent() override;
    void listen();
    // Signing in ends the login window. The visitor is told to expect this Mac back.
    void leave();
    // For tests: whether a visit is on, and generated displays.
    bool visiting() const {return link!=nullptr;}
    void setDisplays(std::function<QVector<Display>()> list) {screens=std::move(list);}
private:
    void reload();
    void begin(Link *l,const Saved::Device &device);
    void finished(const QString &error);
    void closeListeners();
    Places places;
    uid_t owner;
    CaptureFactory capture;
    Link::InputSink sink;
    std::function<QVector<Display>()> screens;
    std::array<Link *,2> listeners{};
    Link *link=nullptr;
    Saved::Device visitor;
    bool leaving=false;
    QByteArray seen; // The files as last read, to notice changes.
    std::shared_ptr<void> awake;
};
}
