#include "halls.h"
#include "home.h"
#include "language.h"
#include "shelldoor.h"
#include "brandinfo.h"
#include "log.h"
#include "managed.h"
#include "participants.h"
#include "sharedinput.h"
#include "team.h"
#include "viewingsession.h"
#include "workspace.h"
#include <QApplication>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QTimer>

// What the viewer asks of this computer: another display mode, or a restart
// or shutdown. The person here answers each question, and it is no if nobody
// does. A visit by invitation that loses its connection may come back for a
// short while without a new question.
namespace flux {
namespace {
QString who(const QString &name) {return name.isEmpty()?tr("The viewer"):name;}
}
void Home::watchHostRequests() {
    restoreDisplays->hide();
    connect(link,&Link::displayModeRequested,this,[this,l=link](int id,DisplayMode mode){
        if (disconnecting || l!=link) return;
        // Other viewers would lose their picture of this display.
        if (participants && participants->count()) {
            alert->setText(tr("A viewer asked for another resolution. It is not allowed while other viewers are connected."));
            qCInfo(lcAccess)<<"Refused a request for another resolution, because other viewers are connected.";
            QMetaObject::invokeMethod(l,[l]{l->answerRequest(false);});
            return;
        }
        askHost(tr("Allow %1 to change display %2 to %3?").arg(who(visitor)).arg(id+1).arg(flux::describe(mode)),
                tr("It stays that way until the session ends or you choose Restore display. Windows here may move."),
                tr("Change resolution"));
    });
    connect(link,&Link::powerRequested,this,[this,l=link](int action){
        if (disconnecting || l!=link) return;
        const QString here=QString::fromUtf8(brand::name);
        askHost((action==ShutDown?tr("Allow %1 to shut down this computer?"):action==SafeMode?tr("Allow %1 to restart this computer in safe mode?"):
            tr("Allow %1 to restart this computer?")).arg(who(visitor)),
                action==ShutDown ? tr("Programs here may ask to save their work. The session ends, and nobody can connect until "
                                   "this computer is turned on again.") :
                action==SafeMode ? tr("Windows starts with basic drivers and %1 access before sign-in. The session ends now, and the restart after safe mode is normal again.").arg(here) :
                tr("Programs here may ask to save their work. The session ends now. A saved device connects again by itself "
                "when this computer is back."),
                action==ShutDown?tr("Shut down"):tr("Restart"));
    });
    connect(link,&Link::displayModesChanged,this,[this,l=link](const QString &summary){
        if (l!=link || !sharing) return;
        restoreDisplays->setVisible(!summary.isEmpty());
        alert->setText(summary.isEmpty()?tr("Your displays are back to their own resolution."):tr("Changed for the viewer: %1.").arg(summary));
    });
    connect(link,&Link::displayChanged,this,[this,l=link](int id,const Display &screen){
        if (l==link && id>=0 && id<originalDisplays.size()) originalDisplays[id]=screen;
    });
    connect(link,&Link::resumed,this,[this,l=link]{
        if (l!=link) return;
        showNotice(tr("%1 came back after the connection was lost. The visit continues as approved.").arg(who(visitor)));
    });
}
// The question stays until it is answered, the viewer leaves or nobody
// answered in time. Remote input waits meanwhile, also a browser guest's, so
// that the viewer cannot answer it.
void Home::askHost(const QString &question,const QString &detail,const QString &yes) {
    auto *l=link;
    auto input=sharedInput;
    if (input) input->pause(true,SharedInput::Pause::Request);
    hostQuestion(true);
    auto *box=new QMessageBox(QMessageBox::Question,QString::fromUtf8(brand::name),question,QMessageBox::Yes|QMessageBox::No,this);
    box->setTextFormat(Qt::PlainText); // With a name that someone else chose.
    box->setObjectName("hostRequest");
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setDefaultButton(QMessageBox::No);
    box->button(QMessageBox::Yes)->setText(yes);
    box->button(QMessageBox::No)->setText(tr("Don’t allow"));
    box->setInformativeText(detail+"\n\n"+tr("Without an answer within 30 seconds, it is not allowed."));
    // Ends this viewer's questions for the session, also when it only views.
    auto *never=box->addButton(tr("Stop requests"),QMessageBox::RejectRole);
    never->setObjectName("stopRequests");
    box->setEscapeButton(QMessageBox::No);
    connect(box,&QMessageBox::buttonClicked,l,[l,never](QAbstractButton *button){if (button==never) l->withdrawRequests();});
    connect(l,&Link::finished,box,&QDialog::reject);
    connect(l,&Link::requestSettled,box,&QDialog::reject);
    connect(box,&QDialog::finished,this,[input]{if (input) input->pause(false,SharedInput::Pause::Request);hostQuestion(false);});
    connect(box,&QDialog::finished,l,[l](int result){l->answerRequest(result==QMessageBox::Yes);});
    // Only a question after one that was allowed, or the first, takes the
    // focus. The others wait in their window, so that asking again and again
    // cannot keep the person here from working.
    if (l->refusedQuestions()) {
        box->setAttribute(Qt::WA_ShowWithoutActivating);
        box->open();qApp->alert(box);
        return;
    }
    if (isHidden() || isMinimized()) showNormal();
    box->open();box->raise();box->activateWindow();qApp->alert(box);
}
// Personal shares only. A saved device may have been allowed these in advance.
void Home::offerHostControls(const Config &cfg) {
    if (team->signedIn() || team->managed() || cfg.options.managed || !link) return;
    if (visitor.isEmpty()) visitor=pendingDevice.name;
    const bool saved=reconnecting && !pendingDevice.key.isEmpty();
    const bool modes=saved && pendingDevice.displayChanges,power=saved && pendingDevice.powerControls;
    const int seconds=qBound(0,QSettings().value("resumeSeconds",120).toInt(),3600);
    QMetaObject::invokeMethod(link,[l=link,modes,power,seconds]{
        l->enableDisplayModes(flux::resolutions(),modes);
        l->enablePower(powerControl(),power);
        l->enableArranging(arranger());
        l->allowResume(seconds);
    });
    offerShell(link,pendingDevice);
}
// A saved device that may control this computer learns the way to its SSH
// server, and to a terminal, files and ports if someone here allowed those.
void Home::offerShell(Link *to,const Saved::Device &device) {
    if (!to || device.key.isEmpty() || team->signedIn() || team->managed()) return;
    const auto devices=Saved::devices(true);
    const auto visitor=std::find_if(devices.begin(),devices.end(),[&](const Saved::Device &d){
        return d.key==device.key && d.local==device.local;
    });
    const bool known=visitor!=devices.end() && visitor->control;
    if (known) door->update(true,relayAccess()); // This visit may be the first it was allowed.
    const auto key=known?door->keyFor(device.local):QByteArray();
    const auto server=ShellDoor::wanted()?key:QByteArray(),own=known && visitor->terminal && ShellDoor::answers()?key:QByteArray();
    connect(to,&Link::bringRequested,this,&Home::bringDevice,Qt::UniqueConnection);
    // What it may do without a question can change while it is here. One that came with a code asks for each thing.
    if (const bool first=to==link;visitor!=devices.end() && (!first || reconnecting)) {
        const bool modes=visitor->displayChanges && !(participants && participants->count());
        if (first) {pendingDevice.displayChanges=visitor->displayChanges;pendingDevice.powerControls=visitor->powerControls;}
        QMetaObject::invokeMethod(to,[l=to,first,modes,power=visitor->powerControls,lock=visitor->lockAfter]{
            if (first) l->grantDisplayModes(modes);
            l->grantPower(power,first);
            l->lockWhenOver(lock);
        });
    }
    QMetaObject::invokeMethod(to,[l=to,server,own,account=ShellDoor::account(),brings=known && visitor->brings && !visitor->until]{
        if (!server.isEmpty()) l->offerShell(server,account);
        l->offerOwnShell(own,account); // Also when it was taken back during the visit.
        l->letBring(brings);
    });
}
// A device that may do so brings another one of the same person.
void Home::bringDevice(const QByteArray &key,const QString &name) {
    auto *l=qobject_cast<Link *>(sender());
    if (!l || key.size()!=32) return;
    Saved::Device from;
    if (l==link && hosting) from=pendingDevice;
    else if (participants) participants->eachSaved([&](Link *other,const Saved::Device &d){if (other==l) from=d;});
    const auto allowed=Saved::devices(true);
    const auto by=std::find_if(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return !from.key.isEmpty() && d.key==from.key && d.local==from.local;});
    bool in=std::any_of(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return d.key==key;});
    // One that may come for a while only does not let others in, and nobody comes back whom someone here took out.
    if (!in && by!=allowed.end() && by->brings && by->control && !by->until && !Saved::takenOut(key) && !Managed::denied("savedAccess")) {
        // The same as the one that brings it, except that it brings nobody itself.
        auto next=*by;
        next.key=key;next.name=Saved::cleaned(name);next.brings=false;next.broughtBy=by->key;next.routes.clear();
        if (std::count_if(allowed.begin(),allowed.end(),[&](const Saved::Device &d){return d.broughtBy==by->key;})<16) in=Saved::save(next,true);
        if (in) {
            tellDoor(next.local);
            const auto text=tr("%1 may now connect too. %2 brought it.").arg(next.name,Saved::nameOf(*by));
            qCInfo(lcAccess).noquote()<<Log::fingerprint(key)<<"was brought by"<<Log::fingerprint(by->key)<<"and may connect.";
            Workspace::log("Brought a device",next.name+" · "+by->name);
            showNotice(text,true);
            if (tray && tray->isVisible() && !isVisible()) tray->showMessage(qApp->applicationName(),text,QSystemTrayIcon::Information,6000);
            QTimer::singleShot(0,this,&Home::refreshDevices);
        }
    }
    // A no is for good, so only what a person decided is one. The rest can change until the next visit.
    if (in || Saved::takenOut(key)) QMetaObject::invokeMethod(l,[l,key,in]{l->answerBrought(key,in);});
}
void Home::offerShell() {
    if (link && hosting) offerShell(link,pendingDevice);
    if (participants) participants->eachSaved([this](Link *l,const Saved::Device &d){offerShell(l,d);});
}
// Host: the visit was lost, not ended. The same viewer may come back with
// the secret it got, which works once.
bool Home::awaitVisit(Resume ticket) {
    if (!displaysPresent(ticket.cfg.screens,seen())) {
        qCInfo(lcSession)<<"The viewer can't come back after the lost connection, because the displays here changed.";
        return false;
    }
    const auto name=visitor;
    auto input=std::make_shared<SharedInput>();
    std::function<QString(const Display &)> others;
    auto *l=new Link(eyes,{},input->participant("Viewer 1",&others));
    l->displayUsers=std::move(others);
    startTransport(l,this);
    // Adopted links bring their own end, as saved listeners do.
    connect(l,&Link::finished,this,[this,l](QString message){if (link==l) cleanup(nullptr,message);});
    sharedInput=input;online=true;
    setup(Role::Host,l);
    reconnecting=false;awaitingVisit=true;visitor=name;
    status(name.isEmpty()?tr("Waiting for the viewer to come back"):tr("Waiting for %1 to come back").arg(name),
           tr("The connection was lost. The visit continues as approved if the same device returns in time. No one else can use it."));
    const auto &c=ticket.cfg;
    access->setText((c.screens.size()==1?tr("1 display"):tr("%1 displays").arg(c.screens.size()))+"   ·   "+
                    (c.control?tr("Keyboard and mouse"):tr("View only")));
    cancel->setText(tr("Stop waiting"));
    countdown(int(qMax<qint64>(1,(ticket.until-micros())/1000000)));
    QMetaObject::invokeMethod(l,[l,ticket]{l->awaitResume(ticket);});
    return true;
}
// Viewer: the visit can come back through the host's secret, for a while.
bool Home::expectResume(const ViewingSession &client) {
    const auto parting=client.transport->parting();
    if (busy() || client.ending() || team->signedIn() || team->managed() ||
        (parting!=Link::Parting::Lost && parting!=Link::Parting::Returning)) return false;
    const auto ticket=client.transport->resumption();
    if (!ticket.valid()) return false;
    Comeback next;
    next.resume=ticket;next.until=ticket.until;next.privacy=client.privacyWanted;
    for (auto *w:client.windows()) next.windows.append(w->place());
    next.recorded=client.recordings();
    comeback=std::move(next);
    return true;
}
void Home::resumeVisit() {
    if (!comeback || link) return;
    online=true;
    const auto ticket=comeback->resume;
    setup(Role::Viewer);
    reconnecting=true;
    status(tr("Reconnecting"),tr("The connection was lost. The visit continues by itself as soon as the host answers."));
    QMetaObject::invokeMethod(link,[l=link,ticket]{l->resume(ticket);});
}
}
