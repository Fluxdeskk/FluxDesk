// Switching sides: whoever looks at another computer shows this one there
// instead. Both people agree, this one by asking for it, that one in a
// question. Then a new session starts in the other direction. See sideslink.cpp.
#include "hostcontrol.h"
#include "dialogsheet.h"
#include "guide.h"
#include "home.h"
#include "link.h"
#include "log.h"
#include "managed.h"
#include "participants.h"
#include "team.h"
#include "viewer.h"
#include "viewingsession.h"
#include "workspace.h"
#include <QPointer>
#include <QTimer>

namespace flux {
using namespace parts;
namespace {
class SidesSheet final : public Sheet {
public:
    SidesSheet(QWidget *parent,const QString &who,bool wanted,std::function<void(bool control)> yes):Sheet(parent,"sidesDialog",tr("Show this computer to %1 instead?").arg(who),450) {
        page->addWidget(label(wanted?tr("The person there asks to see this computer. If you agree, this session ends, and they see your screen in its place."):
                                     tr("The person there has to agree. Then this session ends, and they see your screen in its place."),"note"));
        level=new Segments(tr("They can"),{tr("Only watch"),tr("Use this computer")});level->setObjectName("sidesLevel");level->setCurrent(0);page->addWidget(level);
        page->addWidget(label(tr("You see who is here in the %1 window, and end it there at any time.").arg(qApp->applicationName()),"note"));
        for (auto *l:findChildren<QLabel *>()) l->setWordWrap(true);
        save->setText(tr("Switch sides"));save->setAutoDefault(false);
        auto *no=buttons->button(QDialogButtonBox::Cancel);no->setDefault(true);
        // The other computer chose the moment and what is under the pointer, so a click that was on its way must not count.
        if (wanted) {save->setEnabled(false);QTimer::singleShot(1000,this,[this]{save->setEnabled(true);});}
        connect(buttons,&QDialogButtonBox::accepted,this,[this,yes=std::move(yes)]{const bool control=level->current()==1;accept();yes(control);});
        finish();
        no->setFocus();
    }
private:
    Segments *level;
};
}
bool Home::othersOpen(ViewingSession *client) {
    if (sessions.size()<2) return false;
    client->tell(tr("You have other sessions open, which %1 would see. Close them first.").arg(client->name()));
    return true;
}
void Home::offerSides(ViewingSession *client,bool wanted) {
    if (!client || client->ending() || sidesDialog) return;
    if (team->signedIn() || team->managed()) return;
    if (wanted && !client->sides.quiet.hasExpired()) return;
    if (busy() || visitors()) return client->tell(tr("Someone is connected to this computer or about to. End that first."));
    if (othersOpen(client)) return;
    QWidget *over=client->windows().value(0);
    sidesDialog=new SidesSheet(over?over:this,client->name(),wanted,[this,to=QPointer(client)](bool control){if (to) askSides(to,control);});
    // Each time it is quiet for longer afterwards.
    if (wanted) connect(sidesDialog,&QDialog::finished,client,[client]{client->sides.quiet.setRemainingTime(30000ll<<qMin(client->sides.asked++,7));});
    sidesDialog->open();sidesDialog->raise();sidesDialog->activateWindow();
}
// What this computer needs to be shared comes first, so that nothing is in the way once the other person agreed.
void Home::askSides(ViewingSession *client,bool control) {
    if (busy() || client->ending() || othersOpen(client)) return;
    if (askAboutRelays([this,to=QPointer(client),control]{if (to) askSides(to,control);})) return;
    refresh(); // The Share page looks for the screens here when someone opens it, which may never have happened.
    auto cfg=offered();
    if (!control) cfg=cfg.watching();
    QString why;
    if (!cfg.supportedDisplays() || AccessGuide::needed(cfg.control) || !permitted(cfg.control,why))
        return client->tell(!why.isEmpty()?why:AccessGuide::needed(cfg.control)?tr("Your system does not let %1 show or control this computer yet. Choose Show code once to set that up.").arg(qApp->applicationName()):
                            tr("Choose at least one screen."));
    // Whoever answers much later must not get to see this screen by that.
    turning=Turning{client,cfg,++turns};
    QTimer::singleShot(sidesWithin,client,[this,client,number=turns]{
        if (!turning || turning->agreed || turning->number!=number || turning->client!=client) return;
        turning.reset();client->tell(tr("%1 did not agree to switch.").arg(client->name()));
    });
    client->tell(tr("Waiting for %1 to agree…").arg(client->name()));
    QMetaObject::invokeMethod(client->transport,[l=client->transport,control]{l->offerSides(control);});
}
void Home::sidesAnswered(ViewingSession *client,int answer) {
    if (answer==HostWire::SidesWanted) return offerSides(client,true);
    if (!turning || turning->client!=client) return;
    if (answer==HostWire::SidesTaken) {
        // The other computer knows where to go. It comes as soon as this session is over.
        turning.reset();
        showNormal();raise();
        return client->end();
    }
    if (answer!=HostWire::SidesAgreed) {
        turning.reset();
        return client->tell(answer==HostWire::SidesBusy?tr("The other computer cannot ask right now. Try again in a moment."):tr("%1 did not agree to switch.").arg(client->name()));
    }
    // Something can have been opened here while the person there thought about it.
    if (busy()) {turning.reset();return client->tell(tr("Someone is connected to this computer or about to. End that first."));}
    if (othersOpen(client)) {turning.reset();return;}
    turning->agreed=true;
    auto cfg=turning->cfg;
    cfg.automaticNetwork=true;cfg.relays=relayAccess();cfg.guests=0;
    // It comes at once or not at all.
    cfg.options.invitationSeconds=qMin(cfg.options.invitationSeconds?cfg.options.invitationSeconds:120,120);
    online=true;
    setup(Role::Host);
    shareRequest=cfg;linkGiven=true;
    letting=Letting{0,false,[to=QPointer(client)](const QString &text){
        if (to && !to->ending()) QMetaObject::invokeMethod(to->transport,[l=to->transport,text]{l->giveSides(text);});
    }};
    status(tr("Switching sides"),tr("%1 connects in a moment.").arg(client->name()));
    access->setText(describeShare(cfg));
    stage(Stage::Preparing);
    qCInfo(lcSession).noquote()<<"Switches sides with"<<client->name()<<(cfg.control?"and lets it use this computer.":"and lets it watch.");
    QMetaObject::invokeMethod(link,[l=link,cfg]{
        l->allowPairing([](bool local){return Saved::publicKey(Saved::seed(local?Saved::Identity::LocalHost:Saved::Identity::InternetHost,true));});
        l->hostInternet(cfg);
    });
}
// ------------------------------------------------- at the computer that was watched
void Home::watchSides() {
    askSwitch->hide();
    if (team->signedIn() || team->managed()) return;
    // One person at the other end, who is the one to see after it.
    QMetaObject::invokeMethod(link,[l=link]{l->allowSides(true);});
    connect(link,&Link::sidesPossible,this,[this,l=link](bool can){if (l==link) askSwitch->setVisible(sharing && can);});
    connect(link,&Link::sidesOffered,this,[this,l=link](bool control){
        if (disconnecting || l!=link) return;
        if ((participants && participants->count()) || !sessions.isEmpty()) {
            alert->setText(tr("%1 offered to switch sides. That needs a session with one person only.").arg(visitor.isEmpty()?tr("The viewer"):visitor));
            QMetaObject::invokeMethod(l,[l]{l->answerRequest(false);});
            return;
        }
        askHost(tr("Switch sides with %1?").arg(visitor.isEmpty()?tr("The viewer"):visitor),
                control?tr("You then see their screen here and can use their computer. They no longer see yours."):
                        tr("You then see their screen here. They no longer see yours."),tr("Switch sides"));
    });
    connect(link,&Link::sidesInvited,this,[this,l=link](const QString &text){
        if (disconnecting || l!=link || (participants && participants->count())) return;
        switchTo=text;
        // The other side ends the session now. If it does not, this one does.
        QTimer::singleShot(sidesLeave,this,[this,l=QPointer(l)]{if (l && l==link && !switchTo.isEmpty() && !disconnecting) end();});
    });
}
void Home::wantSides() {
    if (!link || !sharing || disconnecting) return;
    if (participants && participants->count()) return showNotice(tr("Switching sides needs a session with one person only."));
    alert->setText(tr("Asked %1 to show their screen instead.").arg(visitor.isEmpty()?tr("the viewer"):visitor));
    QMetaObject::invokeMethod(link,[l=link]{l->wantSides();});
}
}
