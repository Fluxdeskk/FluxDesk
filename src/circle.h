#pragma once
#include "model.h"
#include "saveddevices.h"
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <functional>
#include <optional>

// The devices of one person show the same list of computers: which there are,
// and what someone noted about them (marks.h). No server has the list. The
// devices call each other when they are on, directly or through a relay that
// sees nothing of it, and each keeps what it heard, so that the news of one
// also reach another that is never on at the same time (net/src/circle.rs).
//
// Each device tells only which computers let itself in. Nobody else gets in by
// that: another device still needs its own permission from that computer. Where
// a computer allows it, the device that has access brings the others along the
// next time it is there (bringlink.cpp), with the keys they wrote down for it.
//
// A new device is taken in with a code that one of the others shows, and
// someone there has to agree. All others say that it is there now. A device
// that was taken out gets nothing more and has to start again with a new
// identity.
//
// Whoever has a device that was lost can change its program. So each device
// signs what it says about itself and whom it takes out, and the others pass
// that on as it is. Nobody can speak for another one. And each remembers through
// whom it heard of another. When one is taken out, those that came through it
// since then go too, except where someone decided otherwise.
namespace flux {
class Circle final : public QObject {
    Q_OBJECT
public:
    struct Member {
        QByteArray key;    // Its identity here, 32 bytes.
        QString name;
        int system=0;      // As in Saved::Device.
        QByteArray routes; // Where it can be called without a relay.
        // Not told to others: when this device last heard from it, and when for
        // the first time. In milliseconds since 1970.
        qint64 met=0,seen=0;
        // Who told of it here, whom that one has it from, and so on. The last
        // one let it in. Empty if this device did.
        QList<QByteArray> trail;
    };
    explicit Circle(QObject *parent=nullptr);
    ~Circle() override;
    // Whether it may work at the moment, and how. Costs nothing before this
    // device belongs to others.
    void update(bool allowed,RelayAccess relays);
    bool on() const {return !others().isEmpty();}
    QByteArray self() const {return me;} // Empty until there is an identity.
    QList<Member> others() const; // Without this device.
    QList<Member> through(const QByteArray &key) const; // Those that came through this one since this device belongs to them.
    // Tells the others what changed here, soon.
    void share();
    void callAll(); // Now, such as when someone looks at the list.
    // The computers that let in another device but not this one. `via` says which.
    QList<Saved::Device> elsewhere() const;

    // For a session with one of them: the keys and names of the other devices
    // that would like to connect there too, and what that one answered. Each is
    // brought to a computer once, whatever key it asks with later.
    QList<std::pair<QByteArray,QString>> wanting(const QByteArray &computer) const;
    void letIn(const QByteArray &computer,const QByteArray &key,bool in=true);

    // On a device that has the list: invited() has what the code leads to. Then
    // someone waits for the new device, asks() comes, and one of the answers.
    void invite();
    bool inviting() const {return !token.isEmpty();}
    void endInvite();
    bool admit(const QByteArray &key); // False if there is no room for it, or it was taken out before.
    void refuse(const QByteArray &key);
    // On the new device, which must not belong to others yet: what came with the code.
    static bool invites(const QString &text) {return text.startsWith(QStringLiteral("fluxdesk-devices:"));}
    bool join(const QString &text);
    bool joining() const {return host.has_value();}
    void endJoin();
    void remove(const QByteArray &key);
    void leave();
    // Tests have several devices in one program, so each keeps its things elsewhere.
    static inline QString place=QStringLiteral("circle");
    static inline int certain=20000;   // After a device turned this one away, it is asked again after so many ms.
    static inline bool loopback=false; // They are on this computer, so its own address counts.
    static inline int mostCalls=12;    // To all others, within a minute.
    std::function<QList<Saved::Device>()> computers;
    std::function<QByteArray(const QByteArray &)> keyFor; // What a device calls itself at a computer.
    std::function<bool(const Saved::Device &)> keep;
    // What this device would tell, and what it makes of what another one told.
    // The transport adds the time there in front of it.
    QByteArray pack(bool brief=false) const; // `brief`: without what others say, and without notes.
    bool merge(const QByteArray &told,const QByteArray &from,bool first=false);
signals:
    void listChanged();    // Computers of the others, or what is noted about any.
    void devicesChanged(); // Who belongs to it, or what is known about them.
    void invited(QString text);
    void asks(QByteArray key,QString name,int system);
    void unasked(); // It does not wait any longer.
    void joined(QString name); // Of the device that let this one in.
    void failed(bool declined); // Joining did not work.
    void removed();        // Another device took this one out.
    void appeared(QString name,QString by); // Another device let in a new one.
    void vanished(QString name,QString by); // Another one took it out. Nobody, if it left by itself.
    void parted(QString name); // It turns this device away from now on.
    void broughtTo(QString computer,QString by); // This device can connect there now, as another one brought it.
private:
    struct Ear;
    // What a device says about itself, signed: where it is, its computers, its
    // keys for those it would like to reach as well, whom it brought where, and
    // which devices it let in.
    struct Card {QByteArray text,seal;qint64 number=0;QJsonArray computers,let;QJsonObject wants,brought;};
    static bool open(const QByteArray &text,const QByteArray &seal,Member *who,Card *card);
    void heard(const QByteArray &from,int what,const QByteArray &text);
    // `seal`: whoever took it out signs that. `known`: it belonged to those here.
    struct Gone {qint64 at=0;QByteArray by,seal;bool known=false;};
    QList<Member> strike(const QByteArray &key,const Gone &gone); // It is out since then. All that go with it.
    void note(const QByteArray &key,const Gone &gone);
    QJsonObject everyGone(bool here=false) const;
    QSet<QByteArray> about() const; // Those that notes can be about.
    bool begin();   // Makes an identity where there is none.
    void open();
    void close();
    void tell(bool now);
    bool refresh(); // What this device says about itself and its computers.
    void load();
    void store();
    void drop();    // What is on the disk.
    void forget();  // A new start, with another identity.
    QJsonArray mine() const;
    QJsonObject wants() const;
    bool claim();   // Computers that let this device in, because another one brought it.
    Member *member(const QByteArray &key);
    QString path(const char *what) const;
    const QString home=place;
    QByteArray me,secret;          // The own identity. Empty until there is one.
    QList<Member> members;         // This device is one of them.
    QHash<QByteArray,Card> cards;  // By their identity.
    QHash<QByteArray,Gone> gone;   // Taken out for good, since when and by whom.
    void *circle=nullptr;
    Ear *ear=nullptr;
    bool allowed=false,leaving=false;
    RelayAccess relays=RelayAccess::Disabled;
    int ways=0,kinds=0;            // Which relays, proxy and addresses it was opened with.
    QTimer soon,round;
    QElapsedTimer clock;
    qint64 called=0;
    QList<qint64> calls;           // To everyone, lately.
    QByteArray saying;             // What the own card says, without its number.
    QByteArray told,toldTo;      // What the transport has at the moment.
    QByteArray stored;           // And what the file has.
    bool toldOpen=false,wantsInvite=false;
    QHash<QByteArray,qint64> denied; // Who turned this device away, and when for the first time.
    QHash<QByteArray,qint64> away;   // Who did so for good. Others may tell of it for a while.
    QJsonObject refused;             // Devices, and the computers that did not want them.
    mutable QHash<QByteArray,QByteArray> wished; // Whose keys wanting() gave out.
    bool farewell=false;             // One was taken out lately and should hear so when it calls.
    bool owed=false;             // The others have not been called about the latest yet.
    QByteArray token;            // For the new device that someone here waits for.
    std::optional<Member> asked; // The one that asks at the moment.
    struct Host {QByteArray key,routes,token;};
    std::optional<Host> host;    // The device that lets this one in.
    QSet<QByteArray> claimed;    // Computers this device got that way before. Someone may have removed one since.
};
}
