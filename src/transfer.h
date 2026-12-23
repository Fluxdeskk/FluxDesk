#pragma once
#include "filewindow.h"
#include <QCryptographicHash>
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
    QString path() const {return folder.filePath("payload");}
};
using ForwardCopy=std::shared_ptr<ForwardFile>;

// One explicit offer at a time. Peer-provided names are display labels only.
class Transfer final : public QObject {
    Q_OBJECT
public:
    explicit Transfer(QObject *parent=nullptr);
    ~Transfer() override;
    bool offer(QString path,ForwardCopy copy={});
    void acceptForForward();
    bool offerBytes(QString label,QByteArray bytes);
    // Peers that can restore a folder receive one. Others get a ZIP file.
    bool offerFolder(QString zipName,QByteArray zip);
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
    void receivedBytes(QByteArray bytes);
    void verifiedCopy(quint64 ticket,flux::ForwardCopy copy);
    void consumed();
    void snapshot(QString message,int percent,bool active,bool offeredFile,bool pauseEnabled,
                  bool held,quint64 number,QString label,qint64 length);
private:
    enum State { Idle, Waiting, Offered, Sending, Pacing, Receiving, Finishing, Paused, Held,
                 ReadingPrefix, CheckingPrefix, AwaitingProof } state=Idle;
    bool pausing=false;
    bool windowed=false,pumping=false;
    bool fastLocal=false,fastPeer=false,fastSend=false;
    FileWindow flight;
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
    qint64 offset=0;
    QString destination;
    std::unique_ptr<QTemporaryFile> staging;
    QFile partialInput;
    QTimer timeout;
    QString saveFolder;
    bool folder=false,folderPeer=false;
    ForwardCopy forwarding;
    QFile source;
    QByteArray buffer;
    std::unique_ptr<QSaveFile> output;
    QCryptographicHash hash{QCryptographicHash::Sha256};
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
    bool offer(QString path,ForwardCopy copy={});
    void acceptForForward();
    bool offerBytes(QString label,QByteArray data);
    bool offerFolder(QString zipName,QByteArray zip);
    void enableWindow() {windowed=true;}
    void advertiseFastFiles();
    void receive(QByteArray data);
    void accept(QString path);
    void acceptInto(QString folder,QString otherwise={});
    void acceptResumable(QString path,QString partial);
    void acceptBytes(int limit);
    void cancel();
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
    void receivedBytes(QByteArray bytes);
    void verifiedCopy(quint64 ticket,flux::ForwardCopy copy);
    void consumed();
private:
    Transfer *start();
    Transfer *worker=nullptr;
    bool active=false,waiting=false,pauseEnabled=false,held=false;
    bool windowed=false,fast=false,peerFast=false,peerFolders=false;
    quint64 number=0;
    QString label;
    qint64 length=0;
};
}
