#pragma once
#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QStringList>
#include <optional>

// Which addresses may connect to this computer. The transport holds the rules
// and checks every connection with them, see net/src/guard.rs. They come on
// top of everything else: nobody gets in because of an address alone.
namespace flux::Guard {
struct Rules {
    enum Who : quint8 { Everyone, Only, Except };
    Who who=Everyone;
    QStringList places; // Addresses such as 192.168.1.7 and networks such as 192.168.1.0/24.
    bool operator==(const Rules &) const=default;
    QByteArray text() const; // As the transport reads it. Empty for everyone.
    // Nothing for text that is none of these.
    static std::optional<Rules> read(const QByteArray &text);
    // Splits what someone typed or pasted, one or several per line.
    static QStringList split(const QString &typed);
};
constexpr int mostPlaces=150; // Together they fit into one record of the Windows service.
// The first one that is neither an address nor a network, or -1.
int wrong(const QStringList &places);
// What the person here chose. If that is damaged, nobody may connect.
Rules kept();
// Writes it down and puts it in force, also for whoever is connected now.
bool keep(const Rules &rules);
// Puts lists in force, all of them at the same time. Damaged ones admit nobody.
void enforce(const QList<QByteArray> &lists);
bool admits(const QHostAddress &address);
// Which kinds of addresses can get in at all, IPv4 as 1 and IPv6 as 2. What
// listens already has to start anew when this changes.
int kinds();
// The private networks this computer is in, such as 192.168.1.0/24.
QStringList networks();
}
