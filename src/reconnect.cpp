#include "home.h"
#include "language.h"
#include "awake.h"
#include "computers.h"
#include "guide.h"
#include "brandinfo.h"
#include "log.h"
#include "managed.h"
#include "sharedinput.h"
#include "secretstore.h"
#include "shelldoor.h"
#include "sshhosts.h"
#include "startup.h"
#include "team.h"
#include "viewingsession.h"
#include "workspace.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>

namespace flux {
namespace {
Saved::Identity hostRole(bool local) {
    return local?Saved::Identity::LocalHost:Saved::Identity::InternetHost;
}
QString title(const Saved::Device &device) {
    if (device.key.isEmpty()) return device.name;
    return device.name+"  ·  "+QString::fromLatin1(device.key.left(4).toHex().toUpper());
}
}

void Home::refreshDevices() {
    const bool personal=!team->signedIn() && !team->managed();
    const auto recent=Saved::devices(false),allowed=Saved::devices(true);
    door->update(personal,relayAccess());
    const auto service=personal?Unattended::status():Unattended::Status{};
    served=service.serving();
    allSaved=std::all_of(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return service.devices.contains(d.key);});
    computers->setComputers(personal?recent:QList<Saved::Device>());
    allComputers->setComputers(personal?recent:QList<Saved::Device>());
    allComputers->setVisible(personal && !recent.isEmpty() && libraryNav[Library::Computers]->isChecked());
    allowedDevices->setAccessibleName(tr("Allowed devices (%1)").arg(allowed.size()));
    auto *permissions=allowedDevices->menu();
    permissions->clear();
    keepAwake();
    if (!personal) return updateHome();
    if (Managed::denied("savedAccess")) permissions->addAction(tr("Saved access is off · Set by your workspace"))->setEnabled(false);
    else if (allowed.isEmpty()) permissions->addAction(tr("Every connection needs approval"))->setEnabled(false);
    for (const auto &device:allowed) {
        auto *entry=permissions->addMenu(title(device));
        entry->addAction(device.control?tr("Keyboard and mouse"):tr("View only"))->setEnabled(false);
        entry->addAction(device.local?tr("Same network only"):tr("Internet or local network"))->setEnabled(false);
        if (device.files) {
            auto *files=entry->addAction(tr("File sharing"));
            files->setCheckable(true);files->setChecked(true);
            files->setToolTip(tr("Turn off for future connections. A new code is needed to turn it back on."));
            connect(files,&QAction::triggered,this,[this,device]{
                if (!Saved::revokeFiles(device)) showNotice(tr("Could not turn off saved file sharing."));
                auto less=device;less.files=false;
                if (served) Unattended::restrict(less);
                QTimer::singleShot(0,this,&Home::refreshDevices);
            });
        } else entry->addAction(tr("File sharing off"))->setEnabled(false);
        if (device.gamepads) entry->addAction(tr("Gamepads"))->setEnabled(false);
        if (device.privacy) entry->addAction(tr("Privacy mode"))->setEnabled(false);
        // Nobody may be here to answer. These let this device go ahead without a question.
        for (const bool power:{false,true}) {
            auto *grant=entry->addAction(power?tr("Allow power controls"):tr("Allow display changes"));
            grant->setObjectName(power?"allowPower":"allowDisplayChanges");
            grant->setCheckable(true);grant->setChecked(power?device.powerControls:device.displayChanges);
            grant->setToolTip(power?tr("Restart or shut down this computer without asking anyone here."):
                                    tr("Change the resolution of the shared displays without asking anyone here."));
            connect(grant,&QAction::triggered,this,[this,device,power](bool on){
                const bool displays=power?device.displayChanges:on,restart=power?on:device.powerControls;
                if (!Saved::setHostControls(device,displays,restart)) showNotice(tr("Could not change this permission."));
                else if (served && !on) {auto less=device;less.displayChanges=displays;less.powerControls=restart;Unattended::restrict(less);}
                else if (served) showNotice(tr("Choose Update access before sign-in under Startup and sign-in to use this at the sign-in screen."));
                QTimer::singleShot(0,this,&Home::refreshDevices);
            });
        }
        if (served) entry->addAction(service.devices.contains(device.key)?tr("Also before sign-in"):
                                     tr("Not yet approved by Windows"))->setEnabled(false);
        entry->addAction(tr("Remove access"),this,[this,device]{
            if (!Saved::remove(device,true)) return showNotice(tr("Could not remove access. Close FluxDesk and check your settings."));
            if (served && !Unattended::revoke(device.key))
                showNotice(tr("Could not remove access before sign-in. Turn it off under Startup and sign-in."));
            stopListeners();listenForSaved();
            Workspace::log("Removed device",title(device));
            QTimer::singleShot(0,this,&Home::refreshDevices);
        });
    }
    if (!allowed.isEmpty()) {
        permissions->addSeparator();
        auto *ssh=permissions->addAction(tr("SSH for devices with keyboard and mouse"));
        ssh->setObjectName("allowSsh");ssh->setCheckable(true);ssh->setChecked(ShellDoor::wanted());
        ssh->setToolTip(tr("They can reach the SSH server of this computer through %1. It still asks for an account here.").arg(QString::fromUtf8(brand::name)));
        ssh->setEnabled(ShellDoor::permitted());
        connect(ssh,&QAction::triggered,this,[this](bool on){
            ShellDoor::setWanted(on);
            QTimer::singleShot(0,this,&Home::refreshDevices);
        });
        permissions->addAction(tr("Quit FluxDesk"),qApp,&QCoreApplication::quit);
    }
    fillAccess();updateHome();
    showPresence();checkPresence();
}
// Someone who may connect anytime needs this computer awake.
void Home::keepAwake() {
    Awake::keep(Awake::wanted() && !team->signedIn() && !team->managed() && !Managed::denied("savedAccess") && !Saved::devices(true).isEmpty());
}
void Home::checkConnection() {
    auto *check=new ConnectionCheck(relayAccess(),true,this);
    check->setAttribute(Qt::WA_DeleteOnClose);check->open();
}

Presence::State Home::presenceOf(const QByteArray &key) const {
    // A computer in a session with us doesn't answer anyone else.
    for (const auto *client:sessions) if (client->computer==key && !client->ending()) return Presence::Connected;
    return presence->state(key);
}

// Look only while someone can see the answer. A hidden or connecting launcher
// contacts nobody.
void Home::checkPresence() {
    const bool listed=pages->currentIndex()==0 || (pages->currentIndex()==4 && libraryNav[Library::Computers]->isChecked());
    if (!listed || !isVisible() || isMinimized() || busy() || team->signedIn() || team->managed()) {
        presenceTimer->stop();presence->cancel();
        return;
    }
    auto devices=Saved::devices(false);
    devices.removeIf([this](const Saved::Device &d){return d.key.isEmpty() || presenceOf(d.key)==Presence::Connected;});
    presence->check(devices,relayAccess());
    showPresence();
    if (!devices.isEmpty()) presenceTimer->start(qApp->applicationState()==Qt::ApplicationActive?20000:60000);
}

void Home::reconnect(const Saved::Device &device) {
    if (link || sharing || team->signedIn() || team->managed() || device.key.size()!=32) return;
    auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
    if (secret.size()!=32) {
        qCWarning(lcSession).noquote()<<"Can't reconnect to"<<device.name<<"("+Log::fingerprint(device.key)+")"
                                      <<"without this computer's viewer key.";
        return askForCode(Saved::nameOf(device));
    }
    online=true;
    field->clear();setup(Role::Viewer,nullptr,device.key);reconnecting=true;
    connect(link,&Link::started,this,[this,device](Config,bool){
        // Reorder only after authentication. Failed attempts stay in place.
        Saved::save(device,false);refreshDevices();
    });
    lastAttempt=[this,device]{openComputer(device);};
    status(tr("Connecting to %1").arg(Saved::nameOf(device)),tr("This takes a few seconds."));
    QMetaObject::invokeMethod(link,[l=link,secret,peers=device.key+device.routes,
                                    relays=device.local?RelayAccess::Disabled:relayAccess()]() mutable {
        l->openSaved(0,std::move(secret),peers,relays);
    });
}

// Whether a session that just ended is worth waiting for. Only the saved
// access of both computers can open it again without anyone there.
bool Home::expectReturn(const ViewingSession &client) {
    const auto parting=client.transport->parting();
    if (client.ending() || client.computer.isEmpty() || team->signedIn() || team->managed() ||
        (parting!=Link::Parting::Returning && parting!=Link::Parting::Lost)) return false;
    // Something is wrong there if it keeps leaving right away.
    const int hasty=micros()-client.begun<20000000?client.hasty+1:0;
    if (hasty>4) {
        qCWarning(lcSession).noquote()<<"Not reconnecting to saved computer"<<Log::fingerprint(client.computer)
                                      <<"again, as it left right after connecting five times in a row.";
        return false;
    }
    for (const auto &device:Saved::devices(false)) if (device.key==client.computer) {
        Comeback next;
        next.device=device;next.hasty=hasty;next.announced=parting==Link::Parting::Returning;
        next.until=micros()+15*60*1000000ll;next.privacy=client.privacyWanted;
        next.windows=client.places();
        if (busy()) {
            // Another one is on its way already. This one follows by itself.
            next.quiet=true;
            if (waiting.isEmpty()) asked.start();
            waiting.append(std::move(next));
            rejoining->start(4000);
            return false;
        }
        comeback=std::move(next);
        return true;
    }
    return false;
}
void Home::showReturn() {
    stopListeners();presence->cancel();clearInvitation();sessionCode({});
    for (auto *w:QList<QWidget *>{allow,alwaysAllow,forgetAccess,revoke,revokeMics,viewersButton,toolsButton,sendFileButton,screenButton}) w->hide();
    access->clear();alert->clear();
    online=true;sessionLabel->setText(tr("Private session"));
    if (comeback->resume.secret.size()) status(tr("Reconnecting"),tr("The connection was lost. The visit continues by itself if the host "
                                                 "answers in time. Choose Stop trying to end it."));
    else status(tr("Reconnecting to %1").arg(comeback->device.name),comeback->announced ?
        tr("It is restarting, or someone is signing in or out there. The session opens again by itself.") :
        tr("The connection was lost. The session opens again as soon as that computer answers."));
    cancel->setText(tr("Stop trying"));cancel->setEnabled(true);disconnecting=false;
    if (pages->currentIndex()!=3) previous=pages->currentIndex()==4?0:pages->currentIndex();
    updateTabs();pages->setCurrentIndex(3);
    showNormal();raise();
    if (comeback->resume.secret.size()) qCInfo(lcSession)<<"Waiting for the host to continue the visit after the lost connection.";
    else qCInfo(lcSession).noquote()<<"Waiting up to 15 min for"<<comeback->device.name<<"("+Log::fingerprint(comeback->device.key)+")"
                                   <<(comeback->announced?"to come back, as it restarts or someone signs in or out there.":"to answer again.");
    lookForReturn();
}
// Ask whether it would accept, which disturbs nobody there, until it does.
void Home::lookForReturn() {
    if (!comeback || link) return;
    const bool visit=comeback->resume.secret.size();
    if (micros()>=comeback->until) {
        const auto name=comeback->device.name;
        if (visit) qCWarning(lcSession)<<"The host did not continue the visit in time.";
        else qCWarning(lcSession).noquote()<<"Gave up reconnecting to"<<name<<"("+Log::fingerprint(comeback->device.key)+"): no answer in 15 min.";
        stopWaiting();
        return showNotice(visit?tr("The host did not answer in time. Ask for a new code."):tr("Could not reach %1 again. Connect when it is back.").arg(name));
    }
    // A visit by invitation has no saved access to ask with. Try it directly, a moment apart.
    if (visit) {
        auto given=comeback->given=std::make_shared<std::atomic<quint8>>(0);
        QTimer::singleShot(1500,this,[this,given]{if (comeback && comeback->given==given && !*given) resumeVisit();});
        return;
    }
    const auto device=comeback->device;
    auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
    auto given=comeback->given=std::make_shared<std::atomic<quint8>>(0);
    auto *work=new QFutureWatcher<Link::Answer>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,given,device]{
        work->deleteLater();
        if (!comeback || comeback->given!=given || *given || link) return;
        if (work->result()==Link::Answer::Ready) {
            qCInfo(lcSession).noquote()<<device.name<<"("+Log::fingerprint(device.key)+")"<<"answers again. Reconnecting.";
            return reconnect(device);
        }
        if (work->result()==Link::Answer::Revoked) {
            qCInfo(lcSession).noquote()<<"Stopped reconnecting to"<<device.name<<"("+Log::fingerprint(device.key)+"):"
                                       <<"it no longer allows this computer.";
            stopWaiting();
            return showNotice(tr("%1 no longer allows this computer. Ask for a new code.").arg(device.name));
        }
        QTimer::singleShot(1500,this,[this,given]{if (comeback && comeback->given==given) lookForReturn();});
    });
    work->setFuture(QtConcurrent::run([secret,peer=device.key+device.routes,given,
                                       relays=device.local?RelayAccess::Disabled:relayAccess()]{
        return Link::askSaved(secret,peer,relays,*given);
    }));
}
void Home::restoreWindows(ViewingSession *client) {
    const auto places=comeback->windows;
    client->hasty=comeback->hasty;client->privacyWanted=comeback->privacy;
    comeback.reset();
    // Virtual screens went away with the session. The others are there again.
    QList<WindowPlace> own,extra;
    for (const auto &p:places) (p.extra?extra:own).append(p);
    const auto windows=client->windows();
    // It may show fewer displays now, or more.
    for (int i=0;i<qMin(windows.size(),own.size());++i) windows[i]->restore(own[i]);
    if (std::none_of(windows.begin(),windows.end(),[](Viewer *w){return w->isVisible();}) && !windows.isEmpty()) windows.first()->showNormal();
    client->focus();
    if (!extra.isEmpty()) client->addScreens(extra);
}
void Home::stopWaiting() {
    if (!comeback) return;
    if (comeback->given) *comeback->given=1;
    comeback.reset();
    if (link) return; // It ends like any other connection.
    updateTabs();showPage(previous);
    refreshDevices();listenForSaved();
}
Unattended::Settings Home::streamSettings() const {
    return {Mode(modes->checkedId()),rates->currentData().toInt(),mbps->value(),resolutions->currentData().toInt(),relayAccess()};
}
void Home::openStartup() {
    const bool personal=!team->signedIn() && !team->managed();
    Startup::settings(this,personal,streamSettings(),[home=QPointer(this)](bool changing){
        if (!home) return;
        // Both would answer on the same port for a moment.
        if (changing) home->stopListeners();
        else {home->refreshDevices();home->listenForSaved();}
    });
}

void Home::rememberViewer(const Config &cfg) {
    if (reconnecting) {forgetAccess->show();return;}
    if (pendingDevice.key.isEmpty() || cfg.options.managed) return;
    alert->clear();
    QByteArray info;
    if (alwaysAllow->isChecked() && !team->signedIn() && !team->managed() && !Managed::denied("savedAccess")) {
        const auto identity=Saved::publicKey(Saved::seed(hostRole(pendingDevice.local)));
        info=Saved::hostInfo(identity,pendingDevice.local,pairingAddresses);
        if (identity.isEmpty() || Saved::fromHost(info).key.isEmpty() || !Saved::save(pendingDevice,true)) {
            info.clear();
            alert->setText(tr("This visit is allowed once. Its access could not be saved. See Settings, Access."));
        } else {
            forgetAccess->show();
            // The service of Windows answers from a copy, which must not allow more than was chosen now.
            if (served) Unattended::restrict(pendingDevice);
            Workspace::log("Allowed device",title(pendingDevice));
        }
    } else {
        for (const auto &device:Saved::devices(true)) if (device.key==pendingDevice.key) {
            forgetAccess->show();
            alert->setText(tr("This computer can still connect without asking, as you chose before."));
            break;
        }
    }
    if (info.isEmpty()) info=Saved::hostInfo();
    QMetaObject::invokeMethod(link,[l=link,info]{l->confirmPairing(info);});
}

void Home::forgetViewer() {
    if (!Saved::remove(pendingDevice,true)) {
        alert->setText(tr("Could not change this. Close FluxDesk to stop accepting connections."));
        return;
    }
    if (served) Unattended::revoke(pendingDevice.key);
    Workspace::log("Removed device",title(pendingDevice));
    forgetAccess->hide();
    alert->setText(tr("It has to ask again next time. This visit goes on until you stop it."));
}

void Home::stopListeners() {
    for (auto &item:listeners) if (auto *l=std::exchange(item,nullptr)) {
        l->disconnect(this);
        QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();},Qt::QueuedConnection);
    }
}

void Home::listenForSaved() {
    if (busy() || !sessions.isEmpty() || team->signedIn() || team->managed()) return;
    if (Managed::denied("savedAccess")) return stopListeners();
    auto allowed=Saved::devices(true);
    // Only one process can answer for this computer.
    if (!allowed.isEmpty() && (served=Unattended::status().serving())) return stopListeners();
    for (int index=0;index<2;++index) {
        if (listeners[index]) continue;
        const bool local=index==0;
        QByteArray keys;
        for (const auto &d:allowed) if (d.local==local) keys+=d.key;
        if (keys.isEmpty()) continue;
        auto secret=Saved::seed(hostRole(local));
        const auto port=Saved::port(Saved::publicKey(secret));
        if (!port) {
            qCWarning(lcAccess)<<"Saved access over the"<<(local?"local network":"internet")<<"is unavailable: this computer's host key is missing.";
            showNotice(tr("Saved access is unavailable. Pair your computers again."));continue;
        }
        auto input=std::make_shared<SharedInput>();
        std::function<QString(const Display &)> others;
        auto *l=new Link(&capture,{},input->participant("Viewer 1",&others));
        l->displayUsers=std::move(others);
        listeners[index]=l;
        startTransport(l);
        // Keep this handler across adoption. An authenticated peer may
        // disconnect before the GUI thread processes the returning signal.
        connect(l,&Link::finished,this,[this,l,index](QString error){
            if (link==l) return cleanup(nullptr,error);
            if (listeners[index]!=l) return;
            listeners[index]=nullptr;
            l->deleteLater();
            if (!error.isEmpty()) showNotice(tr("Saved access is unavailable. %1").arg(error));
            QTimer::singleShot(error.isEmpty()?0:5000,this,&Home::listenForSaved);
        });
        connect(l,&Link::returning,this,[this,l,index,input,local](QByteArray peer){
            if (listeners[index]!=l) return;
            // It may have ended, and a new one may even have its address, by the
            // time that a display is there.
            const auto mine=[this,index,alive=QPointer<Link>(l)]{return alive && listeners[index]==alive.data();};
            const auto decline=[mine,l]{if (mine()) QMetaObject::invokeMethod(l,[l]{l->stop();});};
            if (busy() || !sessions.isEmpty() || team->signedIn() || team->managed() || Managed::denied("savedAccess") ||
                QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
                qCInfo(lcAccess).noquote()<<"Turned away saved device"<<Log::fingerprint(peer)
                                          <<"because a session, a dialog or a workspace setting is in the way.";
                return decline();
            }
            // Check the current grant again, including every selected screen.
            // No falling back to the primary monitor or inheriting Share options.
            const auto grants=Saved::devices(true);
            auto device=std::find_if(grants.begin(),grants.end(),[&](const Saved::Device &d){
                return d.key==peer && d.local==local;
            });
            Config cfg;
            QString error;
            if (device==grants.end()) {
                qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because it is no longer allowed.";
                return decline();
            }
            const auto allowed=*device;
            const auto admit=[this,l,index,input,local,allowed,mine](Config cfg){
                if (!mine()) return false;
                Managed::enforce(cfg.options);
                cfg.mode=Mode(modes->checkedId());cfg.fps=rates->currentData().toInt();
                cfg.mbps=mbps->value();cfg.resolution=resolutions->currentData().toInt();
                cfg.relays=local?RelayAccess::Disabled:relayAccess();
                listeners[index]=nullptr;
                sharedInput=input;online=true;
                setup(Role::Host,l);
                pendingDevice=allowed;pendingDisplays=cfg.screens;
                status(tr("Connecting %1").arg(allowed.name),tr("This device has saved access."));
                access->setText(QString(cfg.control?tr("Keyboard and mouse"):tr("View only"))+
                                (allowed.files?tr("   ·   File sharing"):"")+(cfg.gamepads?"   ·   Gamepads":"")+
                                (cfg.privacy?tr("   ·   Privacy mode"):""));
                showNormal();raise();qApp->alert(this);
                QMetaObject::invokeMethod(l,[l,cfg]{l->acceptSaved(cfg);});
                return true;
            };
            const auto present=displays();
            if (!device->restore(cfg,present) && !device->settle(cfg,present) && present.isEmpty() && device->control) {
                // Nobody needs the screen any more once the visitor has left.
                auto left=std::make_shared<std::atomic_bool>(false);
                connect(l,&Link::finished,l,[left]{left->store(true);});
                return admitWithoutDisplays(allowed,left,admit,decline);
            }
            if (cfg.screens.isEmpty() || !requestPermissions(cfg.control,error)) {
                qCWarning(lcAccess).noquote()<<"Could not accept saved device"<<device->name<<"("+Log::fingerprint(peer)+"):"
                                             <<(error.isEmpty()?QString("the displays it may see changed."):error);
                showNotice(error.isEmpty()?tr("Displays changed. Show a new code for this device."):error);
                return decline();
            }
            admit(cfg);
        });
        QMetaObject::invokeMethod(l,[l,port,secret,keys,relays=local?RelayAccess::Disabled:relayAccess()]() mutable {
            l->openSaved(port,std::move(secret),keys,relays);
        });
    }
}
}
