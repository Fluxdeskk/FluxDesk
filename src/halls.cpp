#include "halls.h"
#include "guard.h"
#include "saveddevices.h"
#include <QThread>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

extern "C" void fx_settle();
namespace flux {
int Halls::most(qint64 pixels) {
    qint64 memory=0;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX all{};all.dwLength=sizeof all;
    if (GlobalMemoryStatusEx(&all)) memory=qint64(all.ullTotalPhys);
#else
    memory=qint64(sysconf(_SC_PHYS_PAGES))*sysconf(_SC_PAGESIZE);
#endif
    // About eight pictures each, from the capture to the encoder. The rest of
    // the memory is for everything else. Three always got in.
    return int(std::clamp<qint64>(memory/4/(std::max<qint64>(1,pixels)*4*8),3,99));
}
#if defined(Q_OS_MACOS) && !defined(FLUX_MOBILE)
void readyCapture(); // mac.mm
#endif
void startTransport(Link *link,QObject *owner) {
    auto *io=new QThread(owner);io->setObjectName("Session transport");
    link->moveToThread(io);
    QObject::connect(link,&QObject::destroyed,io,&QThread::quit,Qt::DirectConnection);
    QObject::connect(io,&QThread::finished,io,&QObject::deleteLater);
    io->start(QThread::HighestPriority);
}
void finishTransports(QObject *owner) {
    for (auto *thread:owner->findChildren<QThread *>(QString(),Qt::FindDirectChildrenOnly)) thread->wait();
    // Sessions that just ended still say goodbye, which takes a moment.
    fx_settle();
}
Halls::~Halls() {
    close(true);
    finishTransports(this);
}
void Halls::drop(int way) {
    auto *l=std::exchange(ways[way],{}).link;
    if (!l) return;
    l->disconnect(this);
    QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();},Qt::QueuedConnection);
}
bool Halls::use(int way,bool wanted,const QByteArray &keys,RelayAccess relays,const std::function<QByteArray()> &secret) {
    auto &w=ways[way];
    if (w.link) {
        // Relays can only change once nobody is inside.
        w.renew|=!wanted || w.relays!=relays || w.kinds!=Guard::kinds();
        if (w.renew && w.inside.isEmpty()) drop(way);
        else {
            QMetaObject::invokeMethod(w.link,[l=w.link,keys,wanted]{l->allowSaved(keys);l->admitVisitors(wanted);});
            return true;
        }
    }
    if (!wanted) return true;
    auto key=secret();
    const auto port=Saved::port(Saved::publicKey(key));
    if (!port) return false;
    auto *l=new Link;
    w.link=l;w.relays=relays;w.kinds=Guard::kinds();
    startTransport(l,this);
#if defined(Q_OS_MACOS) && !defined(FLUX_MOBILE)
    readyCapture();
#endif
    connect(l,&Link::finished,this,[this,l,way](const QString &error){
        if (ways[way].link!=l) return;
        ways[way]={};
        l->deleteLater();
        emit ended(way,error);
    });
    connect(l,&Link::visitorArrived,this,[this,l,way](quint64 visitor,QByteArray peer){
        if (ways[way].link==l) emit arrived(way,visitor,peer);
        else Link::turnAway(visitor);
    });
    QMetaObject::invokeMethod(l,[l,port,key,keys,relays]() mutable {l->openSaved(port,std::move(key),keys,relays,{},true);});
    return true;
}
bool Halls::allow(int way,const QByteArray &keys) {
    auto *l=ways[way].link;
    if (l) QMetaObject::invokeMethod(l,[l,keys]{l->allowSaved(keys);},Qt::BlockingQueuedConnection);
    return l;
}
void Halls::close(bool everyone) {
    for (int way=0;way<2;++way) {
        auto &w=ways[way];
        if (!w.link) continue;
        if (everyone || w.inside.isEmpty()) {drop(way);continue;}
        w.renew=true;
        QMetaObject::invokeMethod(w.link,[l=w.link]{l->admitVisitors(false);});
    }
}
void Halls::enter(int way,Link *visitor) {
    ways[way].inside.insert(visitor);
    const auto left=[this,way,visitor]{
        auto &w=ways[way];
        if (!w.inside.remove(visitor) || !w.inside.isEmpty() || !w.renew) return;
        drop(way);
        emit ended(way,{});
    };
    connect(visitor,&Link::finished,this,left);
    connect(visitor,&QObject::destroyed,this,left);
}
}
