#pragma once
#include <QHash>
#include <QLockFile>
#include <QObject>
#include <QPointer>
#include <QTimer>

class QLocalServer;
class QLocalSocket;
namespace flux {
class Courier;
class DocLine;
class PipeTools;
class SharedDocs;
// On Windows each visit through the service has a window in a process of its
// own, and FluxDesk itself may run beside them. The documents of a person lie
// on one desk all the same: one of these programs keeps them, and the others
// bring their visitor there. So everyone who visits this computer comes
// together, and no two programs write the same files.
class DocDesk final : public QObject {
    Q_OBJECT
public:
    // `first`: FluxDesk itself. It stays longer than a visit does, so whoever
    // has the desk leaves it to that one.
    DocDesk(SharedDocs *docs,bool first,QObject *parent=nullptr);
    ~DocDesk() override;
    // The visitor of this program. `agent` leads to them, and `channel` to the
    // line of this program, which counts while the desk is here.
    void serve(Courier *agent,PipeTools *channel,const QString &visitor);
    void left();                          // They are gone.
    void ready(bool on,const QByteArray &mark); // Whether they can write along now, see Link,
    void heard(const QByteArray &message); // and what they say.
    void open(); // The window with the documents, in whichever program.
    bool here() const {return place==Place::Here || place==Place::Alone;}
    // For tests. Those on GitHub run with the rights of an administrator, with which FluxDesk leaves the desk to others.
    static inline bool alsoElevated=false;
signals:
    void arrived(const QString &title); // The visitor shares it.
private:
    // Alone: the others are there but cannot be talked to, so each has what it had.
    enum class Place {Nowhere,Asking,There,Here,Alone};
    // Another program that came to this desk, and the visitor it brought.
    struct Guest {bool known=false;PipeTools *channel=nullptr;DocLine *line=nullptr;};
    void look();
    bool keep();
    void settle(Place where); // The desk is in this program from now on.
    void enter(QLocalSocket *socket);
    void hear(Courier *guest,int kind,const QByteArray &body);
    void dismiss(Courier *guest);
    void giveUp(Courier *to);
    void answered(int kind,const QByteArray &body);
    void bring();
    void lost();
    void close();
    SharedDocs *const docs;
    const bool first;
    const QString name;
    QLockFile lock;
    Place place=Place::Nowhere;
    QLocalServer *server=nullptr;
    QHash<Courier *,Guest> guests;
    Courier *way=nullptr; // To the desk of another program.
    QPointer<Courier> agent;
    QPointer<PipeTools> channel;
    QString visitor;
    qint64 owed=0;        // Bytes that went there and are not dealt with yet.
    int tries=0;
    bool wanted=false;    // Someone asked for the window before it was clear where that is.
    QByteArray opened;    // What was open where the desk was before.
    QTimer again;
};
}
