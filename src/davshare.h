#pragma once
// A folder of the viewer, shown on the host as a network drive. The host runs
// a small WebDAV server on 127.0.0.1 and passes each request through the
// session. The viewer answers from that one folder and nothing else.
#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>
#include <atomic>
#include <functional>
#include <memory>

namespace flux {
namespace drive {
// Each message rides on the session's tool channel, which refuses anything
// over 32 KiB and ends the session when a peer floods it.
constexpr int maxMessage=32768;
constexpr int piece=32000;          // File bytes in one message.
constexpr qint64 maxFile=4LL<<30;
constexpr int maxEntries=10000;     // Entries listed for one folder.
// How much goes at once: messages a second in one direction, and pieces that
// the other side has not confirmed, of one request and of all.
struct Pace {int rate=300,window=8,inFlight=16;};
// For a version that counts these messages like blocks of files, see FileSkill.
constexpr Pace wide{20000,64,96};
}

// The viewer's side. Offers the folder and serves the host's requests once it
// accepts. Every path from the host is checked against the folder, and links
// of any kind are neither listed nor followed.
class DriveFolder final : public QObject {
    Q_OBJECT
public:
    DriveFolder(const QString &root,bool writable);
    ~DriveFolder() override;
    // Offer the folder. Nothing is served until the host accepts.
    void start();
    // End the share. The drive on the host goes away at once.
    void stop();
    void receive(const QByteArray &message);
    bool active() const;
    QString name() const;
    bool writable() const;
    // Names that start with a dot or carry the hidden attribute stay out of
    // sight unless this is turned on.
    void setHiddenFiles(bool shown);
    void setPace(drive::Pace pace);
    void setTimeout(int milliseconds);
    // Windows also opens an entry under its short 8.3 name, such as SSH~1
    // for .ssh. The rules for hidden names apply to the long name this gives
    // for an existing path, and an entry without one stays out of reach. An
    // empty function restores the system's own.
    void setLongNames(std::function<QString(const QString &path)> resolve);
signals:
    void send(QByteArray message);
    void accepted();
    void ended(QString why);
    // The host created, changed, moved or removed something here.
    void changed(QString path);
public:
    // The thread of DriveShare counts what it handed over, and says when it is gone.
    std::atomic<int> waiting{0};
    std::atomic_bool left{false};
private:
    struct State;
    std::unique_ptr<State> s;
};

// Keeps the folder on a thread of its own. A disk can take long: for a copy of
// gigabytes, on another computer, or when a cloud has to bring the file first.
// On the window's thread, picture and input of every session would wait for it.
class DriveShare final : public QObject {
    Q_OBJECT
public:
    DriveShare(const QString &root,bool writable,QObject *parent=nullptr);
    ~DriveShare() override;
    void start();
    void stop();
    void receive(const QByteArray &message);
    bool active() const {return live;}
    QString name() const {return label;}
    bool writable() const {return mayWrite;}
    void setHiddenFiles(bool shown);
    void setPace(drive::Pace pace);
    void setTimeout(int milliseconds);
    void setLongNames(std::function<QString(const QString &path)> resolve);
signals:
    void send(QByteArray message);
    void accepted();
    void ended(QString why);
    void changed(QString path);
private:
    void finish(const QString &why);
    DriveFolder *folder;
    const QString label;
    const bool mayWrite;
    bool offered=false,live=false,over=false;
};

// The host's side. Serves WebDAV on 127.0.0.1 under a random path, asks every
// request for a random sign-in, and turns each request into a message for the
// viewer.
class DriveServer final : public QObject {
    Q_OBJECT
public:
    // Whether a message from the viewer offers a drive, and what it offers.
    static bool readOffer(const QByteArray &message,QString *name,bool *writable);
    // The answer to an offer that the person at the host turned down.
    static QByteArray decline();
    explicit DriveServer(const QByteArray &offer,QObject *parent=nullptr);
    ~DriveServer() override;
    // Listen and accept the offer. False when the offer is invalid or no
    // local port is free.
    bool start();
    void stop();
    bool running() const;
    QUrl url() const;
    QString name() const;
    bool writable() const;
    // The sign-in, new for each drive. Empty on Windows, whose WebDAV client
    // sends passwords only over HTTPS, so there the address is the only key.
    QString user() const;
    QString password() const;
    // How to open the drive on this system.
    QString mountHint() const;
    // Ask the system's file manager to open the drive.
    bool openInFileManager();
    void receive(const QByteArray &message);
    void setPace(drive::Pace pace);
    void setTimeout(int milliseconds);
signals:
    void send(QByteArray message);
    void ended(QString why);
private:
    struct State;
    std::unique_ptr<State> s;
};
}
