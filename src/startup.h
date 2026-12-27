#pragma once
#include "unattended.h"
#include <QString>
#include <functional>
class QWidget;
// Opening at sign-in, on by default. Each launch adds or repairs the entry
// that starts this copy when the person signs in, unless they turned it off
// here or in the system's own startup settings. That start carries
// `background`, so FluxDesk waits in the tray for allowed devices.
namespace flux::Startup {
inline constexpr char background[]="--background";
// Whether the entry starts this copy, and the system lets it.
bool enabled();
bool setEnabled(bool on);
// Whether the person turned this app's entry off in the system, such as
// Login Items on a Mac or Task Manager on Windows. Only they can undo that there.
bool turnedOffInSystem();
// The person's choice in Startup and sign-in. On until they turn it off.
bool wanted();
void setWanted(bool on);
// Both at once, as someone who chooses it. False if the entry could not change.
bool choose(bool on);
#ifdef Q_OS_WIN
// An installer's entry that opens it for everyone who signs in. It ends at once
// for those who turned that off, so nobody needs an administrator for it.
inline constexpr char everyone[]="--for-everyone";
bool forEveryone();
bool setForEveryone(bool on);
#endif
// Adds the entry quietly when it is wanted and missing, also after the app
// moved. An entry the person removed since stays removed.
void applyDefault();
// Starts this copy again, once the profile is free.
void reopen();
// What starts this app: the program itself, or the AppImage that it is in.
QString program();
// Access before sign-in is set up for this person, and those who may connect
// without asking are no longer the same or may do more now. Only an
// administrator can add to it.
bool accessDiffers();
// `service` is called before access before sign-in changes, and again after.
void settings(QWidget *parent,bool personal,const Unattended::Settings &stream={},std::function<void(bool changing)> service={});
// Whether the person's desktop is the one at the screen. Not while someone else
// is, or a sign-in screen, and this one waits behind it. True if nobody can say.
bool atScreen();
#ifdef Q_OS_MACOS
bool openWindows(const QString &target);
// Whether the app is told to quit because someone logs out, restarts or shuts down.
bool systemQuits();
#endif
}
