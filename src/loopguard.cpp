#include "loopguard.h"
#include "hostcontrol.h"
#include "link.h"
#include "log.h"
#include <QCryptographicHash>
#include <QRandomGenerator>
#include <QSettings>
#include <QSysInfo>
#include <mutex>

namespace flux {
namespace LoopGuard {
namespace {
struct Met {
    Link *link;
    bool hosting;
    QByteArray answer;
    QByteArray here; // Only tests have several computers in one process.
    qint64 since;
};
std::mutex mutex;
QList<Met> &met() {static QList<Met> list;return list;}
}
const QByteArray &question() {
    static const QByteArray mine=[]{
        QByteArray value(size,Qt::Uninitialized);
        for (auto &c:value) c=char(QRandomGenerator::system()->generate());
        return value;
    }();
    return mine;
}
QByteArray answer(const QByteArray &question,const QByteArray &identity) {
    static const QByteArray here=[]{
        auto name=QByteArray("FluxDesk computer")+QSysInfo::machineUniqueId()+'\n'+QSysInfo::machineHostName().toUtf8();
#ifdef Q_OS_ANDROID
        // Every phone is called localhost there and has no number that apps may read.
        QSettings prefs;
        auto own=prefs.value("loopIdentity").toByteArray();
        if (own.size()!=size) {
            own.resize(size);
            for (auto &c:own) c=char(QRandomGenerator::system()->generate());
            prefs.setValue("loopIdentity",own);
        }
        name+=own;
#endif
        return name;
    }();
    return QCryptographicHash::hash(question+(identity.isEmpty()?here:identity),QCryptographicHash::Sha256).left(size);
}
QByteArray visitors() {
    std::lock_guard lock(mutex);
    QByteArray all=question();
    for (const auto &m:std::as_const(met())) if (m.hosting && m.here.isEmpty()) all+=m.answer;
    return all.size()>size?all:QByteArray();
}
}
namespace G=LoopGuard;
void Link::askComputer(const QByteArray &question) {
    if (phase==Phase::Live && can(Introduces) && question.size()==G::size)
        send(Machine,0,QByteArray(1,char(hosting?HostWire::Computer:HostWire::ViewerComputer))+question);
}
void Link::avoid(const QByteArray &visitors) {
    if (hosting || visitors.size()<2*G::size || visitors.size()%G::size) return;
    controls->avoided=visitors;
    askComputer(visitors.left(G::size));
}
// Both sides ask and answer in the same way.
bool Link::computerMessage(const QByteArray &b) {
    auto &c=*controls;
    if (b.size()==1+G::size) {
        if (++c.computersAsked>16) return false;
        const auto question=b.mid(1);
        send(Machine,0,QByteArray(1,char(hosting?HostWire::Computer:HostWire::ViewerComputer))+question+G::answer(question,c.computer));
        return true;
    }
    if (b.size()!=1+2*G::size) return false;
    const auto question=b.mid(1,G::size),answer=b.mid(1+G::size);
    // This computer itself, as in a trial with both ends here.
    if (answer==G::answer(question,c.computer) || !cfg.control || revoked) return true;
    const auto end=[]{return tr("That computer controls this one right now. If both control each other, the pointer runs in circles. Disconnect it first.");};
    if (!hosting && !c.avoided.isEmpty() && question==c.avoided.left(G::size)) {
        for (qsizetype i=G::size;i<c.avoided.size();i+=G::size) if (c.avoided.mid(i,G::size)==answer) {stop(end());return true;}
        return true;
    }
    if (question!=G::question()) return true;
    bool circle=false;
    {
        std::lock_guard lock(G::mutex);
        G::met().removeIf([this](const G::Met &m){return m.link==this;});
        G::met().append({this,hosting,answer,c.computer,startedAt});
        for (const auto &m:std::as_const(G::met())) {
            if (m.hosting==hosting || m.answer!=answer || m.here!=c.computer) continue;
            // The view that began later ends. The visitor's side does the same with its own.
            if (!hosting) circle|=m.since<=startedAt;
            else if (m.since>startedAt) QMetaObject::invokeMethod(m.link,[l=m.link,end]{l->stop(end());},Qt::QueuedConnection);
        }
    }
    if (circle) {
        qCInfo(lcSession).noquote()<<tag()<<"ends, as the computer there controls this one.";
        stop(end());
    } else if (hosting) emit visitorIntroduced();
    return true;
}
void Link::forgetComputer() {
    std::lock_guard lock(G::mutex);
    G::met().removeIf([this](const G::Met &m){return m.link==this;});
}
}
