#include "viewingsession.h"
#include "language.h"
#include "log.h"
#include <QMenu>

// The viewer's side of administrator access on a Windows host: the session
// menu asks for it or ends it, and the viewer hears what the host said. The
// mobile app builds this too. See elevation.h.
namespace flux {
namespace W=ElevationWire;
void ViewingSession::watchElevation() {
    connect(transport,&Link::elevationChanged,this,[this](int answer){
        elevation=answer;
        const auto text=W::viewerText(W::Answer(answer));
        // What the host settled. Its own log has the cause.
        if (!text.isEmpty() && !W::waiting(W::Answer(answer))) qCInfo(lcAccess).noquote()<<"Administrator access on the host:"<<text;
        if (!text.isEmpty()) tell(text);
    });
    connect(transport,&Link::abilitiesChanged,this,[this](quint32 allowed){if (!(allowed&ElevatedInput)) elevation=W::Off;});
}
void ViewingSession::elevationMenu(QMenu *menu) {
    if (!(abilities&ElevatedInput) || !canControl()) return;
    const auto state=W::Answer(elevation);
    const bool on=state==W::On,waiting=W::waiting(state);
    auto *admin=menu->addAction(on?tr("End administrator access"):waiting?tr("Waiting for administrator access…"):tr("Request administrator access…"));
    admin->setObjectName("administratorAccess");
    admin->setEnabled(!waiting);
    admin->setToolTip(on?tr("Your input goes the ordinary way again, and programs there that run as administrator stop taking it."):
        tr("Asks the person there. Once they allow it and approve the Windows prompt, your keyboard and mouse also reach "
        "programs there that run as administrator. Windows prompts stay out of reach."));
    connect(admin,&QAction::triggered,this,[this,on]{
        if (!stopping) QMetaObject::invokeMethod(transport,[l=transport,on]{if (on) l->endElevation(); else l->requestElevation();});
    });
}
}
