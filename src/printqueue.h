#pragma once
// The system print queue for the printer of a session, and the cleanup that
// removes it again, also after a crash. On macOS and Linux it is a CUPS queue
// in front of the IPP printer of ipprinter.h. On Windows it uses the built-in
// Microsoft Print to PDF driver and a file, see winprintq.cpp.
#include <QByteArray>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QList>
#include <QObject>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

namespace flux {
struct QueueCommand {
    QString program;
    QStringList arguments;
    QByteArray input={}; // What it reads, such as a script. Nothing by default.
    bool operator==(const QueueCommand &) const=default;
};
// Runs one command and returns its exit code, or -1 when it could not run.
// What it prints goes to `output`. Tests pass a runner of their own.
using QueueRunner=std::function<int(const QueueCommand &,QByteArray *output)>;
int runQueueCommand(const QueueCommand &command,QByteArray *output);

// One printer that this computer adds for a session.
struct QueueSpec {
    enum Kind : quint8 {Cups=1,Windows=2};
    Kind kind=Cups;
    QString tag;          // Random. Names the settings record and the lock file.
    QString name;         // Of the queue. Empty when it must not be added.
    QString description;  // What print dialogs show.
    QString location;
    QString uri;          // CUPS: where the queue sends documents.
    QString user;         // CUPS: the only account here that may print to it.
    QString port;         // Windows: the file that the PDF driver writes.
};
// Eight hexadecimal digits from the system's random source.
QString randomTag();
// The viewer's name as print dialogs may show it. Control, format and
// private characters are removed, so that it cannot hide or reorder text.
QString viewerLabel(const QString &viewer);
QueueSpec cupsQueue(const QString &viewer,const QString &uri,const QString &tag);
QueueSpec windowsQueue(const QString &viewer,const QString &folder,const QString &tag);
QList<QueueCommand> addCommands(const QueueSpec &spec);
QList<QueueCommand> removeCommands(const QueueSpec &spec);
QList<QueueCommand> windowsCommands(const QueueSpec &spec,bool add);
// Exit codes of the Windows commands.
enum QueueExit {QueueRemains=2,QueueExists=3,PortRemains=4,QueueForbidden=5};
// What went wrong, in words for the person at this computer.
QString queueProblem(const QueueSpec &spec,int code,const QByteArray &output);
// Deletes the file of a Windows printer and the documents taken from it.
void purgeSpool(const QString &port);
// Where Windows writes the documents of session printers.
QString spoolFolder();
// Whether `port` is the file that windowsQueue() names for `tag` in `folder`,
// also once links and dots in the path are resolved.
bool spoolPort(const QString &port,const QString &tag,const QString &folder);
// The queue that a record in the settings describes, without a name unless
// the record holds exactly what this code writes. Other programs of this
// account can change the settings, and the cleanup, which may run with
// administrator rights, must not remove other printers or files.
QueueSpec recordedQueue(const QString &tag,const QVariantMap &record,const QString &folder=spoolFolder());

inline QString lpadminPath() {
#ifdef _WIN32
    return {};
#else
    for (const char *path:{"/usr/sbin/lpadmin","/usr/bin/lpadmin","/sbin/lpadmin","/usr/local/sbin/lpadmin"})
        if (QFileInfo(QString::fromLatin1(path)).isExecutable()) return QString::fromLatin1(path);
    return QStandardPaths::findExecutable("lpadmin");
#endif
}
// Whether this system can add a printer for a session at all.
inline bool canAddPrinters() {
#ifdef _WIN32
    return true;
#else
    static const bool found=!lpadminPath().isEmpty();
    return found;
#endif
}

// Adds the queue in the background and removes it when asked or destroyed.
// Before anything is added, a record in the settings and a lock file are
// written, so that the next start removes a queue that a crash left behind.
class PrintQueue final : public QObject {
    Q_OBJECT
public:
    explicit PrintQueue(QueueRunner runner={},QObject *parent=nullptr);
    ~PrintQueue() override;
    // Emits added() once.
    void add(const QueueSpec &spec);
    void remove();
    bool active() const;
signals:
    void added(bool ok,QString problem);
private:
    struct State;
    std::shared_ptr<State> s;
};
// Removes the queues that earlier runs recorded and that no running process
// holds, and the documents they left. Waits for every command, so call it
// off the window thread. Returns how many it removed.
int removeStaleQueues(const QueueRunner &runner);
// Runs removeStaleQueues() in the background with the real commands. The
// same thread later adds and removes queues, so they never overlap.
void cleanUpPrinters();

// Picks up what the Microsoft Print to PDF driver writes to the file of the
// session printer. Each file becomes one document once it is complete, and
// moves aside at once so that the next job can start a new file.
class SpoolFolder final : public QObject {
    Q_OBJECT
public:
    explicit SpoolFolder(const QString &port,QObject *parent=nullptr);
    // Deletes the documents that were not taken.
    ~SpoolFolder() override;
    void start();
    void setLimit(qint64 bytes) {limit=bytes;}
    bool take(QByteArray &pdf);
signals:
    void ready();
    void skipped(QString why);
private:
    void scan();
    struct Part {QString path;qint64 size=-1;int still=0;};
    QString port;
    QFileSystemWatcher watcher;
    QTimer timer;
    std::vector<Part> parts;
    std::deque<QByteArray> done;
    qint64 limit;
    int serial=0;
};
}
