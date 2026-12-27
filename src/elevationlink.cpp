#include "link.h"
#include "log.h"
#include <QTimer>

// Administrator access for one attended session on a Windows host. The viewer
// asks, the person here answers, and then Windows asks for an administrator, or
// checks the account that the viewer typed. Nobody answering means no. Either
// side can end it at any time, and it ends with control, with the session and
// when FluxDesk quits. See elevation.h.
namespace flux {
namespace W=ElevationWire;

// Host: only while the viewer may use the keyboard and mouse. Access before
// sign-in reaches programs that run as administrator without it.
bool Link::elevationOffered() const {
    return hosting && elevation.factory && cfg.control && !revoked && !cfg.unattended;
}
void Link::enableElevation(ElevationFactory factory,bool accounts) {
    elevation.factory=std::move(factory);
    elevation.accounts=accounts && elevation.factory;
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
void Link::requestElevationAs(AdminAccountPtr account) {
    if (hosting || phase!=Phase::Live || !account || !can(ElevatedInput) || !can(AdminSignIn) || !cfg.control || revoked) return;
    if (elevation.state==W::On || W::waiting(elevation.state)) return;
    auto request=W::askAs(*account);
    if (!request.isEmpty()) send(Collaboration,0,request);
    wipe(request);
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
    auto account=std::exchange(e.account,{});
    emit elevationSettled();
    if (phase!=Phase::Live) return;
    if (allow && ElevationBar::held()) return tellElevation(W::Unavailable);
    if (!allow || !elevationOffered()) {
        qCInfo(lcAccess).noquote()<<tag()<<"did not get administrator access: not allowed here, or nobody answered.";
        e.declinedAt=micros();
        return tellElevation(W::Declined);
    }
    qCInfo(lcAccess).noquote()<<tag()<<"starts the administrator input helper"<<(account?"with the account that the viewer typed, as allowed here.":"as allowed here.");
    const auto starting=account?W::Checking:W::Starting;
    e.state=starting;
    tellElevation(starting);
    if (phase!=Phase::Live || e.state!=starting) return;
    e.helper=e.factory([this,serial=++e.serial](Elevation::Event event){
        QMetaObject::invokeMethod(this,[this,serial,event]{elevationEvent(serial,event);},Qt::QueuedConnection);
    },std::move(account));
    if (!e.helper) {
        qCWarning(lcAccess).noquote()<<tag()<<"could not start the administrator input helper.";
        e.state=W::Off;tellElevation(W::Failed);
    }
}
void Link::askElevation(AdminAccountPtr account) {
    auto &e=elevation;
    // Others' input, such as a browser guest's, would go through the helper too.
    if (!can(ElevatedInput) || (account && !can(AdminSignIn)) || ElevationBar::held()) return tellElevation(W::Unavailable);
    // Asked again while it waits or is on: where it stands.
    if (e.state!=W::Off) return tellElevation(e.state);
    // Every refusal could have shown a question. Space them out.
    if (asking() || stalledAt || extra==Extra::Requested || extra==Extra::Creating ||
        (e.declinedAt && micros()-e.declinedAt<3000000)) return tellElevation(W::Busy);
    if (account && e.tries.wait(quint64(micros()/1000))) return tellElevation(W::Later);
    qCInfo(lcAccess).noquote()<<tag()<<"got a request for administrator access"<<(account?"with an account of its own and asks the person here.":"and asks the person here.");
    e.state=W::Asking;
    e.account=std::move(account);
    // The viewer must not answer the question for the person here.
    inputSink(cfg.screens.first(),{Action::Release});
    tellElevation(W::Asking);
    if (phase!=Phase::Live || e.state!=W::Asking) return;
    emit elevationRequested(e.account?e.account->name:QString());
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
        if (e.state!=W::Starting && e.state!=W::Checking) return;
        e.tries.worked();
        if (ElevationBar::held()) return dropElevation(W::Ended);
        qCInfo(lcAccess).noquote()<<tag()<<"gives the viewer administrator access now.";
        e.state=W::On;
        return tellElevation(W::On);
    }
    const bool on=e.state==W::On;
    const auto why=on?W::Lost:event==Elevation::Cancelled?W::Cancelled:event==Elevation::Wrong?W::Wrong:event==Elevation::NoAdministrator?W::NoAdministrator:
        event==Elevation::Refused?W::Refused:event==Elevation::ServiceOff?W::ServiceOff:W::Failed;
    // Whoever guesses waits longer each time.
    if (why==W::Wrong || why==W::NoAdministrator || why==W::Refused) e.tries.failed(quint64(micros()/1000));
    if (on) qCWarning(lcAccess).noquote()<<tag()<<"lost administrator access: the helper stopped.";
    else if (why==W::Cancelled) qCInfo(lcAccess).noquote()<<tag()<<"did not get administrator access: the Windows prompt was cancelled.";
    else if (why==W::Failed) qCWarning(lcAccess).noquote()<<tag()<<"could not give administrator access: the helper failed to start.";
    else qCInfo(lcAccess).noquote()<<tag()<<"did not get administrator access:"<<(why==W::Wrong?"the name or password of the account is wrong.":
        why==W::NoAdministrator?"the account is no administrator here.":why==W::Refused?"Windows does not let the account sign in here now.":
        "the Secondary Logon service is off.");
    e.helper.reset();e.state=W::Off;++e.serial;
    // The helper lets go of what it pressed, unless something stopped it first.
    if (on) inputSink(cfg.screens.first(),{Action::Release});
    if (phase==Phase::Live) tellElevation(why);
}
// Host: it ends, and input goes the ordinary way again.
void Link::dropElevation(W::Answer why) {
    auto &e=elevation;
    if (!hosting || e.state==W::Off) return;
    const bool asked=e.state==W::Asking;
    if (e.state==W::On) qCInfo(lcAccess).noquote()<<tag()<<"ended administrator access"<<(why==W::Released?"for the viewer.":"here.");
    e.helper.reset();e.account.reset();e.state=W::Off;++e.serial;
    if (asked) emit elevationSettled();
    if (phase==Phase::Live) tellElevation(why);
}
bool Link::elevationMessage(const QByteArray &b) {
    // Only a peer that stated it sends these, and only in exactly this form.
    auto message=W::read(b);
    if (!message) return false;
    if (hosting) {
        if (!(peerAbilities&ElevatedInput) || message->op==W::State) return false;
        // Permission can end while a request is on its way. Only the form counts.
        if (message->op==W::AskAs && !(peerAbilities&AdminSignIn)) return false;
        if (message->op==W::End) dropElevation(W::Released);
        else askElevation(std::move(message->account));
        return true;
    }
    if (message->op!=W::State || !(abilities()&ElevatedInput) || (message->answer>W::Lost && !(abilities()&peerStated&AdminSignIn))) return false;
    elevation.state=message->answer;
    emit elevationChanged(message->answer);
    return true;
}
}
