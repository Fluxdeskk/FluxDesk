#pragma once
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <atomic>
#include <memory>
class QWidget;

namespace flux {
class Team;
// Recordings that a workspace collects, uploaded one at a time. The list is kept in the settings,
// so uploads survive restarts, and an interrupted upload continues where the workspace stopped
// receiving. A failure waits before the next attempt. Every item belongs to one workspace origin
// and member and is only sent there. Nothing is queued unless the workspace collects this member's
// recordings and the person, or a settings profile, turned on archiveRecordings.
class ArchiveQueue final : public QObject {
    Q_OBJECT
public:
    // The queue of a Team, created on first use. It resumes the items of that workspace.
    static ArchiveQueue *of(Team *team);
    // A recording was saved here. Every signed-in workspace that collects it gets it queued.
    static void recorded(const QString &path);
    // What the person recording sees while new recordings go to a workspace, or empty.
    static QString notice();
    static bool offered(const Team *team);     // The workspace collects this member's recordings.
    static bool collecting(const Team *team);  // ... and the person or profile agreed.
    // The choice and the queue state for the Recordings library, or null when nothing is offered.
    static QWidget *controls(Team *team);
    void add(const QString &path,const QString &kind,qint64 recorded);
    void kick();   // Starts the next upload that is due.
    void stop();   // Abandons the current upload and, when uploads are off, the queue.
    int pending() const;
    QString status() const;
    // Seconds before attempt number `failures`+1: one minute, doubling up to an hour.
    static int backoff(int failures);
    static constexpr int maxItems=50,maxFailures=12;
signals:
    void changed();
    // Something the person should know, such as a finished or abandoned upload.
    void message(QString text);
private:
    explicit ArchiveQueue(Team *team);
    ~ArchiveQueue() override;
    void hash();
    void resume();
    void begin();
    void next();
    void finish();
    void failed(int status,QString error,bool restart=false);
    bool owns(const QJsonObject &item) const;
    void save(const QJsonObject &item);
    void drop(const QString &key,QString why);
    QPointer<Team> team;
    QTimer retry;
    QJsonObject item;    // The upload in progress, empty while idle.
    int run=0;           // Answers that belong to an earlier attempt are ignored.
    qint64 offset=0;
    int chunk=1024*1024;
    std::shared_ptr<std::atomic_bool> stopped=std::make_shared<std::atomic_bool>(false);
    QString progress;
};
}
