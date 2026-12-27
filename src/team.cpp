#include "team.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include "saveddevices.h"
#include "managed.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QSettings>
#include <QStorageInfo>
#include <QDir>
#include <QFileInfo>
#include <QSslKey>
#include <QSslSocket>
#include <QDateTime>

namespace flux {
namespace {
QString workspacePolicy() {
#ifdef Q_OS_WIN
    QSettings settings("HKEY_LOCAL_MACHINE\\SOFTWARE\\Policies\\FluxDesk",QSettings::Registry64Format);
    if (settings.contains("WorkspaceOrigin")) {
        const auto url=settings.value("WorkspaceOrigin").toString().trimmed();
        return url.isEmpty()?QStringLiteral(""):url;
    }
#endif
    // A branded build that locks its workspace behaves like the registry policy above.
    return brand::policyOrigin();
}
// The last failure logged for each kind of request. Heartbeats, leases and polls
// repeat, so a failure is logged when it starts or changes, and once when it ends.
QHash<QString,QString> failing;
QString tokenName(const QUrl &origin) {
    return "reconnect/team-"+QString::fromLatin1(QCryptographicHash::hash(origin.adjusted(QUrl::StripTrailingSlash|QUrl::RemovePath).toEncoded(),QCryptographicHash::Sha256).toHex().left(32));
}
QString originOf(const QUrl &url) {return url.adjusted(QUrl::RemoveUserInfo|QUrl::RemovePath|QUrl::RemoveQuery|QUrl::RemoveFragment).toString();}
// Why a request failed: the status or network error and any certificate problems. Never the path, body or keys.
QString failure(QNetworkReply *reply,int status) {
    QStringList parts;
    if (status) parts<<QString("HTTP %1 %2").arg(status).arg(reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString()).trimmed();
    if (reply->error()!=QNetworkReply::NoError && status<400) parts<<reply->errorString();
    if (const auto tls=reply->property("tlsErrors").toStringList();!tls.isEmpty()) parts<<"TLS: "+tls.join("; ");
    return parts.isEmpty()?QStringLiteral("an answer that is not a JSON object"):parts.join(", ");
}
}
bool Team::policyManaged() {return !workspacePolicy().isNull();}
Team::Team(QObject *parent) : Team(parent,workspacePolicy()) {}
Team::Team(QObject *parent,QString policyOrigin) : QObject(parent),requiredOrigin(std::move(policyOrigin)) {
    managedDevice=new Managed(this);
    // Certificate problems end a request. They are kept with it for its failure message.
    connect(&network,&QNetworkAccessManager::sslErrors,this,[](QNetworkReply *reply,const QList<QSslError> &errors){
        QStringList list;
        for (const auto &error:errors) list<<error.errorString();
        reply->setProperty("tlsErrors",list);
    });
    pulse.setInterval(60000);
    connect(&pulse,&QTimer::timeout,this,[this]{
        QJsonObject body{{"installation",installation}};
        if (shareHealth) {
            const auto health=deviceHealth();
            if (!health.isEmpty()) body["health"]=health;
        }
        call("heartbeat",body,this,[this,id=enrolled](QJsonObject,QString error){
            if (id!=enrolled) return;
            if (!error.isEmpty()) {
                qCWarning(lcTeam).noquote()<<"Device check-ins to"<<originOf(server)<<"stopped after a failed heartbeat.";
                return checkIn({},0);
            }
            managedDevice->heartbeat();
        });
    });
}
QJsonObject Team::deviceHealth() {
    const QStorageInfo disk(QDir::homePath());
    constexpr qint64 mib=1024*1024;
    if (!disk.isValid() || !disk.isReady() || disk.bytesTotal()<mib || disk.bytesAvailable()<0) return {};
#ifdef FLUX_LITE
    const auto edition="Lite";
#else
    const auto edition="Full";
#endif
    return {{"kernel",QSysInfo::kernelVersion().left(64)},{"qt",QString::fromLatin1(qVersion())},
            {"edition",edition},{"totalMiB",disk.bytesTotal()/mib},{"freeMiB",disk.bytesAvailable()/mib}};
}
void Team::checkIn(QString identifier,int deviceId,bool health) {
    pulse.stop();installation=identifier;enrolled=deviceId;shareHealth=health;
    if (deviceId && signedIn()) pulse.start();
    managedDevice->enrolled();
}
bool Team::trustedOrigin(const QUrl &url) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasQuery()
        || url.hasFragment() || (!url.path().isEmpty() && url.path()!="/")) return false;
    return url.scheme()=="https" || (url.scheme()=="http" && url.host()=="127.0.0.1");
}
QString Team::managedOrigin() const {return requiredOrigin.isNull()?Managed::requiredOrigin():requiredOrigin;}
bool Team::permitsOrigin(const QUrl &url) const {
    if (!trustedOrigin(url)) return false;
    // Policies name an HTTPS origin. A profile names the trusted workspace that it came from.
    const auto origin=managedOrigin();
    return origin.isNull() || ((url.scheme()=="https" || requiredOrigin.isNull()) && url==QUrl(origin,QUrl::StrictMode));
}
void Team::signIn(QUrl url,QByteArray token,Done done,QString code,QString certificate,QByteArray password) {
    if (managed() && !permitsOrigin(url)) return done({},tr("Check the managed HTTPS workspace address with your administrator."));
    if (signedIn() || !trustedOrigin(url) || token.size()!=43 ||
        !QRegularExpression("^[A-Za-z0-9_-]{43}$").match(QString::fromLatin1(token)).hasMatch())
        return done({},tr("Enter an HTTPS server origin and a valid workspace key."));
    std::optional<QSslConfiguration> tls;
    if (!certificate.isEmpty()) {
        if (url.scheme()!="https") return done({},tr("Device certificates require HTTPS."));
        QFile file(certificate);
        QFileInfo info(file);
        QSslCertificate leaf;
        QSslKey privateKey;
        QList<QSslCertificate> chain;
        if (!info.isFile() || info.isSymLink() || info.size()>1024*1024 || !file.open(QIODevice::ReadOnly)
            || !QSslCertificate::importPkcs12(&file,&privateKey,&leaf,&chain,password)
            || leaf.isNull() || privateKey.isNull()) {
            qCWarning(lcTeam).noquote()<<QString("Could not read the device certificate %1: %2 (TLS backend %3).").arg(QDir::toNativeSeparators(certificate),
                !info.isFile()?"not a file":info.isSymLink()?"a symbolic link":info.size()>1024*1024?"larger than 1 MiB":
                !file.isOpen()?file.errorString():"no certificate and key could be imported with this password",QSslSocket::activeBackend());
            return done({},tr("Unable to read the device certificate. Check the file, password and TLS backend."));
        }
        chain.prepend(leaf);
        tls=QSslConfiguration::defaultConfiguration();
        tls->setLocalCertificateChain(chain);
        tls->setPrivateKey(privateKey);
    }
    ++generation;
    failing.clear();
    network.clearAccessCache();
    clientTls=std::move(tls);
    server=url;key=token;
    network.setProxy(QNetworkProxy(url.host()=="127.0.0.1"?QNetworkProxy::NoProxy:QNetworkProxy::DefaultProxy));
    const auto how=QString(certificate.isEmpty()?"a key":"a key and a device certificate")+(code.isEmpty()?"":", with an authenticator code");
    call("login",remembering?QJsonObject{{"code",code},{"remember",true}}:QJsonObject{{"code",code}},this,
         [this,done,how,keep=remembering && certificate.isEmpty()](QJsonObject result,QString error){
        auto session=result["session"].toString();
        if (!error.isEmpty() || !QRegularExpression("^[A-Za-z0-9_-]{43}$").match(session).hasMatch()) {
            if (error.isEmpty()) qCWarning(lcTeam).noquote()<<"The workspace at"<<originOf(server)<<"answered the sign-in without a valid session.";
            key.clear();signOut();
            return done({},error.isEmpty()?tr("Invalid sign-in response."):error);
        }
        key=session.toLatin1();
        if (keep && !Saved::keep(tokenName(server),key)) qCWarning(lcTeam)<<"This sign-in could not be kept for the next start.";
        call("directory",{},this,[this,done,how](QJsonObject data,QString error){
            if (!error.isEmpty()) signOut();
            else qCInfo(lcTeam).noquote()<<QString("Signed in to the workspace \"%1\" at %2 as %3 with %4.").arg(title(),originOf(server),role(),how);
            done(data,error);
        });
    });
}
bool Team::remembered(const QUrl &origin) {return origin.isValid() && Saved::kept(tokenName(origin)).size()==43;}
void Team::forget(const QUrl &origin) {Saved::keep(tokenName(origin),{});}
void Team::resume(const QUrl &origin,Done done) {
    const auto token=Saved::kept(tokenName(origin));
    if (signedIn() || !permitsOrigin(origin) || token.size()!=43) return done({},tr("Sign in again."));
    failing.clear();network.clearAccessCache();clientTls.reset();
    server=origin;key=token;
    network.setProxy(QNetworkProxy(origin.host()=="127.0.0.1"?QNetworkProxy::NoProxy:QNetworkProxy::DefaultProxy));
    send("directory",{},this,[this,done,origin](int status,QJsonObject data,QString error){
        if (error.isEmpty()) {
            qCInfo(lcTeam).noquote()<<QString("Signed in to the workspace \"%1\" at %2 again.").arg(title(),originOf(server));
            return done(data,{});
        }
        // Without a connection the sign-in is still good. Only the server can end it.
        if (status==401) forget(origin);
        key.clear();signOut();
        done({},status==401?tr("The sign-in on this device has ended. Sign in again."):error);
    });
}
void Team::directorySignIn(QUrl url,QString username,QString password,Done done,QString code) {
    if (managed() && !permitsOrigin(url)) return done({},tr("Check the managed HTTPS workspace address with your administrator."));
    if (signedIn() || !trustedOrigin(url)) return done({},tr("Enter an HTTPS server origin."));
    if (username.isEmpty() || username.size()>128 || password.isEmpty() || password.size()>256)
        return done({},tr("Enter your directory username and password."));
    auto target=url;target.setPath("/ldap/login");
    auto request=prepare(target);
    network.setProxy(QNetworkProxy(url.host()=="127.0.0.1"?QNetworkProxy::NoProxy:QNetworkProxy::DefaultProxy));
    auto body=QJsonDocument(QJsonObject{{"username",username},{"password",password}}).toJson(QJsonDocument::Compact);
    auto *reply=network.post(request,body);
    body.fill(0);
    connect(reply,&QNetworkReply::readyRead,reply,[reply]{if (reply->bytesAvailable()>4096) reply->abort();});
    QTimer::singleShot(6500,reply,[reply]{if (!reply->isFinished()) reply->abort();});
    connect(reply,&QNetworkReply::finished,reply,&QObject::deleteLater);
    connect(reply,&QNetworkReply::finished,this,[this,reply,url,done,code,epoch=generation]{
        if (epoch!=generation) return done({},tr("Sign-in was interrupted."));
        const auto status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto data=QJsonDocument::fromJson(reply->isReadable()?reply->readAll():QByteArray()).object();
        const auto key=data["key"].toString();
        if (status!=200 || reply->error()!=QNetworkReply::NoError || !QRegularExpression("^[A-Za-z0-9_-]{43}$").match(key).hasMatch()) {
            qCWarning(lcTeam).noquote()<<"Directory sign-in at"<<originOf(url)<<"failed:"
                <<(status==200 && reply->error()==QNetworkReply::NoError?QStringLiteral("the answer has no valid key."):failure(reply,status)+".");
            const auto error=data["error"].toString().left(160);
            return done({},!error.isEmpty()?error:status==404?tr("Directory sign-in is not available on this server."):
                                                       tr("Workspace unavailable. Check the address, certificate and connection."));
        }
        qCInfo(lcTeam).noquote()<<"The directory at"<<originOf(url)<<"accepted the sign-in. Signing in with the key it issued.";
        signIn(url,key.toLatin1(),done,code);
    });
}
void Team::signOut(bool keep) {
    if (signedIn()) qCInfo(lcTeam).noquote()<<"Signed out of the workspace at"<<originOf(server)+".";
    checkIn({},0);
    if (signedIn() && !ownKey && !keep) forget(server);
    if (signedIn() && !ownKey && !keep) call("logout",{},this,[](auto,auto){});
    ownKey=doubting=false;
    ++generation;
    key.clear();workspace={};server.clear();
    clientTls.reset();
    network.clearAccessCache();
    emit changed();
}
QNetworkRequest Team::prepare(const QUrl &url,int timeout) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute,QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute,QNetworkRequest::Manual);
    request.setTransferTimeout(timeout);
    return request;
}
void Team::call(QString method,QJsonObject body,QObject *context,Done done,int timeout) {
    send(std::move(method),std::move(body),context,[done=std::move(done)](int,QJsonObject data,QString error){done(data,error);},timeout);
}
void Team::send(QString method,QJsonObject body,QObject *context,Reply done,int timeout) {
    if (key.isEmpty()) return done(0,{},tr("Sign in to the workspace."));
    auto url=server;url.setPath("/v1/"+method);
    auto request=prepare(url,timeout);
    if (clientTls) request.setSslConfiguration(*clientTls);
    request.setRawHeader("Authorization","Bearer "+key);
    auto *reply=network.post(request,QJsonDocument(body).toJson(QJsonDocument::Compact));
    connect(reply,&QNetworkReply::readyRead,reply,[reply]{
        if (reply->bytesAvailable()>1024*1024) reply->abort();
    });
    QTimer::singleShot(timeout+1500,reply,[reply]{if (!reply->isFinished()) reply->abort();});
    connect(reply,&QNetworkReply::finished,reply,&QObject::deleteLater);
    connect(reply,&QNetworkReply::finished,context,[this,reply,method,done,epoch=generation,sent=QDateTime::currentMSecsSinceEpoch()]{
        if (epoch!=generation) return;
        auto status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        auto doc=QJsonDocument::fromJson(reply->isReadable()?reply->readAll():QByteArray());
        auto data=doc.object();
        if (status!=200 || reply->error()!=QNetworkReply::NoError || !doc.isObject()) {
            const auto why=failure(reply,status);
            // Once a sign-in has ended every request is refused, which is said once.
            const bool expired=status==401 && method!="login" && method!="claim";
            if (std::exchange(failing[expired?QStringLiteral("session"):method],why)!=why) {
                if (expired) qCWarning(lcTeam).noquote()<<QString("The workspace at %1 no longer accepts this sign-in (%2 for %3). It expired or was revoked.")
                    .arg(originOf(server),why,method);
                else qCWarning(lcTeam).noquote()<<QString("Workspace request %1 to %2 failed after %3: %4.")
                    .arg(method,originOf(server),Log::duration(QDateTime::currentMSecsSinceEpoch()-sent),why);
            }
            const auto error=data["error"].toString().left(160);
            const QPointer<Team> here(this);
            done(status,{},error.isEmpty()?tr("Workspace unavailable. Check the address, certificate and connection."):error);
            // A code that is wrong is refused in the same way. The directory takes
            // none, so it tells whether the sign-in itself has ended. Then this
            // app is signed out as well, and does what it does without one.
            if (!here || !expired || ownKey || epoch!=generation || !signedIn()) return;
            if (method=="directory") signOut();
            else if (!std::exchange(doubting,true)) send("directory",{},this,[this](int,QJsonObject,QString){doubting=false;});
            return;
        }
        if (method=="directory") {
            auto policy=data["policy"].toObject();
            if (data["me"].toInt()<=0 || data["title"].toString().isEmpty() || !data["members"].isArray()
                || policy["allow"].toInt(-1)<0 || policy["duration"].toInt()<1 || policy["duration"].toInt()>1440
                || policy["idle"].toInt(-1)<0 || policy["idle"].toInt()>1440 || policy["displays"].toInt()<1) {
                qCWarning(lcTeam).noquote()<<"The workspace at"<<originOf(server)<<"sent a directory this version cannot use.";
                return done(status,{},tr("Invalid workspace directory."));
            }
            workspace=data;
            emit changed();
        }
        if (failing.remove(method)) qCInfo(lcTeam).noquote()<<QString("Workspace request %1 to %2 works again.").arg(method,originOf(server));
        done(status,data,{});
    });
}
QJsonObject Team::member(int id) const {
    for (const auto &entry:workspace["members"].toArray()) {
        auto m=entry.toObject();
        if (m["id"].toInt()==id) return m;
    }
    return {};
}
int Team::permissions(int viewer) const {
    const auto other=member(viewer);
    const auto role=other["role"].toString();
    const bool restricted=role=="viewer" || role=="guest";
    const auto self=member(workspace["me"].toInt());
    return rules()["allow"].toInt() & self["allow"].toInt(511) & other["allow"].toInt(511)
           & (restricted?(Chat|Board|64):511);
}
int Team::permissions(const Config &cfg) {
    return toolFlags(cfg.options.tools) | (cfg.control?32:0) | (cfg.audio?64:0) | ((cfg.hostMic||cfg.viewerMic)?128:0) | (cfg.viewerCam?256:0);
}
QString Team::describe(int flags) {
    QStringList names{(flags&32)?tr("Control"):tr("View only")};
    for (auto [flag,name]:std::initializer_list<std::pair<int,QString>>{{64,tr("sound")},{128,tr("microphone")},{Chat,tr("chat")},
                           {Clipboard,tr("clipboard")},{Files,tr("files and printing")},{Board,tr("whiteboard")},{Recording,tr("recording")},{256,tr("camera")}})
        if (flags&flag) names.append(name);
    return names.join(" · ");
}
bool Team::actAs(const QUrl &origin,const QByteArray &computerKey,const QString &title) {
    if (signedIn() || !permitsOrigin(origin) || computerKey.size()!=43) return false;
    server=origin;key=computerKey;ownKey=true;++generation;
    workspace={{"title",title},{"me",0},{"policy",QJsonObject()},{"members",QJsonArray{QJsonObject{{"id",0},{"role","member"},{"allow",511}}}}};
    emit changed();
    return true;
}
void Team::learn(const QJsonObject &policy,int viewer,const QString &name,const QString &group,int allowed) {
    if (!ownKey) return;
    workspace["policy"]=policy;
    workspace["members"]=QJsonArray{QJsonObject{{"id",0},{"role","member"},{"allow",511}},
                                    QJsonObject{{"id",viewer},{"name",name},{"team",group},{"role","member"},{"allow",allowed}}};
}
QString Team::apply(Config &cfg,int viewer,bool internet,bool own) const {
    auto policy=rules();
    if (!signedIn() || member(viewer).isEmpty() || (viewer==workspace["me"].toInt() && !own)
        || !QStringList{"member","owner","admin"}.contains(role())) return tr("Choose a team recipient in Workspaces.");
    if (policy["lan"].toBool() && internet) return tr("Your team requires a local connection. Choose a local network in Share.");
    if (permissions(cfg)&~permissions(viewer)) return tr("Remove permissions outside this recipient’s access policy.");
    if (cfg.screens.size()>policy["displays"].toInt()) return tr("Too many displays for the team policy.");
    auto cap=[](int &seconds,int minutes){if (minutes && (!seconds || minutes*60<seconds)) seconds=minutes*60;};
    cap(cfg.options.durationSeconds,policy["duration"].toInt());
    cap(cfg.options.idleSeconds,policy["idle"].toInt());
    if (policy["watermark"].toBool()) cfg.options.watermark=member(viewer)["name"].toString()+" · "+title();
    cfg.options.managed=true;
    return {};
}

TeamShare::TeamShare(Team *t,Link *l,int viewer,const Config &cfg,QObject *parent,bool advance)
    : QObject(parent),team(t),link(l) {
    offer={{"viewer",viewer},{"policy",team->rules()},{"flags",Team::permissions(cfg)},{"preapproved",advance},
           {"ttl",cfg.options.invitationSeconds},{"displays",int(cfg.screens.size())}};
    timer.setInterval(4500);
    connect(&timer,&QTimer::timeout,this,[this]{renew(false);});
}
void TeamShare::publish(const QString &invite) {
    if (ended || !team) return;
    auto body=offer;body["link"]=invite;
    inFlight=true;
    team->call("publish",body,this,[this](QJsonObject data,QString error){
        inFlight=false;
        sid=data["id"].toString();
        if (ended) return finish();
        if (sid.isEmpty()) return stop(error.isEmpty()?tr("Team invitation failed."):error);
        if (preapproved()!=data["preapproved"].toBool()) return stop(tr("The workspace did not confirm the approval mode."));
        emit published();
    });
}
void TeamShare::stop(QString why) {
    timer.stop();
    if (!ended && link) QMetaObject::invokeMethod(link,[l=link,why]{if (l) l->stop(why);});
}
void TeamShare::finish() {
    ended=true;
    timer.stop();
    if (!sid.isEmpty() && team) team->call("end",{{"id",std::exchange(sid,{})}},team,[](auto,auto){});
    if (!inFlight) deleteLater();
}
void TeamShare::restrict(const QString &request,std::function<bool(const QJsonObject &)> check) {
    offer["unattended"]=request;admits=std::move(check);
}
void TeamShare::approve() {renew(true);}
void TeamShare::renew(bool initial) {
    if (ended || inFlight || sid.isEmpty() || !link) return;
    if (!team) return stop(tr("Team authorization expired."));
    inFlight=true;
    team->call(initial?"approve":"lease",{{"id",sid}},this,[this,initial,sent=micros()](QJsonObject data,QString error){
        inFlight=false;
        if (ended) return finish();
        int seconds=data["seconds"].toInt();
        auto until=sent+qint64(seconds)*1000000;
        if (seconds<1 || seconds>15 || until<=micros() || !link)
            return stop(error.isEmpty()?tr("Team authorization expired."):error);
        // This computer's own list decides, whatever the workspace answered.
        if (admits && !admits(data["claimer"].toObject()))
            return stop(tr("This computer does not allow unattended support from this person."));
        QMetaObject::invokeMethod(link,[l=link,initial,until]{
            if (!l) return;
            l->renewLease(until);
            if (initial) l->approve();
        });
        if (initial) timer.start();
    });
}
}
