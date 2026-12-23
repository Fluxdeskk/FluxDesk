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
    // Whoever copied it, such as a password manager, asked for that.
    static bool concealed(const QMimeData *data);
    // Whether the program that copied last can hand it over. Reading waits for
    // that program, and one that hangs would take every session here with it.
    static bool answers();
    // Counts the changes of the system's clipboard. Tests use their own.
    void setCounter(std::function<qint64()> source);
signals:
    // Someone at this computer copied something. Not for what a session placed.
    void changed();
private:
    explicit LocalClipboard(QObject *parent);
    void noticed();
    std::function<qint64()> counter;
    qint64 counted=0;
    quint64 number=1;
    const QObject *placedBy=nullptr;
    QByteArray placed;     // Marks the contents a session placed last.
    bool placing=false;
    QSet<QObject *> watching;
    QTimer timer;
};
}
