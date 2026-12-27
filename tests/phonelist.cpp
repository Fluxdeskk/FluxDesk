// The list of computers in the phone app, without a phone. Built with
// -DFLUX_MOBILE=ON on a Mac and run with the offscreen platform, each part by
// itself:
//   --list     names, groups, tags, favorites and the search
//   --devices  another device of the same person joins the list, and leaves it
//   --typed    the codes of other devices, typed on either page
//   --nearby   a computer on this network is found, and its person asked
//   --waking   a computer that sleeps is called until it answers
//   --visit    what a session tells about waking and other devices, and the
//              choices for the picture in the menu of a session
//   --shots <folder>  the new pages as pictures
//   --other [seconds]  the other side for a trial with a phone or an emulator,
//              by hand: a computer it can find on the network, and a device
//              whose list it can join with the code that this prints. It says
//              yes to everything, and has nothing but made-up names and pictures.
// Everything stays on this computer, with made-up displays and names.
#include "circle.h"
#include "code.h"
#include "collaboration.h"
#include "computers.h"
#include "connect.h"
#include "connectpages.h"
#include "design.h"
#include "devices.h"
#include "link.h"
#include "marks.h"
#include "nearby.h"
#include "phonewidgets.h"
#include "reception.h"
#include "sessionmenu.h"
#include "sheet.h"
#include "viewer.h"
#include "viewingsession.h"
#include "wake.h"
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QUdpSocket>
#include <iostream>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
template<class F> bool until(int ms,F done) {return QTest::qWaitFor(done,ms);}
struct Pattern final : Capture {
    QImage image;
    int n=0;
    explicit Pattern(const Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> pattern(const Display &d,int,Sound) {return std::make_unique<Pattern>(d);}
Config basics() {
    Config cfg;cfg.mode=Mode::Weave;cfg.control=cfg.liveControls=true;cfg.fps=30;cfg.mbps=40;cfg.relays=RelayAccess::Disabled;
    cfg.screens={{"one","One",{0,0,1280,720},{1280,720}},{"two","Two",{1280,0,800,600},{800,600}}};
    return cfg;
}
QByteArray secretOf(char c) {return QByteArray(32,c);}
QByteArray keyOf(char c) {return Saved::publicKey(secretOf(c));}
Saved::Device computer(char c,const char *name) {
    Saved::Device d;d.key=keyOf(c);d.name=name;d.control=true;d.place="192.168.77.20";d.system=1;
    return d;
}
void keep(std::initializer_list<Saved::Device> devices) {for (const auto &d:devices) check(Saved::save(d,false),"could not save a computer");}
template<class T> T *shown() {
    for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<T *>(w);v && v->isVisible()) return v;
    return nullptr;
}
// The phone, and what someone sees and touches there.
struct Phone {
    Connect window;
    QStackedWidget *pages=window.findChild<QStackedWidget *>();
    QPlainTextEdit *field=window.findChild<QPlainTextEdit *>("invitation");
    QLabel *state=window.findChild<QLabel *>("connectTitle");
    QPushButton *cancel=window.findChild<QPushButton *>("cancelConnection");
    ComputerList *list=window.findChild<ComputerList *>();
    Phone() {window.resize(412,892);window.show();window.activateWindow();}
    QWidget *page() const {return pages->currentWidget();}
    // Of the page that shows, or of the sheet on it.
    template<class T=QPushButton> T *find(const char *name) {
        QWidget *in=Sheet::shown(&window);
        for (auto *w:(in?in:page())->findChildren<T *>(name)) if (w->isVisible()) return w;
        return nullptr;
    }
    void press(const char *name) {
        auto *b=find<QAbstractButton>(name);
        if (!b || !b->isEnabled()) throw std::runtime_error(std::string("nothing to press: ")+name);
        b->click();
    }
    QList<ComputerCard *> cards() {
        QList<ComputerCard *> all;
        for (auto *c:list->findChildren<ComputerCard *>()) if (c->isVisibleTo(&window)) all.append(c);
        // As the eye goes over them.
        std::stable_sort(all.begin(),all.end(),[this](auto *a,auto *b){return a->mapTo(&window,QPoint()).y()<b->mapTo(&window,QPoint()).y();});
        return all;
    }
    QStringList names() {QStringList l;for (auto *c:cards()) l.append(c->accessibleName().remove("Connect to "));return l;}
    ComputerCard *card(const QString &name) {
        for (auto *c:cards()) if (c->accessibleName().remove("Connect to ")==name) return c;
        throw std::runtime_error("no card for "+name.toStdString());
    }
    void more(const QString &name) {card(name)->findChild<QPushButton *>("more")->click();check(Sheet::shown(&window),"the dots show nothing");}
    void type(const QString &text) {auto *t=find<QLineEdit>("askedText");check(t,"nothing asks for text");t->setText(text);press("askedYes");}
    void quiet() {check(until(3000,[&]{return !window.findChild<Sheet *>();}),"a sheet stayed");}
    QStringList titles() {
        QStringList l;
        for (auto *t:list->findChildren<QLabel *>("field")) if (t->isVisibleTo(&window)) l.append(t->text());
        return l;
    }
    QStringList said() {
        QStringList l;
        for (const auto *name:{"problem","devicesTrouble","devicesNews"}) for (auto *t:page()->findChildren<QLabel *>(name)) if (t->isVisible()) l.append(t->text());
        return l;
    }
};
void back(QWidget *w) {QTest::keyClick(w,Qt::Key_Back);}

void list() {
    ui::setDarkMode(false);
    keep({computer('3',"Attic"),computer('2',"Studio"),computer('1',"Office PC")}); // The newest one comes first.
    Phone phone;
    check(phone.names()==QStringList({"Office PC","Studio","Attic"}) && phone.titles()==QStringList({"Other computers"}),"the computers do not show in the order of their use");
    auto *search=phone.list->findChild<QLineEdit *>("computerSearch");auto *chips=phone.list->findChild<QWidget *>("tagChoice");
    check(search && chips && !search->isVisible() && !chips->isVisible(),"three computers need no search");
    // Another name, which the other side does not hear of.
    phone.more("Attic");phone.press("renameSaved");
    check(phone.find<QLineEdit>("askedText")->text()=="Attic","the name to change is not there");
    phone.type("  Home server ");
    check(Mark::of(keyOf('3')).name=="Home server" && phone.names().contains("Home server") && Saved::devices(false)[2].name=="Attic","a new name does not show");
    phone.quiet();phone.more("Home server");phone.press("renameSaved");phone.type({});
    check(Mark::of(keyOf('3')).name.isEmpty() && phone.names().contains("Attic"),"it does not get its own name back");
    // A favorite comes before the others, but the large one is still what was used last.
    phone.quiet();phone.more("Attic");phone.press("favoriteSaved");
    check(Mark::of(keyOf('3')).favorite && phone.names()==QStringList({"Office PC","Attic","Studio"}) && phone.card("Attic")->accessibleDescription().contains("Favorite") &&
          phone.card("Office PC")->property("large").toBool(),"a favorite is not first");
    // The first group is typed, the next computer finds it in a list.
    phone.quiet();phone.more("Attic");phone.press("groupSaved");phone.type("Family, ");
    check(Mark::of(keyOf('3')).group=="Family" && phone.titles()==QStringList({"Family","Without a group"}),"a group has no part of the list");
    phone.quiet();phone.more("Studio");phone.press("groupSaved");phone.press("groupChoice");
    check(Mark::of(keyOf('2')).group=="Family" && phone.titles()==QStringList({"Family"}),"a group that is there was not taken");
    phone.quiet();phone.more("Studio");phone.press("groupSaved");phone.press("newGroup");phone.type("family");
    check(Mark::of(keyOf('2')).group=="Family","another way to write it made a second group");
    phone.quiet();phone.more("Studio");phone.press("groupSaved");phone.press("noGroup");
    check(Mark::of(keyOf('2')).group.isEmpty(),"it does not leave its group");
    // Tags, several at once, and one by one from those that are known.
    phone.quiet();phone.more("Studio");phone.press("tagsSaved");phone.type("linux, build machine, Linux");
    check(Mark::of(keyOf('2')).tags==QStringList({"linux","build machine"}) && phone.card("Studio")->accessibleDescription().contains("build machine"),"tags someone typed");
    phone.quiet();phone.more("Attic");phone.press("tagsSaved");
    const auto choice=[&](const QString &tag){for (auto *t:Sheet::shown(&phone.window)->findChildren<QCheckBox *>("tagChoice")) if (t->text()==tag) return t;throw std::runtime_error("a tag is missing");};
    choice("linux")->click();
    check(Mark::of(keyOf('3')).tags==QStringList({"linux"}) && Sheet::shown(&phone.window),"a tag that is there was not taken, or the choice closed at once");
    choice("linux")->click();choice("build machine")->click();
    check(Mark::of(keyOf('3')).tags==QStringList({"build machine"}),"a tag can't be taken away");
    back(&phone.window);phone.quiet();

    // Many of them, with a search and the tags.
    keep({computer('4',"Garage"),computer('5',"Kitchen"),computer('6',"Barn"),computer('7',"Tower"),computer('8',"Büro")});
    phone.window.away(true);phone.window.away(false);
    check(phone.cards().size()==8 && search->isVisible() && chips->isVisible() && phone.names().first()=="Büro","many computers have no search");
    for (const auto size:{QSize(412,892),QSize(320,568),QSize(892,412),QSize(640,360)}) {
        phone.window.resize(size);QTest::qWait(60);
        auto *area=qobject_cast<QScrollArea *>(phone.page());
        check(area && area->widget()->width()<=area->viewport()->width(),"the page is wider than the window");
        for (auto *w:phone.list->findChildren<QWidget *>()) if (w->isVisible() && (qobject_cast<ComputerCard *>(w) || qobject_cast<QPushButton *>(w) || w==search)) {
            const QRect at(w->mapTo(&phone.window,QPoint()),w->size());
            check(at.left()>=0 && at.right()<phone.window.width() && (at.height()>=40 || !w->isEnabled()),"something does not fit, or is too small for a finger");
        }
        // The sheet has more rows than a phone held sideways has room for.
        phone.more("Attic");QTest::qWait(300);
        auto *sheet=Sheet::shown(&phone.window);auto *rows=sheet->findChild<QScrollArea *>("sheetScroll");
        auto *last=sheet->findChild<QPushButton *>("forgetSaved");
        rows->ensureWidgetVisible(last);QTest::qWait(30);
        const QRect at(last->mapTo(&phone.window,QPoint()),last->size());
        check(last->height()>=50 && phone.window.rect().contains(at),"the last row of a sheet is out of reach");
        back(&phone.window);phone.quiet();
    }
    phone.window.resize(412,892);QTest::qWait(60);
    // The same computers keep their cards, with their pictures.
    const auto before=phone.cards();
    phone.window.away(true);phone.window.away(false);QTest::qWait(30);
    check(phone.cards()==before,"the cards are made again although nothing changed");
    // While someone looks for one, all that match have a small card.
    QTest::keyClicks(search,"linux");
    check(phone.names()==QStringList({"Studio"}) && phone.titles().isEmpty(),"the search does not look at the tags");
    search->setText("family");check(phone.names()==QStringList({"Attic"}) && phone.titles()==QStringList({"Family"}),"the search does not look at the groups");
    search->setText(QString::fromUtf8("büro"));check(phone.names()==QStringList({QString::fromUtf8("Büro")}) && !phone.cards()[0]->property("large").toBool(),"the one that was used last is not found, or takes the page");
    search->setText("nothing like it");
    auto *none=phone.list->findChild<QLabel *>("body");check(phone.cards().isEmpty() && none && none->isVisible(),"an empty result says nothing");
    phone.press("clearSearch");check(phone.cards().size()==8 && search->text().isEmpty() && !none->isVisible(),"the search does not end");
    const auto chip=[&](const QString &name){for (auto *b:chips->findChildren<QPushButton *>("tagChip")) if (b->isVisible() && b->text()==name) return b;throw std::runtime_error("a tag has no button");};
    chip("build machine")->click();check(phone.names()==QStringList({"Attic","Studio"}),"a tag does not choose its computers");
    chip("Favorites")->click();check(phone.names()==QStringList({"Attic"}),"two choices do not add up");
    chip("Favorites")->click();chip("build machine")->click();check(phone.cards().size()==8,"the choice does not end");
    // Of many tags those in use most show first.
    auto *more=chips->findChild<QPushButton *>("moreTags");check(!more,"a few tags do not all show");
    Mark many;many.tags={"a","b","c","d","e","f","linux"};Mark::set(keyOf('8'),many);
    phone.window.away(true);phone.window.away(false);
    const auto shownTags=[&]{QStringList l;for (auto *b:chips->findChildren<QPushButton *>("tagChip")) if (b->isVisible()) l.append(b->text());return l;};
    more=chips->findChild<QPushButton *>("moreTags");
    check(more && shownTags().size()==ComputerList::someTags+1 && shownTags().contains("linux") && shownTags().contains("build machine") && more->text()=="4 more","many tags take the page");
    more->click();check(shownTags().size()==9,"the other tags do not show");
    // Pictures keep the colors they were drawn with, so another theme makes them again.
    ui::setDarkMode(true);
    check(until(3000,[&]{return phone.cards().size()==8 && !phone.cards().contains(before[0]);}),"the cards keep the colors of the light theme");
    ui::setDarkMode(false);QTest::qWait(50);
    // Forgetting asks, and takes the notes along.
    phone.more("Attic");phone.press("forgetSaved");phone.press("forgetYes");
    check(phone.cards().size()==7 && Mark::of(keyOf('3')).empty(),"a computer was not forgotten");
}

// Another device of the same person, in this process.
struct Device {
    QList<Saved::Device> own;
    std::unique_ptr<Circle> circle;
    QString invitation,asked,joined;
    QByteArray asks;
    int failed=0;
    Device(const char *place,QList<Saved::Device> list):own(std::move(list)) {
        const auto before=std::exchange(Circle::place,QString("circle-")+place);
        circle=std::make_unique<Circle>();
        Circle::place=before;
        circle->computers=[this]{return own;};
        circle->keyFor=[place=QByteArray(place)](const QByteArray &host){return Saved::publicKey(QCryptographicHash::hash(host+place,QCryptographicHash::Sha256));};
        circle->keep=[this](const Saved::Device &d){own.append(d);return true;};
        QObject::connect(circle.get(),&Circle::invited,circle.get(),[this](const QString &t){invitation=t;});
        QObject::connect(circle.get(),&Circle::asks,circle.get(),[this](const QByteArray &k,const QString &n){asks=k;asked=n;});
        QObject::connect(circle.get(),&Circle::joined,circle.get(),[this](const QString &n){joined=n;});
        QObject::connect(circle.get(),&Circle::failed,circle.get(),[this]{++failed;});
        circle->update(true,RelayAccess::Disabled);
    }
    QStringList sees() const {QStringList l;for (const auto &d:circle->elsewhere()) l.append(d.name);l.sort();return l;}
};
// From the code on the phone to the list on both.
void takeIn(Phone &phone,Device &other) {
    QString invitation;
    const auto told=QObject::connect(phone.window.devicesOfMine(),&Circle::invited,&phone.window,[&](const QString &t){invitation=t;});
    phone.press("inviteDevice");
    auto *digits=phone.find<QLabel>("bigCode");
    check(digits && Code::valid(Code::digits(digits->text())),"there is no code");
    check(until(8000,[&]{return !invitation.isEmpty();}) && Circle::invites(invitation),"the code leads nowhere");
    QObject::disconnect(told);
    check(other.circle->join(invitation),"what the code leads to");
    check(until(15000,[&]{return phone.find("shareList")!=nullptr;}) && !phone.find("shareList")->isEnabled(),"nobody is asked, or a finger agrees by accident");
    check(until(3000,[&]{return phone.find("shareList")->isEnabled();}),"it can't be answered");
}
void devices() {
    Circle::loopback=true;Circle::certain=2000;Circle::mostCalls=100;
    QSettings().setValue("publicRelays",false);
    keep({computer('2',"Studio"),computer('1',"Office PC")});
    Mark m;m.name="Front desk";Mark::set(keyOf('1'),m);
    Phone phone;
    phone.press("openDevices");
    auto *page=phone.window.findChild<DevicesPage *>();
    check(page && page->isVisible() && phone.find<QLineEdit>("deviceCode") && !phone.find("leaveDevices"),"the page of the other devices");
    // A slip is noticed before anything is looked for, below what was typed.
    auto *code=phone.find<QLineEdit>("deviceCode");
    QTest::keyClicks(code,"48210937");check(code->text()=="4821 0937","the digits are not in groups");
    phone.press("joinDevices");check(phone.said()==QStringList({"A code has 12 digits."}) && !page->busy() && phone.find<QLineEdit>("deviceCode")==code,"half a code was used");
    QTest::keyClicks(code,"1");check(phone.said().isEmpty(),"the problem stays while someone types on");
    code->setText("4821 0937 5515");phone.press("joinDevices");check(phone.said().size()==1 && !page->busy(),"a slip in a code went unnoticed");

    // Back ends a code, and so does another app in front.
    phone.press("inviteDevice");check(page->busy() && phone.window.devicesOfMine()->inviting()+1,"no code");
    back(&phone.window);check(!page->busy() && page->isVisible() && !phone.window.devicesOfMine()->inviting(),"Back does not end a code");
    phone.press("inviteDevice");phone.window.away(true);phone.window.away(false);
    check(!page->busy() && phone.said().size()==1 && phone.said()[0].startsWith("The code has ended"),"a code goes on behind another app");
    back(&phone.window);check(phone.pages->currentIndex()==0,"Back did not leave the page");
    phone.press("openDevices");check(phone.said().isEmpty(),"old news");

    // Someone declines, and then agrees.
    Device laptop("laptop",{computer('3',"Attic"),computer('1',"Office PC")});
    takeIn(phone,laptop);
    phone.press("keepList");
    check(until(10000,[&]{return laptop.failed==1;}) && laptop.sees().isEmpty() && !phone.window.devicesOfMine()->on() && phone.find<QLineEdit>("deviceCode"),"a declined device got something");
    takeIn(phone,laptop);
    phone.press("shareList");
    check(until(15000,[&]{return !laptop.joined.isEmpty() && laptop.sees()==QStringList({"Studio"});}),"the other device does not get the list");
    check(phone.said().size()==1 && phone.find("otherDevice") && phone.find("leaveDevices") && !phone.find<QLineEdit>("deviceCode"),"the new device is not on the page");
    // Its computers are in the list here, but they did not let this phone in.
    back(&phone.window);
    check(until(10000,[&]{return phone.names()==QStringList({"Front desk","Studio","Attic"});}),"its computers do not show up here");
    auto *attic=phone.card("Attic");
    check(attic->accessibleName()=="Attic" && attic->findChild<QLabel *>("note")->text().startsWith("From ") && !attic->findChild<QLabel *>("presence")->isVisible(),"nothing says where a computer comes from");
    check(phone.find<Row>("openDevices")->accessibleDescription()==phone.window.devicesOfMine()->others()[0].name,"the list does not say which devices share it");
    phone.more("Attic");check(phone.find("renameSaved") && phone.find("connectSaved") && !phone.find("forgetSaved"),"what can be done with a computer of another device");
    back(&phone.window);phone.quiet();
    // One without an address takes a code first.
    laptop.own[0].place.clear();laptop.own[0].local=false;laptop.circle->share();
    check(until(10000,[&]{for (const auto &d:phone.window.devicesOfMine()->elsewhere()) if (d.place.isEmpty()) return true;return false;}),"news do not arrive");
    check(until(3000,[&]{return phone.card("Attic")!=attic;}),"the card is out of date");
    phone.card("Attic")->click();
    check(phone.field->isVisible() && phone.said()==QStringList({"Type a code from Attic"}),"a computer of another device was dialed");
    back(&phone.window);
    // Behind another app nothing goes on, and what is known stays.
    const auto cards=phone.cards();
    phone.window.away(true);QTest::qWait(300);
    check(phone.cards()==cards && phone.window.devicesOfMine()->elsewhere().isEmpty(),"the list changes behind another app, or the devices still talk");
    phone.window.away(false);QTest::qWait(300);
    check(phone.cards()==cards && phone.window.devicesOfMine()->elsewhere().size()==1,"the computers of the others are gone");

    // The other device lets in a third one. This phone did not do that, so it
    // says so above every page until someone closes it, also after a restart.
    const auto letIn=[&](Device &third) {
        laptop.invitation.clear();laptop.asks.clear();laptop.circle->invite();
        check(until(8000,[&]{return !laptop.invitation.isEmpty();}) && third.circle->join(laptop.invitation),"no invitation for a third device");
        check(until(15000,[&]{return !laptop.asks.isEmpty();}),"nobody is asked about a third device");
        laptop.circle->admit(laptop.asks);
    };
    auto *news=phone.window.findChild<QWidget *>("news");auto *words=news->findChild<QLabel *>("newsText");
    check(!news->isVisible(),"there is news before anything happened");
    Device watch("watch",{});letIn(watch);
    check(until(20000,[&]{return news->isVisible();}) && words->text().contains(" now has your list of computers. ") && QSettings().value("deviceNews").toStringList()==QStringList({words->text()}),
          "a device that someone else let in goes unnoticed");
    phone.window.findChild<QAbstractButton *>("navSettings")->click();QTest::qWait(3000);
    check(news->isVisible() && news->height()<200 && phone.window.rect().contains(QRect(news->mapTo(&phone.window,QPoint()),news->size())),"the news goes away by itself, or takes the page");
    news->findChild<QPushButton *>("newsDevices")->click();
    check(!news->isVisible() && page->isVisible() && phone.window.devicesOfMine()->others().size()==2 && !QSettings().contains("deviceNews"),"the news leads nowhere, or stays");
    // Removing the one that let it in offers to remove both. Keep means keep.
    phone.press("otherDevice");phone.press("removeDevice");
    auto *also=phone.find<QCheckBox>("removeAlso");
    check(also && !also->isChecked() && also->text().contains(phone.window.devicesOfMine()->others()[1].name),"nothing says which device came through the other");
    phone.press("removeNo");check(phone.window.devicesOfMine()->others().size()==2,"Keep removed something");
    // Someone takes it out on the other device, which is news as well.
    laptop.circle->remove(watch.circle->self());
    check(until(20000,[&]{return news->isVisible() && words->text().contains("took it out");}) && phone.window.devicesOfMine()->others().size()==1,"a device that someone else took out goes unnoticed");
    news->findChild<QPushButton *>("closeNews")->click();check(!news->isVisible() && !QSettings().contains("deviceNews"),"the news can't be closed");

    // A device that is taken out, after a question, and what came through it.
    Device clock("clock",{});letIn(clock);
    check(until(20000,[&]{return phone.window.devicesOfMine()->others().size()==2;}),"another device does not show up");
    news->findChild<QPushButton *>("closeNews")->click();phone.quiet();
    phone.press("otherDevice");phone.press("removeDevice");phone.press("removeAlso");
    check(phone.window.devicesOfMine()->on(),"it did not ask first");
    phone.press("removeYes");
    check(until(3000,[&]{return !phone.window.devicesOfMine()->on() && phone.find<QLineEdit>("deviceCode");}) && !news->isVisible(),"they were not taken out");
    back(&phone.window);check(until(3000,[&]{return phone.names()==QStringList({"Front desk","Studio"});}),"its computers stayed");
}
// The other way around: the phone types the code of another device, in either place.
void typed() {
    Circle::loopback=true;Circle::certain=2000;Circle::mostCalls=100;
    QSettings().setValue("publicRelays",false);
    keep({computer('2',"Studio")});
    Device desktop("desktop",{computer('4',"Cabin")});
    Phone phone;
    auto *page=phone.window.findChild<DevicesPage *>();
    const auto offer=[&](const std::function<void(const QString &)> &type) {
        desktop.invitation.clear();desktop.asks.clear();
        CodeDesk desk(RelayAccess::Disabled);
        desktop.circle->invite();
        check(until(8000,[&]{return !desktop.invitation.isEmpty();}),"no invitation");
        desk.offer(desktop.invitation);
        QTest::qWait(2500);
        type(desk.code());
        check(until(25000,[&]{return !desktop.asks.isEmpty();}) && !desktop.asked.isEmpty(),"the code did not lead to the other device");
        check(page->isVisible() && page->busy(),"the phone does not wait");
    };
    // Typed as if it were for a session, it only asks. The code can come from
    // anyone, and nothing leaves this phone before its person says so.
    offer([&](const QString &code){
        const auto propose=[&]{
            phone.press("addComputer");phone.field->setPlainText(code);phone.press("connectInvitation");
            check(until(25000,[&]{return page->isVisible();}) && phone.find("shareOwnList"),"a code for the list does not lead to its page");
            check(!until(1500,[&]{return !desktop.asks.isEmpty() || phone.window.devicesOfMine()->joining();}),"it joins although nobody said so");
        };
        propose();phone.press("cancelDevices");
        check(!page->busy() && phone.find<QLineEdit>("deviceCode") && !phone.window.devicesOfMine()->joining(),"Cancel joins");
        back(&phone.window);propose();phone.press("shareOwnList");
    });
    back(&phone.window);check(!phone.window.devicesOfMine()->joining() && !phone.window.findChild<DevicesPage *>()->busy(),"Back does not stop waiting");
    desktop.circle->refuse(desktop.asks);
    offer([&](const QString &code){QTest::keyClicks(phone.find<QLineEdit>("deviceCode"),code);phone.press("joinDevices");});
    desktop.circle->admit(desktop.asks);
    check(until(15000,[&]{return phone.window.devicesOfMine()->on() && !phone.said().isEmpty() && phone.said()[0].startsWith("This device now has the list of");}),"it was not let in");
    back(&phone.window);check(until(8000,[&]{return phone.names().contains("Cabin");}),"the list did not arrive");
    // Leaving asks as well.
    phone.press("openDevices");phone.press("leaveDevices");phone.press("leaveYes");
    check(until(9000,[&]{return !phone.window.devicesOfMine()->on() && phone.find<QLineEdit>("deviceCode");}),"it did not leave");
    // A code for a session is not for the list.
    CodeDesk desk(RelayAccess::Disabled);desk.offer("flux://join?i=nonsense");
    QTest::qWait(2500);
    QTest::keyClicks(phone.find<QLineEdit>("deviceCode"),desk.code());phone.press("joinDevices");
    check(until(25000,[&]{return !phone.window.findChild<DevicesPage *>()->busy();}) && phone.said().size()==1 && phone.said()[0].startsWith("This code is for a session"),"a code for a session was taken for the list");
}

quint16 freePort() {QTcpServer free;check(free.listen(QHostAddress::LocalHost),"a port");return free.serverPort();}
void nearby() {
    {QUdpSocket free;check(free.bind(QHostAddress(QHostAddress::AnyIPv4),0),"a port");Nearby::port=free.localPort();}
    QSettings().setValue("publicRelays",false);
    const auto local=keyOf('h');
    Reception porch;const auto port=freePort();porch.setPlace(QHostAddress(QHostAddress::AnyIPv4),port);
    std::optional<Reception::Question> question;
    QObject::connect(&porch,&Reception::asked,&porch,[&](Reception::Question q){question=q;});
    // Whoever was declined or gave up has to wait a while, so time passes here.
    qint64 later=0;porch.clock=[&]{return QDateTime::currentSecsSinceEpoch()+later;};
    Reception::House house;house.local=local;house.asks=true;porch.update(house);
    check(porch.listening(),"nobody can ask");
    NearbyDesk desk;desk.update(local,{},port);
    Phone phone;phone.window.lookout()->self=true;
    // It asks three times in the first two seconds.
    check(until(4000,[&]{return phone.find<Row>("nearbyComputer")!=nullptr;}),"a computer on this network does not show");

    const auto name=phone.find<Row>("nearbyComputer")->text();
    check(!name.isEmpty() && phone.find<Row>("nearbyComputer")->text()==phone.window.lookout()->found()[0].name,"what the row says");
    // It came up below a finger that was on its way to something else.
    phone.press("nearbyComputer");check(phone.pages->currentIndex()==0,"a row was taken as it appeared");
    // It answers at each of its addresses, and is still one computer.
    until(1500,[&]{return phone.window.lookout()->found().size()>1;});
    check(phone.page()->findChildren<Row *>("nearbyComputer").size()==1,"one computer shows twice");
    QTest::qWait(450);
    phone.press("nearbyComputer");
    check(until(10000,[&]{return question.has_value();}) && until(5000,[&]{return phone.state->text()=="Now choose Allow on the other computer";}),"nobody is asked");
    auto *digits=phone.page()->findChild<QWidget *>("code");
    check(digits && digits->isVisible() && digits->accessibleName().remove("Digits: ").remove(' ')==QString(question->digits).remove(' '),"the two screens show different numbers");
    porch.decline(question->id);
    check(until(8000,[&]{return phone.state->text().startsWith("Could not connect");}),"a no is not heard");
    bool heard=false;
    for (auto *l:phone.page()->findChildren<QLabel *>()) heard|=l->isVisible() && l->text().contains("said no");
    check(heard && !phone.find("tryAgain"),"a no is not explained, or can be asked away at once");
    back(&phone.window);check(phone.pages->currentIndex()==0,"Back did not leave");
    // Someone who asks again at once hears how long to wait, and nobody there is disturbed.
    question.reset();QTest::qWait(450);phone.press("nearbyComputer");
    check(until(8000,[&]{return phone.state->text().startsWith("Could not connect");}) && !question,"someone who was turned down asks again at once");
    heard=false;
    for (auto *l:phone.page()->findChildren<QLabel *>()) heard|=l->isVisible() && l->text().contains("does not want to be asked again so soon. Try again in a minute.");
    check(heard,"nothing says how long to wait");
    back(&phone.window);
    // Back takes the question back.
    later=10000;question.reset();quint64 gone=0;
    QObject::connect(&porch,&Reception::withdrawn,&porch,[&](quint64 id){gone=id;});
    check(until(4000,[&]{return phone.find<Row>("nearbyComputer")!=nullptr;}),"the computer is gone");QTest::qWait(450);
    phone.press("nearbyComputer");check(until(10000,[&]{return question.has_value();}),"nobody is asked again");
    back(&phone.window);
    check(until(5000,[&]{return gone==question->id;}) && phone.pages->currentIndex()==0,"the question stays although nobody waits");
    // The person there agrees, and the session opens without another number.
    later=20000;question.reset();
    Link host(&pattern,{},[](const Display &,Input){});
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&host,[&](const QString &text){if (question) porch.give(question->id,text);});
    check(until(4000,[&]{return phone.find<Row>("nearbyComputer")!=nullptr;}),"the computer is gone");QTest::qWait(450);
    phone.press("nearbyComputer");check(until(10000,[&]{return question.has_value() && phone.state->text().startsWith("Now choose");}),"nobody is asked a third time");
    bool other=false;
    QTimer look;QObject::connect(&look,&QTimer::timeout,&look,[&]{other|=phone.state->text().startsWith("Do the digits");});look.start(5);
    host.hostInternet(basics());
    check(until(20000,[]{return shown<Viewer>()!=nullptr;}),"the session did not open");
    check(!other,"other digits showed after the person there had agreed");
    check(!phone.window.lookout()->found().isEmpty(),"what was found is forgotten during a session");
    host.stop();check(until(10000,[&]{return !shown<Viewer>() && phone.window.isVisible();}),"the session did not end");
    // A computer that is saved has its card already.
    phone.press("closeProgress");
    check(phone.find<Row>("nearbyComputer"),"the computer is gone after the session");
    auto saved=computer('h',"Mine");keep({saved});
    phone.window.away(true);check(!phone.window.lookout()->findChildren<QUdpSocket *>().size(),"it looks for computers behind another app");phone.window.away(false);
    check(until(3000,[&]{return phone.names()==QStringList({"Mine"}) && !phone.find<Row>("nearbyComputer");}),"a saved computer shows twice");
    // Nor does it look on the other pages.
    phone.window.findChild<QAbstractButton *>("navSettings")->click();
    check(phone.window.lookout()->findChildren<QUdpSocket *>().isEmpty(),"it looks for computers while nobody sees the list");
}

void waking() {
    QUdpSocket ear;check(ear.bind(QHostAddress(QHostAddress::AnyIPv4),0),"a port");
    Wake::ports={ear.localPort()};
    int calls=0;const auto mac=QByteArray::fromHex("0011223344aa");
    QObject::connect(&ear,&QUdpSocket::readyRead,&ear,[&]{
        while (ear.hasPendingDatagrams()) {QByteArray data(ear.pendingDatagramSize(),0);ear.readDatagram(data.data(),data.size());calls+=data==Wake::packet(mac);}
    });
    auto asleep=computer('h',"Tower");asleep.place="127.0.0.1";asleep.cards=Wake::pack({{mac,QHostAddress("192.168.77.20"),24}});
    keep({asleep});
    const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),asleep.key);
    Phone phone;
    const auto says=[&](const char *text){return phone.card("Tower")->findChild<QLabel *>("presence")->text()==text;};
    check(until(30000,[&]{return says("Offline");}),"a computer that is off answers");
    phone.card("Tower")->click();
    check(phone.state->text()=="Waking Tower" && phone.cancel->isVisible() && phone.cancel->text()=="Stop trying","it is not called awake");
    const bool network=until(4000,[&]{return calls>0;});
    if (!network) qInfo()<<"This computer has no network to call on.";
    // Stopping is one touch, and then it is quiet.
    phone.cancel->click();check(phone.pages->currentIndex()==0 && phone.names()==QStringList({"Tower"}),"it can't be stopped");
    // The dots call it as well, without opening anything.
    calls=0;phone.more("Tower");phone.press("wakeSaved");
    check(phone.pages->currentIndex()==0 && (!network || until(4000,[&]{return calls>0;})),"the dots do not call it");
    phone.quiet();
    // It wakes up while another app is in front, where nothing goes on. Then it opens.
    check(until(30000,[&]{return says("Offline");}),"it is not off");
    phone.card("Tower")->click();QTest::qWait(300);
    phone.window.away(true);
    QByteArray came;
    Link host(&pattern,{},[](const Display &,Input){});
    QObject::connect(&host,&Link::returning,&host,[&](QByteArray who){came=who;host.acceptSaved(basics());});
    host.openSaved(Saved::port(asleep.key),secretOf('h'),Saved::publicKey(secret),RelayAccess::Disabled);
    check(!until(5000,[&]{return !came.isEmpty() || shown<Viewer>();}),"it goes on behind another app");
    phone.window.away(false);
    check(until(30000,[]{return shown<Viewer>()!=nullptr;}) && came==Saved::publicKey(secret),"the session did not open once it was awake");
    host.stop();check(until(10000,[&]{return !shown<Viewer>();}),"the session did not end");
}

void visit() {
    Circle::loopback=true;Circle::mostCalls=100;
    QSettings().setValue("publicRelays",false);
    auto office=computer('h',"Office PC");office.place="127.0.0.1";keep({office});
    const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),office.key);
    Phone phone;
    phone.press("openDevices");
    Device tablet("tablet",{});
    takeIn(phone,tablet);phone.press("shareList");
    check(until(15000,[&]{return tablet.sees()==QStringList({"Office PC"}) && phone.window.devicesOfMine()->wanting(office.key).size()==1;}),"the other device does not ask to be brought along");
    back(&phone.window);
    // A computer that lets this phone bring its other devices.
    const QList<Wake::Card> cards{{QByteArray::fromHex("0011223344bb"),QHostAddress("192.168.77.20"),24}};
    Link host(&pattern,{},[](const Display &,Input){});
    host.cardSource=[&]{return cards;};
    QByteArray brought;QString who;QList<QByteArray> chat;int picture=0;
    QObject::connect(&host,&Link::returning,&host,[&](QByteArray){auto cfg=basics();cfg.options.tools=Chat|Clipboard|Recording;host.acceptSaved(cfg);});
    QObject::connect(&host,&Link::started,&host,[&]{host.letBring(true);});
    QObject::connect(&host,&Link::bringRequested,&host,[&](const QByteArray &key,const QString &name){brought=key;who=name;host.answerBrought(key,true);});
    QObject::connect(&host,&Link::toolReceived,&host,[&](const QByteArray &data){chat.append(data);host.toolConsumed();});
    QObject::connect(&host,&Link::pictureChanged,&host,[&](Mode,int height,int){picture=height;});
    host.openSaved(Saved::port(office.key),secretOf('h'),Saved::publicKey(secret),RelayAccess::Disabled);
    check(until(30000,[&]{return phone.card("Office PC")->findChild<QLabel *>("presence")->text()=="Online";}),"the computer is not online");
    phone.card("Office PC")->click();
    check(until(20000,[]{return shown<Viewer>()!=nullptr;}),"no session");
    auto *viewer=shown<Viewer>();
    check(until(8000,[&]{return !Saved::devices(false)[0].cards.isEmpty();}) && Saved::devices(false)[0].cards==Wake::pack(cards),"it does not keep how to wake the computer");
    check(until(8000,[&]{return brought==tablet.circle->keyFor(office.key);}) && who==phone.window.devicesOfMine()->others()[0].name,"the other device was not brought along");
    check(until(10000,[&]{return !tablet.own.isEmpty();}) && tablet.own[0].key==office.key,"the other device does not hear that it may come in");
    // "No more recording" ends that alone, and the person here reads it.
    auto *tools=[]{for (auto *w:QApplication::topLevelWidgets()) if (auto *t=qobject_cast<Collaboration *>(w)) return t;return static_cast<Collaboration *>(nullptr);}();
    check(tools && until(8000,[&]{return tools->enabled() && chat.contains(QByteArray(1,char(Recording))+"2");}),"the host does not hear that recording can end by itself");
    QString said;QObject::connect(tools,&Collaboration::notice,&phone.window,[&](const QString &text){said=text;});
    host.withdrawRecording();
    check(until(5000,[&]{return said=="The other computer no longer allows recording.";}) && tools->enabled(),"the end of recording is not told, or took the other tools along");
    // The menu of the session offers the picture within the limits of the host, and following the pointer.
    auto *menu=viewer->findChild<SessionMenu *>();
    // What a menu in a menu offers shows one event later.
    const auto row=[&](const char *name){
        QAbstractButton *found=nullptr;
        until(2000,[&]{for (auto *b:menu->findChildren<QAbstractButton *>(name)) if (b->isVisible()) found=b;return found!=nullptr;});
        if (!found) throw std::runtime_error(std::string("not in the menu: ")+name);
        return found;
    };
    menu->open(false);
    check(until(5000,[&]{return menu->findChild<QPushButton *>("picture")->isVisible();}),"the picture can't be chosen");
    row("picture")->click();
    row("mode3");
    bool more=false;for (auto *b:menu->findChildren<QAbstractButton *>()) more|=b->isVisible() && b->objectName()=="mbps50";
    check(!more && row("mbps40")->isVisible(),"more speed than the host allows");
    row("height540")->click();
    check(until(8000,[&]{return picture==540;}) && !menu->isOpen(),"a smaller picture was not chosen");
    menu->open(false);row("displays")->click();row("followMenu")->click();row("follow1")->click();
    check(QSettings().value("followDisplay").toInt()==1,"following the pointer can't be chosen");
    host.stop();check(until(10000,[&]{return !shown<Viewer>();}),"the session did not end");
}
// The new pages as pictures, for a look at them.
void shots(const QString &folder) {
    QDir().mkpath(folder);
    Circle::loopback=true;QSettings().setValue("publicRelays",false);
    const auto desktop=[](QColor from,QColor to,QColor window){
        QImage i(1920,1200,QImage::Format_RGB32);QPainter g(&i);QLinearGradient sky(0,0,1200,1200);sky.setColorAt(0,from);sky.setColorAt(1,to);g.fillRect(i.rect(),sky);
        g.fillRect(QRect(0,1140,1920,60),QColor(16,20,28));g.fillRect(QRect(180,150,1080,760),window);g.fillRect(QRect(180,150,1080,56),window.darker(112));
        for (int y=0;y<13;++y) g.fillRect(QRect(240,250+y*46,300+(y*197)%560,14),QColor(120,130,150));
        g.end();return i;
    };
    {
        Phone phone;QTest::qWait(300);
        phone.window.grab().save(folder+"/welcome.png");
    }
    keep({computer('7',"Tower"),computer('6',"Render box"),computer('5',"Kitchen iMac"),computer('4',"Home server"),computer('3',"Studio PC"),computer('2',"MacBook Pro"),computer('1',"DESKTOP-4F7K2QA")});
    const auto noted=[](char c,const Mark &m){Mark::set(keyOf(c),m);};
    noted('1',{"Office PC","Work",{"windows"},true});noted('2',{{},"Work",{"travel"},true});noted('6',{{},"Work",{"linux","build","render farm","second floor"}});
    noted('4',{{},"Home",{"linux"},true});noted('5',{{},"Home",{}});
    for (const auto &[c,host,from,to]:{std::tuple('1',KeyboardHost::Windows,QColor(30,84,120),QColor(190,120,90)),std::tuple('2',KeyboardHost::Apple,QColor(96,40,72),QColor(36,20,60)),
                                       std::tuple('4',KeyboardHost::X11,QColor(20,70,60),QColor(10,30,40))}) {
        LastSeen::used(keyOf(c),host);LastSeen::keep(keyOf(c),[image=desktop(from,to,c=='1'?QColor(250,250,252):QColor(30,30,36))]{return image;});
    }
    QTest::qWait(800);
    Phone phone;
    const auto states=[&]{int n=0;for (auto *c:phone.cards()) c->setState(++n%4==3?Presence::Offline:Presence::Online);};
    const auto keepIt=[&](const QString &name){QTest::qWait(350);states();QApplication::processEvents();phone.window.grab().save(folder+"/"+name+".png");};
    const auto scroll=[&](int part){auto *b=qobject_cast<QScrollArea *>(phone.page())->verticalScrollBar();b->setValue(b->maximum()*part/2);};
    const QSize tall(412,892),wide(892,412),small(320,568);
    const auto pages=[&](const QString &theme) {
        phone.window.resize(tall);keepIt("list"+theme);scroll(1);keepIt("list-middle"+theme);scroll(2);keepIt("list-end"+theme);scroll(0);
        phone.more("Office PC");keepIt("dots"+theme);phone.press("groupSaved");keepIt("group"+theme);phone.press("newGroup");keepIt("new-group"+theme);back(&phone.window);phone.quiet();
        phone.more("Office PC");phone.press("tagsSaved");keepIt("tags"+theme);back(&phone.window);phone.quiet();
        phone.more("Office PC");phone.press("renameSaved");keepIt("rename"+theme);back(&phone.window);phone.quiet();
        phone.press("openDevices");keepIt("devices"+theme);
    };
    pages({});phone.press("inviteDevice");keepIt("devices-code");back(&phone.window);back(&phone.window);
    phone.window.resize(wide);keepIt("list-wide");phone.more("Office PC");keepIt("dots-wide");back(&phone.window);phone.quiet();
    phone.window.resize(small);keepIt("list-small");phone.press("openDevices");keepIt("devices-small");phone.press("inviteDevice");keepIt("devices-code-small");back(&phone.window);back(&phone.window);
    phone.window.resize(tall);
    auto *search=phone.list->findChild<QLineEdit *>("computerSearch");
    search->setText("lin");keepIt("search");search->setText("xyz");keepIt("search-nothing");search->clear();
    phone.list->findChild<QPushButton *>("tagChip")->click();keepIt("favorites");phone.list->findChild<QPushButton *>("tagChip")->click();
    // Another device, and a computer on this network.
    Device laptop("laptop",{computer('8',"Attic"),computer('9',"Mac mini")});
    phone.press("openDevices");takeIn(phone,laptop);keepIt("devices-question");phone.press("shareList");keepIt("devices-done");
    phone.press("otherDevice");keepIt("device");phone.press("removeDevice");keepIt("device-remove");back(&phone.window);phone.quiet();back(&phone.window);
    {QUdpSocket free;free.bind(QHostAddress(QHostAddress::AnyIPv4),0);Nearby::port=free.localPort();}
    Reception porch;porch.setPlace(QHostAddress(QHostAddress::AnyIPv4),freePort());
    Reception::House house;house.local=keyOf('h');house.asks=true;porch.update(house);
    NearbyDesk desk;desk.update(house.local,{},porch.port());
    phone.window.lookout()->stop();phone.window.lookout()->self=true;phone.window.lookout()->start();
    until(4000,[&]{return phone.find<Row>("nearbyComputer")!=nullptr;});
    scroll(2);keepIt("nearby");QTest::qWait(300);
    phone.press("nearbyComputer");until(8000,[&]{return phone.state->text().startsWith("Now choose");});keepIt("nearby-digits");back(&phone.window);
    phone.window.findChild<QAbstractButton *>("navSettings")->click();scroll(1);keepIt("settings");
    phone.window.findChild<QAbstractButton *>("navComputers")->click();
    // News about a device, and the question after a code that leads to someone's list.
    emit phone.window.devicesOfMine()->appeared("Old laptop","MacBook Pro");keepIt("news");
    phone.window.findChild<QPushButton *>("closeNews")->click();
    phone.window.devicesOfMine()->remove(laptop.circle->self());
    phone.press("openDevices");phone.window.findChild<DevicesPage *>()->offer("fluxdesk-devices:1:x:x:x");keepIt("devices-agree");back(&phone.window);back(&phone.window);
    ui::setDarkMode(true);QTest::qWait(300);pages("-dark");
}
void other(int seconds) {
    const auto say=[](const QString &text){std::cout<<text.toStdString()<<std::endl;};
    Link host(&pattern,{},[](const Display &,Input){});
    Reception porch;porch.setPlace(QHostAddress(QHostAddress::AnyIPv4),0);
    quint64 question=0;
    QObject::connect(&porch,&Reception::asked,&porch,[&](const Reception::Question &q){
        say(QString("Asked by %1 at %2, digits %3").arg(q.name,q.address,q.digits));question=q.id;
        QTimer::singleShot(8000,&host,[&]{host.hostInternet(basics());});
    });
    QObject::connect(&porch,&Reception::withdrawn,&porch,[&]{say("The question was taken back");question=0;});
    QObject::connect(&host,&Link::invitation,&porch,[&](const QString &text){if (question) porch.give(question,text);});
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::started,&host,[&]{say("The session is there");});
    QObject::connect(&host,&Link::finished,&host,[&](const QString &why){say("The session ended. "+why);});
    Reception::House house;house.local=keyOf('h');house.asks=true;porch.update(house);
    NearbyDesk desk;desk.update(house.local,{},porch.port());
    say(QString("Can be found: %1").arg(desk.open() && porch.listening()?"yes":"no"));

    Mark m;m.name="Attic server";m.group="Home";m.tags={"linux"};m.favorite=true;Mark::set(keyOf('8'),m);
    Device mine("trial",{computer('8',"Attic"),computer('9',"Mac mini")});
    CodeDesk code(RelayAccess::Disabled);
    QObject::connect(mine.circle.get(),&Circle::invited,&code,&CodeDesk::offer);
    QObject::connect(mine.circle.get(),&Circle::asks,&code,[&](const QByteArray &key,const QString &name){
        say(name+" would like the list");QTimer::singleShot(3000,&code,[&,key]{mine.circle->admit(key);say("It has the list now");});
    });
    QObject::connect(mine.circle.get(),&Circle::listChanged,&code,[&]{say("Its computers: "+mine.sees().join(", "));});
    mine.circle->invite();
    say("Code of the list: "+Code::grouped(code.code()));
    QTest::qWait(seconds*1000);
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    const auto words=app.arguments();
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("PhoneListTest"+QString::number(app.applicationPid()));
    app.setQuitOnLastWindowClosed(false);
    qputenv("FLUXDESK_PUBLIC_RELAYS","0");
    styleApp();
    int result=0;
    try {
        if (words.contains("--shots")) shots(words.last());
        else if (words.contains("--other")) other(qMax(60,words.last().toInt()));
        else if (words.contains("--list")) list();
        else if (words.contains("--devices")) devices();
        else if (words.contains("--typed")) typed();
        else if (words.contains("--nearby")) nearby();
        else if (words.contains("--waking")) waking();
        else if (words.contains("--visit")) visit();
        else result=2;
    } catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    // Only what this run made: its own name is in the path.
    for (const auto where:{QStandardPaths::AppDataLocation,QStandardPaths::AppLocalDataLocation})
        if (const auto data=QStandardPaths::writableLocation(where);data.contains(app.applicationName())) QDir(data).removeRecursively();
    return result;
}
