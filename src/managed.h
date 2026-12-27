#pragma once
#include "model.h"
#include "packages.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <atomic>
#include <functional>
#include <memory>

class QTemporaryDir;
namespace flux {
class Team;
// One upload to the workspace archive. Progress and the result arrive as signals.
class ArchiveUpload final : public QObject {
    Q_OBJECT
public:
    ArchiveUpload(Team *team,QString path,QString kind,qint64 recorded,QObject *parent);
    void cancel();
signals:
    void progress(qint64 sent,qint64 total);
    void finished(QString error,QJsonObject item);
private:
    void begin(qint64 size,QString digest);
    void next();
    void fail(QString error);
    QPointer<Team> team;
    QString path,kind,id;
    qint64 recorded,size=0,offset=0;
    int chunk=1024*1024;
    std::shared_ptr<std::atomic_bool> stopped=std::make_shared<std::atomic_bool>(false);
    bool done=false;
};

// Workspace management for this device: fleet reports, managed settings,
// background jobs and archive uploads. Owned by Team; every opt-in is per origin.
class Managed final : public QObject {
    Q_OBJECT
public:
    using Result=std::function<void(QString error)>;
    enum Consent {Off,Diagnostics,Maintenance};
    enum Section {Hardware=1,Software=2,Updates=4,Posture=8,Online=16,Everything=31};
    explicit Managed(Team *team);
    // The installation id sent by enroll, claim and jobs. Empty until enrollment creates it.
    static QString installation(const QUrl &origin,bool create=false);

    // Fleet inventory. Collection blocks on local tools, so run inventory() on a worker thread.
    bool reporting() const;
    void setReporting(bool on);
    static QJsonObject inventory(int sections,QStringList displays);
    static QStringList displays();
    void report(QJsonObject inventory,Result done);
    void enrolled();
    void heartbeat();

    // Managed settings from the device's rollout profile. Locked keys use either the
    // profile name (allowInternet) or the local settings key (publicRelays).
    static bool locked(const QString &key);
    static QStringList lockedKeys();
    void applySettings(Result done={});
    QString settingsSummary() const;
    // The applied profile, checked when it arrived. Empty without one.
    static QJsonObject profile();
    // The keys of a received profile that this version enforces. The rest become errors for the report.
    static QJsonObject accept(const QJsonObject &settings,QStringList &errors);
    // A locked false of savedAccess, fileSharing, clipboardSync or personal turns that off here, in every role.
    static bool denied(const QString &key);
    // Whether saved devices, the permanent password and Tailscale accounts may let someone in here.
    // Where a workspace manages this computer, only people signed in to it can.
    static bool personalAccess();
    static int deniedTools();
    // The next share starts from these. enforce() strips denied tools and sets locked values.
    static ShareOptions shareDefaults();
    static void enforce(ShareOptions &options);
    // The workspace that a profile without Personal requires, or null.
    static QString requiredOrigin();
    // The transport reads its relays from the environment, so profile relays apply from the next start.
    static void startRelays();
    static bool profileRelays();
    // The person removed this device's listing: the workspace no longer manages it.
    void forget();

    // Background jobs, authenticated with a per-origin device key.
    Consent consent() const;
    void allowJobs(Consent level,Result done);
    void stopJobs(Result done);
    void poll();
    QStringList history() const;
    static QString builtin(const QString &job);
    static bool verify(const QByteArray &pem,const QByteArray &message,const QByteArray &signature);
    // The device key of a jobs account from the credential store. Earlier versions kept it in settings,
    // from where it moves once. Empty without a key.
    static QByteArray storedKey(const QString &account);

    // Uploads a recording in 1 MiB chunks. The upload deletes itself after finished().
    ArchiveUpload *archive(QString path,QString kind,qint64 recorded);
signals:
    void changed();
    // The profile's values or locks changed. Open windows apply them without a restart.
    void profileChanged();
private:
    struct Run;
    struct Outcome {QString status,output,error;int exit=0;};
    using Then=std::function<void(Outcome)>;
    QString scope() const;
    QString scope(const QUrl &origin) const;
    void collect();
    QByteArray deviceKey(const QString &base);
    bool storeKey(const QString &base,const QByteArray &key);
    void forgetKey(const QString &base);
    void fetch(const QString &route,QByteArray body,qint64 limit,std::function<void(int,QByteArray,QString)> done);
    void execute(const QJsonObject &run);
    void signedLibrary(std::function<void(QJsonObject manifest,QString status,QString error)> done);
    void library(const Run &run);
    void diagnose(const QString &job,Then then);
    void script(const QJsonObject &entry,const QJsonObject &args,Then then);
    void launch(const QJsonObject &entry,QByteArray payload,const QJsonObject &args,Then then);
    void package(const QJsonObject &entry,Then then);
    void download(const QString &file,const QString &sha256,int timeout,
                  std::function<void(std::shared_ptr<QTemporaryDir>,QString path,Outcome failure)> done);
    void sequence(QList<Packages::Command> commands,std::shared_ptr<QTemporaryDir> folder,qint64 deadline,QString log,Then then);
    void spawn(const QString &program,const QStringList &arguments,const QHash<QString,QString> &environment,
               std::shared_ptr<QTemporaryDir> folder,int timeout,Then then);
    void workflow(const Run &run,const QJsonObject &manifest);
    void proceed(const Run &run,std::shared_ptr<Packages::Workflow> flow,std::shared_ptr<QJsonArray> results,bool failed);
    void finish(const Run &run,QString status,QString output,QString error,int exit,QJsonArray steps={});
    void finish(const Run &run,const Outcome &result,const QJsonArray &steps={});
    void record(const QString &line);
    void resume();
    Team *team;
    QNetworkAccessManager network;
    QTimer jobs;
    QUrl jobOrigin;
    bool collecting=false,polling=false;
    qint64 collected=0,refreshed=0,full=0;
    QHash<QString,QByteArray> sent,keys;
    int running=0;
    quint32 choosing=0; // A reply to an earlier allowJobs() or stopJobs() does not change the person's newer choice.
};
}
