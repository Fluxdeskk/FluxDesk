#pragma once
#include "bundle.h"
#include "filewindow.h"
#include "sha256.h"
#include <QElapsedTimer>
#include <QFile>
#include <QSaveFile>
#include <QTemporaryFile>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>

namespace flux {
// The sender and receiver share only the lifetime of this private directory.
// User-provided filenames never become paths in the staging area.
struct ForwardFile {
    QTemporaryDir folder;
    QString label;
    bool archive=false;     // A folder as a ZIP file, or
    int bundle=0;           // this many files and folders in one, see bundle.h.
    QString path() const {return folder.filePath("payload");}
};
using ForwardCopy=std::shared_ptr<ForwardFile>;

// What the other side can do with files, as it says at the start. Version
// 1.0.0 says nothing about any of it.
enum FileSkill {
    DragsOut=1,     // Files can be dragged out of the session, see filedrag.h.
    WideWindow=2,   // Takes more data at once, and files of any size.
    Bundles=4,      // Several files and folders in one go, see bundle.h.
    CopiesOut=8,    // Files that were copied there can be asked for, see copiedfiles.h.
    WideDrive=16,   // A shared folder may send as fast as files do, see davshare.h.
};

// One explicit offer at a time. Peer-provided names are display labels only.
class Transfer final : public QObject {
    Q_OBJECT
public:
    explicit Transfer(QObject *parent=nullptr);
    ~Transfer() override;
    // `kept` is a folder that must not go before this file has gone.
    bool offer(QString path,ForwardCopy copy={},ForwardCopy kept={});
    void acceptForForward();
    bool offerBytes(QString label,QByteArray bytes);
    // Peers that can restore a folder receive one. Others get a ZIP file.
    bool offerFolder(QString zipName,QByteArray zip);
    // Files and folders in one go, for a peer that knows Bundles.
    bool offerBundle(BundlePlan plan);
    // The FileSkills of the other side. `spacious` says that files have a way
    // of their own through the connection, so more of them hold up nothing.
    void meet(int skills,bool spacious);
    void accept(QString path);
    // Save under the offered name without replacing anything in the folder.
    // Use the other folder if the first is gone or cannot be written.
    void acceptInto(const QString &folder,const QString &otherwise={});
    void acceptResumable(const QString &path,const QString &partial={});
    void interrupt();
    void acceptBytes(int limit);
    qint64 size() const {return total;}
    void receive(const QByteArray &body);
    void cancel();
    void pause(bool enabled);
    void enableWindow() {if (!busy()) windowed=true;}
    void advertiseFastFiles();
    // How many files and folders come in one go, or 0 for a single one.
    int bundled() const {return bundle;}
    bool canPause() const {return state==Receiving || state==Paused;}
    bool paused() const {return pausing || state==Paused;}
    bool pending() const {return state==Offered;}
    bool busy() const {return state!=Idle;}
    QString name() const {return filename;}
    // Dialog callbacks must identify a local offer, even when a peer
    // reuses its wire ID after cancellation.
    quint64 ticket() const {return offerNumber;}
signals:
    void send(QByteArray data);
    void update(QString status,int progress);
    void offered();
    void complete(bool received);
    // The transfer ended early. An outgoing one was declined, cancelled or lost.
    void stopped(bool outgoing);
    // What was offered here has to be offered again once the transfer that
    // came in between is over.
    void yielded();
    void receivedBytes(QByteArray bytes);
    void verifiedCopy(quint64 ticket,flux::ForwardCopy copy);
    // Right before complete(): so many could not be read on the other computer.
    void damaged(int files);
    void consumed();
    void snapshot(QString message,int percent,bool active,bool offeredFile,bool pauseEnabled,
                  bool held,quint64 number,QString label,qint64 length,int items);
private:
    enum State { Idle, Waiting, Offered, Sending, Pacing, Receiving, Finishing, Paused, Held,
                 ReadingPrefix, CheckingPrefix, AwaitingProof } state=Idle;
    bool pausing=false;
    bool windowed=false,pumping=false;
    bool fastLocal=false,fastPeer=false,fastSend=false;
    int skills=0;
    bool spacious=false;
    bool wide() const {return skills&WideWindow;}
    FileWindow flight;
    bool flown=false;       // The window knows this connection already.
    QElapsedTimer clock;
    QElapsedTimer started; // When the data began to flow, for the log.
    QTimer delayedAck;
    qint64 confirmed=0;
    void acknowledge();
    bool canSend() const;
    void pump();
    // The detail goes to the log only, such as what the system said about a file.
    void reset(QString message,bool notify=false,const QString &detail={});
    void clear(const QString &message);
    QString keepReceived();
    void packet(char kind,const QByteArray &body={});
    void next();
    bool begin(qint64 size);
    void progress();
    int lastPercent=-1;
    State lastState=Idle;
    bool lastPaused=false;
    void readPrefix();
    void retainPartial();
    // Enough room for all of it, or false after saying so.
    bool fits(const QString &where);
    void finish(const QByteArray &digest);
    qint64 offset=0;
    QString destination;
    std::unique_ptr<QTemporaryFile> staging;
    QFile partialInput;
    QTimer timeout;
    QString saveFolder;
    bool folder=false,folderPeer=false;
    ForwardCopy forwarding,holding;
    QFile source;
    std::unique_ptr<BundleSource> parts;
    std::unique_ptr<BundleSink> sink;
    int bundle=0;
    QByteArray buffer,ending;
    std::unique_ptr<QSaveFile> output;
    Sha256 hash;
    QByteArray id;
    quint64 offerNumber=0;
    QString filename;
    qint64 total=0,done=0;
};

// GUI-side view of one ordered file protocol. Disk handles, timers and
// compression state belong exclusively to the worker.
class FileTransfer final : public QObject {
    Q_OBJECT
public:
    ~FileTransfer() override;
    // `kept` is a folder that must not go before this file has gone.
    bool offer(QString path,ForwardCopy copy={},ForwardCopy kept={});
    void acceptForForward();
    bool offerBytes(QString label,QByteArray data);
    bool offerFolder(QString zipName,QByteArray zip);
    bool offerBundle(BundlePlan plan);
    void meet(int skills,bool spacious);
    int bundled() const {return items;}
    void enableWindow() {windowed=true;}
    void advertiseFastFiles();
    void receive(QByteArray data);
    void accept(QString path);
    void acceptInto(QString folder,QString otherwise={});
    void acceptResumable(QString path,QString partial);
    void acceptBytes(int limit);
    void cancel();
    // Ends the offer with this ticket. The next one may have come in meanwhile.
    void decline(quint64 ticket);
    void interrupt();
    void pause(bool enabled);
    bool busy() const {return active;}
    bool pending() const {return waiting;}
    bool canPause() const {return pauseEnabled;}
    bool paused() const {return held;}
    QString name() const {return label;}
    qint64 size() const {return length;}
    quint64 ticket() const {return number;}
signals:
    void send(QByteArray data);
    void update(QString status,int progress);
    void offered();
    void complete(bool received);
    // The transfer ended early. An outgoing one was declined, cancelled or lost.
    void stopped(bool outgoing);
    // What was offered here has to be offered again once the transfer that
    // came in between is over.
    void yielded();
    void receivedBytes(QByteArray bytes);
    void verifiedCopy(quint64 ticket,flux::ForwardCopy copy);
    void damaged(int files);
    void consumed();
private:
    Transfer *start();
    Transfer *worker=nullptr;
    bool active=false,waiting=false,pauseEnabled=false,held=false;
    bool windowed=false,fast=false,peerFast=false,peerFolders=false;
    quint64 number=0;
    QString label;
    qint64 length=0;
    int items=0,skills=0;
    bool spacious=false;
};
}
