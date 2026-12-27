#pragma once
// Tells the agent on this computer about the server of mcp.h, so that turning
// it on is all there is to do. Claude Code gets an entry in the settings of
// this person that starts this app as its connector (`FluxDesk --mcp`). So it
// holds no key and outlives a new one. The entry goes when the server is
// turned off.
#include <QObject>
#include <QStringList>
#include <functional>

namespace flux {
class AgentSetup final : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    // Only the app itself changes the settings of other programs. Tests have a
    // program and settings of their own instead.
    static inline bool allowed=false;
    static inline QString program,settings;
    // Where Claude Code is installed, or nothing.
    static QString claude();
    // How an agent starts this app as its connector.
    static QStringList connector();
    // What agents call this app. Each edition has its own switch, so each has
    // an entry of its own.
    static QString name();
    // Follows the switch. `asked` when the person just turned it on. An entry
    // that they took out of Claude Code themselves comes back only then.
    void settle(bool on,bool asked);
    // Whether Claude Code has an entry that leads here, also one made by hand.
    static bool known();
    bool working() const {return busy;}
signals:
    void changed();
private:
    void run(const QStringList &arguments,std::function<void(bool ok,QString said)> done);
    void work();
    bool on=false,asked=false,busy=false,again=false;
};
}
