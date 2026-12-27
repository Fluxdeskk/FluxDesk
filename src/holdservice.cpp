#include "holdservice.h"
#include "log.h"
#include "model.h"
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTimer>
#include <sys/socket.h>

namespace flux {
HoldService::HoldService(QString where,std::function<bool(uid_t)> who,std::function<std::unique_ptr<Hold>()> how,QObject *parent)
    : QObject(parent),place(std::move(where)),may(std::move(who)),make(std::move(how)),server(std::make_unique<QLocalServer>()),clock(new QTimer(this)) {
    QFile::remove(place); // Of a run before this one.
    server->setSocketOptions(QLocalServer::WorldAccessOption); // Who asks is checked below.
    server->setMaxPendingConnections(4);
    connect(server.get(),&QLocalServer::newConnection,this,&HoldService::arrived);
    if (!server->listen(place)) qCWarning(lcInput).noquote()<<"Privacy mode on Wayland is off, as the service cannot listen at"<<place+":"<<server->errorString();
    clock->setInterval(20);
    connect(clock,&QTimer::timeout,this,&HoldService::step);
}
HoldService::~HoldService() {
    // Those that still wait end with the server, and have nothing to tell this any more.
    for (auto *s:server->findChildren<QLocalSocket *>()) {s->disconnect(this);s->disconnect(clock);}
    server->close();
}
bool HoldService::listening() const {return server->isListening();}
void HoldService::arrived() {
    while (auto *next=server->nextPendingConnection()) {
        ucred who{};
        socklen_t size=sizeof who;
        const bool known=!::getsockopt(int(next->socketDescriptor()),SOL_SOCKET,SO_PEERCRED,&who,&size);
        // Anyone on this computer can connect. Those who may not have it take no
        // place, and even the others do not use up what root may open.
        if (!known || waiting>=8 || !may(who.uid)) {delete next;continue;}
        ++waiting;
        connect(next,&QObject::destroyed,clock,[this]{--waiting;}); // Not `this`, which stops listening to it earlier.
        next->setReadBufferSize(16); // It has one letter to say. The rest stays with whoever sends it.
        next->write("r");
        connect(next,&QLocalSocket::disconnected,next,&QObject::deleteLater);
        connect(next,&QLocalSocket::readyRead,this,[this,next,uid=who.uid]{
            // It says one letter, once.
            const auto word=next->read(16);
            next->disconnect(this);
            if (word!="h" || app || !may(uid)) {
                next->write(word=="h" && app?"b":"n");next->flush();next->disconnectFromServer();
                return;
            }
            app=next;person=uid;hold=make();begun=false;leaving=0;asked=told=judged=micros();seen=0;
            // The app has ended or does not want it any more.
            connect(app,&QLocalSocket::disconnected,this,[this]{over(0);});
            connect(app,&QLocalSocket::readyRead,this,[this]{over(0);}); // It has nothing more to say.
            clock->start();
            step();
        });
        // Whoever says nothing takes no place.
        QTimer::singleShot(3000,next,[this,next]{if (next!=app) next->abort();});
    }
}
void HoldService::over(char word) { // Zero says nothing. The app sees that the connection ends.
    if (!app) return;
    clock->stop();
    hold.reset();
    auto *was=std::exchange(app,nullptr);
    was->disconnect(this);
    if (word) {was->write(&word,1);was->flush();}
    was->disconnectFromServer();
    qCInfo(lcInput)<<"The keyboard and mouse here work again.";
}
void HoldService::step() {
    if (!app) return;
    const auto now=micros();
    if (!begun) {
        // A key that is down now goes up first, so that the desktop hears of it.
        if (hold->pressed() && now-asked<2500000) return;
        QString why;
        if (!hold->begin(&why)) {
            qCWarning(lcInput).noquote()<<"Could not block the keyboard and mouse:"<<why;
            return over('n');
        }
        begun=true;
        app->write("y");
        qCInfo(lcInput)<<"Blocks the keyboard and mouse of this computer for the app of user"<<person;
        return;
    }
    // Another person at the screen gets their keyboard within a second.
    if (!hold->step()) return over(0);
    if (now-judged>1000000) {
        judged=now;
        if (!may(person)) return over(0);
    }
    // It ends here, whatever the app does meanwhile. While it is dark, nobody
    // should type into what the viewer left open, so the app gets a moment to lock.
    if (leaving) {if (now>leaving) over(0);return;}
    if (hold->escape && now-hold->escape>=holdToEnd) {leaving=now+7000000;app->write("o");return;}
    if (now-told<100000) return;
    told=now;
    app->write(hold->escape?"e":hold->touched>seen?"t":"a");
    seen=hold->touched;
}
}
