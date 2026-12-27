#pragma once
#include "entrance.h"
#include "knock.h"
#include <QObject>
#include <QSet>
#include <functional>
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
        bool known=false;           // Saved devices may ask whether it is this computer.
        bool trusted=false;         // This process may do more than a person, so it runs only what the system owns.
        bool open() const {return local.size()==32 && (rules.open() || code || known);}
    };
    explicit Reception(QObject *parent=nullptr);
    ~Reception() override;
    // Opens, changes or closes it.
    void update(const House &house);
    void close() {update({});}
    bool listening() const;
    // Adds someone to those who may connect, at once and for good. False if it
    // can't be done now.
    std::function<bool(const Saved::Device &)> admit;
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
    Entrance::Tries tries;
    QHostAddress ip_{QHostAddress::Any};
    quint16 port_=Front::port;
    bool told=false;
    // What Tailscale just said about an address, so that nobody makes us ask all the time.
    struct Known {QString account;qint64 at=0;};
    QHash<QString,Known> known;
};
}
