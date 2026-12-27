#include "hostingpage.h"
#include "brandinfo.h"
#include "collaboration.h"
#include "connectpages.h"
#include "language.h"
#include "phone.h"
#include "sheet.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QLabel>
#include <QStyle>
#include <QVBoxLayout>

namespace flux {
namespace {
using Stage=Hosting::Stage;
QWidget *part(QVBoxLayout *page,QVBoxLayout *&inside) {
    auto *w=new QWidget;inside=new QVBoxLayout(w);
    inside->setContentsMargins(0,0,0,0);inside->setSpacing(0);
    page->addWidget(w);
    return w;
}
}
SharePage::SharePage(Hosting *hosting,QWidget *parent) : QWidget(parent),hosting(hosting) {
    const auto product=QString::fromUtf8(brand::name);
    auto *all=new QVBoxLayout(this);all->setContentsMargins(0,10,0,0);all->setSpacing(0);
    QPushButton *back=nullptr;
    auto *top=phoneHeader(tr("Share this phone"),back);all->addWidget(top);
    static_cast<QHBoxLayout *>(top->layout())->setContentsMargins(10,0,20,0);
    connect(back,&QPushButton::clicked,this,&SharePage::closed);
    auto *page=new QVBoxLayout;page->setContentsMargins(20,14,20,24);page->setSpacing(0);all->addLayout(page,1);
    title=phoneText("connectTitle");page->addWidget(title);page->addSpacing(8);
    text=phoneText("body");page->addWidget(text);
    note=phoneText("shareNote");note->setContentsMargins(0,10,0,0);note->hide();page->addWidget(note);
    page->addSpacing(18);

    // What the next person may do.
    QVBoxLayout *v=nullptr;
    choices=part(page,v);
    v->addWidget(phoneText("field",tr("The other person can")));v->addSpacing(8);
    auto *group=new Group;v->addWidget(group);
    control=new Toggle(tr("Use this phone"));control->setObjectName("shareControl");group->add(control);
    sound=new Toggle(tr("Hear its sound"),tr("Of apps that allow it. Android asks about the microphone for this, but the microphone stays off."));sound->setObjectName("shareSound");group->add(sound);
    clipboard=new Toggle(tr("Share copied text"),tr("What is copied there can be pasted here. What you copy here goes there once you open %1, because Android hides it before.").arg(product));
    clipboard->setObjectName("shareClipboardText");group->add(clipboard);
    files=new Toggle(tr("Copy files both ways"),tr("Files from there go to Downloads > FluxDesk"));files->setObjectName("shareFiles");group->add(files);
    v->addSpacing(20);
    show=phoneButton(tr("Show code"),Weight::Primary,"shareStart");v->addWidget(show);
    connect(show,&QPushButton::clicked,this,&SharePage::started);
    connect(control,&QCheckBox::toggled,this,[this](bool on){
        if (putting) return;
        if (on && !this->hosting->phone()->controllable()) {put(control,false);return explainControl();}
        settleTerms();
    });
    for (auto *t:{sound,clipboard,files}) connect(t,&QCheckBox::toggled,this,&SharePage::settleTerms);

    // The code, large enough to read it out.
    codePart=part(page,v);
    bigCode=phoneText("bigCode");bigCode->setAlignment(Qt::AlignCenter);v->addWidget(bigCode);v->addSpacing(6);
    left=phoneText("note");left->setAlignment(Qt::AlignCenter);v->addWidget(left);v->addSpacing(20);
    copy=phoneButton(tr("Copy code"),Weight::Soft,"shareCopy");send=phoneButton(tr("Send a link instead"),Weight::Soft,"shareLink");
    cancel=phoneButton(tr("Cancel"),Weight::Quiet,"shareCancel");
    v->addWidget(copy);v->addSpacing(10);v->addWidget(send);v->addSpacing(4);v->addWidget(cancel);
    connect(copy,&QPushButton::clicked,this,[this]{
        QGuiApplication::clipboard()->setText(Code::grouped(this->hosting->code()));toast(window(),tr("Code copied"));
    });
    connect(send,&QPushButton::clicked,this,[this]{if (!this->hosting->link().isEmpty()) Phone::send(this->hosting->link());});
    connect(cancel,&QPushButton::clicked,this,[this]{this->hosting->withdraw();});

    // Someone is at the door.
    askPart=part(page,v);
    digits=new Digits;v->addWidget(digits,0,Qt::AlignHCenter);v->addSpacing(10);
    digitsNote=phoneText("note");digitsNote->setAlignment(Qt::AlignCenter);v->addWidget(digitsNote);v->addSpacing(18);
    group=new Group;v->addWidget(group);
    again=new Toggle(tr("Let this device come back anytime"),tr("It then needs no code and no answer, but only while this phone is shared."));again->setObjectName("shareAgain");group->add(again);
    v->addSpacing(18);
    yes=phoneButton(tr("Allow"),Weight::Primary,"shareAllow");no=phoneButton(tr("Decline"),Weight::Soft,"shareDecline");
    v->addWidget(yes);v->addSpacing(10);v->addWidget(no);
    connect(yes,&QPushButton::clicked,this,[this]{yes->setEnabled(false);this->hosting->allow(again->isChecked());});
    connect(no,&QPushButton::clicked,this,[this]{this->hosting->withdraw();});

    // Who is here.
    sharePart=part(page,v);
    people=new Group;people->setObjectName("sharePeople");v->addWidget(people);v->addSpacing(18);
    another=phoneButton(tr("Let someone else in"),Weight::Soft,"shareAnother");stop=phoneButton(tr("Stop sharing"),Weight::Danger,"shareStop");
    v->addWidget(another);v->addSpacing(10);v->addWidget(stop);
    connect(another,&QPushButton::clicked,this,[this]{this->hosting->invite();});
    connect(stop,&QPushButton::clicked,this,[this]{this->hosting->stop();});

    allowedPart=part(page,v);
    v->addSpacing(24);v->addWidget(phoneText("field",tr("Can come in anytime")));v->addSpacing(8);
    allowed=new Group;allowed->setObjectName("shareDevices");v->addWidget(allowed);v->addSpacing(8);
    v->addWidget(phoneText("note",tr("Without a code, for as long as this phone is shared.")));
    page->addStretch(1);

    connect(hosting,&Hosting::changed,this,&SharePage::refresh);
    connect(hosting,&Hosting::silent,this,[this]{
        auto *sheet=new Sheet(window(),tr("Turn on notifications first"),tr("A notification shows for as long as this phone is shared, and stops it with one tap. Without it, %1 does not share the screen.").arg(QString::fromUtf8(brand::name)));
        connect(sheet->add(ui::Icon::Settings,tr("Open notification settings"),"openNotifications"),&QPushButton::clicked,this,[this]{this->hosting->phone()->openNotifications();});
        sheet->open();
    });
    connect(hosting->phone(),&HostPhone::controlChanged,this,&SharePage::refresh);
    clock.setInterval(1000);connect(&clock,&QTimer::timeout,this,&SharePage::count);
    settled.setSingleShot(true);settled.setInterval(700);
    connect(&settled,&QTimer::timeout,this,[this]{yes->setEnabled(this->hosting->stage()==Stage::Asking);});
    // Nor by the tap on the notification that led here.
    connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState now){
        if (now==Qt::ApplicationActive && this->hosting->stage()==Stage::Asking) {yes->setEnabled(false);settled.start();}
    });
    cover.setSingleShot(true);connect(&cover,&QTimer::timeout,this,[this]{covered=true;refresh();});
    const auto t=Hosting::Terms::chosen();
    for (const auto &[toggle,state]:{std::pair(control,t.control && hosting->phone()->controllable()),std::pair(sound,t.sound),std::pair(clipboard,t.clipboard),std::pair(files,t.files)}) {
        put(toggle,state);
    }
    refresh();
}
// Its picture follows the signal, so that has to come.
void SharePage::put(Toggle *toggle,bool on) {
    putting=true;toggle->setChecked(on);putting=false;
}
void SharePage::settleTerms() {
    if (putting) return;
    // Without Android's switch this one shows as off, and what was chosen waits for it.
    const bool use=hosting->phone()->controllable()?control->isChecked():Hosting::Terms::chosen().control;
    Hosting::Terms{use,sound->isChecked(),files->isChecked(),clipboard->isChecked()}.keep();
    refresh();
}
QString SharePage::describe() const {
    const auto &t=hosting->offered();
    QStringList can{tr("see this screen")};
    if (t.control) can.append(tr("use this phone"));
    if (t.sound && hosting->phone()->hearable()) can.append(tr("hear its sound"));
    if (t.clipboard && t.control) can.append(tr("share copied text"));
    if (t.files) can.append(tr("copy files"));
    const auto end=can.size()>1?can.takeLast():QString();
    return end.isEmpty()?tr("They can %1.").arg(can.first()):tr("They can %1 and %2.").arg(can.join(", "),end);
}
QString SharePage::summary(const Hosting &h) {
    int live=0;QString name;
    for (const auto &g:h.guests()) if (g.live) {++live;name=g.name;}
    if (h.stage()==Stage::Asking) return tr("Someone wants to connect");
    if (live>1) return tr("%1 others are connected").arg(live);
    if (live) return name.isEmpty()?tr("Someone is connected"):tr("%1 is connected").arg(name);
    return h.on()?tr("This phone can be reached now"):tr("Show this screen to someone, and let them help you");
}
void SharePage::refresh() {
    const auto stage=hosting->stage();
    const bool can=hosting->phone()->controllable(),off=stage==Stage::Off || stage==Stage::Starting;
    const auto guests=hosting->guests();
    choices->setVisible(off);show->setEnabled(stage==Stage::Off);
    codePart->setVisible(stage==Stage::Inviting);askPart->setVisible(stage==Stage::Asking);
    sharePart->setVisible(!off && stage!=Stage::Asking);
    if (const bool on=can && Hosting::Terms::chosen().control;control->isChecked()!=on) put(control,on);
    control->setNote(can?tr("Tap, scroll and type from there"):tr("Needs a switch in Android's settings. Tap to see how."));
    sound->setVisible(hosting->phone()->hearable());
    clipboard->setEnabled(control->isChecked());
    for (auto *t:{control,sound,clipboard,files}) t->setAttribute(Qt::WA_TransparentForMouseEvents,stage==Stage::Starting);

    const auto who=hosting->asker().isEmpty()?tr("Someone"):hosting->asker();
    title->setText(stage==Stage::Asking?tr("%1 wants to connect").arg(who):stage==Stage::Inviting?tr("Type this code on the other device"):
                   stage==Stage::Off || stage==Stage::Starting?tr("Show your screen to someone"):summary(*hosting));
    text->setText(stage==Stage::Asking?tr("The other screen shows these digits too. If they are different, choose Decline."):
                  stage==Stage::Inviting?tr("There, open %1 and connect with it. You decide here who comes in.").arg(QString::fromUtf8(brand::name)):
                  stage==Stage::Starting?tr("Android asks whether to share the screen. Choose the whole screen."):
                  stage==Stage::Off?tr("You get a code for one person, and let them in yourself. A notification shows for as long as this phone is shared."):
                  tr("Everything on the screen can be seen, also notifications and what you type. Apps that protect themselves stay black."));
    note->setText(hosting->note());note->setVisible(!hosting->note().isEmpty() && stage!=Stage::Asking);

    // Whoever is here watches this page too.
    const bool seen=!guests.isEmpty() && (stage==Stage::Inviting || stage==Stage::Asking);
    if (!seen || !isVisible()) {covered=false;cover.stop();}
    else if (!covered && !cover.isActive()) cover.start(coverMs);
    const bool wait=seen && !covered;
    // Once someone came with the code, this stays as it is until the question shows.
    if (stage==Stage::Inviting && hosting->digits().isEmpty()) {
        const auto code=hosting->code();
        // Without a way for others to find a code, the link is what remains.
        bigCode->setText(!code.isEmpty()?Code::grouped(wait?QString(code.size(),QChar(0x2022)):code):seen?tr("A code does not work right now"):tr("Only a link works right now"));
        bigCode->setAccessibleName(tr("Code: %1").arg(Code::grouped(code)));
        bigCode->setProperty("only",code.isEmpty()?"link":"");bigCode->style()->unpolish(bigCode);bigCode->style()->polish(bigCode);
        // Android shows what is copied or sent in windows of its own, which are never black.
        copy->setVisible(!code.isEmpty() && !seen);send->setVisible(!seen);send->setEnabled(!hosting->link().isEmpty());
    }
    if (stage==Stage::Asking) {
        digits->setText(wait?QString(6,QChar(0x2022)):hosting->digits());
        again->parentWidget()->setVisible(hosting->rememberable());
        if (!yes->property("asked").toBool()) {
            again->setChecked(false);
            // Whoever touches the screen at this moment must not agree by accident.
            yes->setEnabled(false);settled.start();
        }
    }
    yes->setProperty("asked",stage==Stage::Asking);
    people->clear();
    for (const auto &g:guests) {
        auto *row=new Row(g.name.isEmpty()?tr("Someone"):g.name,
            g.returning?tr("The connection was lost. It can come back within two minutes."):!g.live?tr("Connecting…"):
            g.control?tr("Uses this phone"):tr("Watches the screen"));
        row->setObjectName("shareGuest");row->setSymbol(g.control?ui::Icon::Hand:ui::Icon::Eye);row->setOpens(true);people->add(row);
        connect(row,&QPushButton::clicked,this,[this,l=g.link]{offer(l);});
    }
    people->setVisible(!guests.isEmpty());
    another->setVisible(stage==Stage::Open && guests.size()<Hosting::mostGuests);
    stop->setVisible(stage==Stage::Open || !guests.isEmpty()); // Before that, Cancel does the same.
    if (stage==Stage::Inviting || stage==Stage::Asking) clock.start();else clock.stop();
    count();devices();
}
void SharePage::count() {
    const int s=hosting->secondsLeft();
    if (hosting->stage()==Stage::Inviting && hosting->digits().isEmpty())
        left->setText(describe()+" "+(s>=60?tr("The code works for %1 more minutes.").arg((s+59)/60):tr("The code works for %1 more seconds.").arg(s)));
    else if (hosting->stage()==Stage::Asking) digitsNote->setText(describe()+" "+tr("%1 seconds to answer.").arg(s));
}
void SharePage::devices() {
    allowed->clear();
    const auto all=Saved::devices(true);
    for (const auto &d:all) {
        auto *row=new Row(Saved::nameOf(d),d.control?tr("Uses this phone"):tr("Watches the screen"));
        row->setObjectName("shareDevice");row->setSymbol(ui::Icon::Monitor);row->setOpens(true);allowed->add(row);
        connect(row,&QPushButton::clicked,this,[this,d]{
            auto *sheet=new Sheet(window(),Saved::nameOf(d),tr("It then needs a code and your answer again."));
            auto *gone=sheet->add(ui::Icon::Close,tr("Take away its access"),"shareForget");gone->setDanger(true);
            connect(gone,&QPushButton::clicked,this,[this,d]{hosting->forget(d);refresh();});
            sheet->open();
        });
    }
    allowedPart->setVisible(!all.isEmpty() && hosting->stage()!=Stage::Asking && hosting->stage()!=Stage::Inviting);
}
// What to do about someone who is here.
void SharePage::offer(Link *guest) {
    for (const auto &g:hosting->guests()) {
        if (g.link!=guest) continue;
        const auto name=g.name.isEmpty()?tr("Someone"):g.name;
        auto *sheet=new Sheet(window(),name,!g.live?QString():g.control?tr("Sees the screen and uses this phone"):tr("Sees the screen"));
        if (g.tools && g.tools->enabled())
            connect(sheet->add(ui::Icon::Clipboard,tr("Clipboard and files"),"shareTools"),&QPushButton::clicked,g.tools,&Collaboration::present);
        if (g.control) connect(sheet->add(ui::Icon::Hand,tr("Take back control"),"shareTakeBack"),&QPushButton::clicked,this,[this,guest]{hosting->takeBack(guest);});
        auto *end=sheet->add(ui::Icon::Exit,tr("Disconnect"),"shareEnd");end->setDanger(true);
        connect(end,&QPushButton::clicked,this,[this,guest]{hosting->part(guest);});
        return sheet->open();
    }
}
// Android lets no app do this by itself. Its owner turns it on in the settings, once.
void SharePage::explainControl() {
    const auto product=QString::fromUtf8(brand::name);
    auto *sheet=new Sheet(window(),tr("Let others use this phone"),
        tr("Android has a switch for this under Accessibility. %1 uses it only to tap, scroll and type for someone you let in, and for typing it looks at the text field you are in. It is off until you turn it on.").arg(product));
    auto *steps=new QWidget;auto *v=new QVBoxLayout(steps);v->setContentsMargins(20,4,20,12);v->setSpacing(8);
    v->addWidget(phoneText("body",tr("1. Open the settings and choose %1 under Downloaded apps.").arg(product)));
    v->addWidget(phoneText("body",tr("2. Turn it on and confirm.")));
    v->addWidget(phoneText("note",tr("Android says that the setting is restricted? It does that for apps from outside a store. Open App info, choose the three dots at the top and then Allow restricted settings. After that, the switch works.")));
    sheet->add(steps);
    connect(sheet->add(ui::Icon::Accessibility,tr("Open settings"),"openControl"),&QPushButton::clicked,this,[this]{hosting->phone()->openSettings();});
    connect(sheet->add(ui::Icon::Settings,tr("Open App info"),"openAppInfo"),&QPushButton::clicked,this,[this]{hosting->phone()->openAppInfo();});
    sheet->open();
}
}
