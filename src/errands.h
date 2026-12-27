#pragma once
// What AI agents here do on other computers of this person: run commands, copy
// files both ways and give a task to the agent there. It goes through FluxDesk
// on that computer (see shelldoor.h), without a window, a session or another
// sign-in, and only where someone there allowed this computer a terminal.
#include "sshhosts.h"
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <functional>
#include <memory>

namespace flux {
class SshSession;
class Errands final : public QObject {
    Q_OBJECT
public:
    explicit Errands(QObject *parent=nullptr);
    ~Errands() override;
    // Something that goes on there. It stays until its end was told, or for a
    // while after it, so that a tool can come back to it by its number.
    struct Job {
        int number=0;
        QString computer,what;   // Its name, and in a few words what it does.
        QString out,err;         // What it printed since somebody looked.
        qint64 began=0,ended=0;  // In milliseconds since the epoch.
        bool over=false,stopped=false;
        int status=-1;           // Of a command that ended by itself.
        QString signal,problem;
        QJsonObject files;       // Of a copy: how far it is, or what became of it.
        bool agent=false;        // Its output is the answer of an agent.
        bool told=false;         // Somebody heard how it ended.
    };
    // The computers that let this one do that.
    static QList<SshHost> computers();
    // Each returns the number of the job, or 0 with the reason.
    int run(const SshHost &there,const QString &command,const QString &folder,const QString &input,QString *why);
    // `rule` says what becomes of files that are there: replace, keep or skip.
    int copy(const SshHost &there,bool here,const QStringList &paths,const QString &folder,const QString &rule,QString *why);
    int list(const SshHost &there,const QString &folder,QString *why);
    struct Task {
        QString text,folder,conversation;
        bool edits=false;        // It may change files without asking anyone.
        bool trusted=false;      // The folder's own settings, hooks and servers count.
        QStringList tools;       // What else it may use, as Claude Code writes that.
    };
    int ask(const SshHost &there,const Task &task,QString *why);
    static inline QString program=QStringLiteral("claude"); // Tests have one of their own.
    const Job *job(int number) const;
    QList<int> jobs() const;
    // What it printed since the last time.
    std::pair<QString,QString> news(int number);
    void stop(int number);
    // Everything, as when AI agents are turned off. What does not end in time
    // loses its connection.
    void halt();
    // The end of a job was told. A list has no other use after that.
    void tell(int number);
    // Something goes on, or its end waits for somebody to hear it.
    bool busy() const;
    static bool windows(const SshHost &there);
    // What the shell of the account there is given, or nothing with the reason.
    static QString line(const QString &command,const QString &folder,bool windows,QString *why);
    // One word for the shell that a command goes through there.
    static QString quoted(const QString &text,bool windows);
signals:
    void changed(int number);
    // Again and again while nothing goes on.
    void rested();
private:
    struct Line;
    struct Order;
    int begin(const SshHost &there,const QString &what,std::function<quint32(SshSession &)> send,std::function<void(SshSession &,quint32)> stop,QString *why,const QString &rule={});
    Line *connection(const SshHost &there,QString *why);
    void drop(const QByteArray &key,const QString &why);
    void end(int number,const QString &problem={});
    void tidy();
    QHash<QByteArray,std::shared_ptr<Line>> lines; // By the key of the computer.
    QHash<int,std::shared_ptr<Job>> all;
    QTimer idle;
    int next=1;
};
}
