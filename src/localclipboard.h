#pragma once
#include <QMimeData>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <functional>
#include <memory>

namespace flux {
// The clipboard of this computer, one for all sessions. It knows who put the
// contents there, so that nothing goes back to where it came from and no
// session passes on by itself what another one brought.
//
// Qt tells about a change at once on Windows and X11. On a Mac it looks only
// when the app comes to the front, and a host stays in the background. There
// the change counter of the system is read while a session watches.
class LocalClipboard final : public QObject {
    Q_OBJECT
public:
    static LocalClipboard &shared();
    // Grows with every new content. Looks first, so it is never behind.
    quint64 revision() {look();return number;}
    // The session that placed the contents, or null if someone here copied them.
    const QObject *author() {look();return placedBy;}
    void watch(QObject *session);
    void unwatch(QObject *session);
    void look();
    // `secret` asks clipboard managers here not to keep it.
    void place(std::unique_ptr<QMimeData> data,QObject *session,bool secret=false);
    // Something the contents need, such as the folder with the files that they
    // name. It is let go when other contents take their place.
    void keep(std::shared_ptr<void> what);
    std::shared_ptr<void> keeps() {look();return kept;}
    // Whether a session can place something right now. Wayland lets only the
    // program in front do that. Tests use their own.
    bool open() const {return !gate || gate();}
    bool gated() const {return bool(gate);}
    void setGate(std::function<bool()> source) {gate=std::move(source);}
    // Whoever copied it, such as a password manager, asked for that.
    static bool concealed(const QMimeData *data);
    // Whether the program that copied last can hand it over. Reading waits for
    // that program, and one that hangs would take every session here with it.
    static bool answers();
    // Counts the changes of the system's clipboard. Tests use their own.
    // `idle`: how often to look, in ms, when no session watches but something is kept.
    void setCounter(std::function<qint64()> source,int idle=30'000);
signals:
    // Someone at this computer copied something. Not for what a session placed.
    void changed();
private:
    explicit LocalClipboard(QObject *parent);
    void noticed();
    std::function<qint64()> counter;
    std::function<bool()> gate;
    std::shared_ptr<void> kept;
    int seldom=30'000;
    void pace();
    qint64 counted=0;
    quint64 number=1;
    const QObject *placedBy=nullptr;
    QByteArray placed;     // Marks the contents a session placed last.
    bool placing=false,away=false;
    QSet<QObject *> watching;
    QTimer timer;
};
}
