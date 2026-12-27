#pragma once
#include "entrance.h"
#include "knock.h"
#include <QObject>
#include <QSet>
#include <functional>
#include <memory>
class QTcpServer;

namespace flux {
// The host's side of connecting by address, see knock.h. It listens as long as
// there is a way in, for computers on private networks and on Tailscale, and
// never for the internet. It lets nobody see or do anything: whoever proves
// the password, or belongs to a chosen Tailscale account, leaves as a saved
// device and then connects like one.
class Reception final : public QObject {
    Q_OBJECT
public:
    struct House {
        QByteArray local,internet;  // Public keys of this computer, see Saved::Identity.
        Entrance::Settings rules;
        bool code=false;            // Someone here shows a code.
        bool busy=false;            // A session is on, so nobody else can connect.
        bool asks=false;            // Someone is here who can be asked, and wants to be.
        bool known=false;           // Saved devices may ask whether it is this computer.
        bool trusted=false;         // This process may do more than a person, so it runs only what the system owns.
        bool open() const {return local.size()==32 && (rules.open() || code || known || asks);}
    };
    // What all doors of a computer remember together, as they lead to the same password and the same person.
    struct Memory {
        // After a few times there is a wait, each time longer. An hour without another one ends that.
        struct Limit {
            int times=0;
            qint64 until=0,last=0;
            int wait(qint64 now) const;
            void count(qint64 now,int free);
            void takeBack(int free);
        };
        Entrance::Tries tries;
        qint64 lastCode=0;           // The step of the last code that was right. It does not work again.
        QHash<QString,Limit> turned; // Whoever was turned down has to wait before asking again.
        Limit questions;             // The same for everyone, as one computer can have many addresses.
        Limit exchanges;             // That got our half of the number and led to no question. Someone in
                                     // between could go on with these until both numbers are the same.
    };
    explicit Reception(QObject *parent=nullptr,std::shared_ptr<Memory> memory={});
    ~Reception() override;
    // Opens, changes or closes it.
    void update(const House &house);
    void close() {update({});}
    bool listening() const;
    // Adds someone to those who may connect, at once and for good. False if it
    // can't be done now.
    std::function<bool(const Saved::Device &)> admit;
    // Someone wants to be let in, and this person decides within Front::patience. See Asking.
    struct Question {quint64 id=0;QString name,address,digits;};
    void decline(quint64 id);
    void later(quint64 id);                          // Nobody said no, but there is no room for it now.
    bool give(quint64 id,const QString &invitation); // It comes in with this one. False if it did not wait that long.
    // Tests listen elsewhere and let time pass.
    void setPlace(const QHostAddress &ip,quint16 at) {ip_=ip;port_=at;}
    quint16 port() const;
    std::function<qint64()> clock;
    // Whose computer it is that connects from there to here, if Tailscale knows.
    using Whois=std::function<void(QObject *context,const QHostAddress &from,quint16 port,const QHostAddress &here,std::function<void(QString)> then)>;
    Whois whois;
signals:
    // For the log and for the person here. `account` is empty for the password.
    void entered(QString name,QString account);
    void refused(QString address);  // Without the password.
    void asked(flux::Reception::Question question);
    void withdrawn(quint64 id);     // Nobody waits for that answer any more.
private:
    struct Guest;
    void arrive();
    void greet(Guest *guest);
    void read(Guest *guest);
    bool handle(Guest *guest,char kind,const QByteArray &content);
    void decline(Guest *guest,quint8 why,int seconds=0);
    void refuse(Guest *guest);
    void leave(Guest *guest);
    House house;
    QTcpServer *server=nullptr;
    QSet<Guest *> guests;
    std::shared_ptr<Memory> memory;
    quint64 questions=0;
    int pause(const QHostAddress &from) const;
    void unwelcome(const QHostAddress &from,int free=0);
    QHostAddress ip_{QHostAddress::Any};
    quint16 port_=Front::port;
    bool told=false;
    // What Tailscale just said about an address, so that nobody makes us ask all the time.
    struct Known {QString account;qint64 at=0;};
    QHash<QString,Known> known;
};
}
