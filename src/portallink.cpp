// A host whose desktop itself asks which screen others may see, as Wayland
// desktops do. The person there may take a while, or nobody is there at all.
// The viewer hears about that instead of looking at nothing. The session also
// takes the size of the screen that was chosen, and keeps it while its
// pictures start again, so that the desktop asks once.
#include "hostcontrol.h"
#include "language.h"
#include "link.h"
#include "log.h"
#if defined(__linux__) && !defined(__ANDROID__) && !defined(FLUX_X11_ONLY)
#define FLUX_PORTAL
#include "portal.h"
#include "portaldesk.h"
#endif

namespace flux {
namespace W=HostWire;
void Link::tellDesktop(int i,DesktopNews what) {
    if (std::exchange(controls->desktopTold[size_t(i)],int(what))==int(what)) return;
    emit desktopNews(i,what);
    if (phase==Phase::Live && can(Introduces)) send(Machine,0,QByteArray(1,char(W::DesktopAsks))+char(i)+char(what));
}
bool Link::heardDesktop(const QByteArray &b) {
    if (b.size()!=3 || !can(Introduces) || quint8(b[1])>=maxDisplays || quint8(b[2])<quint8(DesktopNews::Asks) || quint8(b[2])>quint8(DesktopNews::Stopped)) return false;
    if (!present(quint8(b[1]))) return true; // That display went a moment ago, which travels on its own.
    const auto what=DesktopNews(quint8(b[2]));
    emit desktopNews(quint8(b[1]),what);
    // Another screen may still be there. Without one, this is why it ends.
    if (cfg.screens.size()>1) return true;
    const QString why=what==DesktopNews::Unanswered?tr("Nobody there answered when that computer's desktop asked which screen to share. Someone has to choose it there once and let the desktop remember it."):
                      what==DesktopNews::TurnedDown?tr("Someone at that computer turned down sharing the screen."):
                      what==DesktopNews::Stopped?tr("The desktop of that computer stopped sharing its screen. Someone there ended it, or the screen locked."):QString();
    if (why.isEmpty()) return true;
    routine=true;
    stop(why);
    return true;
}
#ifdef FLUX_PORTAL
static std::shared_ptr<PortalDesk> deskAt(const HostControls &c,int i) {return std::static_pointer_cast<PortalDesk>(c.desktop[size_t(i)]);}
// The largest size with this shape that a session carries.
static QSize carried(QSize size) {
    if (size.isEmpty()) return {};
    QSize fit=size;
    for (int part=100;!supported(fit) && part>5;part-=2) fit=QSize(size.width()*part/100&~1,size.height()*part/100&~1);
    return supported(fit)?fit:QSize();
}
void Link::watchDesktop(int i) {
    if (!cfg.screens[i].portal || source!=&capture) return;
    auto &c=*controls;
    auto shown=cfg.screens[i];
    shown.control=cfg.control;
    c.desktop[size_t(i)]=keepPortal(shown);
    if (!c.desktopTimer) {
        c.desktopTimer=std::make_unique<QTimer>();
        connect(c.desktopTimer.get(),&QTimer::timeout,this,&Link::lookAtDesktop);
    }
    c.desktopTimer->start(150);
}
void Link::lookAtDesktop() {
    auto &c=*controls;
    if (phase!=Phase::Live) return c.desktopTimer->stop();
    for (int i=0;i<cfg.screens.size() && phase==Phase::Live;++i) {
        const auto desk=deskAt(c,i);
        if (!desk || !present(i)) continue;
        const auto since=desk->askingSince();
        // One that remembers answers at once.
        if (since && micros()-since>700000) tellDesktop(i,DesktopNews::Asks);
        if (desk->stage()!=PortalDesk::Stage::Shared) continue;
        tellDesktop(i,DesktopNews::Shared);
        if (cfg.control && !revoked && !desk->devices()) {
            qCInfo(lcSession).noquote()<<tag()<<"only watches, as the desktop was not allowed to pass input on.";
            emit desktopNews(i,DesktopNews::NoControl);
            revokeControl();
            continue;
        }
        // It started with a size that nobody knew. This is the real one, once two looks agree.
        const auto size=carried(desk->size());
        if (size.isEmpty() || cfg.screens[i].virtualScreen || size==cfg.screens[i].pixels || !takesSizes() || stalledAt) continue;
        if (std::exchange(c.desktopSize[size_t(i)],size)!=size) continue;
        auto next=cfg;
        next.screens[i].pixels=size;
        if (!next.supportedDisplays()) continue;
        auto now=cfg.screens[i];
        now.pixels=size;now.bounds.setSize(size);
        refitDisplay(i,now);
    }
}
// Somebody or nobody there decided. Coming back by itself would only bring the
// same question again, so the visit is over. The viewer has a moment to hear why.
bool Link::desktopEnded(int i,const QString &reason) {
    auto &c=*controls;
    const auto desk=deskAt(c,i);
    if (!desk || !desk->over() || phase!=Phase::Live) return false;
    const auto how=desk->end();
    c.desktop[size_t(i)].reset();
    if (how!=PortalDesk::End::Unanswered && how!=PortalDesk::End::TurnedDown && how!=PortalDesk::End::Stopped) return false;
    tellDesktop(i,how==PortalDesk::End::Unanswered?DesktopNews::Unanswered:how==PortalDesk::End::TurnedDown?DesktopNews::TurnedDown:DesktopNews::Stopped);
    if (phase!=Phase::Live) return true;
    if (cfg.screens[i].virtualScreen) return false; // The others go on.
    c.desktopReason=reason;
    QTimer::singleShot(600,this,[this]{if (phase==Phase::Live) stop();});
    return true;
}
#else
void Link::watchDesktop(int) {}
void Link::lookAtDesktop() {}
bool Link::desktopEnded(int,const QString &) {return false;}
#endif
void Link::leaveDesktop() {
    controls->desktopTimer.reset();
    controls->desktop.fill({});
}
}
