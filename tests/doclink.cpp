// Shared documents over real connections: on the local network, and over QUIC
// with --quic. An earlier version at the other end hears nothing of them.
// With --crowd [number [picture]], many people who came with the same link.
// With --menu [folder], from the button on the remote screen to the window.
#include "codeeditor.h"
#include "codewindow.h"
#include "collaboration.h"
#include "design.h"
#include "home.h"
#include "link.h"
#include "participants.h"
#include "saveddevices.h"
#include "shareddocs.h"
#include "sessionmenu.h"
#include "sharedinput.h"
#include "shortcuts.h"
#include "team.h"
#include "toolchannel.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QPushButton>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QDebug>
#include <deque>
#include <functional>
#include <limits>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
static bool until(int limit,const std::function<bool()> &done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {
        if (clock.elapsed()>limit) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(1);
    }
    return true;
}
namespace {
struct Still final : Capture {
    QImage image;
    explicit Still(QSize size):image(size,QImage::Format_RGB32) {image.fill(Qt::darkGray);}
    bool acquire(int ms) override {QThread::msleep(std::min(ms,30));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
struct Side {
    Side(Link *link,bool hosting,const QString &name):channel(link,nullptr),docs(folder.path()),line(&docs,hosting,"The other one") {
        docs.setMyName(name);
        carry(&channel,&line);
        channel.shareDocuments(true);
    }
    QTemporaryDir folder;
    LinkTools channel;
    SharedDocs docs;
    DocLine line;
};
// A connection as slow and as long as one says, each way. What does not fit through waits before it.
struct Narrow final : QTcpServer {
    struct Held {qint64 due;QByteArray data;};
    struct Way {QTcpSocket *from,*to;std::deque<Held> flying;double room=0;};
    quint16 target=0;
    double rate;   // Bytes in a millisecond.
    int trip;      // Milliseconds one way.
    QList<Way *> ways;
    QTimer tick;
    QElapsedTimer clock;
    qint64 last=0;
    Narrow(double rate,int trip):rate(rate),trip(trip) {
        clock.start();tick.setTimerType(Qt::PreciseTimer);
        QObject::connect(&tick,&QTimer::timeout,this,&Narrow::move);
        QObject::connect(this,&QTcpServer::newConnection,this,[this]{
            auto *near=nextPendingConnection(),*far=new QTcpSocket(this);
            far->connectToHost(QHostAddress::LocalHost,target);far->waitForConnected(2000);
            for (auto *s:{near,far}) {
                s->setReadBufferSize(16384);s->setSocketOption(QAbstractSocket::LowDelayOption,1);
            }
            ways.append(new Way{near,far,{},0});ways.append(new Way{far,near,{},0});
            for (auto [a,b]:{std::pair(near,far),std::pair(far,near)}) QObject::connect(a,&QTcpSocket::disconnected,b,[b]{b->disconnectFromHost();});
        });
        listen(QHostAddress::LocalHost);tick.start(1);
    }
    ~Narrow() override {tick.stop();for (auto *w:ways) {w->from->disconnect();delete w;}}
    void move() {
        const auto now=clock.elapsed();
        for (auto *w:ways) {
            w->room=std::min(w->room+double(now-last)*rate,20*rate);
            if (const auto part=w->from->read(qint64(w->room));!part.isEmpty()) {w->room-=double(part.size());w->flying.push_back({now+trip,part});}
            while (!w->flying.empty() && w->flying.front().due<=now) {w->to->write(w->flying.front().data);w->flying.pop_front();}
        }
        last=now;
    }
};
struct Pair {
    Narrow *through=nullptr;
    Link host{[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture> {return std::make_unique<Still>(d.pixels);},{},[](const flux::Display &,Input){}},viewer;
    std::unique_ptr<Side> office,anna;
    QByteArray marks[2]; // What each side says of the connection.
    bool live=false,ended=false;
    QString why;
    explicit Pair(bool quic,bool oldHost=false,bool oldViewer=false,bool managed=false,int tools=0,Narrow *through=nullptr):through(through) {
        if (oldHost) host.limitAbilities(~Abilities(SharedDocuments));
        if (oldViewer) viewer.limitAbilities(~Abilities(SharedDocuments));
        office=std::make_unique<Side>(&host,true,"Office-PC");anna=std::make_unique<Side>(&viewer,false,"Anna");
        for (auto *l:{&host,&viewer}) QObject::connect(l,&Link::documentsReady,l,[this,l](bool on,const QByteArray &mark){if (on) marks[l==&viewer]=mark;});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,[this](const QString &text){
            auto invite=Invite::parse(text);
            if (this->through) {this->through->target=invite.port;invite.port=this->through->serverPort();}
            viewer.join(this->through?invite.text():text);
        });
        QObject::connect(&viewer,&Link::started,&viewer,[this]{live=true;});
        QObject::connect(&viewer,&Link::finished,&viewer,[this](QString text){ended=true;why=text;});
        QObject::connect(&viewer,&Link::frame,&viewer,[this](int i,Picture p){viewer.presented(i,p.sequence);});
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=10;cfg.options.tools=tools;cfg.options.managed=managed;
        cfg.screens.append({"still","Still",{0,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        host.renewLease(std::numeric_limits<qint64>::max()/2); // As a workspace does while the session may go on.
        check(until(20000,[&]{return live;}),"the connection did not start");
    }
    ~Pair() {viewer.stop();host.stop();}
    bool ready() const {return office->line.ready() && anna->line.ready();}
};
void session(bool quic) {
    Pair p(quic); // No tool is allowed here, and it works all the same.
    check(until(8000,[&]{return p.ready();}),"the two sides did not say hello");
    check(p.marks[0].size()>=16 && p.marks[0]==p.marks[1],"the two sides say different things about their connection");
    auto *doc=p.anna->docs.create("main.py","start\n");
    p.anna->docs.share(doc,&p.anna->line,true);
    SharedDoc *there=nullptr;
    check(until(5000,[&]{there=p.office->docs.latest(nullptr);return there && there->text()=="start\n";}),"the document did not arrive");
    // One key after the other, there and back.
    qint64 worst=0,sum=0;
    for (int i=0;i<40;++i) {
        auto *from=i%2?doc:there,*to=i%2?there:doc;
        QElapsedTimer t;t.start();
        from->edit(from->size(),0,QString(QChar('a'+i%26)));
        check(until(3000,[&]{return to->text()==from->text();}),"a letter did not arrive");
        worst=std::max(worst,t.elapsed());sum+=t.elapsed();
        until(35,[]{return false;});
    }
    // Large ones take the way of files, and typing goes on beside them.
    QString much;for (int i=0;i<60000;++i) much+=QString("line %1 of a long file %2\n").arg(i).arg(i*7919%10007);
    auto *large=p.anna->docs.create("large.log",much);
    QElapsedTimer t;t.start();
    p.anna->docs.share(large,&p.anna->line,true);
    qint64 slowest=0;
    SharedDoc *copy=nullptr;
    for (int i=0;!copy || copy->loading();++i) {
        check(t.elapsed()<30000,"a large document did not arrive");
        QElapsedTimer key;key.start();
        doc->edit(0,0,"x");
        check(until(5000,[&]{return there->text()==doc->text();}),"typing stops while a large document is on its way");
        slowest=std::max(slowest,key.elapsed());
        for (const auto &e:p.office->docs.entries()) if (e.title=="large.log") copy=p.office->docs.open(e.id);
    }
    const auto took=t.elapsed();
    check(copy->text()==much,"a large document arrived changed");
    qInfo().noquote()<<QString("%1: a letter takes %2 ms (at most %3), %4 kB of text %5 ms, and a letter meanwhile at most %6 ms")
        .arg(quic?"QUIC":"TLS").arg(double(sum)/40,0,'f',1).arg(worst).arg(much.size()/1024).arg(took).arg(slowest);
    // One side stops, and begins again.
    p.anna->channel.shareDocuments(false);
    check(until(4000,[&]{return !p.office->line.ready() && !doc->live() && !there->live();}),"one side cannot stop it");
    doc->edit(0,0,"meanwhile ");
    p.anna->channel.shareDocuments(true);
    check(until(6000,[&]{return p.ready() && doc->live() && there->text()==doc->text();}),"it does not go on after that");
    check(!p.ended,"the session ended");
}
void others(bool quic) {
    // A FluxDesk that does not know them yet, on either side, and a workspace without chat.
    for (int i=0;i<4;++i) {
        Pair p(quic,i==0,i==1,i>=2,i==3?int(Chat):0);
        const bool wanted=i==3;
        check(until(wanted?6000:1500,[&]{return p.ready();})==wanted,wanted?"a workspace with chat has none":"it is there although one side cannot");
        check(!p.ended && p.anna->docs.circles().size()==1 && p.anna->docs.circles()[0].able==wanted,"the session suffers from it");
    }
}
// Between saved devices, which know each other by their keys and need no invitation.
void devices() {
    const QByteArray office(32,'o'),laptop(32,'l');
    const auto still=[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture> {return std::make_unique<Still>(d.pixels);};
    Link hall(still),host(still),viewer;
    Side there(&host,true,"Office-PC"),anna(&viewer,false,"Anna");
    QByteArray marks[2];
    for (auto *l:{&host,&viewer}) QObject::connect(l,&Link::documentsReady,l,[&marks,l,&viewer](bool on,const QByteArray &mark){if (on) marks[l==&viewer]=mark;});
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=10;cfg.relays=RelayAccess::Disabled;
    cfg.screens.append({"still","Still",{0,0,320,180},{320,180}});
    QObject::connect(&hall,&Link::visitorArrived,&host,[&](quint64 visitor,const QByteArray &key){host.adoptSaved(visitor,key);});
    QObject::connect(&host,&Link::returning,&host,[&]{host.acceptSaved(cfg);});
    QObject::connect(&viewer,&Link::frame,&viewer,[&](int i,Picture p){viewer.presented(i,p.sequence);});
    hall.openSaved(quint16(Saved::port(Saved::publicKey(office))),office,Saved::publicKey(laptop),RelayAccess::Disabled,{},true);
    viewer.openSaved(0,laptop,Saved::publicKey(office),RelayAccess::Disabled,{QHostAddress::LocalHost});
    check(until(30000,[&]{return there.line.ready() && anna.line.ready();}),"saved devices do not say hello");
    check(marks[0]==Saved::publicKey(laptop) && marks[0]==marks[1],"saved devices say different things about their connection");
    auto *doc=anna.docs.create("notes.txt","for the office\n");
    anna.docs.share(doc,&anna.line,true);
    check(until(5000,[&]{const auto *d=there.docs.latest(nullptr);return d && d->text()==doc->text();}),"a document does not arrive between saved devices");
    viewer.stop();host.stop();hall.stop();
}
// 5 Mbit/s and 30 ms there and back, where all goes through one door. Keys keep their pace while a large document is on its way.
void slow() {
    constexpr double rate=625;
    Narrow narrow(rate,15);
    Pair p(false,false,false,false,0,&narrow);
    check(until(8000,[&]{return p.ready();}),"the two sides did not say hello");
    auto *doc=p.anna->docs.create("main.py","start\n");
    p.anna->docs.share(doc,&p.anna->line,true);
    SharedDoc *there=nullptr;
    check(until(5000,[&]{there=p.office->docs.latest(nullptr);return there && there->text()=="start\n";}),"the document did not arrive");
    const auto letter=[&]{
        QElapsedTimer t;t.start();
        doc->edit(0,0,"x");
        check(until(8000,[&]{return there->text()==doc->text();}),"typing stops while a large document is on its way");
        return int(t.elapsed());
    };
    QList<int> alone,meanwhile;
    for (int i=0;i<20;++i) {alone.append(letter());until(30,[]{return false;});}
    // Noise that nothing makes smaller, so 3 MB take about 5 seconds.
    QRandomGenerator dice(1);QString much;much.reserve(3000000);
    for (int i=0;i<3000000;++i) much.append(QChar(' '+dice.bounded(95)));
    auto *large=p.anna->docs.create("large.txt",much);
    QElapsedTimer t;t.start();
    p.anna->docs.share(large,&p.anna->line,true);
    SharedDoc *copy=nullptr;
    while (!copy || copy->loading()) {
        check(t.elapsed()<30000,"a large document did not arrive");
        meanwhile.append(letter());until(40,[]{return false;});
        for (const auto &e:p.office->docs.entries()) if (e.title=="large.txt") copy=p.office->docs.open(e.id);
    }
    const auto took=double(t.elapsed()),least=double(much.size())*.83/rate; // 95 characters are 6.6 bits.
    check(copy->text()==much,"a large document arrived changed");
    std::sort(alone.begin(),alone.end());std::sort(meanwhile.begin(),meanwhile.end());
    const int usual=meanwhile[meanwhile.size()/2],late=meanwhile[meanwhile.size()*95/100];
    qInfo().noquote()<<QString("5 Mbit/s: a letter takes %1 ms alone, and beside 3 MB of text %2 ms (95 %: %3, at most %4). They take %5 s, %6 at least")
        .arg(alone[alone.size()/2]).arg(usual).arg(late).arg(meanwhile.last()).arg(took/1000,0,'f',1).arg(least/1000,0,'f',1);
    check(usual<220 && late<350,"keys wait behind a large document");
    check(took<least*1.6+500,"a large document does not use the connection");
}
// The way of a person: a remote screen, the FluxDesk button on it, Shared code.
void menu(const QString &folder) {
    Link host{[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture> {return std::make_unique<Still>(d.pixels);},{},[](const flux::Display &,Input){}},link;
    Side office(&host,true,"Anna");
    ViewingSession session(&link,"Office-PC",nullptr);
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&link,&Link::join);
    QObject::connect(&link,&Link::started,&session,[&](Config c){session.start(c,1);});
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=10;cfg.screens.append({"still","Still",{0,0,1280,720},{1280,720}});
    host.host(cfg,QHostAddress::LocalHost,0);
    check(until(20000,[&]{return !session.windows().isEmpty() && office.line.ready();}),"the remote screen did not come up");
    auto *screen=session.windows().first();
    screen->resize(1120,700);until(300,[]{return false;});
    auto *controls=screen->findChild<SessionMenu *>();
    auto *row=screen->findChild<QPushButton *>("code");
    check(controls && row && row->text().contains("Shared code"),"the menu of the remote screen has no Shared code");
    const auto shot=[&](QWidget *w,const char *name){if (!folder.isEmpty()) {until(200,[]{return false;});w->grab().save(folder+"/"+name+".png");}};
    const auto news=[&]{for (auto *b:screen->findChildren<QAbstractButton *>()) if (b->property("news").toBool()) return true;return false;};
    // Someone at the other end begins. The button says that something waits.
    check(!news(),"the button has news before there are any");
    shot(screen,"button-before");
    auto *notes=office.docs.create("Notes.md","# Today\n");
    office.docs.share(notes,nullptr,true);
    check(until(5000,[&]{return !SharedDocs::here().entries().isEmpty();}),"the document of the other side did not arrive");
    check(until(2000,news),"the button does not say that something waits");
    shot(screen,"button-news");
    controls->open(true);
    check(until(2000,[&]{return controls->isOpen() && row->isVisible();}),"the menu does not open");
    shot(screen,"menu");
    row->click();
    auto *window=CodeWindow::now();
    check(window && window->isVisible() && window->isWindow() && !controls->isOpen(),"no window of its own opens");
    check(until(3000,[&]{return window->doc() && window->doc()->text()=="# Today\n";}),"the window does not show what the other side began");
    check(until(2000,[&]{return !news();}),"the news stay although they were looked at");
    window->editor()->setFocus();
    QTextCursor end(window->editor()->document());end.movePosition(QTextCursor::End);window->editor()->setTextCursor(end);
    for (const QChar c:QString("- call Ben")) {
        QKeyEvent down(QEvent::KeyPress,0,Qt::NoModifier,QString(c)),up(QEvent::KeyRelease,0,Qt::NoModifier,QString(c));
        QApplication::sendEvent(window->editor(),&down);QApplication::sendEvent(window->editor(),&up);
    }
    check(until(3000,[&]{return notes->text()=="# Today\n- call Ben";}),"what is written there does not reach the other side");
    shot(window,"window");
    // The key does the same, from the remote screen.
    window->hide();
    const auto keys=Shortcuts::keys(Shortcuts::Code)[0];
    QKeyEvent key(QEvent::KeyPress,keys.key(),keys.keyboardModifiers());
    QApplication::sendEvent(screen,&key);
    check(until(2000,[&]{return window->isVisible();}),"the key does not open it");
    // It stays when the session ends, and so does the text.
    host.stop();
    check(until(8000,[&]{return !window->doc()->live();}) && window->isVisible() && window->doc()->text()==notes->text(),"the window goes with the session");
    window->close();
}
// A picture that never stands still.
struct Busy final : Capture {
    QImage image;
    int n=0;
    explicit Busy(QSize size):image(size,QImage::Format_RGB32) {image.fill(Qt::darkGray);}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> busy(const flux::Display &d,int,Sound) {return std::make_unique<Busy>(d.pixels);}
// One link for many people. Everyone who opens it gets in and writes along, and
// the picture of the first one stays as quick as it was.
void crowd(int many,const QString &picture) {
    auto input=std::make_shared<SharedInput>([](const flux::Display &,Input){});
    Link host{&busy,{},input->participant("Viewer 1")};
    Team team(nullptr,QString());
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;cfg.relays=RelayAccess::Disabled;cfg.guests=1;
    const QSize size=qEnvironmentVariableIsSet("CROWD_4K")?QSize(3840,2160):QSize(320,180);
    cfg.screens.append({"busy","Busy",QRect({0,0},size),size});
    auto first=std::make_unique<Collaboration>(&host,true);
    auto room=std::make_unique<Participants>(&team,cfg,QHostAddress(),0,nullptr,&busy,input);
    QString invitation;
    QObject::connect(&host,&Link::pending,&host,&Link::approve);
    QObject::connect(&host,&Link::invitation,&host,[&](QString text){invitation=text;});
    QObject::connect(&host,&Link::guestArrived,room.get(),[&](quint64 guest,QString text){room->adopt(guest,text);});
    host.hostInternet(cfg);
    check(until(15000,[&]{return !invitation.isEmpty();}),"no invitation");
    struct Visitor {
        Link link;
        std::unique_ptr<Side> side;
        SharedDoc *doc=nullptr;
        int frames=0;
        bool ended=false;
        QString why;
        ~Visitor() {link.stop();}
    };
    std::vector<std::unique_ptr<Visitor>> all;
    const auto join=[&]{
        auto *v=all.emplace_back(std::make_unique<Visitor>()).get();
        v->side=std::make_unique<Side>(&v->link,false,QString("Person %1").arg(all.size()));
        QObject::connect(&v->link,&Link::frame,&v->link,[v](int i,Picture p){++v->frames;v->link.presented(i,p.sequence);});
        QObject::connect(&v->link,&Link::finished,&v->link,[v](QString text){v->ended=true;v->why=text;});
        v->link.join(invitation);
        return v;
    };
    const auto everyone=[&](const std::function<bool(Visitor &)> &is){return std::all_of(all.begin(),all.end(),[&](auto &v){return is(*v);});};
    auto *lead=join();
    check(until(15000,[&]{return lead->frames>0;}),"the first viewer does not get in");
    for (int i=1;i<many;++i) join();
    check(until(40000,[&]{return everyone([](Visitor &v){return v.frames>0 && v.side->line.ready();});}) && room->count()==many-1,"not everyone with the link gets in");
    auto &docs=SharedDocs::here();
    auto *doc=docs.create("Plan.md",{});
    docs.share(doc,nullptr,true);
    check(until(10000,[&]{return everyone([](Visitor &v){v.doc=v.side->docs.latest(&v.side->line);return v.doc && !v.doc->loading();});}),"not everyone gets the document");
    QElapsedTimer t;t.start();
    for (int round=0;round<5;++round) for (auto &v:all) v->doc->edit(0,0,v->side->docs.myName()+" was here\n");
    check(until(15000,[&]{return doc->text().count('\n')==5*many && everyone([&](Visitor &v){return v.doc->text()==doc->text();});}),"what all write at once does not come together");
    const auto took=t.elapsed();
    check(until(5000,[&]{return doc->people().size()==many+1 && lead->doc->people().size()==many+1;}),"someone is missing in the list of people");
    // Pictures go to the first one as before. The others share what is left.
    for (auto &v:all) v->frames=0;
    until(3000,[]{return false;});
    int least=1000,most=0;
    for (auto &v:all) if (v.get()!=lead) {least=std::min(least,v->frames);most=std::max(most,v->frames);}
    qInfo().noquote()<<QString("%1 people with one link: all wrote at once and agreed after %2 ms, %3 pictures a second for the first, %4 to %5 for the others")
        .arg(many).arg(took).arg(lead->frames/3).arg(least/3).arg(most/3);
    const int share=many-1>3?qBound(5,120/(many-1),30):30;
    check(lead->frames>=45 && least>=3*share/2 && most<=3*share*5/4,"the pictures are not shared out well");
    if (!picture.isEmpty()) {room->show();until(300,[]{return false;});room->grab().save(picture);room->hide();}
    // Whoever is still too many hears why.
    Participants::maxGuests=room->count();
    auto *late=join();
    check(until(15000,[&]{return late->ended;}) && late->why.contains("as many viewers") && room->count()==many-1,"one too many got in, or does not hear why not");
    all.clear();
    check(until(15000,[&]{return room->count()==0;}),"those who left are still in the list");
    room.reset();first.reset();host.stop();
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("FluxDesk tests");QCoreApplication::setApplicationName("documents over a link");
    styleApp();
    const bool quic=app.arguments().contains("--quic");
    try {
        if (const int at=int(app.arguments().indexOf("--crowd"));at>0) crowd(qBound(5,app.arguments().value(at+1,"12").toInt(),60),app.arguments().value(at+2));
        else if (const int at=int(app.arguments().indexOf("--menu"));at>0) menu(app.arguments().value(at+1));
        else if (app.arguments().contains("--slow")) slow();
        else {session(quic);others(quic);if (quic) devices();}
        qInfo()<<"Shared documents over a connection passed";
        return 0;
    } catch (const std::exception &e) {
        qCritical().noquote()<<e.what();
        delete CodeWindow::now(); // As at the end of the app, before the documents.
        return 1;
    }
}
