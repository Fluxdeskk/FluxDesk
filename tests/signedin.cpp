// Whose screen of a Windows PC a saved device sees, where several people are
// signed in: what the service decides, who hears which names, the messages
// with malformed ones, and the choice in the viewer's menu. Real connections
// on this computer with made-up people. Nothing here changes a session.
#include "halls.h"
#include "home.h"
#include "hostcontrol.h"
#include "saveddevices.h"
#include "signedin.h"
#include "viewingsession.h"
#include "../packaging/serviceplace.h"
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace flux {struct SignedInTest;} // A friend is not enough of a declaration for GCC.
using namespace flux;
namespace W=HostWire;
using fluxservice::Place;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(2);
    }
    return true;
}
// Which screen the service serves. 1 is at the computer, 2 and 3 are over Remote Desktop.
void place() {
    const std::wstring device(64,L'a');
    {
        Place p;
        check(p.settle(1,false,false,0)==1 && p.settle(4,false,false,1000)==4 && p.settle(Place::nowhere,false,false,2000)==Place::nowhere,"without a choice it follows the computer");
        check(!p.choose(0,device,0) && !p.choose(Place::nowhere,device,0) && !p.choose(2,L"",0) && p.chosen()==Place::nowhere,"it took a choice that is none");
    }
    {
        // Someone visits, chooses, comes back there and stays as long as they like.
        Place p;
        p.visited(true,0);
        check(p.choose(2,device,10000) && p.device()==device && p.settle(1,true,true,10000)==2,"it does not go where someone chose");
        p.visited(false,11000);
        check(p.settle(1,true,true,12000)==2,"it goes back before the visitor is there again");
        p.visited(true,14000);
        check(p.settle(1,true,true,14000+10*Place::patience)==2,"a long visit ends by itself");
        // The computer's own screen changes meanwhile, which does not matter here.
        check(p.settle(5,true,true,15000)==2 && p.settle(Place::nowhere,true,true,15000)==2,"it follows the computer although someone chose");
        // The visit is over. It waits two minutes, also if its process starts again and again.
        const uint64_t end=5000000;
        p.visited(false,end);
        for (int i=1;i<12;++i) {
            p.visited(false,end+i*10000);
            check(p.settle(1,true,true,end+i*10000)==2,"it does not wait for the visitor");
        }
        check(p.settle(1,true,true,end+Place::patience-1)==2 && p.settle(1,true,true,end+Place::patience)==1,"it stays in the session of someone else");
        check(p.chosen()==Place::nowhere && p.device().empty() && p.settle(1,true,true,end+Place::patience+1)==1,"it went back only once");
    }
    {
        // Nobody comes back after the choice.
        Place p;
        p.choose(2,device,1000);
        check(p.settle(1,true,true,1000+Place::patience-1)==2 && p.settle(1,true,true,1000+Place::patience)==1,"it waits forever for whoever chose");
    }
    // The session ends or leaves its screen, or whoever chose may no longer do so. It never returns by itself.
    for (const bool active:{false,true}) {
        Place p;
        p.visited(true,0);p.choose(3,device,0);
        check(p.settle(1,true,true,1000)==3 && p.settle(1,active,!active,2000)==1,"it stays where it may not be");
        check(p.settle(1,true,true,3000)==1 && p.settle(3,true,true,4000)==3,"it returns by itself");
    }
    {
        // That person sits down at the computer. From then on it follows the computer as always.
        Place p;
        p.visited(true,0);p.choose(2,device,0);
        check(p.settle(2,true,true,1000)==2 && p.chosen()==Place::nowhere && p.settle(4,true,true,2000)==4,"it does not follow the computer again");
        p.choose(2,device,3000);p.back();
        check(p.settle(1,true,true,3000)==1,"it cannot be called back");
        // Another choice takes the place of the first one, and its time.
        p.visited(false,4000);p.choose(2,device,4000);p.choose(3,std::wstring(64,L'b'),4000+Place::patience-1);
        check(p.settle(1,true,true,4000+Place::patience+1)==3 && p.device()==std::wstring(64,L'b'),"the second choice does not count");
    }
    qInfo()<<"The service: goes there, waits, comes back after each way it can end, and follows the computer otherwise";
}
const QList<Sessions::Found> &office() {
    static const QList<Sessions::Found> all{{0,"","",false},{1,"anna","PC",true},{2,"ben","OFFICE",true},{3,"carla","PC",false},{4,"ben","PC",false},{65536,"","",false},{65537,"","",false}};
    return all;
}
void lists() {
    const auto names=[](const QVector<SignedIn> &people){QStringList all;for (const auto &p:people) all.append(p.name);return all.join(' ');};
    auto people=Sessions::listed(office(),1,1,true);
    check(names(people)=="anna OFFICE\\ben carla PC\\ben","the people who are signed in, or their order");
    check(people[0].screen && people[0].active && people[0].shown && !people[0].asksPassword(),"who is at the computer");
    check(!people[1].screen && people[1].active && people[1].elsewhere() && !people[1].asksPassword(),"who is there over Remote Desktop");
    check(!people[2].active && people[2].asksPassword() && !people[2].elsewhere(),"who is on no screen");
    // Who may only watch could type no password.
    check(names(Sessions::listed(office(),1,2,false))=="anna OFFICE\\ben" && Sessions::listed(office(),1,2,false)[1].shown,"someone who watches is offered a sign-in");
    // Nobody at the computer: its sign-in screen can be chosen, and says no name.
    people=Sessions::listed({{0,"","",false},{2,"ben","PC",true},{7,"","",false}},7,2,true);
    check(people.size()==2 && people[0].screen && people[0].name.isEmpty() && people[0].active && Sessions::describe(people[0])=="Sign-in screen" && people[1].shown,"the sign-in screen is missing");
    // Windows is changing the screen, and says something odd.
    check(names(Sessions::listed(office(),0xffffffff,2,true))=="OFFICE\\ben anna carla PC\\ben","nobody at the computer for a moment");
    people=Sessions::listed({{1,QString("a\nb")+QChar(0x202e)+"c","",true},{2,QString(300,QChar(0x20ac)),"",true},{3,QString(QChar(7)),"",true}},1,1,true);
    check(people.size()==2 && people[0].name=="a bc" && people[1].name==QString(21,QChar(0x20ac)),"a name that is none, or a long one");
    QList<Sessions::Found> crowd;
    for (quint32 i=1;i<=60;++i) crowd.append({i,QString("person %1").arg(i),"",i%2==0});
    people=Sessions::listed(crowd,59,57,true);
    check(people.size()==Sessions::most && people[0].id==59 && people[1].id==57 && Sessions::together(people),"too many, or without the ones that count");
    // What follows from a choice.
    const auto all=Sessions::listed(office(),1,1,true);
    const auto is=[&](Sessions::Plan p,Sessions::Answer answer,Sessions::Step step=Sessions::Step::Nothing){return p.answer==answer && p.step==step;};
    check(is(Sessions::plan(all,2,true,true,1),Sessions::Moves,Sessions::Step::Session),"someone over Remote Desktop");
    check(is(Sessions::plan(all,3,true,true,1),Sessions::Moves,Sessions::Step::SignIn),"someone on no screen has to sign in");
    check(is(Sessions::plan(all,1,true,true,1),Sessions::Here) && is(Sessions::plan(all,9,true,true,1),Sessions::Gone) && is(Sessions::plan(all,0,true,true,1),Sessions::Gone),"what is there already, or no longer");
    check(is(Sessions::plan(all,2,false,true,1),Sessions::Refused) && is(Sessions::plan(all,9,false,true,1),Sessions::Refused),"someone who may not choose got an answer about others");
    check(is(Sessions::plan(all,3,true,false,1),Sessions::Refused) && is(Sessions::plan(all,2,true,false,1),Sessions::Moves,Sessions::Step::Session),"someone who watches");
    check(is(Sessions::plan(all,2,true,true,2),Sessions::Others) && is(Sessions::plan(all,3,true,true,2),Sessions::Others),"others who are connected would move too");
    const auto there=Sessions::listed(office(),1,2,true);
    check(is(Sessions::plan(there,1,true,true,1),Sessions::Moves,Sessions::Step::Screen),"back to the computer");
    // At the sign-in screen already, there is nothing to change.
    const auto waiting=Sessions::listed({{3,"carla","PC",false},{7,"","",false}},7,7,true);
    check(is(Sessions::plan(waiting,3,true,true,1),Sessions::Here) && Sessions::answerText(Sessions::Here,waiting[1]).contains("carla"),"the sign-in screen shows already");
    for (int a=Sessions::Moves;a<=Sessions::Failed;++a) check(!Sessions::answerText(quint8(a),all[2]).isEmpty(),"an answer without words");
    check(Sessions::describe(all[2]).contains("password of carla") && !Sessions::describe(all[1]).contains("password"),"the menu does not say who has to sign in");
    qInfo()<<"Lists: order, names, limits and what follows from each choice";
}
QByteArray entry(quint32 id,int flags,const QByteArray &name,int size=-1) {
    QByteArray b;
    b.append(char(id>>24)).append(char(id>>16)).append(char(id>>8)).append(char(id)).append(char(flags)).append(char(size<0?name.size():size));
    return b+name;
}
QByteArray head(int part,int parts) {return QByteArray(1,char(W::Sessions)).append('\0').append(char(part)).append(char(parts));}
void wire() {
    const auto whole=[](const QList<QByteArray> &parts) {
        QVector<SignedIn> all;
        for (int i=0;i<parts.size();++i) {
            const auto p=Sessions::readPart(parts[i]);
            check(parts[i].size()<=128 && p && p->part==i && p->parts==parts.size(),"a part of a list does not read back");
            all+=p->people;
        }
        return all;
    };
    const auto people=Sessions::listed(office(),1,2,true);
    check(whole(Sessions::pack(people))==people && Sessions::pack(people).size()==1,"a list does not read back");
    check(whole(Sessions::pack({})).isEmpty() && Sessions::pack({}).size()==1,"an empty list");
    QVector<SignedIn> long_;
    for (quint32 i=1;i<=32;++i) long_.append({i,QString("%1").arg(i,2,10,QChar('0'))+QString(62,'n'),i==1,i<9,i==2});
    check(Sessions::pack(long_).size()==32 && whole(Sessions::pack(long_))==long_,"the longest list does not read back");
    check(Sessions::pack({{2,"ben",false,true,false}}).first()==head(0,1)+entry(2,2,"ben"),"the bytes of a list changed");
    const auto one=head(0,1);
    const QList<QByteArray> bad{{},QByteArray(1,char(W::Sessions)),one.left(3),head(0,0),head(1,1),head(0,33),head(5,3),head(0,2),"\x0e"+one.mid(1)+entry(2,2,"ben"),
        QByteArray(one).replace(1,1,"\x02")+entry(2,2,"ben"),one+entry(2,2,"ben").chopped(1),one+entry(2,2,"ben")+'x',one+entry(0,2,"ben"),one+entry(2,8,"ben"),one+entry(2,2,"ben",9),
        one+entry(2,2,""),one+entry(2,2,QByteArray(65,'n')),one+entry(2,2,"b\nn"),one+entry(2,2,"b\xffn"),one+entry(2,2,"b\xe2\x80\xaen"),one+entry(2,2,"b\xc3"),
        one+entry(2,2,"ben")+entry(2,2,"anna"),one+entry(2,3,"ben")+entry(3,3,"anna"),one+entry(2,6,"ben")+entry(3,6,"anna"),one+entry(2,2,QByteArray(60,'n'))+entry(3,2,QByteArray(60,'n'))};
    for (int i=0;i<bad.size();++i) {
        if (Sessions::readPart(bad[i])) qWarning()<<"read"<<i<<bad[i].toHex();
        check(!Sessions::readPart(bad[i]),"a malformed list was read");
    }
    check(Sessions::readWish(Sessions::wish(0))==0u && Sessions::readWish(Sessions::wish(0x01020304))==0x01020304u && Sessions::wish(2)==QByteArray("\x1b\0\0\0\2",5),"a wish does not read back");
    for (const auto &b:{QByteArray(),QByteArray("\x1b\0",2),QByteArray("\x1b\0\0\0\0",5),QByteArray("\x1b\0\0\0\2\0",6),QByteArray("\x1c\0\0\0\2",5)}) check(!Sessions::readWish(b),"a malformed wish was read");
    qInfo()<<"Messages: lists of every length, wishes and malformed ones";
}
struct Still final : Capture {
    QImage image;
    int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,90,160));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> still(const flux::Display &d,int,Sound) {return std::make_unique<Still>(d);}
QByteArray secretOf(char c) {return QByteArray(32,c);}
// As the session menu is now. What it opened before stays its child.
void refill(QMenu &menu,ViewingSession &session) {
    qDeleteAll(menu.findChildren<QMenu *>(Qt::FindDirectChildrenOnly));
    menu.clear();
    emit session.windows().first()->sessionsRequested(&menu);
}
// A saved device, or someone with an invitation, and its windows.
struct Visit {
    Link host{&still,{},[](const flux::Display &,Input){}};
    Link viewer;
    ViewingSession session{&viewer,"Local",nullptr};
    QList<QVector<SignedIn>> told;
    QList<quint32> chosen;
    QList<int> answers;
    bool live=false,ended=false;
    Abilities shared=0;
    explicit Visit(bool saved=true,Abilities viewers=~Abilities(0),bool asks=true) {
        viewer.limitAbilities(viewers);
        session.sessionsAsked=!asks;
        QObject::connect(&host,&Link::sessionChosen,&host,[this](quint32 id){chosen.append(id);});
        QObject::connect(&viewer,&Link::signedInTold,&viewer,[this](const QVector<SignedIn> &people){told.append(people);});
        QObject::connect(&viewer,&Link::sessionAnswered,&viewer,[this](int a){answers.append(a);});
        QObject::connect(&viewer,&Link::started,&session,[this](Config c){session.start(c,1);live=true;});
        QObject::connect(&viewer,&Link::finished,&viewer,[this]{ended=true;});
        QObject::connect(&viewer,&Link::abilitiesChanged,&viewer,[this](Abilities now){shared=now;});
        Config cfg;
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.mbps=40;cfg.control=true;cfg.relays=RelayAccess::Disabled;
        cfg.screens={{"one","One",{0,0,640,360},{640,360}}};
        if (saved) {
            QObject::connect(&host,&Link::returning,&host,[this,cfg]{host.acceptSaved(cfg);});
            const auto mine=Saved::publicKey(secretOf('s'));
            host.openSaved(Saved::port(mine),secretOf('s'),Saved::publicKey(secretOf('w')),RelayAccess::Disabled);
            viewer.openSaved(0,secretOf('w'),mine,RelayAccess::Disabled,{QHostAddress::LocalHost});
        } else {
            QObject::connect(&host,&Link::pending,&host,&Link::approve);
            QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
            host.host(cfg,QHostAddress::LocalHost,0);
        }
        check(until(30000,[this]{return live && shared;}),"no session");
    }
    QMenu menu;
    QMenu *people() {
        refill(menu,session);
        return menu.findChild<QMenu *>("windowsSessions");
    }
    ~Visit() {viewer.stop();host.stop();}
};
QDialog *dialog() {
    for (auto *w:QApplication::topLevelWidgets()) {
        if (w->objectName()=="sessionsDialog" && w->isVisible()) return qobject_cast<QDialog *>(w);
        if (auto *d=w->findChild<QDialog *>("sessionsDialog");d && d->isVisible()) return d;
    }
    return nullptr;
}
void visits() {
    const auto people=Sessions::listed(office(),1,1,true);
    {
        // Without the permission there is no list, no name and no choice.
        Visit v;
        v.viewer.requestSession(2);
        check(!until(1500,[&]{return !v.told.isEmpty() || !v.chosen.isEmpty() || v.ended;}) && !(v.shared&OtherSessions) && !v.people(),"someone who may not choose heard of others");
        // It comes during the visit, with a question right away as there is someone else.
        v.host.offerPeople(people);
        check(until(5000,[&]{return v.told.size()==1 && (v.shared&OtherSessions);}) && v.told[0]==people,"the list does not arrive");
        check(until(3000,[]{return dialog();}),"nobody asks whose screen to see");
        auto choices=dialog()->findChildren<QRadioButton *>("sessionChoice");
        check(choices.size()==4 && choices[0]->isChecked() && choices[2]->accessibleName().contains("password of carla"),"the question shows something else");
        // One of them at a time, though each is in a row of its own.
        choices[1]->setChecked(true);
        check(!choices[0]->isChecked(),"two people are chosen at the same time");
        choices[0]->setChecked(true);
        // The one that is there already changes nothing.
        dialog()->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        check(!until(700,[&]{return !v.chosen.isEmpty();}),"staying was a choice");
        // The same list again is no news. Another one is, and asks nothing anymore.
        v.host.offerPeople(people);
        auto next=people;next.removeAt(1);
        v.host.offerPeople(next);
        check(until(5000,[&]{return v.told.size()==2;}) && v.told[1]==next && !until(700,[]{return dialog();}),"news of the list, or a question that comes twice");
        // The menu.
        v.host.offerPeople(people);
        check(until(5000,[&]{return v.told.size()==3;}),"the list does not change back");
        auto *m=v.people();
        check(m && m->actions().size()==4 && m->actions()[0]->isChecked() && !m->actions()[0]->isEnabled() && m->actions()[1]->text().contains("OFFICE\\ben"),"the menu shows something else");
        m->actions()[1]->trigger();
        check(until(5000,[&]{return v.chosen==QList<quint32>{2};}),"the choice does not arrive");
        v.host.answerSession(Sessions::Moves);
        check(until(5000,[&]{return v.answers==QList<int>{Sessions::Moves} && v.session.movingOn;}),"the viewer does not hear that it moves");
        v.host.answerSession(Sessions::Failed);
        check(until(5000,[&]{return v.answers.size()==2 && !v.session.movingOn;}),"the viewer does not hear that it stays");
        // A flood of choices is one.
        until(600,[]{return false;});
        for (int i=0;i<100;++i) v.viewer.requestSession(3);
        check(!until(1000,[&]{return v.chosen.size()>2 || v.ended;}) && v.chosen.size()==2,"every message is a choice, or too many end the session");
        // The permission ends. The viewer forgets every name, and a choice on its way is no error.
        v.host.offerPeople(std::nullopt);
        v.viewer.requestSession(2);
        check(until(5000,[&]{return !(v.shared&OtherSessions) && v.told.last().isEmpty();}) && !v.people(),"the viewer keeps the names");
        v.viewer.requestSession(2);
        check(!until(700,[&]{return v.chosen.size()>2 || v.ended;}),"a choice counts although it may not");
    }
    {
        // As it comes back after a choice, nothing asks again. Control that is taken away ends the choice as well.
        Visit v(true,~Abilities(0),false);
        v.host.offerPeople(Sessions::listed(office(),1,2,true));
        check(until(5000,[&]{return v.told.size()==1;}) && !until(700,[]{return dialog();}) && v.people(),"a session that comes back asks again");
        v.host.withdrawRequests();
        check(until(5000,[&]{return !(v.shared&OtherSessions) && v.told.last().isEmpty();}),"the choice outlives what the host took back");
    }
    {
        // One person alone is no choice, and somebody on no screen no reason to ask.
        Visit v;
        v.host.offerPeople(Sessions::listed({{1,"anna","PC",true}},1,1,true));
        check(until(5000,[&]{return v.told.size()==1;}) && !v.people() && !until(500,[]{return dialog();}),"one person alone is a choice");
    }
    for (const int who:{0,1}) {
        // An earlier viewer, and someone with an invitation, never hear of it.
        Visit v(who==0,who?~Abilities(0):~Abilities(OtherSessions));
        v.host.offerPeople(people);
        v.viewer.requestSession(2);
        check(!until(1500,[&]{return !v.told.isEmpty() || !v.chosen.isEmpty() || v.ended;}) && !v.people(),"someone else heard who is signed in");
    }
    qInfo()<<"Visits: nothing without the permission, the question at the start, the menu, a choice, floods, and the permission that ends";
}
// A PC where Windows is made up. What the service and its process decide is the real thing, and so is the door.
struct Pc {
    const QByteArray secret=QByteArray(32,'x'),viewer;
    Place service;
    QList<Sessions::Found> people=office();
    quint32 screen=1,shown=0;
    bool allowed=true,live=false;
    int starts=0;
    uint64_t now=0;
    std::unique_ptr<Halls> halls;
    QPointer<Link> visit;
    QObject here;
    explicit Pc(QByteArray key):viewer(std::move(key)) {start();}
    ~Pc() {if (visit) {visit->disconnect(&here);visit->stop();delete visit;}}
    quint32 place() {
        const bool active=std::any_of(people.begin(),people.end(),[&](const Sessions::Found &f){return f.id==service.chosen() && f.active;});
        return service.settle(screen,active,allowed,now);
    }
    // The service starts its process on that screen.
    void start() {
        ++starts;shown=place();
        halls=std::make_unique<Halls>();
        QObject::connect(halls.get(),&Halls::arrived,&here,[this](int way,quint64 who,const QByteArray &key){
            if (visit) return Link::turnAway(who,true);
            auto *l=new Link(&still,{},[](const flux::Display &,Input){});
            visit=l;halls->enter(way,l);
            QObject::connect(l,&Link::returning,&here,[l]{
                Config cfg;
                cfg.mode=Mode::Weave;cfg.fps=20;cfg.control=true;cfg.unattended=true;cfg.relays=RelayAccess::Disabled;
                cfg.screens={{"one","One",{0,0,640,360},{640,360}}};
                l->acceptSaved(cfg);
            });
            QObject::connect(l,&Link::started,&here,[this,l]{live=true;service.visited(true,now);if (allowed) l->offerPeople(Sessions::listed(people,screen,shown,true));});
            QObject::connect(l,&Link::sessionChosen,&here,[this,l](quint32 id){choose(l,id);});
            QObject::connect(l,&Link::finished,&here,[this,l]{live=false;service.visited(false,now);if (visit==l) visit.clear();l->deleteLater();});
            l->adoptSaved(who,key);
        });
        check(halls->use(0,true,viewer,RelayAccess::Disabled,[this]{return secret;}),"the made-up PC does not listen");
    }
    void choose(Link *l,quint32 id) {
        const auto plan=Sessions::plan(Sessions::listed(people,screen,shown,true),id,allowed,true,1);
        l->answerSession(plan.answer);
        if (plan.step==Sessions::Step::Nothing) return;
        QTimer::singleShot(300,&here,[this,id,step=plan.step]{
            if (step==Sessions::Step::Session) check(service.choose(id,std::wstring(64,L'a'),now),"the service does not take the choice");
            else service.back();
            // Whoever was at the computer keeps their programs, and the sign-in screen has a session of its own.
            if (step==Sessions::Step::SignIn) sit(9,"");
            settle();
        });
    }
    // This one is at the computer from now on.
    void sit(quint32 id,const QString &name) {
        people.removeIf([](const Sessions::Found &f){return f.id==9;});
        for (auto &f:people) if (f.id==screen || f.id==id) f.active=f.id==id;
        if (std::none_of(people.begin(),people.end(),[id](const Sessions::Found &f){return f.id==id;})) people.append({id,name,"",false});
        screen=id;
    }
    // The service looks where its process belongs.
    void settle() {
        if (place()==shown) return;
        if (visit) visit->leave();
        halls->close(true);
        QTimer::singleShot(400,&here,[this]{start();});
    }
};
}
struct flux::SignedInTest {
    static void wholeWay() {
        const auto id=Saved::publicKey(QByteArray(32,'x'));
        Pc pc(Saved::publicKey(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),id)));
        Saved::Device there;there.name="Office PC";there.key=id;there.local=true;there.place="127.0.0.1";
        check(Saved::save(there,false),"could not save the computer");
        Home home;home.show();
        home.openComputer(there);
        const auto open=[&]{return home.sessions.size()==1 && pc.live && !home.comeback;};
        const auto shows=[&](quint32 session,int starts,const char *why) {
            const bool came=until(30000,[&]{return pc.starts==starts && open() && pc.shown==session;});
            if (!came) qWarning()<<"starts"<<pc.starts<<"shown"<<pc.shown<<"sessions"<<home.sessions.size()<<"live"<<pc.live;
            check(came,why);
        };
        QMenu menu;
        const auto entry=[&](quint32 session)->QAction * {
            refill(menu,*home.sessions.first());
            return menu.findChild<QAction *>(QString("windowsSession%1").arg(session));
        };
        const auto known=[&](quint32 session){check(until(5000,[&]{auto *a=entry(session);return a && a->isChecked();}),"the menu does not say whose screen it is");};
        shows(1,1,"the session does not open");
        // The question at the start, and Ben, who is there over Remote Desktop.
        check(until(5000,[]{return dialog();}),"nobody asks whose screen to see");
        dialog()->findChildren<QRadioButton *>("sessionChoice").value(1)->setChecked(true);
        dialog()->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        check(until(15000,[&]{return home.comeback && home.comeback->moves;}),"the window does not wait for the other screen");
        shows(2,2,"it does not come back at Ben's screen");
        known(2);
        check(!until(800,[]{return dialog();}),"it asks again after the choice");
        // Carla is on no screen. She has to sign in, at the sign-in screen and with her password. As Anna is at the
        // computer, it asks before that screen takes her place.
        const auto sure=[&]()->QMessageBox * {
            auto *over=home.sessions.first()->windows().first();
            for (auto *b:over->findChildren<QMessageBox *>("confirmSignIn")) if (b->isVisible()) return b;
            return nullptr;
        };
        entry(3)->trigger();
        check(until(3000,[&]{return sure();}) && sure()->informativeText().contains("anna") && sure()->informativeText().contains("carla"),"the sign-in screen opens by a slip");
        sure()->button(QMessageBox::Cancel)->click();
        check(!until(1500,[&]{return pc.starts!=2 || !open();}) && !sure(),"no was a yes");
        entry(3)->trigger();
        check(until(3000,[&]{return sure();}),"it asks only once");
        sure()->button(QMessageBox::Yes)->click();
        shows(9,3,"the sign-in screen does not show");
        known(9);
        check(entry(3) && !entry(3)->isChecked() && entry(3)->text().contains("password of carla") && entry(1)->text().contains("password of anna"),"someone's session opened without a password");
        pc.sit(3,"carla");pc.settle();
        shows(3,4,"it does not follow Carla's sign-in");
        known(3);
        // The permission ends in the session of someone else. That is over at once, and so are the names.
        entry(2)->trigger();
        shows(2,5,"it does not go to Ben again");
        pc.allowed=false;pc.settle();
        shows(3,6,"it stays with Ben without the permission");
        check(!until(1500,[&]{return entry(2);}),"the names of others are still there");
        home.sessions.first()->end();
        check(until(8000,[&]{return home.sessions.isEmpty() && !pc.live;}),"the visit does not end");
        // Nobody is there anymore. Two minutes later the service would be at the computer again, wherever it was.
        pc.allowed=true;
        check(pc.service.choose(2,std::wstring(64,L'a'),pc.now) && pc.place()==2,"the last choice");
        pc.now+=Place::patience;
        check(pc.place()==3,"it stays after the visit");
        qInfo()<<"The whole way: the question, someone over Remote Desktop, the sign-in screen, a sign-in, and the end of the permission";
    }
};
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("SignedInTest");
    app.setQuitOnLastWindowClosed(false);
    QSslSocket::setActiveBackend("openssl");
    try {place();lists();wire();visits();SignedInTest::wholeWay();}
    catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
