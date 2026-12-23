#pragma once
#include "link.h"
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSslConfiguration>
#include <optional>

namespace flux {
class Managed;
class Team final : public QObject {
    Q_OBJECT
public:
    using Done=std::function<void(QJsonObject,QString)>;
    explicit Team(QObject *parent);
    Team(QObject *parent,QString policyOrigin);
    // A machine or brand policy, or a settings profile that turns Personal off, requires one workspace.
    bool managed() const {return !managedOrigin().isNull();}
    QString managedOrigin() const;
    // Whether an administrator set this computer to one workspace.
    static bool policyManaged();
    bool permitsOrigin(const QUrl &url) const;
    static bool trustedOrigin(const QUrl &url);
    void signIn(QUrl url,QByteArray token,Done done,QString code={},QString certificate={},QByteArray password={});
    // Exchanges directory credentials for a single-use key at <origin>/ldap/login, then signs in with it.
    void directorySignIn(QUrl url,QString username,QString password,Done done,QString code={});
    void signOut();
    void checkIn(QString installation,int deviceId,bool health=false);
    static QJsonObject deviceHealth();
    int reporting() const {return enrolled;}
    bool signedIn() const {return !workspace.isEmpty();}
    void call(QString method,QJsonObject body,QObject *context,Done done,int timeout=5000);
    // As call(), with the HTTP status or 0 without an answer, for callers that retry.
    using Reply=std::function<void(int status,QJsonObject,QString)>;
    void send(QString method,QJsonObject body,QObject *context,Reply done,int timeout=5000);
    // Requests outside /v1/ use the same rules: no redirects or cookies and a bounded transfer time.
    static QNetworkRequest prepare(const QUrl &url,int timeout=5000);
    std::optional<QSslConfiguration> tls() const {return clientTls;}
    QString installationId() const {return installation;}
    Managed *device() const {return managedDevice;}
    QJsonObject member(int id) const;
    // Read only. QJsonObject inserts a missing key when a mutable object is
    // read with [], which made a Personal session look signed in to a team.
    const QJsonObject &directory() const {return workspace;}
    QUrl origin() const {return server;}
    QString title() const {return workspace["title"].toString();}
    QString role() const {return member(workspace["me"].toInt())["role"].toString();}
    QJsonObject rules() const {return workspace["policy"].toObject();}
    int permissions(int viewer) const;
    QString apply(Config &cfg,int viewer,bool internet) const;
    static int permissions(const Config &cfg);
    // The original policy uses bit 5 for control. Camera is bit 5 on the
    // tool channel and bit 8 in workspace policy.
    static int tools(int flags) {return (flags&legacyTools)|((flags&256)?Camera:0);}
    static int toolFlags(int mask) {return (mask&legacyTools)|((mask&Camera)?256:0);}
    static QString describe(int flags);
signals:
    void changed();
private:
    QJsonObject workspace;
    QNetworkAccessManager network;
    std::optional<QSslConfiguration> clientTls;
    QUrl server;
    const QString requiredOrigin;
    QByteArray key;
    int generation=0;
    QTimer pulse;
    int enrolled=0;
    bool shareHealth=false;
    QString installation;
    Managed *managedDevice=nullptr;
};

// Created for one incoming share. Only the transport thread can start capture
// and it requires a fresh authorization deadline even if the UI stops polling.
class TeamShare final : public QObject {
    Q_OBJECT
public:
    TeamShare(Team *team,Link *link,int viewer,const Config &cfg,QObject *parent,bool preapproved=false);
    bool preapproved() const {return offer["preapproved"].toBool();}
    // An unattended visit answers one request. Every lease must name a person that
    // admits() accepts, or capture never starts and the visit ends.
    void restrict(const QString &request,std::function<bool(const QJsonObject &claimer)> admits);
    bool unattended() const {return offer.contains("unattended");}
    void publish(const QString &invite);
    bool ready() const { return !sid.isEmpty() && !ended; }
    void approve();
    void finish();
signals:
    void published();
private:
    void renew(bool initial);
    void stop(QString why);
    Team *team;
    QPointer<Link> link;
    QJsonObject offer;
    std::function<bool(const QJsonObject &)> admits;
    QString sid;
    QTimer timer;
    bool ended=false,inFlight=false;
};
}
