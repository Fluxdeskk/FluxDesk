#pragma once
#include <QString>
class QLockFile;

// One launch at a time owns a profile. Someone who opens a new version while
// the earlier one still runs in the background wants the new one, so the
// earlier one ends and this one goes on. The other way around, the launch goes
// to the one that runs, as it always did.
namespace flux::TakeOver {
struct Other {
    qint64 pid=0;
    QString version;   // Empty up to 1.0.2, which did not write it down.
    QString program;   // Its executable, as far as the system tells.
};
// Says beside the lock what runs now. Right after the lock was taken.
void note(const QString &profile);
Other running(const QLockFile &lock,const QString &profile);
// Whether this launch takes its place: it is newer, or an installer (--replace) put it somewhere else.
bool due(const Other &other,bool replace);
// Ends the other one, politely first, and takes the lock. `name` is that of its local server.
bool end(QLockFile &lock,const QString &name,const Other &other);
// Moves a released copy in Downloads, on the desktop or in Documents to the trash, if there is nothing else
// in it. Never one that someone built or installed. Takes a while. False when it stays.
bool tidy(const QString &program,QString *where=nullptr);
// The folder, app or file that tidy() would move, or empty.
QString loose(const QString &program,const QStringList &folders);
}
