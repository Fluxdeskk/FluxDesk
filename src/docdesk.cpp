#include "docdesk.h"
#include "codewindow.h"
#include "collaboration.h"
#include "commands.h"
#include "companion.h"
#include "log.h"
#include "shareddocs.h"
#include <QCryptographicHash>
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <algorithm>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
namespace {
// Of what these programs say to each other, and of the files. One that still
// runs after an update can be of another.
constexpr char version=1;
constexpr int patience=8; // Tries, until it is clear that nobody will answer.
// The windows of visits cannot look into a program with the rights of an
// administrator, so they would not trust it with their visitors.
bool elevated() {
#ifdef Q_OS_WIN
    HANDLE token=nullptr;
    TOKEN_ELEVATION rights{};
    DWORD size=0;
    const bool known=OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token) && GetTokenInformation(token,TokenElevation,&rights,sizeof(rights),&size);
    if (token) CloseHandle(token);
    return known && rights.TokenIsElevated;
#else
    return false;
#endif
}
}
DocDesk::DocDesk(SharedDocs *docs,bool first,QObject *parent):QObject(parent),docs(docs),first(first && (alsoElevated || !elevated())),
    name("FluxDocs-"+QString::fromLatin1(QCryptographicHash::hash(docs->folder().toUtf8(),QCryptographicHash::Sha256).toHex().left(32))),
    lock(QDir(docs->folder()).filePath("desk.lock")) {
    QDir().mkpath(docs->folder());
    lock.setStaleLockTime(0); // Only the end of its program ends it.
    again.setSingleShot(true);
    connect(&again,&QTimer::timeout,this,&DocDesk::look);
    look();
}
DocDesk::~DocDesk() {
    if (way) way->disconnect(this);
    close();
}

// ---- Where it is --------------------------------------------------------------
void DocDesk::look() {
    if (way || (place!=Place::Nowhere && place!=Place::Alone)) return;
    auto *socket=new QLocalSocket;
    if (Commands::reach(*socket,name)) {
        if (place==Place::Nowhere) place=Place::Asking;
        way=new Courier(socket,this);
        connect(way,&Courier::received,this,&DocDesk::answered);
        connect(way,&Courier::closed,this,&DocDesk::lost);
        QTimer::singleShot(2000,way,[this]{if (place!=Place::There) {tries+=3;lost();}}); // It stands still.
        way->send(Courier::DeskHello,QByteArray(1,version)+char(first));
        return;
    }
    delete socket;
    if (keep()) return;
    if (place==Place::Alone) return again.start(10000);
    // Someone has it and does not answer yet, or not any more.
    if (++tries<patience) return again.start(150);
    qCWarning(lcFiles)<<"Another FluxDesk of this person keeps the shared documents and does not answer. Their visitors do not meet.";
    settle(Place::Alone);
    again.start(10000);
}
bool DocDesk::keep() {
#ifdef Q_OS_WIN
    // Windows ends programs at sign-out without a word, so the file of an earlier one can be there. Nobody can delete that of a living one.
    QFile::remove(QDir(docs->folder()).filePath("desk.lock"));
#endif
    if (!lock.tryLock(0)) return false;
    server=new QLocalServer(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(name);
    if (!server->listen(name)) {
        qCWarning(lcFiles).noquote()<<"Visitors of another process cannot reach the shared documents:"<<server->errorString();
        delete std::exchange(server,nullptr);lock.unlock();
        return false;
    }
    connect(server,&QLocalServer::newConnection,this,[this]{while (auto *socket=server?server->nextPendingConnection():nullptr) enter(socket);});
    settle(Place::Here);
    return true;
}
void DocDesk::settle(Place where) {
    const auto before=std::exchange(place,where);
    tries=0;
    if (before==Place::Alone) return; // They are here already.
    docs->reload();
    if (channel) {channel->aside=false;channel->shareDocuments(docs->allowed());}
    if (const auto id=std::exchange(opened,{});!id.isEmpty()) CodeWindow::openDoc(id);
    if (std::exchange(wanted,false)) open();
}
void DocDesk::open() {
    if (here()) return CodeWindow::open(nullptr);
    if (place!=Place::There) {wanted=true;return;}
#ifdef Q_OS_WIN
    // Someone clicked in this program, so only this one can let the other come to the front.
    ULONG id=0;
    if (auto *socket=way->findChild<QLocalSocket *>();socket && GetNamedPipeServerProcessId(HANDLE(socket->socketDescriptor()),&id)) AllowSetForegroundWindow(id);
#endif
    way->send(Courier::DeskOpen);
}
// Leaves it to the next one, with everything saved.
void DocDesk::close() {
    again.stop();
    if (channel) {channel->aside=true;emit channel->documentsReady(false);}
    const auto all=guests.keys();
    for (auto *guest:all) delete std::exchange(guests[guest].line,nullptr);
    if (here()) docs->saveAll();
    delete std::exchange(server,nullptr);
    lock.unlock();
    for (auto *guest:all) dismiss(guest);
    place=Place::Nowhere;
}

// ---- The visitor of this program ----------------------------------------------
void DocDesk::serve(Courier *a,PipeTools *c,const QString &who) {
    agent=a;channel=c;visitor=who;
    channel->aside=!here();
    if (here()) channel->shareDocuments(docs->allowed());
    else if (place==Place::There) bring();
}
void DocDesk::left() {
    agent=nullptr;channel=nullptr;
    if (place==Place::There) way->close();
}
void DocDesk::ready(bool on,const QByteArray &mark) {
    if (place==Place::There) way->send(Courier::DocumentsReady,on?'1'+mark:QByteArray("0"));
    else if (here() && channel) emit channel->documentsReady(on,mark);
}
void DocDesk::heard(const QByteArray &message) {
    if (place==Place::There) {
        owed+=message.size();
        way->send(Courier::DocumentReceived,message);
    } else if (here() && channel) emit channel->documentReceived(message);
    // Nobody has the desk for a moment. Whoever gets it begins anew with them.
    else if (agent) agent->send(Courier::DocumentConsumed,QByteArray::number(message.size()));
}
void DocDesk::bring() {
    channel->aside=true;
    emit channel->documentsReady(false);
    way->send(Courier::DeskVisit,visitor.toUtf8());
}
void DocDesk::answered(int kind,const QByteArray &body) {
    switch (kind) {
    case Courier::DeskWelcome:
        if (place==Place::Alone) {
            // There is one again. What was written here goes there with the window.
            if (auto *window=CodeWindow::now()) {wanted=true;window->close();}
            if (channel) {channel->aside=true;emit channel->documentsReady(false);}
            docs->saveAll();
        }
        place=Place::There;tries=0;
        if (agent && channel) bring();
        if (std::exchange(wanted,false)) open();
        return;
    case Courier::DeskYours: if (!body.isEmpty()) opened=body;return; // Asked twice, it says so once.
    case Courier::DeskArrived: emit arrived(QString::fromUtf8(body));return;
    case Courier::DocumentConsumed:
        owed-=std::min(owed,body.toLongLong());
        if (agent) agent->send(Courier::DocumentConsumed,body);
        return;
    case Courier::SendDocument: if (agent) agent->send(Courier::SendDocument,body);return;
    // A rule for this computer counts whatever the other program knows of it.
    case Courier::ShareDocuments: if (agent) agent->send(Courier::ShareDocuments,docs->allowed()?body:QByteArray(1,'\0'));return;
    }
}
void DocDesk::lost() {
    if (!way) return;
    way->disconnect(this);way->close();std::exchange(way,nullptr)->deleteLater();
    if (const auto rest=std::exchange(owed,0);rest && agent) agent->send(Courier::DocumentConsumed,QByteArray::number(rest));
    if (place==Place::Alone) return again.start(10000);
    const bool was=std::exchange(place,Place::Nowhere)==Place::There;
    if (was) tries=0;
    else if (++tries>=patience) {
        qCWarning(lcFiles)<<"The FluxDesk that keeps the shared documents is of another version. Their visitors do not meet until it was restarted.";
        settle(Place::Alone);
        return again.start(10000);
    }
    // FluxDesk itself comes before the window of a visit.
    again.start(first?50:was?400:200);
}

// ---- The visitors of the others -------------------------------------------------
void DocDesk::enter(QLocalSocket *socket) {
    auto *guest=new Courier(socket,this);
    guests.insert(guest,{});
    connect(guest,&Courier::closed,this,[this,guest]{dismiss(guest);});
    connect(guest,&Courier::received,this,[this,guest,socket](int kind,const QByteArray &body){
        if (!guests.contains(guest)) return;
        if (guests.value(guest).known) return hear(guest,kind,body);
        if (kind!=Courier::DeskHello || body.size()!=2 || body[0]!=version || !Commands::mine(*socket,true)) return dismiss(guest);
        guests[guest].known=true;
        if (body[1] && !first) return giveUp(guest);
        guest->send(Courier::DeskWelcome);
    });
    QTimer::singleShot(10000,guest,[this,guest]{if (guests.contains(guest) && !guests.value(guest).known) dismiss(guest);});
}
void DocDesk::hear(Courier *guest,int kind,const QByteArray &body) {
    const auto at=guests.value(guest);
    switch (kind) {
    case Courier::DeskVisit: {
        if (at.line) return;
        const auto who=QString::fromUtf8(body);
        auto *tools=new PipeTools(guest,guest);
        auto *line=new DocLine(docs,true,who,guest);
        line->setName(who,true);
        guests[guest]={true,tools,line};
        carry(tools,line);
        line->setLive(true);
        connect(docs,&SharedDocs::arrived,line,[guest,line](SharedDoc *doc,DocLine *from){if (from==line) guest->send(Courier::DeskArrived,doc->title().toUtf8());});
        connect(docs,&SharedDocs::allowedChanged,tools,[tools](bool on){tools->shareDocuments(on);});
        return tools->shareDocuments(docs->allowed());
    }
    case Courier::DocumentsReady: if (at.channel) emit at.channel->documentsReady(body.startsWith('1'),body.mid(1));return;
    case Courier::DocumentReceived: if (at.channel) emit at.channel->documentReceived(body);return;
    case Courier::DeskOpen: return CodeWindow::open(nullptr);
    }
}
void DocDesk::dismiss(Courier *guest) {
    if (!guests.contains(guest)) return;
    delete guests.take(guest).line;
    guest->disconnect(this);guest->close();guest->deleteLater();
}
void DocDesk::giveUp(Courier *to) {
    QByteArray open;
    if (auto *window=CodeWindow::now()) {
        if (window->doc()) open=window->doc()->id;
        window->close();
    }
#ifdef Q_OS_WIN
    // The window opens there now, and only the one that has the front can give it away.
    ULONG id=0;
    if (auto *socket=to->findChild<QLocalSocket *>();socket && GetNamedPipeClientProcessId(HANDLE(socket->socketDescriptor()),&id)) AllowSetForegroundWindow(id);
#endif
    to->send(Courier::DeskYours,open);
    close();
    again.start(700); // The other one is at it by then.
}
}
