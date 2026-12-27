#pragma once
#include "pake.h"
#include "places.h"
#include "saveddevices.h"
#include <QObject>
#include <QTcpSocket>
#include <atomic>
#include <memory>
class QTimer;

// Connecting to a computer by its address or name. An address says nothing
// about who is there, so before a session both sides meet here for a moment:
// the viewer learns whether it knows this computer already and what it asks
// for, proves the permanent password without telling it, and leaves with saved
// access. The session then starts like that of any saved computer. The host's
// side is in reception.h.
//
// Each message is a length of two bytes, a letter and its content:
//   H  viewer  "FluxDesk", version, 16 random bytes
//   G  host    "FluxDesk", version, Front::Flag, two marks of 16 bytes, salt, seconds to wait
//   S  viewer  how it comes in, and its share for the password (pake.h)
//   A  host    its share and proof
//   P  viewer  its proof
//   K  host    who it is, as Saved::hostInfo(), sealed
//   V  viewer  its key for this host, whether to remember it and its name, sealed
//   O  host    until when it may come back, sealed
//   N  host    Front::No and seconds, instead of any answer
namespace flux {
namespace Front {
constexpr quint16 port=43133; // TCP
constexpr quint8 version=1;
constexpr int longest=512;
enum Flag : quint8 { Password=1, ShowsCode=2, Account=4, Busy=8 };
enum Way : quint8 { ByPassword=0, ByAccount=1 };
enum No : quint8 { Wrong=1, Wait=2, InUse=3, Closed=4, Failed=5 };
const QByteArray name("FluxDesk");
QByteArray message(char kind,const QByteArray &content);
// The next one, or nothing yet. False for something that is none of ours.
bool take(QByteArray &buffer,char &kind,QByteArray &content);
// What a computer answers to 16 random bytes. Only those who know its key
// recognize it, so the answer tells nobody else that it is the same computer.
QByteArray mark(const QByteArray &hostKey,const QByteArray &random);
// The same steps as with a password, where Tailscale already vouches for both.
Pake::Secret vouched();
QByteArray context(Way way,const QByteArray &hello,const QByteArray &greeting);
}

class Knock final : public QObject {
    Q_OBJECT
public:
    enum class Problem {
        Unknown,      // Nobody knows this name.
        Internet,     // It leads to the internet.
        NoTailscale,  // It leads to Tailscale, which is not connected here.
        Silent,       // Nobody answers there.
        Other,        // Something else does.
        Nothing,      // It lets nobody in this way.
        Wrong,        // Another password.
        Wait,         // Too many wrong ones. See seconds().
        InUse,        // Someone is connected there.
        Failed
    };
    Q_ENUM(Problem)
    explicit Knock(QObject *parent=nullptr);
    ~Knock() override;
    // Looks the computer up and asks what it wants. Then answered() or failed().
    void start(const Places::Typed &place);
    // What it said. A computer can want nothing more, see is().
    bool wantsPassword() const {return flags&Front::Password;}
    bool showsCode() const {return flags&Front::ShowsCode;}
    bool knowsAccount() const {return flags&Front::Account;}
    bool busy() const {return flags&Front::Busy;}
    int seconds() const {return pause;}
    bool is(const QByteArray &hostKey) const; // Whether it is this saved computer.
    Places::Typed place() const {return typed;}
    QHostAddress address() const {return at;} // Where it answered.
    // Comes in with the password, or without one if it knows our account.
    // Then admitted() or failed(). Can be repeated after a wrong password.
    void enter(const QString &password,bool remember);
    void cancel();
    // Whether FluxDesk answers there. It waits up to five seconds.
    static bool there(const QString &place,const std::atomic<quint8> &stop);
    // Only a computer that is reached through Tailscale can say that Tailscale
    // vouches for us. Anyone else could say so to get around the password,
    // which also proves who that computer is. Tests have no Tailscale.
    bool anywhere=false;
signals:
    void answered();
    void failed(flux::Knock::Problem problem);
    // Saved access, not yet in the list.
    void admitted(flux::Saved::Device device);
private:
    void dial();
    void connected(QTcpSocket *socket);
    void read();
    bool handle(char kind,const QByteArray &content);
    void prove(const Pake::Secret &secret);
    void fail(Problem problem);
    void drop();
    Places::Typed typed;
    QList<QHostAddress> addresses;
    QList<QTcpSocket *> calls;
    QTcpSocket *line=nullptr;
    QTimer *deadline;
    QHostAddress at;
    QByteArray buffer,random,hello,greeting,marks,salt;
    quint8 flags=0;
    int pause=0;
    bool entering=false,remember=true;
    QString password;
    std::unique_ptr<Pake::Prover> prover;
    QByteArray sending,receiving,secretKey;
    Saved::Device device;
    int round=0; // Answers for an earlier start or try come too late.
};
}
