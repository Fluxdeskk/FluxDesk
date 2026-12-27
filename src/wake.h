#pragma once
#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <optional>

// Waking a computer over the network (Wake-on-LAN). While it is awake, a
// computer tells its saved devices which network cards it has. When it sleeps
// later, such a device calls the card by its number, on its own networks and
// through every computer it is connected to at that moment. The call carries
// nothing but that number, and only a card that is set up to listen for it
// wakes its computer. See wakelink.cpp for what both sides say.
namespace flux::Wake {
struct Card {
    QByteArray mac;     // Six bytes.
    QHostAddress ip;    // Its IPv4 address, to know its network.
    int bits=0;
    bool operator==(const Card &) const=default;
};
constexpr int mostCards=4;
inline QList<quint16> ports{9,7}; // Only tests use others.
QList<Card> own();                                  // Of this computer.
QByteArray pack(const QList<Card> &cards);
std::optional<QList<Card>> unpack(const QByteArray &data); // Nothing for what is none.
QByteArray packet(const QByteArray &mac);           // What the card listens for.
// Calls each of them once on every network of this computer. Doesn't wait for
// an answer, as there is none. Returns how many calls went out.
int call(const QList<Card> &cards);
}
