#pragma once
// Several people with a FluxDesk each, and the connections between them, in one
// process. For shareddocs.cpp and codewindow.cpp.
#include "shareddocs.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <deque>
#include <functional>
#include <map>
#include <stdexcept>
using namespace flux;
static void check(bool value,const char *reason) {
    if (!value) throw std::runtime_error(reason);
}
namespace {
// Someone with a FluxDesk. Their folder outlives a restart of it.
struct Someone {
    explicit Someone(const QString &name):name(name) {start();}
    QString name;
    QTemporaryDir folder;
    std::unique_ptr<SharedDocs> docs;
    QList<QByteArray> arrived;
    void start() {
        docs=std::make_unique<SharedDocs>(folder.path());
        docs->setMyName(name);
        QObject::connect(docs.get(),&SharedDocs::arrived,docs.get(),[this](SharedDoc *doc,DocLine *){arrived.append(doc->id);});
    }
    SharedDoc *doc(const QByteArray &id) {return docs->open(id);}
};
// A document of theirs by its number, as the program itself goes about it. One that nobody looks at or shares is put away
// after two seconds. On a slow machine those are over in the middle of a test, and a pointer to it leads nowhere.
struct Page {
    Page(Someone &of,const QByteArray &id):of(&of),id(id) {}
    operator SharedDoc *() const {return of->doc(id);}
    SharedDoc *operator->() const {auto *doc=of->doc(id);check(doc,"A document is gone");return doc;}
    Someone *of;
    QByteArray id;
};
// What a window would show: only what it was told.
struct Mirror {
    explicit Mirror(SharedDoc *doc):doc(doc),shown(doc->text()) {
        doc->look(true);
        QObject::connect(doc,&SharedDoc::edited,&here,[this](const QList<SharedText::Edit> &edits,qsizetype){
            for (const auto &e:edits) {check(e.at>=0 && e.at+e.removed<=shown.size(),"A step is outside of the text");shown.replace(e.at,e.removed,e.added);}
            check(shown==this->doc->text(),"The window shows something else");
        });
        QObject::connect(doc,&SharedDoc::refused,&here,[this]{++refused;});
    }
    ~Mirror() {if (doc) doc->look(false);}
    void type(qsizetype at,qsizetype removed,const QString &added) {
        if (!doc->editable()) return;
        shown.replace(at,removed,added);
        doc->edit(at,removed,added);
        check(shown==doc->text(),"An own change went wrong");
        doc->place(at+added.size(),at+added.size());
    }
    QObject here;
    QPointer<SharedDoc> doc;
    QString shown;
    int refused=0;
};
QRandomGenerator dice(1);
QStringList latest; // What went over the connections last, for when a test cannot go on.
// Two ways lead across, as in a real connection, and they do not wait for each other.
struct Wire {
    Wire(Someone &host,Someone &viewer):toViewer(host.docs.get(),true,viewer.name),toHost(viewer.docs.get(),false,host.name) {
        QObject::connect(&toViewer,&DocLine::send,&here,[this](const QByteArray &m,bool large){ways[large].push_back(m);if (large) ++pieces;else fullest=std::max(fullest,int(ways[0].size()));bytes+=m.size();});
        QObject::connect(&toHost,&DocLine::send,&here,[this](const QByteArray &m,bool large){ways[2+large].push_back(m);if (large) ++pieces;else fullest=std::max(fullest,int(ways[2].size()));bytes+=m.size();});
        for (auto *l:{&toViewer,&toHost}) QObject::connect(l,&DocLine::broken,&here,[this]{++broken;});
        toViewer.setAble(true);toHost.setAble(true);
    }
    bool step() {
        const int first=dice.bounded(4);
        for (int i=0;i<4;++i) {
            auto &way=ways[(first+i)%4];
            if (way.empty()) continue;
            const auto m=way.front();way.pop_front();
            check(m.size()<=32768,"A message is larger than a connection takes");
            const bool right=(first+i)%4<2;
            latest.append(QString("%1 to %2: %3 %4").arg(right?toHost.name():toViewer.name(),right?toViewer.name():toHost.name()).arg(QChar(m[0])).arg(m.size()));
            if (latest.size()>60) latest.removeFirst();
            (right?toHost:toViewer).receive(m);
            return true;
        }
        return false;
    }
    QObject here;
    std::deque<QByteArray> ways[4];
    DocLine toViewer,toHost;
    int fullest=0; // How many small messages were on the way at a time.
    int broken=0,pieces=0;
    qint64 bytes=0;
};
QList<Wire *> wires;
// Until nothing is on its way and nobody has anything left to say.
void calm(int rounds=3) {
    int quiet=0;
    QElapsedTimer clock;clock.start();
    while (quiet<rounds) {
        bool moved=false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,5);
        for (auto *w:wires) while (w->step()) moved=true;
        if (moved) quiet=0;else {++quiet;QThread::msleep(35);}
        if (clock.elapsed()>15000) {qWarning().noquote()<<latest.join("\n");check(false,"It never comes to rest");}
    }
    for (auto *w:wires) check(!w->broken,"A connection between honest copies broke");
}
void scatter(int steps) {
    // Some messages arrive, others are still under way.
    for (int i=0;i<steps;++i) {if (!wires.isEmpty()) wires[dice.bounded(wires.size())]->step();if (i%8==0) QCoreApplication::processEvents();}
}
struct Joined {
    Joined(Someone &host,Someone &viewer):wire(std::make_unique<Wire>(host,viewer)) {wires.append(wire.get());}
    ~Joined() {wires.removeOne(wire.get());}
    Wire *operator->() const {return wire.get();}
    std::unique_ptr<Wire> wire;
};
}
