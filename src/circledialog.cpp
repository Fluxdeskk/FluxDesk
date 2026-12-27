// Your other devices: which of them show the same list of computers, how to add
// one with a code, and how to take one out. See circle.h.
#include "circle.h"
#include "code.h"
#include "computers.h"
#include "dialogsheet.h"
#include "home.h"
#include "managed.h"
#include "team.h"
#include <QCheckBox>
#include <QDateTime>
#include <QHash>
#include <QMessageBox>

namespace flux {
using namespace parts;
namespace {
QString met(qint64 at) {
    if (!at) return tr("Not heard from it yet");
    const auto then=QDateTime::fromMSecsSinceEpoch(at);
    const qint64 minutes=(QDateTime::currentMSecsSinceEpoch()-at)/60000;
    if (minutes<2) return tr("Up to date");
    if (minutes<60) return tr("Last heard %1 minutes ago").arg(minutes);
    if (then.date()==QDate::currentDate()) return tr("Last heard at %1").arg(QLocale().toString(then.time(),QLocale::ShortFormat));
    return tr("Last heard on %1").arg(QLocale().toString(then.date(),QLocale::ShortFormat));
}
class CircleSheet final : public Sheet {
public:
    CircleSheet(QWidget *parent,Circle *circle,std::function<RelayAccess()> relays,std::function<bool(std::function<void()>)> ask)
        :Sheet(parent,"circleDialog",tr("Your other devices"),470),circle(circle),relays(std::move(relays)),ask(std::move(ask)) {
        page->addWidget(label(tr("Keep your list of computers the same on all your devices, with its names, groups, tags and favorites. They tell each other directly and encrypted, and no server keeps the list."),"note"));
        body=column(nullptr,0,14);page->addLayout(body);
        save->hide();
        auto *close=buttons->button(QDialogButtonBox::Cancel);close->setText(tr("Close"));close->setAutoDefault(false);
        connect(circle,&Circle::devicesChanged,this,&CircleSheet::update);
        connect(circle,&Circle::invited,this,[this](const QString &text){if (desk) desk->offer(text);});
        connect(circle,&Circle::asks,this,[this](const QByteArray &key,const QString &name){if (step==Step::Code) {guest=key;guestName=name;show(Step::Question);}});
        connect(circle,&Circle::joined,this,[this](const QString &name){
            show(Step::List);say(tr("This device now has the list of %1.").arg(name));
        });
        connect(circle,&Circle::failed,this,[this](bool declined){
            show(Step::List);complain(declined?tr("The other device declined."):tr("The other device does not answer. Check that it is on and still shows the code, then try again."));
        });
        connect(circle,&Circle::unasked,this,[this]{if (step==Step::Question) {show(Step::List);complain(tr("%1 no longer waits. Show a new code to try again.").arg(guestName));}});
        connect(circle,&Circle::removed,this,[this]{show(Step::List);complain(tr("Another device took this one out of the common list. This device keeps its own computers."));});
        expiry.setSingleShot(true);connect(&expiry,&QTimer::timeout,this,[this]{endCode();show(Step::List);say(tr("The code has ended. Show another one when you are ready."));});
        circle->callAll();
        show(circle->joining()?Step::Waiting:Step::List);
        finish(640);
        clock.setInterval(20000);connect(&clock,&QTimer::timeout,this,&CircleSheet::update);clock.start();
    }
    ~CircleSheet() override {
        if (!circle) return;
        disconnect(circle,nullptr,this,nullptr);endCode();
        if (step==Step::Waiting) circle->endJoin();
    }
    // A code that someone typed on Home. It can come from anyone, so nothing happens by itself.
    void propose(const QString &invitation) {
        if (circle->on()) {show(Step::List);return complain(tr("This device shares a list already. To share the one of another device, choose Stop sharing on this device first."));}
        offer=invitation;show(Step::Agree);
    }
private:
    enum class Step {List,Code,Question,Searching,Agree,Waiting};
    // The same devices keep their rows, and whoever uses the keyboard their place.
    void update() {
        if (step!=Step::List) return;
        const auto others=circle->others();
        bool same=others.size()==times.size();
        for (const auto &m:others) same=same && times.contains(m.key) && times[m.key].first==m.name;
        if (!same) return show(Step::List);
        for (const auto &m:others) times[m.key].second->setText(met(m.met));
    }
    void say(const QString &text) {
        auto *l=label(text,"note");l->setWordWrap(true);body->insertWidget(0,l);
        ui::announce(l,text);settleSize();
    }
    void settleSize() {QTimer::singleShot(0,this,[this]{ui::fitHeight(this);grow();});}
    void endCode() {
        expiry.stop();
        if (desk) desk->deleteLater();
        desk=nullptr;
        if (circle->inviting() || step==Step::Code || step==Step::Question) circle->endInvite();
    }
    // One step at a time, so everything that is there fits what happens now.
    void show(Step next) {
        if (next==Step::List && step!=Step::List) endCode();
        step=next;problem->hide();code=nullptr;times.clear();
        for (auto *w:std::exchange(parts,{})) {body->removeWidget(w);w->hide();w->deleteLater();}
        while (auto *item=body->takeAt(0)) {if (item->widget()) {item->widget()->hide();item->widget()->deleteLater();}delete item;}
        switch (step) {
        case Step::List:list();break;
        case Step::Code: {
            put(label(tr("Type this code on the other device, under Computers, Your other devices."),"rowTitle"));
            auto *digits=label(Code::grouped(desk->code()),"code");digits->setAlignment(Qt::AlignCenter);digits->setFont(ui::figures(digits->font()));
            digits->setAccessibleName(tr("Code"));digits->setAccessibleDescription(QString(desk->code()).split(QString(),Qt::SkipEmptyParts).join(' '));
            digits->setTextInteractionFlags(Qt::TextSelectableByMouse);put(digits);
            put(label(tr("It works once, for 10 minutes. You decide here before the other device gets the list."),"note"));
            put(back(tr("Cancel")));
            ui::announce(digits,digits->accessibleDescription());
            break;
        }
        case Step::Question: {
            put(label(tr("Share the list with %1?").arg(guestName),"rowTitle"));
            put(label(tr("It gets the names and addresses of your computers, and you see its computers here. It does not get into any of them by that: each computer still decides for itself."),"note"));
            auto *yes=button(tr("Share"),"primary"),*no=button(tr("Don't share"));
            yes->setObjectName("shareList");yes->setProperty("primary",true);yes->setAutoDefault(false);no->setAutoDefault(false);
            // Someone who types at this moment must not agree by accident.
            yes->setEnabled(false);QTimer::singleShot(700,yes,[yes]{yes->setEnabled(true);});
            connect(yes,&QPushButton::clicked,this,[this]{
                const auto name=guestName;const bool in=circle->admit(guest);
                show(Step::List);
                if (in) say(tr("%1 now has the list.").arg(name));
                else complain(tr("%1 did not get the list. It was taken out before, or there are too many devices.").arg(name));
            });
            connect(no,&QPushButton::clicked,this,[this]{circle->refuse(guest);show(Step::List);});
            auto *both=new QWidget;auto *h=horizontal(both,8);h->setContentsMargins(0,0,0,0);h->addWidget(yes);h->addWidget(no);h->addStretch();put(both);
            no->setFocus();raise();activateWindow();
            break;
        }
        case Step::Agree: {
            put(label(tr("Share your list with the device that shows this code?"),"rowTitle"));
            put(label(tr("Only do this with a device of your own. It gets the names, addresses, groups and tags of your computers, and you see its computers here. This code never shows anyone's screen."),"note"));
            auto *yes=button(tr("Share my list"),"primary"),*no=button(tr("Cancel"));
            yes->setObjectName("shareOwnList");yes->setProperty("primary",true);yes->setAutoDefault(false);no->setAutoDefault(false);
            yes->setEnabled(false);QTimer::singleShot(700,yes,[yes]{yes->setEnabled(true);});
            connect(yes,&QPushButton::clicked,this,[this]{takeOffer();});
            connect(no,&QPushButton::clicked,this,[this]{offer.clear();show(Step::List);});
            auto *both=new QWidget;auto *h=horizontal(both,8);h->setContentsMargins(0,0,0,0);h->addWidget(yes);h->addWidget(no);h->addStretch();put(both);
            no->setFocus();
            break;
        }
        case Step::Searching:
            put(label(tr("Looking for the other device…"),"rowTitle"));put(back(tr("Cancel")));break;
        case Step::Waiting:
            put(label(tr("Waiting for the other device"),"rowTitle"));
            put(label(tr("Someone there has to choose Share."),"note"));put(back(tr("Cancel")));break;
        }
        for (auto *l:findChildren<QLabel *>()) l->setWordWrap(l->objectName()!="code");
        settleSize();
    }
    void put(QWidget *w) {body->addWidget(w);parts.append(w);}
    QPushButton *back(const QString &text) {
        auto *b=button(text);b->setAutoDefault(false);b->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
        connect(b,&QPushButton::clicked,this,[this]{if (search) search->deleteLater();search=nullptr;circle->endJoin();show(Step::List);});
        return b;
    }
    void list() {
        const auto others=circle->others();
        if (!others.isEmpty()) {
            auto *card=frame("card");auto *rows=column(card,14,12);
            for (int i=0;i<others.size();++i) {
                const auto &m=others[i];
                if (i) rows->addWidget(line());
                auto *r=row(rows,11);
                r->addWidget(tile(m.system==4?Icon::Phone:Icon::Monitor,36,19));
                auto *words=column(nullptr,0,2);r->addLayout(words,1);
                auto *when=label(met(m.met),"note");times[m.key]={m.name,when};
                words->addWidget(new Elided(m.name,"rowTitle"));words->addWidget(when);
                auto *out=button(tr("Remove"));out->setObjectName("removeDevice");out->setAutoDefault(false);out->setAccessibleName(tr("Remove %1").arg(m.name));
                connect(out,&QPushButton::clicked,this,[this,m]{removeDevice(m);});
                r->addWidget(out,0,Qt::AlignVCenter);
            }
            put(card);
        }
        auto *invite=button(tr("Show a code"),others.isEmpty()?"soft":"");invite->setObjectName("inviteDevice");invite->setAutoDefault(false);
        connect(invite,&QPushButton::clicked,this,[this]{startCode();});
        put(option(others.isEmpty()?tr("This device has the list"):tr("Add another device"),tr("Show a code here and type it on the other one."),invite));
        // A device belongs to one list. Others join it, not the other way around.
        if (others.isEmpty()) {
            put(line());
            put(label(tr("Another device has the list"),"rowTitle"));
            auto *typing=new QWidget;auto *h=horizontal(typing,8);h->setContentsMargins(0,0,0,0);
            code=flux::typing(tr("Code of the other device"),tr("Code of the other device"),40);code->setObjectName("deviceCode");code->setInputMethodHints(Qt::ImhDigitsOnly);
            auto *go=button(tr("Continue"));go->setObjectName("joinDevices");go->setAutoDefault(false);
            h->addWidget(code,1);h->addWidget(go);put(typing);
            connect(go,&QPushButton::clicked,this,[this]{startSearch(code->text());});
            connect(code,&QLineEdit::returnPressed,this,[this]{startSearch(code->text());});
            put(label(tr("Only for a device of your own, as it gets your list too."),"note"));
        } else {
            auto *leave=button(tr("Stop sharing on this device"),"link");leave->setObjectName("leaveDevices");leave->setAutoDefault(false);
            leave->setSizePolicy(QSizePolicy::Maximum,QSizePolicy::Fixed);
            connect(leave,&QPushButton::clicked,this,[this]{
                question(tr("Stop sharing the list"),tr("This device keeps its own computers and forgets those of the others. The others forget the ones that only this device can reach."),[this]{circle->leave();})->open();
            });
            put(leave);
        }
    }
    QMessageBox *question(const QString &title,const QString &text,std::function<void()> yes) {
        auto *box=new QMessageBox(QMessageBox::Question,title,text,QMessageBox::Yes|QMessageBox::Cancel,this);
        box->setAttribute(Qt::WA_DeleteOnClose);box->setTextFormat(Qt::PlainText);box->setDefaultButton(QMessageBox::Cancel);
        connect(box,&QMessageBox::finished,this,[this,yes=std::move(yes)](int answer){if (answer==QMessageBox::Yes && circle) yes();});
        return box;
    }
    void removeDevice(const Circle::Member &m) {
        // Someone who has a lost device could have added another one with it.
        QStringList names;QList<QByteArray> through;
        for (const auto &o:circle->through(m.key)) {names.append(o.name);through.append(o.key);}
        auto *all=names.isEmpty()?nullptr:new QCheckBox(tr("Also remove what came through it: %1").arg(names.join(", ")));
        // Those that have not met this device do not believe it.
        QStringList apart;
        for (const auto &o:circle->others()) if (o.key!=m.key && !o.met) apart.append(o.name);
        auto text=tr("%1 then gets no more news of your list. What it has already stays there, and so does its access to computers that let it in.").arg(m.name);
        if (!apart.isEmpty()) text+="\n\n"+tr("Not met by this device yet: %1. They go on sharing with %2, so open FluxDesk there first, or remove it there too.").arg(apart.join(", "),m.name);
        auto *box=question(tr("Remove device"),text,
            [this,key=m.key,through,all]{
                const bool more=all && all->isChecked();
                circle->remove(key);
                if (more) for (const auto &k:through) circle->remove(k);
            });
        if (all) box->setCheckBox(all);
        box->open();
    }
    void takeOffer() {
        if (!circle->join(std::exchange(offer,{}))) {show(Step::List);return complain(tr("The other device sent something this version cannot use. Update both and try again."));}
        show(Step::Waiting);
    }
    void startCode() {
        if (ask([p=QPointer(this)]{if (p) p->startCode();})) return;
        show(Step::List);
        desk=new CodeDesk(relays(),this);
        connect(desk,&CodeDesk::failed,this,[this]{show(Step::List);complain(tr("Could not make a code. Check the network connection and try again."));});
        show(Step::Code);
        expiry.start(10*60*1000);
        circle->invite();
    }
    void startSearch(const QString &typed) {
        const auto digits=Code::digits(typed);
        if (!Code::valid(digits)) {
            const auto trouble=Code::trouble(digits);
            complain(trouble.isEmpty()?tr("A code has %1 digits.").arg(Code::length):trouble);settleSize();
            if (code) code->setFocus();
            return;
        }
        if (ask([p=QPointer(this),typed]{if (p) p->startSearch(typed);})) return;
        show(Step::Searching);
        search=new CodeSearch(this);
        connect(search,&CodeSearch::found,this,[this](const QString &text){
            search->deleteLater();search=nullptr;
            if (!Circle::invites(text)) {show(Step::List);return complain(tr("This code is for a session, not for your list. Type it on the Home page."));}
            offer=text;takeOffer();
        });
        connect(search,&CodeSearch::failed,this,[this](CodeSearch::Problem why){
            search->deleteLater();search=nullptr;show(Step::List);
            complain(why==CodeSearch::Problem::Offline?tr("This computer has no internet connection, and nothing on this network shows that code."):
                     tr("No computer shows that code right now. Check that its code is still on the screen, or choose Show code there again."));
        });
        search->start(digits,relays());
    }
    QPointer<Circle> circle;
    QHash<QByteArray,std::pair<QString,QLabel *>> times;
    std::function<RelayAccess()> relays;
    std::function<bool(std::function<void()>)> ask;
    Step step=Step::List;
    QVBoxLayout *body;
    QList<QWidget *> parts;
    QPointer<QLineEdit> code;
    CodeDesk *desk=nullptr;
    CodeSearch *search=nullptr;
    QByteArray guest;
    QString guestName,offer;
    QTimer expiry,clock;
};
}
void Home::openCircle(const QString &invitation) {
    if (team->signedIn() || team->managed() || !Managed::personalAccess()) return;
    if (!circleDialog) {
        circleDialog=new CircleSheet(this,circle,[this]{return relayAccess();},[this](std::function<void()> then){return askAboutRelays(std::move(then));});
        circleDialog->open();
    }
    if (!invitation.isEmpty()) static_cast<CircleSheet *>(circleDialog.data())->propose(invitation);
    circleDialog->raise();circleDialog->activateWindow();
}
}
