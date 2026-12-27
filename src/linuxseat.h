#pragma once
#include "linuxscreen.h"
#include <QByteArray>
#include <QString>
#include <sys/types.h>

// Who is at this computer's own screen, as the login manager of the system
// has it: a sign-in screen, someone's desktop, or nobody.
namespace flux::Seat {
struct Session {
    QByteArray id,type,kind;   // Such as "c1", "wayland" and "greeter". Empty if there is none.
    uid_t person=0;
    bool signedIn() const {return kind.startsWith("user");}
    bool desktop() const {return kind.startsWith("user") && (type=="x11" || type=="wayland" || type=="mir");}
    bool operator==(const Session &) const=default;
};
Session now();
// Whether that person has the app open. A desktop with X11 can be shared by
// the app itself, with everything that takes a signed-in person.
bool appRuns(uid_t person,const QStringList &programs,const QByteArray &session={}); // In this session only, if it is given.
// Whether the session of this process is the one at the screen. True if nobody can say.
bool atScreen();
// The keyboard layout that the person at the screen uses, if their desktop says so.
Kernel::Layout layout(const Session &session);
}
