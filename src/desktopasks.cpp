#include "desktopasks.h"
#include "model.h"
#include <QFutureWatcher>
#include <QtConcurrentRun>
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID) && !defined(FLUX_X11_ONLY)
#define FLUX_PORTAL
#include "portal.h"
#include "portaldesk.h"
#include "saveddevices.h"
#endif

namespace flux::DesktopAsks {
bool here() {
    const auto list=displays();
    return !list.isEmpty() && list.first().portal;
}
#ifdef FLUX_PORTAL
namespace {std::atomic<int> able{-1};}
void begin(QObject *context,std::function<void()> changed) {
    auto &parts=PortalDesk::parts();
    parts.kept=[](const QString &name){return Saved::kept(name);};
    parts.keep=[](const QString &name,const QByteArray &data){return Saved::keep(name,data);};
    if (!here()) return;
    auto *work=new QFutureWatcher<bool>(context);
    QObject::connect(work,&QFutureWatcherBase::finished,context,[work,changed=std::move(changed)]{
        work->deleteLater();
        // What the window shows holds until this says no.
        if (!work->result()) changed();
    });
    // The portal may only start now, which takes a moment after signing in.
    work->setFuture(QtConcurrent::run([]{
        usePortal();
        const bool can=PortalDesk::canUse(10000);
        able=can;
        return can;
    }));
}
bool control() {return !here() || able!=0;}
bool remembers(bool control) {return here() && PortalDesk::promised(control);}
void forget() {PortalDesk::forget();}
#else
void begin(QObject *,std::function<void()>) {}
bool control() {return true;}
bool remembers(bool) {return false;}
void forget() {}
#endif
}
