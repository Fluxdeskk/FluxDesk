#pragma once
#include "places.h"
#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QTimer>
#include <array>
#include <optional>
class QUdpSocket;

// Finding computers on the local network without a code. A computer answers
// only while its owner lets others there find it, which is off at first, and
// being found lets nobody in: whoever wants to connect asks the person there,
// see knock.h. Messages, over UDP:
//   question  "FXNEAR1?", 16 random bytes, zeros up to 128 bytes, to everyone
//   answer    "FXNEAR1!", the same 16 bytes, system, the port of its Front,
//             its two marks (knock.h) and its name, at most 128 bytes
// The answer is never longer than the question, so nobody can use this to
// flood someone else.
namespace flux {
namespace Nearby {
inline quint16 port=43135; // Only tests use another.
constexpr int longest=128;
struct Computer {
    QHostAddress address;
    quint16 port=0;
    QString name;
    int system=0;             // As Saved::Device::system.
    QByteArray random,marks;
    bool is(const QByteArray &hostKey) const; // Whether it is this saved computer.
    QString place() const;    // As someone would type it.
};
QByteArray question(const QByteArray &random);
QByteArray answer(const QByteArray &question,int system,quint16 port,const QByteArray &local,const QByteArray &internet,const QString &name);
std::optional<Computer> read(const QByteArray &answer);
}
// Host: answers those who ask.
class NearbyDesk final : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // Without a local key it is quiet.
    void update(const QByteArray &local,const QByteArray &internet,quint16 port);
    bool open() const {return socket!=nullptr;}
private:
    void hear();
    QUdpSocket *socket=nullptr;
    QByteArray local_,internet_;
    quint16 port_=0;
    QElapsedTimer second,looked;
    QList<Places::Adapter> cards; // The network cards here. Looking them up takes a moment.
    int answers=0;
    bool told=false;
};
// Viewer: who is there. It asks while someone looks at the list.
class NearbySearch final : public QObject {
    Q_OBJECT
public:
    explicit NearbySearch(QObject *parent=nullptr);
    void start();
    void stop();
    QList<Nearby::Computer> found() const;
    bool self=false; // Only tests look for this computer itself.
signals:
    void changed();
private:
    void ask();
    void hear();
    QUdpSocket *socket=nullptr;
    QTimer *timer;
    int round=0;
    std::array<QByteArray,2> randoms; // Of this round and the one before.
    struct Entry {Nearby::Computer computer;qint64 at=0;};
    QList<Entry> entries;
};
}
