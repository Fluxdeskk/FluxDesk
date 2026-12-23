#include "link.h"
#include "log.h"
#include <QTimer>

// Administrator access for one attended session on a Windows host. The viewer
// asks, the person here answers, and then Windows asks for an administrator.
// Nobody answering means no. Either side can end it at any time, and it ends
// with control, with the session and when FluxDesk quits. See elevation.h.
namespace flux {
namespace W=ElevationWire;

// Host: only while the viewer may use the keyboard and mouse. Access before
// sign-in reaches programs that run as administrator without it.
bool Link::elevationOffered() const {
    return hosting && elevation.factory && cfg.control && !revoked && !cfg.unattended;
}
void Link::enableElevation(ElevationFactory factory) {
    elevation.factory=std::move(factory);
    elevation.bars=!elevation.factory?std::shared_ptr<void>():ElevationBar::watch([this]{
        QMetaObject::invokeMethod(this,[this]{dropElevation(W::Ended);},Qt::QueuedConnection);
    });
    if (!elevation.factory) dropElevation(W::Ended);
    stateAbilities();
}
void Link::requestElevation() {
    if (hosting || phase!=Phase::Live || !can(ElevatedInput) || !cfg.control || revoked) return;
    if (elevation.state!=W::On && !W::waiting(elevation.state)) send(Collaboration,0,W::ask());
}
void Link::endElevation() {
    if (phase!=Phase::Live) return;
    if (hosting) return dropElevation(W::Ended);
    if (can(ElevatedInput) && (elevation.state==W::On || W::waiting(elevation.state))) send(Collaboration,0,W::end());
}
void Link::answerElevation(bool allow) {
    auto &e=elevation;
    if (!hosting || e.state!=W::Asking) return;
    e.state=W::Off;
    emit elevationSettled();
    if (phase!=Phase::Live) return;
    if (allow && ElevationBar::held()) return tellElevation(W::Unavailable);
    if (!allow || !elevationOffered()) {
        qCInfo(lcAccess).noquote()<<tag()<<"did not get administrator access: not allowed here, or nobody answered.";
        e.declinedAt=micros();
        return tellElevation(W::Declined);
    }
    qCInfo(lcAccess).noquote()<<tag()<<"starts the administrator input helper, as allowed here.";
    e.state=W::Starting;
    tellElevation(W::Starting);
    if (phase!=Phase::Live || e.state!=W::Starting) return;
    e.helper=e.factory([this,serial=++e.serial](Elevation::Event event){
        QMetaObject::invokeMethod(this,[this,serial,event]{elevationEvent(serial,event);},Qt::QueuedConnection);
    });
    if (!e.helper) {
        qCWarning(lcAccess).noquote()<<tag()<<"could not start the administrator input helper.";
        e.state=W::Off;tellElevation(W::Failed);
    }
}
void Link::askElevation() {
    auto &e=elevation;
    // Others' input, such as a browser guest's, would go through the helper too.
    if (!can(ElevatedInput) || ElevationBar::held()) return tellElevation(W::Unavailable);
    // Asked again while it waits or is on: where it stands.
    if (e.state!=W::Off) return tellElevation(e.state);
    // Every refusal could have shown a question. Space them out.
    if (asking() || stalledAt || extra==Extra::Requested || extra==Extra::Creating ||
        (e.declinedAt && micros()-e.declinedAt<3000000)) return tellElevation(W::Busy);
    qCInfo(lcAccess).noquote()<<tag()<<"got a request for administrator access and asks the person here.";
    e.state=W::Asking;
    // The viewer must not answer the question for the person here.
    inputSink(cfg.screens.first(),{Action::Release});
    tellElevation(W::Asking);
    if (phase!=Phase::Live || e.state!=W::Asking) return;
    emit elevationRequested();
    QTimer::singleShot(int(e.patience/1000),this,[this,serial=++e.serial]{
        if (elevation.serial==serial) answerElevation(false);
    });
}
// Host: where it stands, for the viewer and for the person here.
void Link::tellElevation(W::Answer answer) {
    if (peerAbilities&ElevatedInput) send(Collaboration,0,W::state(answer));
    if (phase==Phase::Live) emit elevationChanged(answer);
}
void Link::elevationEvent(quint32 serial,Elevation::Event event) {
    auto &e=elevation;
    if (phase!=Phase::Live || serial!=e.serial || !e.helper) return;
    if (event==Elevation::Up) {
        if (e.state!=W::Starting) return;
        if (ElevationBar::held()) return dropElevation(W::Ended);
        qCInfo(lcAccess).noquote()<<tag()<<"gives the viewer administrator access now.";
        e.state=W::On;
        return tellElevation(W::On);
    }
    const bool on=e.state==W::On;
    if (on) qCWarning(lcAccess).noquote()<<tag()<<"lost administrator access: the helper stopped.";
    else if (event==Elevation::Cancelled) qCInfo(lcAccess).noquote()<<tag()<<"did not get administrator access: the Windows prompt was cancelled.";
    else qCWarning(lcAccess).noquote()<<tag()<<"could not give administrator access: the helper failed to start.";
    e.helper.reset();e.state=W::Off;++e.serial;
    // The helper lets go of what it pressed, unless something stopped it first.
    if (on) inputSink(cfg.screens.first(),{Action::Release});
    if (phase==Phase::Live) tellElevation(on?W::Lost:event==Elevation::Cancelled?W::Cancelled:W::Failed);
}
// Host: it ends, and input goes the ordinary way again.
void Link::dropElevation(W::Answer why) {
    auto &e=elevation;
    if (!hosting || e.state==W::Off) return;
    const bool asked=e.state==W::Asking;
    if (e.state==W::On) qCInfo(lcAccess).noquote()<<tag()<<"ended administrator access"<<(why==W::Released?"for the viewer.":"here.");
    e.helper.reset();e.state=W::Off;++e.serial;
    if (asked) emit elevationSettled();
    if (phase==Phase::Live) tellElevation(why);
}
bool Link::elevationMessage(const QByteArray &b) {
    // Only a peer that stated it sends these, and only in exactly this form.
    const auto message=W::read(b);
    if (!message) return false;
    if (hosting) {
        if (!(peerAbilities&ElevatedInput) || message->op==W::State) return false;
        // Permission can end while a request is on its way. Only the form counts.
        if (message->op==W::Ask) askElevation();
        else dropElevation(W::Released);
        return true;
    }
    if (message->op!=W::State || !(abilities()&ElevatedInput)) return false;
    elevation.state=message->answer;
    emit elevationChanged(message->answer);
    return true;
}
}
