#pragma once
#include <QByteArray>
#include <QList>
#include <QMetaType>
#include <QString>
#include <QVector>
#include <optional>

// The people who are signed in to a Windows PC at the same time. A saved device
// that may do so chooses whose screen it sees, through access before sign-in.
// winsessions.cpp asks Windows, the service moves the process that serves the
// visit (packaging/serviceplace.h), and sessionslink.cpp has the messages.
namespace flux {
struct SignedIn {
    quint32 id=0;
    QString name;      // Of the account. Empty: nobody is signed in, so this is the sign-in screen.
    bool screen=false; // What people see at the computer itself.
    bool active=false; // On a screen, there or over Remote Desktop.
    bool shown=false;  // The viewer sees this one.
    bool operator==(const SignedIn &) const=default;
    // Windows draws nothing for it. Its person signs in first.
    bool asksPassword() const {return !active && !screen;}
    bool elsewhere() const {return active && !shown && !name.isEmpty();}
};
namespace Sessions {
constexpr int most=32,longestName=64; // Of a name, in bytes of UTF-8.
// As Windows has them.
struct Found {quint32 id=0;QString name,domain;bool active=false;};
// What someone who may choose gets to see. `screen` is the session at the
// computer itself and `shown` the one of this process. Who only watches could
// type no password, so those that need one are left out.
QVector<SignedIn> listed(const QList<Found> &found,quint32 screen,quint32 shown,bool control);
// What to do about a choice, and what the viewer hears.
enum class Step { Nothing, Screen, Session, SignIn };
enum Answer : quint8 { Moves, Here, Others, Gone, Refused, Failed };
struct Plan {Answer answer=Failed;Step step=Step::Nothing;};
// `visits`: everyone who is connected through this process. All of them would move.
Plan plan(const QVector<SignedIn> &people,quint32 id,bool allowed,bool control,int visits);
QString answerText(quint8 answer,const SignedIn &chosen);
QString describe(const SignedIn &one); // In one line.
QString place(const SignedIn &one);    // What to say below the name.
// Messages of the Machine kind, see hostcontrol.h. The list comes in parts: op,
// 0, part, parts, and then for each its number in four bytes, its flags, the
// length of the name and the name. An answer: op, 1, answer.
enum Flag : quint8 { AtScreen=1, Active=2, Shown=4 };
QList<QByteArray> pack(const QVector<SignedIn> &people);
struct Part {int part=0,parts=0;QVector<SignedIn> people;};
std::optional<Part> readPart(const QByteArray &b);
// Whether the parts so far can be one list: every number once, and one screen
// and one that is shown at most.
bool together(const QVector<SignedIn> &people);
// To the host: op alone for the list, or with a number to see that one.
QByteArray wish(quint32 id);
std::optional<quint32> readWish(const QByteArray &b); // 0 for the list.
#ifdef Q_OS_WIN
QList<Found> found();
quint32 own();    // The session of this process.
quint32 screen(); // 0xffffffff while Windows changes it.
#endif
}
}
Q_DECLARE_METATYPE(flux::SignedIn)
