// Finding computers on the local network and asking to be let in: the
// messages, damaged ones, who gets an answer, the numbers that both screens
// show and what someone in between would do to them, and from finding a
// computer to a session with two real parts of the app. Everything stays on
// this computer, with made-up displays.
#include "asking.h"
#include "guard.h"
#include "home.h"
#include "knock.h"
#include "nearby.h"
#include "parts.h"
#include "reception.h"
#include "saveddevices.h"
#include "viewingsession.h"
#include <QApplication>
#include <QButtonGroup>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QUdpSocket>
#include <stdexcept>
using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(2);
    }
    return true;
}
const QByteArray random16("0123456789abcdef"),local=Saved::publicKey(QByteArray(32,'h')),internet=Saved::publicKey(QByteArray(32,'i'));
void words() {
    const auto asked=Nearby::question(random16);
    check(asked.size()==128,"the length of a question");
    const auto told=Nearby::answer(asked,3,43133,local,internet,"Büro im Keller");
    const auto c=Nearby::read(told);
    check(c && c->name==QString::fromUtf8("Büro im Keller") && c->port==43133 && c->system==3 && c->random==random16 && c->is(local) && c->is(internet) &&
          !c->is(Saved::publicKey(QByteArray(32,'x'))) && !c->is({}),"an answer does not read back");
    // Never more than was asked, whatever the name.
    const auto longer=Nearby::answer(asked,1,50000,local,{},QString(300,QChar(0x00fc)));
    check(longer.size()<=128 && Nearby::read(longer) && !Nearby::read(longer)->is(internet),"an answer is longer than its question");
    const auto broken=[&](int at,char value){auto x=told;x[at]=value;return x;};
    for (const auto &bad:{QByteArray(),told.left(59),told+QByteArray(200,'x'),broken(0,'G'),broken(24,9),broken(25,0)}) check(!Nearby::read(bad),"a damaged answer was read");
    // A name that would mess up a line of text is no name.
    const auto odd=Nearby::read(told.left(59)+"\n\t\x1b[2J");
    check(odd && odd->name=="2J" && Nearby::read(told.left(59)+"\n\t")->name=="Computer","a name that is none");
    for (const auto &bad:{QByteArray(),asked.chopped(1),asked+'x',QByteArray(128,'x')}) check(Nearby::answer(bad,1,43133,local,{},"x").isEmpty(),"an answer to something else");
}
void numbers() {
    const Asking viewer,host,between;
    const QByteArray said("what both said before");
    const auto promise=viewer.promise();
    const auto a=viewer.finish(host.share(),viewer.share(),promise,said),b=host.finish(host.share(),viewer.share(),promise,said);
    check(a && b && a->key==b->key && a->digits==b->digits && a->digits.size()==7 && a->digits[3]==' ',"both sides get other numbers");
    check(Asking::keeps(promise,viewer.share(),viewer.opening()) && !Asking::keeps(promise,between.share(),viewer.opening()) && !Asking::keeps(promise,viewer.share(),between.opening()) &&
          !Asking::keeps({},viewer.share(),viewer.opening()),"a promise holds nothing");
    // Someone in between has a key with each side, and other numbers on each screen.
    const auto left=viewer.finish(between.share(),viewer.share(),promise,said),right=host.finish(host.share(),between.share(),between.promise(),said);
    check(left && right && left->key!=right->key && left->digits!=right->digits,"someone in between goes unnoticed");
    check(host.finish(host.share(),viewer.share(),promise,"something else")->digits!=a->digits,"what was said before does not count");
    // Points that lead to the same secret for everyone, and no points at all.
    for (const auto &bad:{QByteArray(32,0),QByteArray(1,1)+QByteArray(31,0),QByteArray(31,'x'),QByteArray(),host.share()}) check(!host.finish(host.share(),bad,promise,said),"a share that is none was taken");
}
quint16 freePort() {QTcpServer free;check(free.listen(QHostAddress::LocalHost),"a port");return free.serverPort();}
void found() {
    {QUdpSocket free;check(free.bind(QHostAddress(QHostAddress::AnyIPv4),0),"a port");Nearby::port=free.localPort();}
    NearbySearch search;search.self=true;
    search.start();
    check(!until(1500,[&]{return !search.found().isEmpty();}),"someone answers although nobody may be found");
    search.stop();
    NearbyDesk desk;desk.update(local,internet,50123);
    check(desk.open(),"nobody listens");
    search.start();
    check(until(5000,[&]{return !search.found().isEmpty();}),"the computer is not found");
    const auto c=search.found().first();
    check(c.port==50123 && c.is(local) && !c.name.isEmpty(),"what the list says");
    // Something that is no question gets no answer, and neither does an address that may not connect.
    QUdpSocket stranger;check(stranger.bind(QHostAddress(QHostAddress::LocalHost),0),"a port");
    const auto hears=[&](const QByteArray &text){
        while (stranger.hasPendingDatagrams()) stranger.readDatagram(nullptr,0);
        stranger.writeDatagram(text,QHostAddress(QHostAddress::LocalHost),Nearby::port);
        // On Windows it also stirs when nobody listens there, so only what can be read is an answer.
        return until(700,[&]{
            QByteArray answer(2048,0);
            while (stranger.hasPendingDatagrams()) if (stranger.readDatagram(answer.data(),answer.size())>0) return true;
            return false;
        });
    };
    check(hears(Nearby::question(random16)) && !hears("FXNEAR1?") && !hears(QByteArray(128,'x')) && !hears(QByteArray(1400,'x')),"who gets an answer");
    Guard::enforce({"not\n127.0.0.0/8\n"});
    check(!hears(Nearby::question(random16)),"an address that may not connect gets an answer");
    Guard::enforce({});
    // A flood gets few answers.
    int answers=0;
    for (int i=0;i<400;++i) stranger.writeDatagram(Nearby::question(random16),QHostAddress(QHostAddress::LocalHost),Nearby::port);
    until(700,[&]{while (stranger.hasPendingDatagrams()) {stranger.readDatagram(nullptr,0);++answers;}return false;});
    check(answers>0 && answers<=80,"a flood gets an answer each time");
    desk.update({},{},0);
    check(!desk.open() && !hears(Nearby::question(random16)),"it still answers once it is off");
}
// The exchange alone, without a window.
void asking() {
    const auto memory=std::make_shared<Reception::Memory>();
    Reception reception(nullptr,memory);const auto port=freePort();
    reception.setPlace(QHostAddress::LocalHost,port);
    qint64 later=0;reception.clock=[&]{return QDateTime::currentSecsSinceEpoch()+later;};
    std::optional<Reception::Question> question;quint64 gone=0;
    QObject::connect(&reception,&Reception::asked,&reception,[&](Reception::Question q){question=q;});
    QObject::connect(&reception,&Reception::withdrawn,&reception,[&](quint64 id){gone=id;});
    Reception::House house;house.local=local;house.asks=true;reception.update(house);
    check(reception.listening(),"nobody can ask");
    struct Asker {
        Knock knock;int answered=0;QString digits,invitation;std::optional<Knock::Problem> problem;
        Asker() {
            QObject::connect(&knock,&Knock::answered,&knock,[this]{++answered;});
            QObject::connect(&knock,&Knock::digits,&knock,[this](QString d){digits=d;});
            QObject::connect(&knock,&Knock::invited,&knock,[this](QString i){invitation=i;});
            QObject::connect(&knock,&Knock::failed,&knock,[this](Knock::Problem p){problem=p;});
        }
        void start(quint16 port) {knock.start(*Places::typed("127.0.0.1:"+QString::number(port)));check(until(8000,[this]{return answered || problem;}) && answered,"no answer");}
        void ask() {digits.clear();invitation.clear();problem.reset();knock.ask();}
    } one,two;
    one.start(port);check(one.knock.asks() && !one.knock.wantsPassword(),"it does not say that someone can be asked");
    one.ask();
    check(until(8000,[&]{return question && !one.digits.isEmpty();}) && question->digits==one.digits && question->address=="127.0.0.1" && !question->name.isEmpty(),"the person there sees something else");
    // One question at a time.
    two.start(port);two.ask();
    check(until(8000,[&]{return bool(two.problem);}) && two.problem==Knock::Problem::InUse,"two questions at once");
    const QString invitation="flux://join?i=nonsense";
    reception.give(question->id,invitation);
    check(until(8000,[&]{return bool(one.problem);}) && one.problem==Knock::Problem::Failed && one.invitation.isEmpty(),"an invitation that is none");
    // Whoever gives up takes the question back.
    question.reset();one.ask();check(until(8000,[&]{return question && !one.digits.isEmpty();}),"asking again");
    one.knock.cancel();
    check(until(5000,[&]{return gone==question->id;}),"the question stays although nobody waits");
    // No means no, and not again at once.
    question.reset();one.ask();check(until(8000,[&]{return bool(question);}),"asking a third time");
    reception.decline(question->id);
    check(until(8000,[&]{return bool(one.problem);}) && one.problem==Knock::Problem::Declined,"a no is not heard");
    question.reset();one.ask();
    check(until(8000,[&]{return bool(one.problem);}) && one.problem==Knock::Problem::Wait && one.knock.seconds()>50 && !question,"someone who was turned down asks again at once");
    later=122;one.ask();check(until(8000,[&]{return bool(question);}),"it never may again");
    reception.decline(question->id);
    later=250;question.reset();one.problem.reset();one.ask();check(until(8000,[&]{return bool(one.problem);}) && one.problem==Knock::Problem::Wait && !question,"the second no lasts no longer than the first");
    // No room for it is not a no, so it may ask again.
    later=20000;question.reset();one.ask();check(until(8000,[&]{return bool(question);}),"asking when there is no room");
    reception.later(question->id);
    check(until(4000,[&]{return bool(one.problem);}) && one.problem==Knock::Problem::InUse,"no room is not a no");
    question.reset();one.ask();check(until(8000,[&]{return bool(question);}),"whoever found no room has to wait");
    // After three questions that led to nothing everyone waits, also at another door and from another address, as one computer can have many.
    reception.decline(question->id);
    Reception porch(nullptr,memory);porch.setPlace(QHostAddress(QHostAddress::LocalHostIPv6),0);porch.clock=reception.clock;
    std::optional<Reception::Question> there;
    QObject::connect(&porch,&Reception::asked,&porch,[&](Reception::Question q){there=q;});
    porch.update(house);
    for (int i=0;i<2;++i) {
        later+=300;question.reset();one.ask();
        check(until(8000,[&]{return bool(question);}),"it never may again");
        reception.decline(question->id);check(until(4000,[&]{return bool(one.problem);}),"no answer");
    }
    if (porch.listening()) {
        Asker three;
        three.knock.start(*Places::typed("[::1]:"+QString::number(porch.port())));
        check(until(8000,[&]{return three.answered || three.problem;}) && three.answered,"no answer from the other door");
        three.ask();
        check(until(8000,[&]{return bool(three.problem);}) && three.problem==Knock::Problem::Wait && three.knock.seconds()>50 && !there,"another address asks at once");
        later+=61;three.ask();check(until(8000,[&]{return bool(there);}),"another address never may ask");
        porch.give(there->id,"x");until(4000,[&]{return bool(three.problem);});
        check(!memory->questions.times,"a yes does not end the wait");
    }
    porch.close();
    // Without another one for an hour it starts from nothing.
    Reception::Memory::Limit limit;
    for (int i=0;i<3;++i) limit.count(1000+i,2);
    check(limit.wait(1002)==60 && !limit.wait(1062) && !limit.wait(900),"the first wait");
    limit.count(1070,2);check(limit.wait(1070)==120,"the second wait");
    for (int i=0;i<20;++i) limit.count(2000+i,2);
    check(limit.wait(2019)==3600,"the longest wait");
    limit.count(9999,2);check(!limit.wait(9999) && limit.times==1,"it never ends");
    // Someone in between repeats the exchange until the numbers are the same. Nobody sees a question, so that has to end soon.
    later=60000;
    {
        int shares=0,waits=0;
        for (int i=0;i<12;++i) {
            QTcpSocket raw;raw.connectToHost(QHostAddress(QHostAddress::LocalHost),port);
            check(until(4000,[&]{return raw.state()==QAbstractSocket::ConnectedState;}),"a connection");
            QByteArray buffer,content;char letter=0;
            const auto next=[&]{return until(4000,[&]{buffer+=raw.readAll();return (Front::take(buffer,letter,content) && letter) || raw.state()!=QAbstractSocket::ConnectedState;}) && letter;};
            raw.write(Front::message('H',Front::name+QByteArray(1,char(Front::version))+random16));check(next() && letter=='G',"no greeting");
            raw.write(Front::message('S',QByteArray(1,char(Front::ByAsking))+Asking().promise()));check(next(),"no answer");
            shares+=letter=='A';waits+=letter=='N' && content.size()==3 && content[0]==char(Front::Wait);
            raw.abort();until(20,[]{return false;});
        }
        check(shares==3 && waits==9,"the numbers can be tried out");
        later+=70;question.reset();one.ask();
        check(until(8000,[&]{return bool(question);}),"it never may be asked again");
        reception.give(question->id,"x");until(4000,[&]{return bool(one.problem);});
    }
    // Another share than the one that was promised, and other damaged steps.
    later=100000;
    for (int kind=0;kind<4;++kind) {
        QTcpSocket raw;raw.connectToHost(QHostAddress(QHostAddress::LocalHost),port);
        check(until(4000,[&]{return raw.state()==QAbstractSocket::ConnectedState;}),"a connection");
        QByteArray buffer;char letter=0;QByteArray content;
        const auto next=[&]{return until(4000,[&]{buffer+=raw.readAll();return (Front::take(buffer,letter,content) && letter) || raw.state()!=QAbstractSocket::ConnectedState;}) && letter;};
        raw.write(Front::message('H',Front::name+QByteArray(1,char(Front::version))+random16));check(next() && letter=='G',"no greeting");
        const Asking mine,other;
        question.reset();
        if (kind==3) {raw.write(Front::message('S',QByteArray(1,2)+QByteArray(5,'x')));}
        else {
            raw.write(Front::message('S',QByteArray(1,2)+mine.promise()));letter=0;check(next() && letter=='A' && content.size()==32,"no share");
            raw.write(Front::message('P',kind==0?other.share()+other.opening()+QByteArray(40,'x'):kind==1?mine.share():mine.share()+mine.opening()+QByteArray(40,'x')));
        }
        check(until(4000,[&]{return raw.state()!=QAbstractSocket::ConnectedState;}) && !question,"a damaged step was taken");
    }
    house.asks=false;reception.update(house);check(!reception.listening(),"it still listens once it is off");
}
}
// From the list on one computer to the question on the other. Both are this app, so one window plays both parts in turn.
namespace flux { struct NearbyTest {
    static void window() {
        QSettings().setValue("findable",true);QSettings().setValue("relays/source","public");
        Home home;home.monitors={{"one","One",{0,0,640,360},{640,360}}};
        home.beFound();
        check(home.porch && home.porch->listening() && home.nearbyDesk->open(),"the window does not let others find this computer");
        Knock knock;QString digits,invitation;std::optional<Knock::Problem> problem;int answered=0;
        QObject::connect(&knock,&Knock::answered,&knock,[&]{++answered;knock.ask();});
        QObject::connect(&knock,&Knock::digits,&knock,[&](QString d){digits=d;});
        QObject::connect(&knock,&Knock::invited,&knock,[&](QString i){invitation=i;});
        QObject::connect(&knock,&Knock::failed,&knock,[&](Knock::Problem p){problem=p;});
        knock.start(*Places::typed("127.0.0.1:"+QString::number(home.porch->port())));
        check(until(10000,[&]{return home.visitorDialog && !digits.isEmpty();}),"nobody asks the person here");
        auto *sheet=home.visitorDialog.data();
        auto *shown=sheet->findChild<QLabel *>("code");
        check(shown && shown->text()==digits && sheet->windowTitle().contains(QSysInfo::machineHostName().left(4),Qt::CaseInsensitive),"the question shows something else");
        auto *buttons=sheet->findChild<QDialogButtonBox *>();
        auto *yes=buttons->button(QDialogButtonBox::Save),*no=buttons->button(QDialogButtonBox::Cancel);
        check(!yes->isEnabled() && no->isDefault(),"someone who types agrees by accident");
        no->click();
        check(until(8000,[&]{return bool(problem);}) && problem==Knock::Problem::Declined && !home.link,"a no lets someone in");
        QSettings().setValue("findable",false);home.beFound();
        check(!home.porch->listening() && !home.nearbyDesk->open(),"it can still be found once it is off");
    }
}; }
int main(int argc,char **argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxNearbyCheck");
    QSettings().clear();
    QSslSocket::setActiveBackend("openssl");
    const auto clean=qScopeGuard([]{QSettings().clear();});
    try {
        words();numbers();found();asking();NearbyTest::window();
        qInfo()<<"Computers nearby passed";
    } catch (const std::exception &e) {
        qCritical()<<"Failed:"<<e.what();
        return 1;
    }
    return 0;
}
