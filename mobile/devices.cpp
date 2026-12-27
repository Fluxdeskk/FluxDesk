#include "devices.h"
#include "code.h"
#include "language.h"
#include "phonewidgets.h"
#include "sheet.h"
#include <QDateTime>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QStyle>
#include <QVBoxLayout>

namespace flux {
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
}
DevicesPage::DevicesPage(Circle *circle,Ways ways,QWidget *parent) : QWidget(parent),circle(circle),ways(std::move(ways)) {
    auto *all=new QVBoxLayout(this);all->setContentsMargins(0,10,0,0);all->setSpacing(0);
    QPushButton *arrow=nullptr;
    auto *top=phoneHeader(tr("Your other devices"),arrow);all->addWidget(top);
    static_cast<QHBoxLayout *>(top->layout())->setContentsMargins(10,0,20,0);
    connect(arrow,&QPushButton::clicked,this,[this]{if (!back()) emit closed();});
    body=new QVBoxLayout;body->setContentsMargins(20,14,20,24);body->setSpacing(0);all->addLayout(body,1);
    connect(circle,&Circle::devicesChanged,this,&DevicesPage::refresh);
    connect(circle,&Circle::invited,this,[this](const QString &text){if (desk) desk->offer(text);});
    connect(circle,&Circle::asks,this,[this](const QByteArray &key,const QString &name){if (step==Step::Code) {guest=key;guestName=name;turn(Step::Question);}});
    connect(circle,&Circle::joined,this,[this](const QString &name){
        turn(Step::List);say(tr("This device now has the list of %1.").arg(name));
    });
    connect(circle,&Circle::failed,this,[this](bool declined){
        turn(Step::List);say(declined?tr("The other device declined."):tr("The other device does not answer. Check that it is on and still shows the code, then try again."),true);
    });
    connect(circle,&Circle::unasked,this,[this]{if (step==Step::Question) {turn(Step::List);say(tr("%1 no longer waits. Show a new code to try again.").arg(guestName),true);}});
    connect(circle,&Circle::removed,this,[this]{
        turn(Step::List);say(tr("Another device took this one out of the common list. This device keeps its own computers."),true);
    });
    expiry.setSingleShot(true);connect(&expiry,&QTimer::timeout,this,[this]{leave(tr("The code has ended. Show another one when you are ready."));});
    clock.setInterval(20000);connect(&clock,&QTimer::timeout,this,&DevicesPage::refresh);
    turn(Step::List);
}
DevicesPage::~DevicesPage() {
    if (!circle) return;
    disconnect(circle,nullptr,this,nullptr);
    endCode();
    if (step==Step::Waiting) circle->endJoin();
}
void DevicesPage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    circle->callAll();refresh();clock.start();
}
void DevicesPage::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    clock.stop();
    if (event->spontaneous() || !circle) return;
    leave();
    said.clear();tell(); // It was read.
    if (code) code->clear();
}
void DevicesPage::offer(const QString &invitation) {
    if (circle->on()) return say(tr("This device shares a list already. To share the one of another device, choose Stop sharing on this device first."),true);
    offered=invitation;turn(Step::Agree);
}
void DevicesPage::join(const QString &invitation) {
    if (!circle->join(invitation)) return say(tr("The other device sent something this version cannot use. Update both and try again."),true);
    turn(Step::Waiting);
}
bool DevicesPage::back() {
    if (step==Step::List) return false;
    leave();
    return true;
}
void DevicesPage::leave(const QString &why) {
    if (step==Step::List || !circle) return;
    if (search) {search->cancel();search->deleteLater();search=nullptr;}
    circle->endJoin();
    turn(Step::List);
    if (!why.isEmpty()) say(why);
}
void DevicesPage::pause() {
    leave(step==Step::Code || step==Step::Question?tr("The code has ended. Show another one when you are ready."):
          tr("This stopped when you left the app. Type the code again when you are ready."));
}
void DevicesPage::endCode() {
    expiry.stop();
    if (desk) desk->deleteLater();
    desk=nullptr;
    if (circle->inviting() || step==Step::Code || step==Step::Question) circle->endInvite();
}
void DevicesPage::say(const QString &text,bool bad) {
    said=text;trouble=bad;
    tell();ui::announce(this,text);
}
void DevicesPage::tell() {
    if (!news) return;
    auto *at=trouble && problem?problem.data():news.data();
    for (auto *l:{news.data(),problem.data()}) if (l) l->setVisible(l==at && !said.isEmpty());
    at->setText(said);at->setObjectName(trouble?"devicesTrouble":"devicesNews");
    at->style()->unpolish(at);at->style()->polish(at);
}
QLabel *DevicesPage::put(const char *name,const QString &text,int below) {
    auto *l=phoneText(name,text);body->addWidget(l);
    if (below) body->addSpacing(below);
    return l;
}
void DevicesPage::putCancel(int above) {
    auto *no=phoneButton(tr("Cancel"),Weight::Soft,"cancelDevices");
    connect(no,&QPushButton::clicked,this,[this]{leave();});
    body->addSpacing(above);body->addWidget(no);
}
// Everything that is there fits what happens now, so each step starts anew.
void DevicesPage::turn(Step next) {
    if (next==Step::List && step!=Step::List) endCode();
    if (next!=Step::List) said.clear();
    const bool was=busy();
    step=next;rows.clear();news=problem=nullptr;code=nullptr;
    while (auto *item=body->takeAt(0)) {
        if (auto *w=item->widget()) {w->hide();w->deleteLater();}
        delete item;
    }
    switch (step) {
    case Step::List:list();break;
    case Step::Code: {
        put("connectTitle",tr("Type this code on the other device"),8);
        put("body",tr("There, open Computers, then Your other devices."),26);
        auto *digits=put("bigCode",Code::grouped(desk->code()),12);digits->setAlignment(Qt::AlignCenter);
        digits->setAccessibleName(tr("Code: %1").arg(desk->code().split(QString(),Qt::SkipEmptyParts).join(' ')));
        put("note",tr("It works once, for 10 minutes. You decide here before the other device gets the list."))->setAlignment(Qt::AlignCenter);
        putCancel(26);
        break;
    }
    case Step::Question: {
        const auto title=tr("Share the list with %1?").arg(guestName);
        put("connectTitle",title,8);
        put("body",tr("It gets the names and addresses of your computers, and you see its computers here. It does not get into any of them by that: each computer still decides for itself."),24);
        auto *yes=phoneButton(tr("Share"),Weight::Primary,"shareList"),*no=phoneButton(tr("Don't share"),Weight::Soft,"keepList");
        // Whoever touches the screen at this moment must not agree by accident.
        yes->setEnabled(false);QTimer::singleShot(700,yes,[yes]{yes->setEnabled(true);});
        connect(yes,&QPushButton::clicked,this,[this]{
            const auto name=guestName;const bool in=circle->admit(guest);
            turn(Step::List);
            say(in?tr("%1 now has the list.").arg(name):tr("%1 did not get the list. It was taken out before, or there are too many devices.").arg(name),!in);
        });
        connect(no,&QPushButton::clicked,this,[this]{circle->refuse(guest);turn(Step::List);});
        body->addWidget(yes);body->addSpacing(10);body->addWidget(no);
        ui::announce(this,title);
        break;
    }
    case Step::Agree: {
        put("connectTitle",tr("Share your list with the device that shows this code?"),8);
        put("body",tr("Only do this with a device of your own. It gets the names, addresses, groups and tags of your computers, and you see its computers here. This code never shows anyone's screen."),24);
        auto *yes=phoneButton(tr("Share my list"),Weight::Primary,"shareOwnList");
        yes->setEnabled(false);QTimer::singleShot(700,yes,[yes]{yes->setEnabled(true);});
        connect(yes,&QPushButton::clicked,this,[this]{
            const auto invitation=offered;
            turn(Step::List);
            if (ways.watched()) return say(tr("Someone is connected to this phone right now. Stop sharing it first."),true);
            join(invitation);
        });
        body->addWidget(yes);putCancel(10);
        break;
    }
    case Step::Searching:
        put("connectTitle",tr("Looking for the other device"),8);
        put("body",tr("Keep its code on the screen. This takes a few seconds."));putCancel(24);break;
    case Step::Waiting:
        put("connectTitle",tr("Waiting for the other device"),8);
        put("body",tr("Someone there has to choose Share."));putCancel(24);break;
    }
    body->addStretch(1);
    // At once, so that nobody sees an empty page in between.
    for (int i=0;i<body->count();++i) if (auto *w=body->itemAt(i)->widget();w && !w->testAttribute(Qt::WA_WState_ExplicitShowHide)) w->show();
    if (was!=busy()) emit busyChanged();
}
void DevicesPage::list() {
    const auto others=circle->others();
    news=put("devicesNews",{});news->setContentsMargins(0,0,0,14);
    put("body",tr("Keep your list of computers the same on all your devices, with its names, groups, tags and favorites. They tell each other directly and encrypted, and no server keeps the list."),22);
    if (!others.isEmpty()) {
        auto *group=new Group;body->addWidget(group);body->addSpacing(22);
        for (const auto &m:others) {
            auto *row=new Row(m.name,met(m.met));row->setObjectName("otherDevice");row->setSymbol(m.system==4?ui::Icon::Phone:ui::Icon::Monitor);row->setOpens(true);
            group->add(row);rows[m.key]={m.name,row};
            connect(row,&QPushButton::clicked,this,[this,m]{describe(m);});
        }
    } else {
        // A device belongs to one list. Others join it, not the other way around.
        put("field",tr("Another device has the list"),4);
        put("note",tr("There, open Computers, then Your other devices, and choose Show a code."),10);
        code=new QLineEdit;code->setObjectName("deviceCode");code->setMinimumHeight(50);code->setMaxLength(40);
        code->setAccessibleName(tr("Code of the other device"));code->setPlaceholderText("0000 0000 0000");code->setInputMethodHints(Qt::ImhDigitsOnly);
        body->addWidget(code);
        problem=put("devicesTrouble",{});problem->setContentsMargins(0,10,0,0);body->addSpacing(8);
        put("note",tr("Only for a device of your own, as it gets your list too."),12);
        auto *go=phoneButton(tr("Continue"),Weight::Primary,"joinDevices");go->setEnabled(false);body->addWidget(go);body->addSpacing(26);
        // In groups of four, like the other screen shows them.
        connect(code,&QLineEdit::textEdited,this,[this](const QString &text){
            if (trouble) {said.clear();tell();}
            const auto digits=Code::digits(text),shaped=Code::grouped(digits);
            if (digits.isEmpty() || digits.size()>Code::length || shaped==text) return;
            const int before=int(Code::digits(text.left(code->cursorPosition())).size());
            code->setText(shaped);code->setCursorPosition(before+(before?(before-1)/4:0));
        });
        connect(code,&QLineEdit::textChanged,go,[go](const QString &text){go->setEnabled(!text.trimmed().isEmpty());});
        connect(code,&QLineEdit::returnPressed,go,&QPushButton::click);
        connect(go,&QPushButton::clicked,this,[this]{if (code) startSearch(code->text());});
    }
    tell();
    put("field",others.isEmpty()?tr("This device has the list"):tr("Add another device"),8);
    auto *invite=phoneButton(tr("Show a code"),Weight::Soft,"inviteDevice");body->addWidget(invite);body->addSpacing(8);
    connect(invite,&QPushButton::clicked,this,&DevicesPage::startCode);
    put("note",tr("Show a code here and type it on the other one."));
    if (others.isEmpty()) return;
    body->addSpacing(26);
    auto *stop=phoneButton(tr("Stop sharing on this device"),Weight::Danger,"leaveDevices");body->addWidget(stop);
    connect(stop,&QPushButton::clicked,this,[this]{
        askFirst(window(),"leave",tr("Stop sharing?"),tr("This device keeps its own computers and forgets those of the others. The others forget the ones that only this device can reach."),
                 tr("Stop sharing the list"),tr("Cancel"),[here=QPointer(this)](bool){if (here && here->circle) here->circle->leave();});
    });
}
// The same devices keep their rows, so nothing moves below a finger.
void DevicesPage::refresh() {
    if (step!=Step::List || !circle) return;
    const auto others=circle->others();
    bool same=others.size()==rows.size();
    for (const auto &m:others) same=same && rows.contains(m.key) && rows[m.key].first==m.name;
    if (!same) return turn(Step::List);
    for (const auto &m:others) if (auto *row=rows[m.key].second.data()) row->setNote(met(m.met));
}
void DevicesPage::describe(const Circle::Member &device) {
    auto *sheet=new Sheet(window(),device.name,met(device.met));
    auto *out=sheet->add(ui::Icon::Close,tr("Remove this device"),"removeDevice");out->setDanger(true);
    connect(out,&QPushButton::clicked,this,[this,device]{remove(device);});
    sheet->open();
}
void DevicesPage::remove(const Circle::Member &device) {
    // Someone who has a lost device could have added another one with it.
    QStringList names;QList<QByteArray> through;
    for (const auto &m:circle->through(device.key)) {names.append(m.name);through.append(m.key);}
    // Those that have not met this device do not believe it.
    QStringList apart;
    for (const auto &m:circle->others()) if (m.key!=device.key && !m.met) apart.append(m.name);
    auto text=tr("%1 then gets no more news of your list. What it has already stays there, and so does its access to computers that let it in.").arg(device.name);
    if (!apart.isEmpty()) text+="\n\n"+tr("Not met by this device yet: %1. They go on sharing with %2, so open FluxDesk there first, or remove it there too.").arg(apart.join(", "),device.name);
    askFirst(window(),"remove",tr("Remove %1?").arg(device.name),text,
             tr("Remove"),tr("Keep"),[here=QPointer(this),key=device.key,through](bool also){
        if (!here || !here->circle) return;
        here->circle->remove(key);
        if (also) for (const auto &other:through) here->circle->remove(other);
    },names.isEmpty()?QString():tr("Also remove what came through it: %1").arg(names.join(", ")));
}
void DevicesPage::startCode() {
    // Whoever sees this phone from elsewhere could take the code, or answer for its owner.
    if (ways.watched()) return say(tr("Someone is connected to this phone right now. Stop sharing it first."),true);
    if (ways.ask([here=QPointer(this)]{if (here && here->isVisible()) here->startCode();})) return;
    desk=new CodeDesk(ways.relays(),this);
    connect(desk,&CodeDesk::failed,this,[this]{turn(Step::List);say(tr("Could not make a code. Check the network connection and try again."),true);});
    turn(Step::Code);
    expiry.start(10*60*1000);
    circle->invite();
}
void DevicesPage::startSearch(const QString &typed) {
    const auto digits=Code::digits(typed);
    if (!Code::valid(digits)) {
        const auto wrong=Code::trouble(digits);
        if (code) code->setFocus();
        return say(wrong.isEmpty()?tr("A code has %1 digits.").arg(Code::length):wrong,true);
    }
    if (ways.watched()) return say(tr("Someone is connected to this phone right now. Stop sharing it first."),true);
    if (ways.ask([here=QPointer(this),typed]{if (here && here->isVisible()) here->startSearch(typed);})) return;
    turn(Step::Searching);
    search=new CodeSearch(this);
    const auto over=[this]{search->deleteLater();search=nullptr;turn(Step::List);};
    connect(search,&CodeSearch::found,this,[this,over](const QString &text){
        over();
        if (!Circle::invites(text)) return say(tr("This code is for a session, not for your list. Go back to Computers and choose + to type it there."),true);
        join(text);
    });
    connect(search,&CodeSearch::failed,this,[this,over](CodeSearch::Problem why){
        over();
        say(why==CodeSearch::Problem::Offline?tr("This device has no internet connection, and nothing on this network shows that code."):
            why==CodeSearch::Problem::NoWay?tr("Nothing on this network shows that code. To look further, allow a relay in Settings."):
            tr("Check that the code is still on the screen of the other device, or choose Show a code there again."),true);
    });
    search->start(digits,ways.relays());
}
}
