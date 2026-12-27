// Being found on the local network, letting in someone who asks, and the list
// of the computers that can be found. See nearby.h and knock.h.
#include "computers.h"
#include "home.h"
#include "guide.h"
#include "link.h"
#include "log.h"
#include "managed.h"
#include "dialogsheet.h"
#include "team.h"
#include "unattended.h"
#include "workspace.h"
#include "participants.h"
#include <QApplication>
#include <QButtonGroup>
#include <QSettings>
#include <QTimer>

namespace flux {
using namespace parts;
namespace {
class VisitorSheet final : public Sheet {
public:
    VisitorSheet(QWidget *parent,const Reception::Question &q,bool mayAlways,std::function<void(bool control,bool always)> yes,std::function<void()> no)
        :Sheet(parent,"visitorDialog",tr("%1 wants to connect").arg(q.name),440) {
        page->addWidget(label(tr("It is at %1 on this network. The other screen shows this number too. If it is different, choose Decline.").arg(q.address),"note"));
        auto *digits=label(q.digits,"code");digits->setAlignment(Qt::AlignCenter);digits->setFont(ui::figures(digits->font()));
        digits->setAccessibleDescription(QString(q.digits).remove(' ').split(QString(),Qt::SkipEmptyParts).join(' '));
        digits->setAccessibleName(tr("Verification code"));page->addWidget(digits);
        level=new Segments(tr("They can"),{tr("Use this computer"),tr("Only watch")});level->setObjectName("visitorLevel");level->setCurrent(0);page->addWidget(level);
        always=new ui::Switch({});always->setObjectName("visitorAlways");
        if (mayAlways) page->addWidget(option(tr("Always let this computer in"),tr("Then also without asking, and when nobody is here. You can end that in Settings, Access."),always));
        else always->hide();
        for (auto *l:findChildren<QLabel *>()) l->setWordWrap(true);
        save->setText(tr("Allow"));buttons->button(QDialogButtonBox::Cancel)->setText(tr("Decline"));
        // Someone who types at this moment must not agree by accident.
        save->setAutoDefault(false);save->setEnabled(false);buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        QTimer::singleShot(700,this,[this]{save->setEnabled(true);});
        connect(buttons,&QDialogButtonBox::accepted,this,[this,yes=std::move(yes)]{agreed=true;const bool control=level->current()==0,keep=always->isChecked();accept();yes(control,keep);});
        connect(this,&QDialog::finished,this,[this,no=std::move(no)]{if (!agreed) no();});
        finish();
        buttons->button(QDialogButtonBox::Cancel)->setFocus();
    }
private:
    Segments *level;
    ui::Switch *always;
    bool agreed=false;
};
}
// ------------------------------------------------------------------- here
bool Home::findable() {return QSettings().value("findable",false).toBool();}
void Home::beFound() {
    const bool on=findable() && !team->signedIn() && !team->managed() && !going && !aside && Managed::personalAccess();
    if (!on && !porch) return;
    if (!porch) {
        porch=openDoor(new Reception(this,doors));porch->setPlace(QHostAddress(QHostAddress::Any),0);
        nearbyDesk=new NearbyDesk(this);
        connect(porch,&Reception::asked,this,&Home::visitorAsks);
        connect(porch,&Reception::withdrawn,this,[this](quint64 id){if (visitorDialog && visitorDialog->property("question").toULongLong()==id) visitorDialog->close();});
    }
    Reception::House house;
    if (on) {
        house.local=Saved::publicKey(Saved::seed(Saved::hostRole(true),true));
        house.internet=Saved::publicKey(Saved::seed(Saved::hostRole(false)));
        house.asks=true;
        // With the password too, except where the process from before sign-in answers for that.
        if (!served) house.rules=Entrance::settings();
        // A visitor with the mouse here could agree in the place of the person.
        house.busy=busy() || !sessions.isEmpty() || visitors()>0 || (served && !Unattended::status().visitors.isEmpty());
    }
    porch->update(house);
    nearbyDesk->update(porch->listening()?house.local:QByteArray(),house.internet,porch->port());
}
void Home::visitorAsks(const Reception::Question &q) {
    if (busy() || !sessions.isEmpty() || visitors() || visitorDialog || QApplication::activeModalWidget()) return porch->later(q.id);
    Workspace::log("Asked to be let in",q.name+" · "+q.address);
    showVisitor(q);
}
void Home::dismissVisitor() {
    if (!visitorDialog) return;
    porch->later(visitorDialog->property("question").toULongLong());
    delete visitorDialog.data(); // At once, as whoever comes asks whether something is open.
}
void Home::showVisitor(const Reception::Question &q) {
    auto *sheet=new VisitorSheet(this,q,!Managed::denied("savedAccess"),[this,id=q.id](bool control,bool always){letIn(id,control,always);},[this,id=q.id]{porch->decline(id);});
    sheet->setProperty("question",q.id);visitorDialog=sheet;
    showNormal();raise();activateWindow();qApp->alert(this);
    sheet->open();
    ui::announce(sheet,sheet->windowTitle());
}
// The person here agreed, so the visitor gets an invitation that nobody else sees, and comes in with it.
void Home::letIn(quint64 question,bool control,bool always) {
    refresh(); // The Share page looks for the screens here when someone opens it, which may never have happened.
    auto cfg=offered();
    if (!control) cfg=cfg.watching();
    QString why;
    if (busy() || !cfg.supportedDisplays() || AccessGuide::needed(cfg.control) || !permitted(cfg.control,why)) {
        porch->later(question); // Nobody said no.
        return showNotice(!why.isEmpty()?why:AccessGuide::needed(cfg.control)?tr("Your system does not let FluxDesk show or control this computer yet. Choose Show code once to set that up."):tr("This computer can't be shared right now. Look at the Share page."));
    }
    cfg.automaticNetwork=false;cfg.relays=RelayAccess::Disabled;cfg.guests=0;
    online=true;
    setup(Role::Host);
    shareRequest=cfg;letting=Letting{question,always};linkGiven=true;
    status(tr("Letting them in"),tr("The other computer connects now."));
    access->setText(describeShare(cfg));
    stage(Stage::Preparing);
    // It waits there and comes at once, or not at all.
    // The link has a thread of its own, so it is not what this waits with.
    QTimer::singleShot(60000,this,[this,l=QPointer(link)]{if (l && l==link && letting) visitorLost();});
    QMetaObject::invokeMethod(link,[l=link,cfg]{
        l->allowPairing([](bool local){return Saved::publicKey(Saved::seed(local?Saved::Identity::LocalHost:Saved::Identity::InternetHost,true));});
        l->hostInternet(cfg);
    });
}
void Home::visitorLost() {
    if (link) QMetaObject::invokeMethod(link,[l=link]{l->stop(tr("The other computer no longer waits. It can ask again."));});
}
// ------------------------------------------------------------------ there
bool Home::showsNetwork() {return QSettings().value("networkComputers",true).toBool();}
void Home::showNetwork(bool on) {
    QSettings().setValue("networkComputers",on);
    if (!on) {lookNearby(false);onNetwork.clear();around->setComputers({});updateHome();}
    checkPresence();
}
void Home::lookNearby(bool on) {
    if (!on || !showsNetwork()) {if (nearbySearch) nearbySearch->stop();return;}
    if (!nearbySearch) {
        nearbySearch=new NearbySearch(this);
        connect(nearbySearch,&NearbySearch::changed,this,&Home::nearbyFound);
    }
    nearbySearch->start();
}
void Home::nearbyFound() {
    QList<Saved::Device> found;
    const auto saved=Saved::devices(false)+onTailscale;
    for (const auto &c:nearbySearch->found()) {
        // One that is saved has its card already.
        if (std::any_of(saved.begin(),saved.end(),[&](const Saved::Device &d){return c.is(d.key) || (!d.place.isEmpty() && d.place==c.place());})) continue;
        Saved::Device d;
        d.name=c.name;d.place=c.place();d.system=c.system;
        found.append(d);
    }
    const auto names=[](const QList<Saved::Device> &list){QStringList l;for (const auto &d:list) l.append(d.name+d.place);return l;};
    const bool news=names(found)!=names(onNetwork);
    onNetwork=found;
    if (!around || !news) return;
    around->setComputers(found);
    updateHome();showPresence();
}
// Asks the person at the other computer, once it said that this is possible.
void Home::askThere() {
    if (!knock) return;
    status(tr("Asking at %1").arg(knockName),tr("Someone there has to allow it."));
    knock->ask();
}
}
