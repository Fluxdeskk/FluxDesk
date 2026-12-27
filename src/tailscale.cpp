#include "tailscale.h"
#include "log.h"
#include "places.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#if QT_CONFIG(process)
#include <QProcess>
#endif
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif
#include <algorithm>
#include <memory>

namespace flux::Tailscale {
namespace {
QString &chosen() {static QString path;return path;}
// Up to the root, each folder could swap what is below it.
bool safe(const QString &path) {
#ifdef Q_OS_UNIX
    for (auto at=QFileInfo(path).canonicalFilePath();;at=QFileInfo(at).path()) {
        struct stat st{};
        if (at.isEmpty() || ::stat(QFile::encodeName(at).constData(),&st)!=0 || st.st_uid!=0 || (st.st_mode&(S_IWGRP|S_IWOTH))) return false;
        if (at=="/") return true;
    }
#else
    // Its folder is below Program Files, which only administrators can change.
    return !path.isEmpty();
#endif
}
QStringList spots() {
#if defined(Q_OS_WIN)
    QStringList result;
    for (const char *base:{"ProgramW6432","ProgramFiles"})
        if (const auto folder=qEnvironmentVariable(base);!folder.isEmpty()) result.append(QDir::fromNativeSeparators(folder)+"/Tailscale/tailscale.exe");
    result.append("C:/Program Files/Tailscale/tailscale.exe");
    return result;
#elif defined(Q_OS_MACOS)
    return {"/Applications/Tailscale.app/Contents/MacOS/Tailscale","/usr/local/bin/tailscale","/opt/homebrew/bin/tailscale"};
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    return {"/usr/bin/tailscale","/usr/local/bin/tailscale","/usr/sbin/tailscale","/snap/bin/tailscale","/run/current-system/sw/bin/tailscale"};
#else
    return {}; // No program on a phone.
#endif
}
QList<QHostAddress> addresses(const QJsonValue &list) {
    QList<QHostAddress> result;
    for (const auto &item:list.toArray())
        if (const QHostAddress ip(item.toString());Places::tailscale(ip) && result.size()<4) result.append(ip);
    return result;
}
// A name from someone else's computer, for one line of text.
QString plain(const QString &text) {
    QString result;
    for (const auto c:text.left(64)) if (c.isPrint()) result+=c;
    return result.simplified();
}
#if QT_CONFIG(process)
void run(QObject *context,const QString &path,const QStringList &arguments,std::function<void(QByteArray)> then) {
    if (path.isEmpty()) {
        QTimer::singleShot(0,context,[then=std::move(then)]{then({});});
        return;
    }
    auto *process=new QProcess(context);
    auto done=std::make_shared<std::function<void(QByteArray)>>(std::move(then));
    const auto finish=[process,done](const QByteArray &output) {
        auto say=std::exchange(*done,{});
        if (!say) return;
        process->disconnect();
        if (process->state()!=QProcess::NotRunning) process->kill();
        process->deleteLater();
        say(output);
    };
    auto environment=QProcessEnvironment::systemEnvironment();
    // The app of the Mac opens a window unless it is told that it is a program.
    environment.insert("TAILSCALE_BE_CLI","1");
    // Ours are for our own libraries.
    for (const char *name:{"LD_LIBRARY_PATH","DYLD_LIBRARY_PATH","DYLD_FALLBACK_LIBRARY_PATH","QT_PLUGIN_PATH"}) environment.remove(name);
    process->setProcessEnvironment(environment);
    process->setStandardErrorFile(QProcess::nullDevice());
    process->setStandardInputFile(QProcess::nullDevice());
    QObject::connect(process,&QProcess::finished,context,[process,finish](int code,QProcess::ExitStatus how){
        const auto output=process->readAllStandardOutput();
        finish(code==0 && how==QProcess::NormalExit && output.size()<8*1024*1024?output:QByteArray());
    });
    QObject::connect(process,&QProcess::errorOccurred,context,[finish](QProcess::ProcessError error){if (error==QProcess::FailedToStart) finish({});});
    // It waits for a service that may be about to start.
    QTimer::singleShot(4000,process,[finish]{finish({});});
    process->start(path,arguments);
}
#endif
}
void setProgram(const QString &path) {chosen()=path;}
QString program(bool trusted) {
#if QT_CONFIG(process)
    if (!chosen().isEmpty()) return chosen();
    for (const auto &path:spots()) if (QFileInfo(path).isExecutable() && (!trusted || safe(path))) return path;
#endif
    return {};
}
Network readNetwork(const QByteArray &json) {
    Network result;
    const auto o=QJsonDocument::fromJson(json).object();
    if (o.value("BackendState").toString()!="Running") return result;
    result.running=true;
    const auto self=o.value("Self").toObject(),users=o.value("User").toObject();
    result.own=addresses(self.value("TailscaleIPs"));
    // Tagged computers belong to the network and not to a person.
    if (!self.value("Tags").toArray().isEmpty()) return result;
    const auto me=self.value("UserID").toInteger();
    if (!me) return result;
    result.account=users.value(QString::number(me)).toObject().value("LoginName").toString().toLower().left(255);
    for (const auto &item:o.value("Peer").toObject()) {
        const auto peer=item.toObject();
        Computer c;
        c.system=peer.value("OS").toString();
        if (peer.value("UserID").toInteger()!=me || !peer.value("Tags").toArray().isEmpty() || !QStringList{"windows","macOS","linux"}.contains(c.system)) continue;
        c.addresses=addresses(peer.value("TailscaleIPs"));
        if (c.addresses.isEmpty()) continue;
        // The name in the network is the one its owner can change. Two
        // computers with the same name of their own differ there.
        c.name=plain(peer.value("DNSName").toString().section('.',0,0));
        if (c.name.isEmpty()) c.name=plain(peer.value("HostName").toString());
        c.place=c.addresses.first().toString();
        c.online=peer.value("Online").toBool();
        if (c.name.isEmpty()) c.name=c.place;
        result.computers.append(c);
        if (result.computers.size()==256) break;
    }
    std::sort(result.computers.begin(),result.computers.end(),[](const Computer &a,const Computer &b){
        return a.online!=b.online?a.online:a.name.compare(b.name,Qt::CaseInsensitive)<0;
    });
    return result;
}
QString readAccount(const QByteArray &json,const QHostAddress &from) {
    const auto o=QJsonDocument::fromJson(json).object();
    const auto node=o.value("Node").toObject();
    if (!node.value("Tags").toArray().isEmpty()) return {};
    // The answer has to be about this very address. A computer that passes on
    // what others send, such as a subnet router, does so with its own.
    bool about=false;
    for (const auto &item:node.value("Addresses").toArray()) about=about || QHostAddress(item.toString().section('/',0,0))==from;
    const auto name=o.value("UserProfile").toObject().value("LoginName").toString().toLower();
    return about && name.contains('@') && name.size()<=255?name:QString();
}
void look(QObject *context,std::function<void(Network)> then) {
#if QT_CONFIG(process)
    run(context,program(),{"status","--json"},[then=std::move(then)](const QByteArray &json){then(readNetwork(json));});
#else
    QTimer::singleShot(0,context,[then=std::move(then)]{then({});});
#endif
}
void whois(QObject *context,const QHostAddress &address,quint16 port,bool trusted,std::function<void(QString)> then) {
    auto from=address;
    bool old=false;
    if (const auto four=address.toIPv4Address(&old);old) from=QHostAddress(four);
    from.setScopeId({});
#if QT_CONFIG(process)
    if (Places::tailscale(from)) {
        const auto place=(from.protocol()==QAbstractSocket::IPv6Protocol?'['+from.toString()+']':from.toString())+':'+QString::number(port);
        return run(context,program(trusted),{"whois","--json",place},[then=std::move(then),from](const QByteArray &json){then(readAccount(json,from));});
    }
#endif
    QTimer::singleShot(0,context,[then=std::move(then)]{then({});});
}
}
