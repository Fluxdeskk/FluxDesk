#pragma once
#include "saveddevices.h"
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <atomic>
#include <memory>

namespace flux {
// Which saved computers would accept a connection right now. Each check is a
// short dial with the saved identity that the other side turns away before it
// becomes a session, so nobody there is disturbed.
class Presence final : public QObject {
    Q_OBJECT
public:
    // The style sheet refers to these by number.
    enum State { Checking, Online, Offline, Removed, Connected };
    struct Label {
        QString text,hint;
    };
    static Label label(State state);
    // Of a computer that asks who comes, as nobody is remembered there.
    static Label labelOf(const Saved::Device &device,State state);
    explicit Presence(QObject *parent=nullptr);
    ~Presence() override;
    void check(const QList<Saved::Device> &devices,RelayAccess relays);
    void cancel();
    State state(const Saved::Device &device) const {return entries.value(id(device)).state;}
signals:
    void changed();
private:
    static QByteArray id(const Saved::Device &device) {return device.key.isEmpty()?'@'+device.place.toUtf8():device.key;}
    struct Entry {
        State state=Checking;
        QElapsedTimer age;
        bool busy=false;
    };
    QHash<QByteArray,Entry> entries;
    QThreadPool pool;
    std::shared_ptr<std::atomic<quint8>> stopped;
    RelayAccess access=RelayAccess::Disabled;
};
}
