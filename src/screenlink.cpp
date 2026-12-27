#include "link.h"
#include "language.h"
#include "log.h"
#include <QFutureWatcher>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <QtEndian>

// Adding and removing virtual screens during a session. Earlier versions know
// one at a time, as the last display. Between current ones, messages about a
// particular screen end with its display number.
namespace flux {
void Link::enableVirtualScreen(ScreenFactory factory) {
    if (phase!=Phase::Live && phase!=Phase::Ended) screenFactory=std::move(factory);
}

// The lowest number that neither shows a display nor still drains one.
int Link::freePlace() const {
    const int limit=can(ManyScreens) ? maxVirtualScreens : 1;
    int used=0;
    for (int i=originals;i<maxDisplays;++i) used+=present(i) || (hosting && places[i].leaving);
    if (used>=limit) return -1;
    // Never beyond the end of the list. It gets shorter as soon as a display goes,
    // while its number is still in use for a moment.
    for (int i=originals;i<maxDisplays && i<=cfg.screens.size();++i) if (!present(i) && !(hosting && places[i].leaving)) return i;
    return -1;
}

int Link::newestScreen() const {
    for (int i=int(cfg.screens.size())-1;i>=originals;--i) if (present(i)) return i;
    return -1;
}

void Link::announceScreens() {
    if (hosting && !hostScreenRequests) return;
    const bool removing=std::any_of(places.begin(),places.end(),[](const Place &p){return p.leaving;});
    switch (extra) {
    case Extra::Requested:
        emit virtualScreenAction(hosting?tr("Waiting for approval..."):tr("Waiting for host approval..."),false);break;
    case Extra::Creating: case Extra::Offered:
        emit virtualScreenAction(tr("Creating virtual screen..."),false);break;
    case Extra::Available:
        if (can(ManyScreens)) {
            const bool room=freePlace()>=0;
            emit virtualScreenAction(room?tr("Add virtual screen"):tr("No more virtual screens"),room);break;
        }
        if (newestScreen()<0 && !removing) {emit virtualScreenAction(tr("Add virtual screen"),true);break;}
        if (!removing) {emit virtualScreenAction(tr("Remove virtual screen"),true);break;}
        [[fallthrough]];
    case Extra::Off:
        if (removing) emit virtualScreenAction(tr("Removing virtual screen..."),false);
    }
}

void Link::requestVirtualScreen(QSize wish) {
    if (phase!=Phase::Live || extra!=Extra::Available || stalledAt || freePlace()<0) return;
    if (hosting) {
        // Both entry points use the same permission dialog and state machine.
        if (hostScreenRequests) send(Screen,0,"request");
        return;
    }
    extra=Extra::Requested;
    announceScreens();
    QByteArray add("add");
    if (can(ScreenWishes) && supported(wish)) {
        add+=QByteArray(4,'\0');
        qToBigEndian<quint16>(quint16(wish.width()),add.data()+3);
        qToBigEndian<quint16>(quint16(wish.height()),add.data()+5);
    }
    send(Screen,0,add);
}

void Link::answerVirtualScreen(bool allow) {
    if (!hosting || phase!=Phase::Live || extra!=Extra::Requested) return;
    screenDeadline=0;
    qCInfo(lcCapture).noquote()<<tag()<<(allow && !stalledAt?"creates a virtual screen for the viewer.":
                                         allow?"can't add a virtual screen while the connection is interrupted.":
                                         "turned down the viewer's virtual screen request.");
    if (!allow || stalledAt) {
        extra=Extra::Available;
        lastScreenRequest=micros();
        emit virtualScreenSetupFinished();
        announceScreens();
        send(Screen,0,"declined");
        return;
    }
    extra=Extra::Creating;
    announceScreens();
    send(Screen,0,"creating");
    if (phase!=Phase::Live) return;
    cancelScreen=std::make_shared<std::atomic_bool>(false);
    auto *work=new QFutureWatcher<VirtualScreen>(this);
    connect(work,&QFutureWatcher<VirtualScreen>::finished,this,[this,work]{
        work->deleteLater();
        finishSetup(work->result());
    });
    work->setFuture(QtConcurrent::run([factory=screenFactory,cancel=cancelScreen,wish=std::exchange(wishedSize,{})]{
        // Threads of the pool serve others later.
        wishedScreen()=wish;
        const auto done=qScopeGuard([]{wishedScreen()={};});
        try {return factory(cancel);}
        catch (const std::exception &error) {
            qCWarning(lcCapture).noquote()<<"Creating a virtual screen threw:"<<error.what();
            return VirtualScreen::failed(tr("This computer could not create a virtual screen."));
        }
        catch (...) {return VirtualScreen::failed(tr("This computer could not create a virtual screen."));}
    }));
}

void Link::finishSetup(VirtualScreen screen) {
    if (phase!=Phase::Live || extra!=Extra::Creating) return;
    emit virtualScreenSetupFinished();
    const int place=freePlace();
    screen.display.virtualScreen=true;
    const auto &output=screen.display;
    const bool duplicate=std::any_of(cfg.screens.begin(),cfg.screens.end(),[&](const Display &d){
        return !d.removed && (d.id==output.id || (!output.portal && d.bounds.intersects(output.bounds)));
    });
    Config next=cfg;
    if (place>=0) {
        if (place==next.screens.size()) next.screens.append(output);
        else next.screens[place]=output;
    }
    if (place<0 || !screen.lease || !next.supportedDisplays() || output.id.isEmpty() || !output.bounds.isValid() || duplicate) {
        // Which check failed, and with what, so that a failed screen can be explained.
        const auto area=QString("%1x%2 at %3,%4").arg(output.bounds.width()).arg(output.bounds.height())
                            .arg(output.bounds.x()).arg(output.bounds.y());
        const QString why=place<0 ? "no display number is free" : !screen.lease ? "creating it failed: "+screen.error :
            output.id.isEmpty() ? "the system gave it no id" : !output.bounds.isValid() ? "it has no valid area ("+area+")" :
            duplicate ? "it overlaps a shared display ("+area+")" :
            QString("the displays would be too many or too large with %1x%2 more").arg(output.pixels.width()).arg(output.pixels.height());
        qCWarning(lcCapture).noquote()<<tag()<<"gave up on a virtual screen:"<<why+".";
        extra=Extra::Available;
        lastScreenRequest=micros();
        emit warning(screen.error.isEmpty() ? tr("Cannot extend the desktop with the current display layout.") : screen.error);
        announceScreens();
        // Nobody should be asked again and again. Version 1.0.0 does not know
        // the word, nor how to wish for a size.
        send(Screen,0,screen.refused && can(ScreenWishes)?"refused":"unavailable");
        return settleScreens();
    }
    qCInfo(lcCapture).noquote()<<tag()<<"made virtual screen"<<output.name<<QString("(%1x%2 at %3,%4) and offers it as display %5.")
        .arg(output.pixels.width()).arg(output.pixels.height()).arg(output.bounds.x()).arg(output.bounds.y()).arg(place+1);
    pendingScreen=std::move(screen);
    pendingPlace=place;
    const auto size=next.streamSize(place);
    QByteArray offer("size0000");
    qToBigEndian<quint16>(size.width(),offer.data()+4);
    qToBigEndian<quint16>(size.height(),offer.data()+6);
    if (can(ManyScreens)) offer.append(char(place));
    extra=Extra::Offered;
    screenDeadline=micros()+30000000;
    send(Screen,0,offer);
}

bool Link::screenMessage(const QByteArray &b) {
    const bool many=can(ManyScreens);
    // Which screen a message is about. Without a number there is only one.
    const auto about=[&](QByteArrayView word){
        if (!b.startsWith(word) || b.size()!=word.size()+int(many)) return -1;
        const int id=many ? quint8(b.back()) : originals;
        return id>=originals && id<maxDisplays ? id : -1;
    };
    if (hosting) {
        const bool wishes=b.size()==7 && b.startsWith("add") && can(ScreenWishes);
        if ((b=="add" || wishes) && extra==Extra::Available) {
            wishedSize=wishes?QSize(qFromBigEndian<quint16>(b.constData()+3),qFromBigEndian<quint16>(b.constData()+5)):QSize();
            // Every failed request could have shown a prompt. Space them out.
            const auto now=micros();
            if (stalledAt || freePlace()<0 || (lastScreenRequest && now-lastScreenRequest<5000000)) {
                qCDebug(lcCapture).noquote()<<tag()<<"is busy for another virtual screen request.";
                send(Screen,0,"busy");
                return true;
            }
            qCInfo(lcCapture).noquote()<<tag()<<"got a virtual screen request from the viewer.";
            screenDeadline=now+60000000;
            extra=Extra::Requested;
            if (cfg.control) inputSink(cfg.screens.first(),{Action::Release});
            announceScreens();
            emit virtualScreenRequested();
            return true;
        }
        if (b=="ready" && extra==Extra::Offered) {
            const int i=pendingPlace;
            screenDeadline=lastScreenRequest=0;
            extra=Extra::Available;
            auto screen=std::exchange(pendingScreen,{});
            // Others may have gone since this place was offered. The viewer counts them.
            while (cfg.screens.size()<i) {Display gone;gone.removed=true;cfg.screens.append(gone);}
            if (i==cfg.screens.size()) cfg.screens.append(screen.display);
            else cfg.screens[i]=screen.display;
            places[i].lease=std::move(screen.lease);
            rates[i]=cfg.fps;
            qCInfo(lcCapture).noquote()<<tag()<<"shares"<<cfg.displayName(i)<<QString("as display %1 now.").arg(i+1);
            startDisplay(i);
            if (stalledAt) senders[i]->setFrameRate(0);
            emit displayAdded(i,cfg.screens[i]);
            controls->recall=true; // Someone may have arranged them before.
            announceScreens();
            settleScreens();
            return true;
        }
        if (const int i=about("remove");i>=0) {
            // Both sides may close the same one at the same moment.
            if (!present(i)) return places[i].leaving;
            removeVirtualScreen(i);
            return true;
        }
        if (const int i=about("closed");i>=0 && places[i].leaving) {
            places[i].leaving=false;
            announceScreens();
            if (!many) send(Screen,0,"available");
            return true;
        }
        return false;
    }
    if (b=="request" && hostScreenRequests) {
        // A simultaneous viewer click may already have sent "add".
        requestVirtualScreen();
        return true;
    }
    if (b=="available" && extra==Extra::Off && newestScreen()<0 && originals<maxDisplays) {
        extra=Extra::Available;
        for (auto &place:places) place.leaving=false;
        if (!hostScreenRequests) {
            hostScreenRequests=true;
            send(Ping,0,"FXVDS002");
        }
        announceScreens();
        return true;
    }
    if (b=="creating" && extra==Extra::Requested) {
        extra=Extra::Creating;
        announceScreens();
        return true;
    }
    if ((extra==Extra::Requested && (b=="declined" || b=="busy")) ||
        (extra==Extra::Creating && (b=="unavailable" || b=="refused"))) {
        const bool person=b=="declined" || b=="refused";
        extra=Extra::Available;
        emit virtualScreenRefused(person);
        announceScreens();
        emit warning(person ? tr("The host did not approve a virtual screen.") :
            b=="busy" ? tr("Wait a few seconds before requesting another screen.") :
            tr("The host could not create a virtual screen. Check the message on the host."));
        return true;
    }
    if (extra==Extra::Creating && b.size()==8+int(many) && b.startsWith("size")) {
        const int i=many ? quint8(b[8]) : int(cfg.screens.size());
        if (i<originals || i>cfg.screens.size() || i>=maxDisplays || present(i)) return false;
        const QSize size(qFromBigEndian<quint16>(b.constData()+4),qFromBigEndian<quint16>(b.constData()+6));
        Display display{{},"Virtual screen",{},size};
        display.virtualScreen=true;
        if (i==cfg.screens.size()) cfg.screens.append(display);
        else cfg.screens[i]=display;
        if (!cfg.supportedDisplays() || cfg.virtualScreens()>(many ? maxVirtualScreens : 1)) return false;
        extra=Extra::Available;
        places[i].leaving=false;
        rates[i]=cfg.fps;
        qCInfo(lcCapture).noquote()<<tag()<<"gets a virtual screen of"<<QString("%1x%2 as display %3.").arg(size.width()).arg(size.height()).arg(i+1);
        startDisplay(i);
        send(Screen,0,"ready");
        if (phase==Phase::Live) {
            emit displayAdded(i,display);
            announceScreens();
        }
        return true;
    }
    return false;
}

void Link::removeVirtualScreen(int i) {
    if (i<0) i=newestScreen();
    if (phase!=Phase::Live || i<originals || !present(i) || places[i].leaving) return;
    if (hosting) {
        // The desktop is being rearranged around the existing screens.
        if (extra==Extra::Creating || extra==Extra::Offered) removeLater|=1u<<i;
        else closeScreen(i,false);
        return;
    }
    // Frames that are still on their way are no longer wanted.
    places[i].leaving=true;
    const bool many=can(ManyScreens);
    if (!many) extra=Extra::Off;
    announceScreens();
    send(Screen,0,many ? "remove"+QByteArray(1,char(i)) : QByteArray("remove"));
}

void Link::closeScreen(int i,bool failed) {
    qCInfo(lcCapture).noquote()<<tag()<<(failed?"closes":"removes")<<cfg.displayName(i)
                               <<QString("(display %1)%2").arg(i+1).arg(failed?" after it failed.":".");
    // End on this display's ordered video stream. Drain it before reusing
    // its number, even when QUIC control messages overtake the last frames.
    places[i].leaving=true;
    dropScreen(i);
    announceScreens();
    send(Video,i,failed ? "error" : "end");
}

void Link::settleScreens() {
    const auto waiting=std::exchange(removeLater,0);
    for (int i=originals;i<maxDisplays && phase==Phase::Live;++i)
        if (waiting>>i&1 && present(i)) closeScreen(i,false);
}

void Link::dropScreen(int i) {
    ++places[i].serial;
    if (hosting && cfg.control) inputSink(cfg.screens[i],{Action::Release});
    senders[i].reset();
    receivers[i].reset();
    latest[i]={};
    received[i]=submitted[i]=acknowledged[i]=0;
    rates[i]=0;
    cfg.screens[i].removed=true;
    while (cfg.screens.last().removed) cfg.screens.removeLast();
    places[i].lease.reset();controls->desktop[size_t(i)].reset();
    controls->desktopTold[size_t(i)]=0;controls->desktopSize[size_t(i)]={};
    emit displayRemoved(i);
}

}
