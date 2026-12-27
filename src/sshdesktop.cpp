#include "sshdesktop.h"
#include "language.h"
#include "log.h"
#include "ssh.h"
#include "startup.h"
#include "workspace.h"
#include <QCryptographicHash>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QProcess>
#include <QStandardPaths>
#include <QTcpSocket>
#ifdef FLUX_FREERDP
#include "rdp.h"
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
namespace {
QList<SshDesktop *> &open_() {static QList<SshDesktop *> list;return list;}
// Nobody came yet, or the last one left. A client may connect once more.
constexpr int beforeMs=10*60*1000,afterMs=90*1000;
}
quint16 SshDesktop::service=3389;
QList<SshDesktop *> SshDesktop::all() {return open_();}
// Below the ports that systems give to programs by themselves.
quint16 SshDesktop::usualPort(const QByteArray &device) {
    const auto mix=QCryptographicHash::hash("FluxDesk RDP "+device,QCryptographicHash::Sha256);
    return quint16(20000+((quint8(mix[0])<<8)|quint8(mix[1]))%12000);
}
SshDesktop *SshDesktop::open(const SshHost &host,QWidget *parent) {
    for (auto *d:open_()) if (d->what.device==host.device && d->what.own==host.own) {
        d->window=parent;
        if (d->ready && !d->visitors) d->launch();
        return d;
    }
    auto *d=new SshDesktop(host,parent);
    QMetaObject::invokeMethod(d,&SshDesktop::begin,Qt::QueuedConnection);
    return d;
}
SshDesktop::SshDesktop(const SshHost &host,QWidget *parent):what(host),window(parent),link(new SshSession(this)) {
    open_().append(this);
    rest.setSingleShot(true);
    connect(&rest,&QTimer::timeout,this,[this]{
        // It is still open, only between two connections.
        if (viewer) return rest.start(afterMs);
        deleteLater();
    });
    connect(link,&SshSession::stateChanged,this,[this](const QString &state,const QString &text){
        if (state=="ready") return;
        ready=false;
        // Without a window there is nobody to answer a question later on.
        if (state=="closed") fail(text);
    });
    // Behind the door nothing is asked. Anything else has a window for that.
    connect(link,&SshSession::question,this,[this](const QJsonObject &q){link->answer(q,{{"cancel",true}});});
    connect(link,&SshSession::tunnelChanged,this,[this](quint32 which,const QJsonObject &news){if (which==id) tunnel(news);});
}
SshDesktop::~SshDesktop() {open_().removeOne(this);}
void SshDesktop::begin() {
    QString why;
    const auto settings=what.settings(&why);
    if (settings.isEmpty() || !link->open(settings)) return fail(why);
    emit said(tr("Opening Remote Desktop on %1…").arg(what.title()),false);
    Workspace::log("Remote Desktop",what.title());
    rest.start(beforeMs);
    listen();
}
void SshDesktop::listen() {
    here=quint16(usualPort(what.device)+tries);
    id=link->openTunnel({{"kind","local"},{"port",here},{"host","127.0.0.1"},{"to",service}});
}
void SshDesktop::tunnel(const QJsonObject &news) {
    if (news.contains("error")) {
        // Someone else has this port. The next one stays the same as well.
        link->endTunnel(id);
        if (++tries<8) return listen();
        return fail(news["error"].toString());
    }
    if (news.contains("warning")) {
        refused=true;
        if (!shown) fail(tr("%1 does not answer to Remote Desktop. Turn it on there under Settings, System, Remote Desktop. Windows Home does not have it.").arg(what.title()));
        return;
    }
    if (news.contains("visitors")) {
        visitors=news["visitors"].toInt();
        // Whoever types a password first may take a while to come.
        if (visitors) {rest.stop();used=shown;}
        else if (ready) rest.start(used?afterMs:beforeMs);
    }
    if (!news.contains("port") || ready) return;
    ready=true;
    // Ask first whether anything answers there. Clients only say that it failed.
    auto *probe=new QTcpSocket(this);
    probe->setProxy(QNetworkProxy::NoProxy);
    probe->connectToHost(QHostAddress::LocalHost,here);
    QTimer::singleShot(1500,this,[this,probe]{
        probe->deleteLater();
        if (!refused) launch();
    });
}
void SshDesktop::launch() {
    shown=true;used=false;
    if (!visitors) rest.start(beforeMs);
    const auto why=client?client(here):start();
    if (!why.isEmpty()) return fail(why);
    emit said(tr("Remote Desktop on %1 is open. This computer reaches it at 127.0.0.1:%2.").arg(what.title()).arg(here),false);
}
QString SshDesktop::start() {
    const auto target=QString("127.0.0.1:%1").arg(here);
    const auto run=[&](const QString &program,const QStringList &arguments) {
        auto *p=new QProcess(this);
        connect(p,&QProcess::finished,this,[this,p]{p->deleteLater();if (!visitors) rest.start(afterMs);});
        // It outlives this only if the person closes the app under it.
        connect(this,&QObject::destroyed,p,[p]{p->disconnect();});
        p->setProcessChannelMode(QProcess::ForwardedErrorChannel);p->setStandardOutputFile(QProcess::nullDevice());
        p->start(program,arguments);viewer=p;
        return p->waitForStarted(3000);
    };
#ifdef FLUX_FREERDP
    if (auto *w=RdpWindow::open("127.0.0.1",here,window)) {
        viewer=w;
        connect(w,&QObject::destroyed,this,[this]{if (!visitors) rest.start(afterMs);});
        return {};
    }
#endif
#if defined(Q_OS_WIN)
    wchar_t path[MAX_PATH];
    const auto n=GetSystemDirectoryW(path,MAX_PATH);
    if (n && n<MAX_PATH && run(QString::fromWCharArray(path,int(n))+"\\mstsc.exe",{"/v:"+target})) return {};
    return tr("Remote Desktop Connection could not be started on this PC. Any other RDP client reaches it at %1 for the next ten minutes.").arg(target);
#elif defined(Q_OS_MACOS)
    if (Startup::openWindows(target)) return {};
    return tr("Install the Windows App by Microsoft from the App Store. Any other RDP client reaches it at %1 for the next ten minutes.").arg(target);
#else
    for (const auto *name:{"xfreerdp3","xfreerdp"}) if (const auto found=QStandardPaths::findExecutable(name);!found.isEmpty())
        if (run(found,{"/v:"+target,"/cert:tofu","/dynamic-resolution","+clipboard","/t:"+what.title()})) return {};
    if (const auto found=QStandardPaths::findExecutable("remmina");!found.isEmpty() && run(found,{"-c","rdp://"+target})) return {};
    return tr("Install FreeRDP or Remmina with your package manager. Any other RDP client reaches it at %1 for the next ten minutes.").arg(target);
#endif
}
void SshDesktop::fail(const QString &text) {
    qCInfo(lcRemote)<<"Remote Desktop through FluxDesk did not open or ended.";
    const bool hint=ready && !refused && shown; // The port is there, only no client.
    emit said(text.isEmpty()?tr("Remote Desktop could not be opened."):text,true);
    if (!hint) deleteLater();
}
}
