// A viewer without a window, to try access before sign-in on a real computer
// or a virtual machine by hand or from a script. It is no test of its own.
//   FluxVisit --password WORDS [APP]      sets the permanent password of this account's FluxDesk
//   FluxVisit ADDRESS WORDS FOLDER        connects by address, and reads commands from stdin:
//     shot NAME    saves the first display as FOLDER/NAME.png
//     type TEXT    types TEXT, and `key NAME` presses one key, such as Return or Escape
//     click X Y    clicks there, in pixels of the picture
//     wait MS      goes on after a while, and `live MS` waits until a session is on
//     quit
// It comes back by itself when the other computer restarts or someone signs in.
#include "entrance.h"
#include "knock.h"
#include "link.h"
#include "saveddevices.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QKeySequence>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
using namespace flux;
static void say(const QString &text) {
    static QElapsedTimer clock;
    if (!clock.isValid()) clock.start();
    std::printf("[%7.1f s] %s\n",double(clock.elapsed())/1000,qPrintable(text));std::fflush(stdout);
}
static bool until(int limit,const std::function<bool()> &done) {
    QElapsedTimer clock;clock.start();
    while (!done() && clock.elapsed()<limit) {QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(2);}
    return done();
}
namespace {
class Visitor final : public QObject {
public:
    std::unique_ptr<Link> link;
    Saved::Device host;
    QVector<flux::Display> screens;
    QImage picture;
    QSize size;
    bool live=false,stopping=false;
    int visits=0,frames=0;
    QTimer again;
    QList<QHostAddress> places;
    explicit Visitor(Saved::Device device):host(std::move(device)) {
        again.setSingleShot(true);
        connect(&again,&QTimer::timeout,this,&Visitor::open);
        places=Places::find(host.place);
    }
    void open() {
        link=std::make_unique<Link>();
        auto *l=link.get();
        connect(l,&Link::started,this,[this](const Config &c,bool){
            live=true;screens=c.screens;++visits;
            say(QString("Session %1: %2 display(s), %3, tools %4").arg(visits).arg(c.screens.size()).arg(c.control?"control":"view only").arg(c.options.tools));
        });
        connect(l,&Link::frame,this,[this,l](int id,const Picture &p){
            if (!id) {picture=p.image();++frames;}
            l->presented(id,p.sequence);
        });
        connect(l,&Link::finished,this,[this,l](const QString &why){
            if (std::exchange(live,false)) say("The session ended"+QString(l->parting()==Link::Parting::Returning?", and the computer comes back: ":": ")+why);
            QTimer::singleShot(0,this,[this]{link.reset();if (!stopping) again.start(1500);});
        });
        const auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),host.key);
        l->openSaved(0,secret,host.key+host.routes,host.local?RelayAccess::Disabled:RelayAccess::Automatic,places);
    }
    void send(Action action,int code=0,QPoint at={-1,-1}) {
        if (!live || screens.isEmpty()) return;
        Input e;e.action=action;e.code=code;
        const auto area=picture.isNull()?screens[0].pixels:picture.size();
        if (at.x()>=0) {
            e.x=quint16(qBound(0,int(65535.*at.x()/qMax(1,area.width()-1)),65535));
            e.y=quint16(qBound(0,int(65535.*at.y()/qMax(1,area.height()-1)),65535));
        }
        link->input(0,e);
    }
    void press(int code,char32_t letter=0) {
        for (const auto action:{Action::KeyDown,Action::KeyUp}) if (live) link->input(0,Input::key(action,code,letter,KeyboardKind::PC));
    }
    void type(const QString &text) {
        for (const auto letter:text.toUcs4()) {
            const auto c=QChar(letter);
            if (letter==U' ') press(Qt::Key_Space,letter);
            else if (letter<127) {
                // As a person does: the key, and Shift with it where that makes the letter.
                static const QString shifted="~!@#$%^&*()_+{}|:\"<>?",plain="`1234567890-=[]\\;',./";
                const auto place=shifted.indexOf(c);
                const bool shift=c.isUpper() || place>=0;
                const int code=place>=0?plain[place].unicode():c.toUpper().unicode();
                if (shift) link->input(0,Input::key(Action::KeyDown,Qt::Key_Shift,0,KeyboardKind::PC));
                press(code,letter);
                if (shift) link->input(0,Input::key(Action::KeyUp,Qt::Key_Shift,0,KeyboardKind::PC));
            } else send(Action::Text,int(letter));
            until(25,[]{return false;});
        }
    }
};
}
int main(int argc,char **argv) {
    qputenv("QT_QPA_PLATFORM","offscreen");
    QGuiApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");
    QSslSocket::setActiveBackend("openssl");
    const auto args=app.arguments();
    if (args.value(1)=="--password" && args.size()>2) {
        app.setApplicationName(args.value(3,"FluxDesk"));
        auto now=Entrance::settings();
        now.password=Pake::record(args[2]);now.control=now.clipboard=now.files=true;
        if (!Entrance::save(now)) return 1;
        say("The permanent password is set.");
        return 0;
    }
    if (args.size()<4) {std::fprintf(stderr,"See the beginning of tests/visit.cpp.\n");return 2;}
    app.setApplicationName("FluxVisit");
    QStandardPaths::setTestModeEnabled(true);
    const auto folder=args[3];
    QDir().mkpath(folder);
    const auto place=Places::typed(args[1]);
    if (!place) {say("This is no address.");return 2;}
    // The computer may still be starting.
    Knock knock;
    std::optional<Saved::Device> got;
    bool answered=false,failed=false;
    QObject::connect(&knock,&Knock::answered,&app,[&]{answered=true;});
    QObject::connect(&knock,&Knock::failed,&app,[&]{failed=true;});
    QObject::connect(&knock,&Knock::admitted,&app,[&](Saved::Device d){got=d;});
    for (int i=0;i<200 && !got;++i) {
        answered=failed=false;knock.start(*place);
        until(6000,[&]{return answered || failed || got;});
        if (answered && !got && knock.wantsPassword()) {failed=false;knock.enter(args[2],true);until(10000,[&]{return got || failed;});}
        if (!got) {if (!i) say("Nobody answers there yet.");until(3000,[]{return false;});}
    }
    if (!got) {say("Nobody let this computer in.");return 1;}
    say("Let in by "+got->name);
    got->place=args[1];
    Visitor visitor(*got);
    visitor.open();
    // Commands come from another thread, as reading them waits.
    std::mutex guard;std::vector<std::string> lines;bool over=false;
    std::thread([&]{
        std::string line;
        while (std::getline(std::cin,line)) {std::lock_guard lock(guard);lines.push_back(line);}
        std::lock_guard lock(guard);over=true;
    }).detach();
    for (;;) {
        QString line;bool end=false;
        until(50,[&]{return false;});
        {
            std::lock_guard lock(guard);
            if (!lines.empty()) {line=QString::fromStdString(lines.front());lines.erase(lines.begin());}
            else end=over;
        }
        if (end || line=="quit") break;
        if (line.isEmpty()) continue;
        const auto word=line.section(' ',0,0),rest=line.section(' ',1);
        if (word=="shot") {
            until(600,[]{return false;});
            const bool saved=!visitor.picture.isNull() && visitor.picture.save(folder+"/"+rest+".png");
            say(QString("Picture %1: %2x%3, %4 so far%5").arg(rest).arg(visitor.picture.width()).arg(visitor.picture.height()).arg(visitor.frames).arg(saved?"":", not saved"));
        } else if (word=="type") visitor.type(rest);
        else if (word=="key") {
            const auto keys=QKeySequence::fromString(rest);
            if (!keys.isEmpty()) visitor.press(keys[0].key());
        } else if (word=="click") {
            const QPoint at(rest.section(' ',0,0).toInt(),rest.section(' ',1,1).toInt());
            visitor.send(Action::Move,0,at);until(120,[]{return false;});
            visitor.send(Action::Down,1,at);until(60,[]{return false;});visitor.send(Action::Up,1,at);
        } else if (word=="wait") until(rest.toInt(),[]{return false;});
        else if (word=="live") say(until(rest.toInt(),[&]{return visitor.live && !visitor.picture.isNull();})?"A session is on.":"No session.");
        else say("Unknown: "+line);
    }
    visitor.stopping=true;
    if (visitor.link) {visitor.link->stop();until(1500,[&]{return !visitor.link;});}
    return 0;
}
