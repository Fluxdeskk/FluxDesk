#include "halls.h"
#include "wake.h"
#include "home.h"
#include "collaboration.h"
#include "participants.h"
#include "language.h"
#include "awake.h"
#include "webcam.h"
#include "computers.h"
#include "entrance.h"
#include "guide.h"
#include "brandinfo.h"
#include "log.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#include "circle.h"
#include "managed.h"
#include "sharedinput.h"
#include "secretstore.h"
#include "shelldoor.h"
#include "sshhosts.h"
#include "tabwindow.h"
#include "startup.h"
#include "reception.h"
#include "team.h"
#include "teamunattended.h"
#include "viewingsession.h"
#include "workspace.h"
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFutureWatcher>
#include <QSettings>
#include <QtConcurrentRun>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScreen>
#include <QSpinBox>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QTcpServer>
#include <QUdpSocket>
#include <QTimer>

namespace flux {
namespace {
struct Later {bool Saved::Device::*what;const char *name;QString text,hint;};
QList<Later> laterPermissions() {
    QList<Later> all{
        {&Saved::Device::terminal,"allowTerminal",tr("Allow a terminal, files and ports"),
         tr("Everything this account can do on this computer, without another password, also while the screen is locked.")},
        {&Saved::Device::recording,"allowRecording",tr("Allow recording"),tr("It can save what it sees and hears as a video.")},
        {&Saved::Device::lockAfter,"lockAfter",tr("Lock this computer when it leaves"),tr("Whoever sits here then has to sign in again.")},
        {&Saved::Device::brings,"allowBringing",tr("Allow the other devices of this person"),
         tr("Devices that share its list of computers can then connect too, with the same permissions. They appear here and go when this one goes.")}};
#ifdef Q_OS_WIN
    all.append({&Saved::Device::everySession,"allowEverySession",tr("Allow the sessions of others who are signed in"),
                tr("It can choose between everyone who is signed in to this PC. This needs access before sign-in.")});
#endif
    return all;
}
QString title(const Saved::Device &device) {
    if (device.key.isEmpty()) return device.name;
    return device.name+"  ·  "+QString::fromLatin1(device.key.left(4).toHex().toUpper());
}
}

// The service of Windows answers from a copy of the list. What was taken back
// here must not go on there without a word.
bool Home::narrow(const Saved::Device &less) {
    if (Unattended::restrict(less)) return true;
    showNotice(tr("%1 can still do that before sign-in, as the service did not answer. Turn off access before sign-in under Startup and sign-in.").arg(Saved::nameOf(less)));
    return false;
}
// The same for devices that may no longer come in at all.
bool Home::takeOutThere(const QList<QByteArray> &gone) {
    const bool all=(!served && !dormant) || gone.isEmpty() || Unattended::takeOut(gone);
    if (!all) showNotice(tr("Could not remove access before sign-in. Turn it off under Startup and sign-in."));
    return all;
}
// It hears what it missed as soon as it answers again. Asking can take a second, so not on the thread of the windows.
void Home::awaitService() {
    if ((!deaf && !dormant) || std::exchange(awaiting,true)) return;
    QTimer::singleShot(20000,this,[this]{
        auto *work=new QFutureWatcher<bool>(this);
        connect(work,&QFutureWatcherBase::finished,this,[this,work]{
            work->deleteLater();awaiting=false;
            if (!work->result()) return awaitService();
            refreshDevices();listenForSaved();takeStation();
        });
        work->setFuture(QtConcurrent::run([]{const auto now=Unattended::status();return !now.silent && !now.asleep;}));
    });
}
void Home::refreshDevices() {
    const bool personal=!team->signedIn() && !team->managed();
    auto service=Unattended::status();
    // Then it goes on by its old list, and nothing here may look as if it had arrived.
    if (const bool now=service.silent && service.ours;std::exchange(deaf,now)!=now && now)
        showNotice(tr("The service for access before sign-in does not answer. It may still let in devices and passwords that you took away here. Restart this PC, or turn it off under Startup and sign-in."));
    // The password or an account changed here, also in another window or while
    // signed in to a workspace. The old one must not work there.
    if (service.ours && !service.entrance.isEmpty() && service.entrance!=Unattended::mark(Entrance::settings())) {
        if (Unattended::shut()) service=Unattended::status();
        else showNotice(tr("Access before sign-in still takes the old password. Turn it off under Startup and sign-in."));
    }
    served=service.serving();dormant=service.unheard() && !served;
#ifdef Q_OS_WIN
    // What it did not hear before. A workspace may also have forbidden all of them meanwhile.
    if (service.running && service.ours) {
        takeOutThere(Unattended::owed(Managed::personalAccess()?Saved::devices(true):QList<Saved::Device>()));
        if (!Managed::personalAccess() && !service.devices.isEmpty()) takeOutThere(service.devices);
        if (QSettings().value("serviceGuardOwed").toBool()) Unattended::guard(Guard::kept());
    }
#endif
    awaitService();
    if (!personal) {service={};served=dormant=false;}
    if (served) {
        // Who came in with it before anyone signed in belongs in the list here.
        if (!service.entrance.isEmpty()) for (const auto &guest:Unattended::guests()) {
            const auto list=Saved::devices(true);
            if (std::none_of(list.begin(),list.end(),[&](const Saved::Device &d){return d.key==guest.key;})) Saved::welcome(guest);
        }
    }
#ifdef FLUX_LOGIN_AGENT
    if (personal && LoginWindow::status().serving()) for (const auto &guest:LoginWindow::arrivals()) Saved::welcome(guest);
#endif
    const auto recent=Saved::devices(false),allowed=Saved::devices(true);
    // Once more for what did not arrive when it was taken back.
    if (served) for (const auto &device:allowed) if (service.exceeds(device) && !narrow(device)) break;
    door->update(personal,relayAccess());
    QTimer::singleShot(0,this,&Home::reviewVisits);
    circle->update(personal && !aside && Managed::personalAccess(),relayAccess()); // One identity, so one window.
    // The favorites come first on the page, but the one that was used last stays marked.
    const auto last=std::find_if(recent.begin(),recent.end(),[](const Saved::Device &d){return !d.key.isEmpty();});
    const auto listed=personal?recent+circle->elsewhere():QList<Saved::Device>();
    computers->setComputers(ComputerList::favoritesFirst(listed),last==recent.end()?QByteArray():last->key);
    allComputers->setComputers(listed);
    allComputers->setVisible(!listed.isEmpty() && libraryNav[Library::Computers]->isChecked());
    allowedDevices->setAccessibleName(tr("Allowed devices (%1)").arg(allowed.size()));
    auto *permissions=allowedDevices->menu();
    permissions->clear();
    keepAwake();
    offerShell(); // What was allowed here may have changed during a visit.
    QTimer::singleShot(0,this,&Home::receive);
    lookOnTailscale();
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
                if (served || dormant) narrow(less);
                QTimer::singleShot(0,this,&Home::refreshDevices);
            });
        } else entry->addAction(tr("File sharing off"))->setEnabled(false);
        // Who may only look has nothing to do with what is copied here.
        if (device.control) {
            auto *share=entry->addAction(tr("Clipboard"));
            share->setObjectName("allowClipboard");
            share->setCheckable(true);share->setChecked(device.clipboard);
            share->setToolTip(tr("Text and pictures that are copied on one computer can be pasted on the other. A change counts from its next connection on."));
            share->setEnabled(!Managed::denied("clipboardSync"));
            connect(share,&QAction::triggered,this,[this,device](bool on){
                if (!Saved::setClipboard(device,on)) showNotice(tr("Could not change this permission."));
                else if ((served || dormant) && !on) {auto less=device;less.clipboard=false;narrow(less);}
                else if (served) showNotice(tr("Choose Update access before sign-in under Startup and sign-in to use this at the sign-in screen."));
                QTimer::singleShot(0,this,&Home::refreshDevices);
            });
        }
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
                else if ((served || dormant) && !on) {auto less=device;less.displayChanges=displays;less.powerControls=restart;narrow(less);}
                else if (served) showNotice(tr("Choose Update access before sign-in under Startup and sign-in to use this at the sign-in screen."));
                QTimer::singleShot(0,this,&Home::refreshDevices);
            });
        }
        for (const auto &[what,name,text,hint]:laterPermissions()) {
            if ((what==&Saved::Device::terminal || what==&Saved::Device::brings) && !device.control) continue;
            if (what==&Saved::Device::brings && !device.broughtBy.isEmpty()) continue;
            auto *grant=entry->addAction(text);
            grant->setObjectName(name);grant->setCheckable(true);grant->setChecked(device.*what);grant->setToolTip(hint);
            connect(grant,&QAction::triggered,this,[this,device,what=what](bool on){
                // A lock when it leaves takes something away, so it is turned off here only.
                // Others are only brought while someone is signed in here.
                const bool protects=what==&Saved::Device::lockAfter || what==&Saved::Device::brings;
                if (!Saved::permit(device,what,on)) showNotice(tr("Could not change this permission."));
                else if ((served || dormant) && !on && !protects) {auto less=device;less.*what=false;narrow(less);}
                else if (served && what!=&Saved::Device::brings) showNotice(tr("Choose Update access before sign-in under Startup and sign-in to use this at the sign-in screen."));
                else if (served && on) showNotice(tr("Its other devices are only let in while access before sign-in is off."));
                // It may be recording right now.
                if (!on && what==&Saved::Device::recording) {
                    if (tools && sharing && pendingDevice.key==device.key) tools->withdrawRecording();
                    if (participants) participants->withdrawRecording(device);
                }
                QTimer::singleShot(0,this,&Home::refreshDevices);
            });
        }
        if (served) entry->addAction(service.knows(device)?tr("Also before sign-in"):
                                     tr("Not yet approved for access before sign-in"))->setEnabled(false);
        for (const auto &d:allowed) if (!device.broughtBy.isEmpty() && d.key==device.broughtBy) entry->addAction(tr("Brought by %1").arg(Saved::nameOf(d)))->setEnabled(false);
        entry->addAction(tr("Remove access"),this,[this,device]{
            const auto gone=Saved::takeOut(device);
            if (gone.isEmpty()) return showNotice(tr("Could not remove access. Close FluxDesk and check your settings."));
            takeOutThere(gone);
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
    const bool personal=!team->signedIn() && !team->managed() && !Managed::denied("savedAccess") &&
                        (!Saved::devices(true).isEmpty() || Entrance::settings().open());
    Awake::keep(Awake::wanted() && (personal || answersWorkspace()));
}
void Home::checkConnection() {
    auto *check=new ConnectionCheck(relayAccess(),true,this);
    check->setAttribute(Qt::WA_DeleteOnClose);check->open();
}

Presence::State Home::presenceOf(const Saved::Device &device) const {
    if (!device.via.isEmpty()) return Presence::Removed; // It let in another device so far, not this one.
    // A computer in a session with us doesn't answer anyone else.
    for (const auto *client:sessions) if (!device.key.isEmpty() && client->computer==device.key && !client->ending()) return Presence::Connected;
    return presence->state(device);
}

// Look only while someone can see the answer. A hidden or connecting launcher
// contacts nobody.
void Home::checkPresence() {
    const bool listed=pages->currentIndex()==0 || (pages->currentIndex()==4 && libraryNav[Library::Computers]->isChecked());
    if (!listed || !isVisible() || isMinimized() || busy() || team->signedIn() || team->managed()) {
        presenceTimer->stop();presence->cancel();lookNearby(false);
        return;
    }
    lookNearby(true);
    // It may connect after this app starts, and computers come and go.
    if (!askedTailscale.isValid() || askedTailscale.elapsed()>60000) lookOnTailscale();
    auto devices=Saved::devices(false);
    // The first page shows one row of them.
    if (pages->currentIndex()==0) devices=ComputerList::favoritesFirst(devices).mid(0,24);
    devices+=onTailscale+onNetwork;
    devices.removeIf([this](const Saved::Device &d){return (d.key.isEmpty() && d.place.isEmpty()) || presenceOf(d)==Presence::Connected;});
    presence->check(devices,relayAccess());
    showPresence();
    if (!devices.isEmpty()) presenceTimer->start(qApp->applicationState()==Qt::ApplicationActive?20000:300000);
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
        Saved::save(device,false);Saved::visitBegins(device,false);refreshDevices();
    });
    lastAttempt=[this,device]{openComputer(device);};
    status(tr("Connecting to %1").arg(Saved::nameOf(device)),tr("This takes a few seconds."));
    QMetaObject::invokeMethod(link,[l=link,secret,peers=device.key+device.routes,place=device.place,
                                    relays=device.local?RelayAccess::Disabled:relayAccess()]() mutable {
        // A check a moment ago looked the name up. If not, this thread can wait, but a name that nobody knows holds
        // nothing up where another way leads there.
        QList<QHostAddress> places;
        if (const auto typed=Places::typed(place)) {
            places=Places::found(typed->host);
            if (places.isEmpty()) places=Places::find(typed->host,relays==RelayAccess::Disabled && peers.size()<=32?-1:700);
        }
        l->openSaved(0,std::move(secret),peers,relays,places);
    });
}

// Calls a computer that sleeps, from here and from every computer that is open
// right now, as one of them may be in its network. See wake.h.
void Home::wake(const Saved::Device &device) {
    const auto cards=Wake::unpack(device.cards);
    if (!cards || cards->isEmpty()) return;
    qCInfo(lcSession).noquote()<<"Calls"<<Saved::nameOf(device)<<"awake.";
    for (auto *s:sessions) if (s->transport && !s->ending()) QMetaObject::invokeMethod(s->transport,[l=s->transport,told=device.cards]{l->wakeThere(told);});
    QThreadPool::globalInstance()->start([cards=*cards]{Wake::call(cards);});
}
// It answers nobody while it sleeps, so this waits until it does.
void Home::wakeAndOpen(const Saved::Device &device) {
    if (busy()) return;
    Comeback next;
    next.device=device;next.waking=true;next.called=micros();next.until=micros()+3*60*1000000ll;
    comeback=std::move(next);
    lastAttempt=[this,device]{openComputer(device);};
    wake(device);
    showReturn();
}

// Whether a session that just ended is worth waiting for. Only the saved
// access of both computers can open it again without anyone there.
bool Home::expectReturn(const ViewingSession &client) {
    const auto parting=client.transport->parting();
    if (client.teamComputer && team->signedIn() && !client.ending() && !busy() &&
        (parting==Link::Parting::Returning || parting==Link::Parting::Lost)) {
        // The same rules as for a saved computer, but the workspace leads there.
        const int hasty=micros()-client.begun<20000000?client.hasty+1:0;
        if (hasty>4) return false;
        Comeback next;
        next.team=client.teamComputer;next.teamControl=client.teamControl;next.hasty=hasty;
        next.device.name=client.teamName;next.announced=parting==Link::Parting::Returning;
        next.until=micros()+15*60*1000000ll;next.windows=client.places();next.recorded=client.recordings();
        comeback=std::move(next);
        return true;
    }
    if (client.ending() || client.computer.isEmpty() || team->signedIn() || team->managed() ||
        (parting!=Link::Parting::Returning && parting!=Link::Parting::Lost)) return false;
    // Something is wrong there if it keeps leaving right away, unless this side asked for it.
    const int hasty=client.movingOn?client.hasty:micros()-client.begun<20000000?client.hasty+1:0;
    if (hasty>4) {
        qCWarning(lcSession).noquote()<<"Not reconnecting to saved computer"<<Log::fingerprint(client.computer)
                                      <<"again, as it left right after connecting five times in a row.";
        return false;
    }
    for (const auto &device:Saved::devices(false)) if (device.key==client.computer) {
        Comeback next;
        next.device=device;next.hasty=hasty;next.announced=parting==Link::Parting::Returning;next.moves=client.movingOn;
        next.until=micros()+15*60*1000000ll;next.privacy=client.privacyWanted;
        next.windows=client.places();next.recorded=client.recordings();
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
    for (auto *w:QList<QWidget *>{allow,alwaysAllow,forgetAccess,revoke,revokeMics,revokeCam,viewersButton,toolsButton,codeButton,sendFileButton,screenButton,askSwitch}) w->hide();
    access->clear();alert->clear();
    online=true;sessionLabel->setText(tr("Private session"));
    if (comeback->resume.secret.size()) status(tr("Reconnecting"),tr("The connection was lost. The visit continues by itself if the host "
                                                 "answers in time. Choose Stop trying to end it."));
    else if (comeback->waking) status(tr("Waking %1").arg(Saved::nameOf(comeback->device)),tr("It does not answer, so this computer calls it awake over the network. The session opens as soon as it is there, which can take a minute or two."));
    else if (comeback->moves) status(tr("Changing the screen"),tr("%1 changes to the screen you chose. The session opens again by itself.").arg(comeback->device.name));
    else status(tr("Reconnecting to %1").arg(comeback->device.name),comeback->announced ?
        tr("It is restarting, or someone is signing in or out there. The session opens again by itself.") :
        tr("The connection was lost. The session opens again as soon as that computer answers."));
    cancel->setText(tr("Stop trying"));cancel->setEnabled(true);disconnecting=false;
    if (pages->currentIndex()!=3) previous=pages->currentIndex()==4?0:pages->currentIndex();
    updateTabs();pages->setCurrentIndex(3);
    if (!toldInTab()) {showNormal();raise();}
    if (comeback->resume.secret.size()) qCInfo(lcSession)<<"Waiting for the host to continue the visit after the lost connection.";
    else if (comeback->waking) qCInfo(lcSession).noquote()<<"Waiting up to 3 min for"<<comeback->device.name<<"to wake up.";
    else qCInfo(lcSession).noquote()<<"Waiting up to 15 min for"<<comeback->device.name<<"("+Log::fingerprint(comeback->device.key)+")"
                                   <<(comeback->announced?"to come back, as it restarts or someone signs in or out there.":"to answer again.");
    lookForReturn();
}
// Ask whether it would accept, which disturbs nobody there, until it does.
void Home::lookForReturn() {
    if (!comeback || link) return;
    const bool visit=comeback->resume.secret.size();
    if (comeback->waking && micros()>=comeback->called+10000000 && micros()<comeback->until) {
        comeback->called=micros();
        wake(comeback->device);
    }
    if (micros()>=comeback->until && comeback->waking) {
        const auto name=Saved::nameOf(comeback->device);
        qCWarning(lcSession).noquote()<<name<<"did not wake up within 3 min.";
        stopWaiting();
        showNotice(tr("%1 did not wake up. It may be switched off, or its network card may not listen while it sleeps.").arg(name));
        return offerRemedy(tr("Try again"),lastAttempt);
    }
    if (micros()>=comeback->until) {
        const auto name=comeback->device.name;
        if (visit) qCWarning(lcSession)<<"The host did not continue the visit in time.";
        else qCWarning(lcSession).noquote()<<"Gave up reconnecting to"<<name<<"("+Log::fingerprint(comeback->device.key)+"): no answer in 15 min.";
        stopWaiting();
        return showNotice(visit?tr("The host did not answer in time. Ask for a new code."):tr("Could not reach %1 again. Connect when it is back.").arg(name));
    }
    if (comeback->team) return askTeamAgain();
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
    work->setFuture(QtConcurrent::run([secret,peer=device.key+device.routes,given,place=device.place,
                                       relays=device.local?RelayAccess::Disabled:relayAccess()]{
        return Link::askSaved(secret,peer,relays,*given,place);
    }));
}
// Its invitation works once, so trying again asks for another one.
void Home::joinTeamComputer(const QString &invitation,int computer,bool control,const QString &name) {
    lastAttempt=[this,computer,control,name]{
        if (!team->signedIn()) return openWorkspace(tr("Unattended"));
        if (busy()) return;
        showNotice(tr("Waiting for %1 to answer…").arg(name),true);
        TeamUnattended::visit(team,computer,control,{},this,[this,computer,control,name](QString link,QString error){
            if (busy() || !team->signedIn()) return;
            if (!link.isEmpty()) return joinTeamComputer(link,computer,control,name);
            showNotice(error);
            offerRemedy(tr("Try again"),lastAttempt);
        });
    };
    joiningTeam=computer;joiningControl=control;joiningName=name;
    joinInvitation(invitation);
    joiningTeam=0;
}
// The computer has to start and to notice that the last visit is over, and the
// workspace takes six requests a minute. So ask every quarter of a minute.
void Home::askTeamAgain() {
    auto given=comeback->given=std::make_shared<std::atomic<quint8>>(0);
    const int first=comeback->asked++?15000:4000;
    QTimer::singleShot(first,this,[this,given]{
        if (!comeback || comeback->given!=given || *given || link) return;
        if (!team->signedIn()) {
            stopWaiting();
            return showNotice(tr("Sign in to the workspace again to connect."));
        }
        const int id=comeback->team;const bool control=comeback->teamControl;const auto name=comeback->device.name;
        TeamUnattended::visit(team,id,control,{},this,[this,given,id,control,name](QString invitation,QString error){
            if (!comeback || comeback->given!=given || *given || link) return;
            if (invitation.isEmpty()) {
                qCInfo(lcTeam).noquote()<<"The team computer"<<name<<"is not back yet:"<<error;
                return lookForReturn();
            }
            // What waits for its return stays until the windows are back in place.
            auto waiting=std::exchange(comeback,std::nullopt);
            joinTeamComputer(invitation,id,control,name);
            comeback=std::move(waiting);
        });
    });
}
void Home::restoreWindows(ViewingSession *client) {
    const auto places=comeback->windows;
    client->hasty=comeback->hasty;client->privacyWanted=comeback->privacy;client->sessionsAsked=true;
    client->record(comeback->recorded);
    comeback.reset();
    if (!teamWaiting.isEmpty()) QTimer::singleShot(1500,this,&Home::nextTeamSession);
    // Virtual screens went away with the session. The others are there again.
    QList<WindowPlace> own,extra;
    for (const auto &p:places) (p.extra?extra:own).append(p);
    const auto windows=client->windows();
    // It may show fewer displays now, or more.
    for (int i=0;i<qMin(windows.size(),own.size());++i) windows[i]->restore(own[i]);
    for (int i=int(own.size());i<windows.size();++i) if (!windows[i]->isOpen()) TabWindow::add(windows[i],TabWindow::Behind);
    if (auto *tabs=TabWindow::here()) for (int i=int(windows.size());i<own.size();++i) tabs->drop(own[i].kept);
    if (std::none_of(windows.begin(),windows.end(),[](Viewer *w){return w->isOpen();}) && !windows.isEmpty()) {
        // Its virtual screen may still be on its way, and someone types in another computer meanwhile.
        if (client->placed) TabWindow::add(windows.first(),TabWindow::Behind);
        else windows.first()->comeForward();
    }
    TabWindow::tidy(client->computer);
    // What comes back into a tab leaves the one in front alone.
    if (!client->placed || std::none_of(windows.begin(),windows.end(),[](Viewer *w){return TabWindow::of(w);})) client->focus();
    if (!extra.isEmpty()) client->addScreens(extra);
}
void Home::stopWaiting() {
    if (!comeback) return;
    if (comeback->given) *comeback->given=1;
    comeback.reset();
    settleTabs();
    if (!teamWaiting.isEmpty()) QTimer::singleShot(1500,this,&Home::nextTeamSession);
    if (link) return; // It ends like any other connection.
    updateTabs();showPage(previous);
    refreshDevices();listenForSaved();
}
Unattended::Settings Home::streamSettings() const {
    return {Mode(modes->checkedId()),rates->currentData().toInt(),mbps->value(),resolutions->currentData().toInt(),relayAccess(),Awake::wanted(),lending::wanted(),viewersChoose()};
}
void Home::openStartup() {
    const bool personal=!team->signedIn() && !team->managed();
    Startup::settings(this,personal,streamSettings(),[home=QPointer(this)](bool changing){
        if (!home) return;
        // Both would answer on the same port for a moment.
        if (changing) home->stopListeners();
        else {home->refreshDevices();home->takeStation();home->listenForSaved();}
    });
}

void Home::rememberViewer(const Config &cfg) {
    if (reconnecting) {forgetAccess->show();return;}
    if (pendingDevice.key.isEmpty() || cfg.options.managed) return;
    alert->clear();
    QByteArray info;
    if (alwaysAllow->isChecked() && !team->signedIn() && !team->managed() && !Managed::denied("savedAccess")) {
        const auto identity=Saved::publicKey(Saved::seed(Saved::hostRole(pendingDevice.local)));
        info=Saved::hostInfo(identity,pendingDevice.local,pairingAddresses);
        if (identity.isEmpty() || Saved::fromHost(info).key.isEmpty() || !Saved::save(pendingDevice,true)) {
            info.clear();
            alert->setText(tr("This visit is allowed once. Its access could not be saved. See Settings, Access."));
        } else {
            forgetAccess->show();savedSomeone=true;
            // The service of Windows answers from a copy, which must not allow more than was chosen now.
            if (served || dormant) narrow(pendingDevice);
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
    const auto gone=Saved::takeOut(pendingDevice);
    if (gone.isEmpty()) {
        alert->setText(tr("Could not change this. Close FluxDesk to stop accepting connections."));
        return;
    }
    const bool all=takeOutThere(gone);
    Workspace::log("Removed device",title(pendingDevice));
    forgetAccess->hide();goesOn=true;
    alert->setText(all?tr("It has to ask again next time. This visit goes on until you stop it."):
                       tr("Could not remove access before sign-in. Turn it off under Startup and sign-in."));
    refreshDevices();listenForSaved(); // Those that it brought leave now.
}

void Home::endRecording(const QByteArray &key) {
    if (key.isEmpty()) return;
    if (pendingDevice.key==key) pendingDevice.recording=false;
    if (!Saved::endRecording(key)) alert->setText(tr("Could not change this permission."));
    if ((served || dormant) && !Unattended::endRecording(key)) showNotice(tr("Could not change this permission."));
    QTimer::singleShot(0,this,&Home::refreshDevices);
}

// Whoever is inside would leave with it, so they stay until they are done, except when this app ends.
void Home::stopListeners() {
    halls->close(leaving);
    QTimer::singleShot(0,this,&Home::receive);
}

void Home::lookAround() {
#ifdef FLUX_LOGIN_AGENT
    const bool now=!Startup::atScreen() && LoginWindow::status().serving();
    if (now==aside) return;
    aside=now;
    qCInfo(lcAccess)<<(aside?"Another session is at the screen, so access before sign-in answers there for now.":"This session is at the screen again.");
    if (aside) stopListeners();else listenForSaved();
    takeStation();
#endif
}
void Home::listenForSaved() {
    if (aside) return stopListeners();
#if defined(Q_OS_LINUX) && defined(FLUX_LOGIN_AGENT)
    // The service from before sign-in leaves once it sees this app, a second or
    // two later. Whoever comes back then looks for this computer at its own ports.
    if (outwaited<15 && !Unattended::status().running && LoginWindow::status().serving()) {
        const auto port=Saved::port(Saved::publicKey(Saved::seed(Saved::hostRole(true))));
        QUdpSocket udp;QTcpServer tcp;
        if ((port && !halls->open(0) && !udp.bind(QHostAddress::AnyIPv4,port,QAbstractSocket::DontShareAddress)) ||
            ((!reception || !reception->listening()) && !tcp.listen(QHostAddress::AnyIPv4,Front::port))) {
            if (!std::exchange(outwaiting,true)) QTimer::singleShot(1500,this,[this]{outwaiting=false;++outwaited;listenForSaved();});
            return;
        }
    }
    outwaited=0;
#endif
    QTimer::singleShot(0,this,&Home::receive);
    if (team->signedIn() || team->managed()) return;
    if (Managed::denied("savedAccess")) return stopListeners();
    auto allowed=Saved::devices(true);
    // Someone who types the address can be let in at any time.
    const bool open=Entrance::settings().open();
    // Only one process can answer for this computer.
    if ((!allowed.isEmpty() || open) && (served=Unattended::status().serving())) return stopListeners();
    for (int way=0;way<2;++way) {
        const bool local=way==0;
        QByteArray keys;
        for (const auto &d:allowed) if (d.local==local) keys+=d.key;
        if (halls->use(way,!keys.isEmpty() || (local && open),keys,local?RelayAccess::Disabled:relayAccess(),
                       [local,open]{return Saved::seed(Saved::hostRole(local),local && open);})) continue;
        qCWarning(lcAccess)<<"Saved access over the"<<(local?"local network":"internet")<<"is unavailable: this computer's host key is missing.";
        showNotice(tr("Saved access is unavailable. Pair your computers again."));
    }
}
int Home::visitors() const {return int(link && hosting)+(participants?participants->count():0);}
// Each visitor gets a connection of its own, so that the place at the door is
// free again at once, for others and also while this computer views another.
void Home::visitorArrived(int way,quint64 visitor,const QByteArray &peer) {
    const bool local=way==0;
    const auto grants=Saved::devices(true);
    const auto device=std::find_if(grants.begin(),grants.end(),[&](const Saved::Device &d){return d.key==peer && d.local==local;});
    if (device==grants.end()) {
        qCInfo(lcAccess).noquote()<<"Turned away device"<<Log::fingerprint(peer)<<"because it is no longer allowed.";
        return Link::turnAway(visitor);
    }
    if (visitors()>Participants::most()) {
        qCInfo(lcAccess).noquote()<<"Turned away saved device"<<Log::fingerprint(peer)<<"because"<<visitors()<<"others are connected.";
        return Link::turnAway(visitor,true);
    }
    // Everyone shares one pointer and one keyboard.
    auto input=sharedInput?sharedInput:std::make_shared<SharedInput>();
    std::function<QString(const Display &)> others;
    auto *l=new Link(eyes,{},input->participant(Saved::nameOf(*device),&others));
    l->displayUsers=std::move(others);
    halls->enter(way,l);
    startTransport(l,this);
    // Keep this handler across adoption. An authenticated peer may
    // disconnect before the GUI thread processes the returning signal.
    connect(l,&Link::finished,this,[this,l](QString error){
        if (link==l) return cleanup(nullptr,error);
        if (!arriving.removeOne(l)) return; // It has a place in Viewers.
        l->deleteLater();
        listenForSaved();
    });
    arriving.append(l);
    connect(l,&Link::returning,this,[this,l,way,input](QByteArray peer){considerVisitor(l,way,input,peer,0);});
    QMetaObject::invokeMethod(l,[l,visitor,peer]{l->adoptSaved(visitor,peer);});
}
void Home::considerVisitor(Link *l,int way,std::shared_ptr<SharedInput> input,const QByteArray &peer,int waited) {
    const bool local=way==0;
    // It may have ended by the time that a display is there.
    const auto mine=[this,alive=QPointer<Link>(l)]{return alive && arriving.contains(alive.data());};
    if (!mine()) return;
    const auto decline=[mine,l]{if (mine()) QMetaObject::invokeMethod(l,[l]{l->stop();});};
    const auto refuse=[&](const char *why) {
        qCInfo(lcAccess).noquote()<<"Turned away saved device"<<Log::fingerprint(peer)<<"because"<<why;
        decline();
    };
    if (team->signedIn() || team->managed() || Managed::denied("savedAccess")) return refuse("of the workspace.");
    dismissVisitor();
    if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) return refuse("a dialog is in the way.");
    // Another connection is just being made. It is a matter of seconds, except
    // for a code that waits for someone.
    const bool first=!link,beside=link && hosting && sharing && participants;
    if ((!first && !beside) || search || knock || comeback) {
        if (waited>=12000 || (link && hosting && !reconnecting)) return refuse("another connection is in the way.");
        QTimer::singleShot(300,this,[this,l=QPointer<Link>(l),way,input,peer,waited]{if (l) considerVisitor(l,way,input,peer,waited+300);});
        return;
    }
    // Check the current grant again, including every selected screen.
    // No falling back to the primary monitor or inheriting Share options.
    const auto grants=Saved::devices(true);
    auto device=std::find_if(grants.begin(),grants.end(),[&](const Saved::Device &d){return d.key==peer && d.local==local;});
    if (device==grants.end()) return refuse("it is no longer allowed.");
    const auto allowed=*device;
    const auto admit=[this,l,input,local,allowed,mine](Config cfg){
        if (!mine()) return false;
        Managed::enforce(cfg.options);
        cfg.mode=Mode(modes->checkedId());cfg.fps=rates->currentData().toInt();
        cfg.mbps=mbps->value();cfg.resolution=resolutions->currentData().toInt();cfg.pictureChoice=viewersChoose();
        cfg.relays=local?RelayAccess::Disabled:relayAccess();
        arriving.removeOne(l);
        if (link) {
            if (!participants || !sharing) {arriving.append(l);return false;}
            participants->welcome(l,cfg,allowed);
            offerShell(l,allowed);
            return true;
        }
        const bool others=participants && participants->count();
        sharedInput=input;online=true;goesOn=false;
        setup(Role::Host,l);
        sharing=others; // They go on.
        pendingDevice=allowed;pendingDisplays=cfg.screens;
        Saved::visitBegins(allowed,true);
        status(tr("Connecting %1").arg(allowed.name),tr("This device has saved access."));
        access->setText(QString(cfg.control?tr("Keyboard and mouse"):tr("View only"))+
                        (cfg.options.tools&Files?tr("   ·   File sharing"):"")+(cfg.gamepads?"   ·   Gamepads":"")+
                        (cfg.privacy?tr("   ·   Privacy mode"):""));
        // Never in front of a computer that the person here is looking at.
        if (sessions.isEmpty()) {showNormal();raise();qApp->alert(this);}
        else tellOfVisit(allowed);
        QMetaObject::invokeMethod(l,[l,cfg]{l->acceptSaved(cfg);});
        return true;
    };
    Config cfg;
    QString error;
    const auto present=seen();
    if (!device->restore(cfg,present) && !device->settle(cfg,present) && present.isEmpty() && device->control && !link) {
        // Nobody needs the screen any more once the visitor has left.
        auto left=std::make_shared<std::atomic_bool>(false);
        connect(l,&Link::finished,l,[left]{left->store(true);});
        return admitWithoutDisplays(allowed,left,admit,decline);
    }
    if (cfg.screens.isEmpty() || !permitted(cfg.control,error)) {
        qCWarning(lcAccess).noquote()<<"Could not accept saved device"<<device->name<<"("+Log::fingerprint(peer)+"):"
                                     <<(error.isEmpty()?QString("the displays it may see changed."):error);
        showNotice(error.isEmpty()?tr("Displays changed. Show a new code for this device."):error);
        return decline();
    }
    admit(cfg);
}
void Home::tellOfVisit(const Saved::Device &device) {
    const auto text=device.control?tr("%1 is using this computer").arg(Saved::nameOf(device)):tr("%1 is watching this screen").arg(Saved::nameOf(device));
    showNotice(text,true);
    offerRemedy(tr("Stop sharing"),[this]{end();});
    if (tray && tray->isVisible()) tray->showMessage(QString::fromUtf8(brand::name),text,QSystemTrayIcon::Information,6000);
}
// The first of several visitors left. The next one that comes gets its place.
void Home::othersStay() {
    sharing=hosting=true;reconnecting=false;pendingDevice={};
    revoke->hide();revokeMics->hide();revokeCam->hide();toolsButton->hide();codeButton->hide();sendFileButton->hide();screenButton->hide();askSwitch->hide();alert->clear();access->clear();
    const int n=participants->count();
    sessionLabel->setText(tr("Connected"));
    status(n==1?tr("Another computer is connected"):tr("%1 other computers are connected").arg(n),tr("Manage each one under Viewers."));
    viewersButton->setText(tr("Viewers (%1)").arg(n));viewersButton->show();
    cancel->setText(tr("Stop sharing"));cancel->setEnabled(true);
    stage(Stage::Sharing);
    listenForSaved();
}
void Home::reviewVisits() {
    if (team->signedIn() || team->managed()) return;
    const auto allowed=Saved::devices(true);
    if (participants) participants->keepOnly(allowed);
    if (link && hosting && reconnecting && !disconnecting && !goesOn && !pendingDevice.key.isEmpty() &&
        std::none_of(allowed.begin(),allowed.end(),[this](const Saved::Device &d){return d.key==pendingDevice.key && d.local==pendingDevice.local;})) {
        qCInfo(lcAccess).noquote()<<"Access for"<<Log::fingerprint(pendingDevice.key)<<"was removed, so its visit ends.";
        QMetaObject::invokeMethod(link,[l=link]{l->stop();});
    }
}
}
