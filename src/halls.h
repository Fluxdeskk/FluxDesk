#pragma once
#include "link.h"
#include <QSet>
#include <algorithm>
#include <array>
#include <functional>

namespace flux {
// Runs a session away from the thread of the windows. It does little at a
// time, and everything waits for it. `owner` waits for the thread at its end.
void startTransport(Link *link,QObject *owner);
void finishTransports(QObject *owner);

// The two ways in for saved devices: 0 over the local network and 1 over the
// internet. Each visitor gets a Link of its own, so a hall stays open for
// others while someone visits. It carries the connections of those who came
// through it, so it only ends or starts anew after the last of them.
class Halls final : public QObject {
    Q_OBJECT
public:
    // How many may visit beside the first one, by the memory of this computer
    // and the size of the picture they see. An invitation admits as many.
    static int most(qint64 pixels);
    // The pictures a second that each of them gets, so that the first one stays quick. 0: all.
    static int share(int others) {return others>3?std::max(5,120/others):0;}
    explicit Halls(QObject *parent=nullptr):QObject(parent) {}
    ~Halls() override;
    bool open(int way) const {return ways[way].link!=nullptr;}
    // Starts or changes one, with the keys of those who may come in. Without
    // `wanted`, nobody may. False if this computer has no key of its own.
    bool use(int way,bool wanted,const QByteArray &keys,RelayAccess relays,const std::function<QByteArray()> &secret);
    // Returns once these keys count, for someone who comes right after an answer.
    bool allow(int way,const QByteArray &keys);
    // Nobody else comes in. With `everyone`, those inside leave too.
    void close(bool everyone=false);
    // This visitor came in here and stays until its session ends.
    void enter(int way,Link *visitor);
signals:
    // Someone proved to have one of the keys. Link::adoptSaved() them or Link::turnAway().
    void arrived(int way,quint64 visitor,const QByteArray &peer);
    // It ended by itself for this reason, or can start anew now. Call use() again.
    void ended(int way,const QString &error);
private:
    struct Way {
        Link *link=nullptr;
        QSet<Link *> inside;
        RelayAccess relays=RelayAccess::Disabled;
        int kinds=0;      // Of the addresses that may connect, see guard.h.
        bool renew=false; // Once nobody is inside.
    };
    void drop(int way);
    std::array<Way,2> ways;
};
}
