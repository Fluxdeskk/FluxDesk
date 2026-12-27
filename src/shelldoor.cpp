#include "shelldoor.h"
#include "guard.h"
#include "link.h"
#include "log.h"
#include "managed.h"
#include "relays.h"
#include "saveddevices.h"
#include <QDateTime>
#include <QFile>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QSettings>
#include <QTcpSocket>
#include <QThreadPool>

extern "C" {
void *fx_door_open(quint16 port,const uint8_t *seed,const uint8_t *peers,size_t size,int options,quint16 server);
void fx_door_allow(const void *,const uint8_t *peers,size_t size,quint16 server);
void fx_door_close(void *);
int fx_door_own();
}
namespace flux {
namespace {
const uint8_t *bytes(const QByteArray &data) {return reinterpret_cast<const uint8_t *>(data.constData());}
enum Right : char { Server=1, Own=2, Elevated=4 }; // As in door.rs.
}
ShellDoor::ShellDoor(QObject *parent):QObject(parent) {
    expiry.setSingleShot(true);
    connect(&expiry,&QTimer::timeout,this,[this]{update(personal,relays);});
}
ShellDoor::~ShellDoor() {for (int i=0;i<2;++i) close(i);}
bool ShellDoor::permitted() {
    // SSH carries files too, so it needs what both of them need.
    return !Managed::denied("savedAccess") && !Managed::denied("personal") && !Managed::denied("fileSharing");
}
bool ShellDoor::wanted() {return permitted() && QSettings().value("sshDoor",true).toBool();}
bool ShellDoor::answers() {return permitted() && fx_door_own()==1;}
void ShellDoor::setWanted(bool on) {QSettings().setValue("sshDoor",on);}
QString ShellDoor::account() {return qEnvironmentVariable("USER",qEnvironmentVariable("USERNAME")).left(64);}
quint16 ShellDoor::serverPort() {
    // For a server that is set up in a way this does not read.
    if (const int own=QSettings().value("sshServerPort").toInt();own>0 && own<=65535) return quint16(own);
#ifdef Q_OS_WIN
    QFile file(qEnvironmentVariable("ProgramData","C:\\ProgramData")+"/ssh/sshd_config");
#else
    QFile file("/etc/ssh/sshd_config");
#endif
    if (file.open(QIODevice::ReadOnly)) {
        static const QRegularExpression line("^[ \\t]*Port[ \\t=]+([0-9]{1,5})[ \\t]*$",QRegularExpression::MultilineOption|QRegularExpression::CaseInsensitiveOption);
        const auto m=line.match(QString::fromUtf8(file.read(1024*1024)).remove('\r'));
        if (const int port=m.captured(1).toInt();port>0 && port<=65535) return quint16(port);
    }
    return 22;
}
bool ShellDoor::serverRuns() {
    QTcpSocket probe;
    probe.setProxy(QNetworkProxy::NoProxy);
    probe.connectToHost(QHostAddress::LocalHost,serverPort());
    return probe.waitForConnected(300);
}
QByteArray ShellDoor::keyFor(bool local) const {return doors[local?0:1].open?doors[local?0:1].key:QByteArray();}
QByteArray ShellDoor::keys() {
    if (!answers()) return {};
    QByteArray both;
    for (const auto which:{Saved::Identity::LocalShell,Saved::Identity::InternetShell}) both+=Saved::publicKey(Saved::seed(which,true));
    return both.size()==64?both:QByteArray();
}
void ShellDoor::close(int index) {
    auto &door=doors[index];
    if (!door.open) return;
    // Nobody stays inside until the pool has a thread for the rest.
    fx_door_allow(door.open,nullptr,0,0);
    QThreadPool::globalInstance()->start([old=std::exchange(door.open,nullptr)]{fx_door_close(old);});
    door={};
}
void ShellDoor::update(bool mine,RelayAccess access) {
    personal=mine;relays=access;expiry.stop();
    const bool server=personal && wanted();
    // As administrator it offers nothing by itself. The door then says why.
    const int offers=personal && permitted()?fx_door_own():0;
    const char own=offers==1?char(Own):offers==2?char(Elevated):char(0);
    const auto devices=server || own?Saved::devices(true):QList<Saved::Device>();
    qint64 next=0;
    for (const auto &d:devices) if (d.control && d.until) next=next?qMin(next,d.until):d.until;
    // Look again within a minute. Once the visit is over that it was given for,
    // it ends sooner, and nobody tells this. The clock may be set too.
    if (next) expiry.start(int(qBound(qint64(1),qint64(next-QDateTime::currentSecsSinceEpoch()+1),qint64(60))*1000));
    for (int i=0;i<2;++i) {
        const bool local=i==0;
        auto &door=doors[i];
        QByteArray allowed;
        // Whoever may not control the desktop does not get a shell either.
        for (const auto &d:devices) if (d.local==local && d.control)
            if (const char rights=char((server?Server:0)|(d.terminal?own:0));rights) allowed+=d.key+rights;
        const auto way=local || Link::directOnly()?RelayAccess::Disabled:relays;
        // Other relays, another proxy, or another kind of address that may connect: it starts again with those.
        const bool other=door.relays!=way || door.kinds!=Guard::kinds() || (way!=RelayAccess::Disabled && door.ways!=Relays::changes());
        if (allowed.isEmpty() || (door.open && other)) close(i);
        if (allowed.isEmpty()) continue;
        const auto port=serverPort();
        if (door.open) {
            if (door.allowed!=allowed || door.server!=port) fx_door_allow(door.open,bytes(allowed),size_t(allowed.size()),port);
            door.allowed=allowed;door.server=port;
            continue;
        }
        const auto secret=Saved::seed(local?Saved::Identity::LocalShell:Saved::Identity::InternetShell,true);
        const auto key=Saved::publicKey(secret);
        if (key.size()!=32) continue;
        Link::hear();
        door.open=fx_door_open(Saved::port(key),bytes(secret),bytes(allowed),size_t(allowed.size()),Link::savedOptions(way),port);
        if (!door.open) {qCWarning(lcAccess)<<"SSH for saved devices is not available.";continue;}
        door.key=key;door.allowed=allowed;door.relays=way;door.server=port;door.ways=Relays::changes();door.kinds=Guard::kinds();
        qCInfo(lcAccess).noquote()<<"Saved devices that may control this computer can also reach"<<(server?"its SSH server":"what was allowed them")<<(local?"on the same network.":"over the internet.");
    }
}
}
