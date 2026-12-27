// Several programs of one person, as the service of Windows makes them: every
// visit has a window in a process of its own, and FluxDesk itself may run too.
// Their visitors meet all the same, whichever of them comes, goes or crashes.
// This process plays the service, the visitors and FluxDesk.
#include "codewindow.h"
#include "companion.h"
#include "docdesk.h"
#include "shareddocs.h"
#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocalServer>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
using namespace flux;
namespace {
void check(bool value,const char *reason) {if (!value) throw std::runtime_error(reason);}
bool until(int limit,const std::function<bool()> &done) {
    QElapsedTimer clock;clock.start();
    while (!done()) {
        if (clock.elapsed()>limit) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(1);
    }
    return true;
}
// Someone who visits this computer, with what the service does for the visit.
struct Visit {
    QLocalServer door;
    QProcess window;
    Courier *way=nullptr;
    QTemporaryDir folder;
    SharedDocs docs{folder.path()};
    DocLine line{&docs,false,"Office-PC"};
    qint64 waiting=0; // Bytes that nobody there has dealt with yet.
    explicit Visit(const QString &name) {
        docs.setMyName(name);
        const auto id=QUuid::createUuid().toString(QUuid::Id128).left(12); // macOS has no room for a longer name.
        check(door.listen("FluxDesk.Visit."+id),"no way for the window of a visit");
        QObject::connect(&door,&QLocalServer::newConnection,&door,[this,name]{
            way=new Courier(door.nextPendingConnection(),&door);
            QObject::connect(way,&Courier::received,&door,[this](int kind,const QByteArray &body){
                if (kind==Courier::ShareDocuments) {
                    // As the agent does: off and on again, for whoever is new at it.
                    line.setAble(false);way->send(Courier::DocumentsReady,"0");
                    if (body=="\1") {way->send(Courier::DocumentsReady,"1");line.setAble(true);}
                } else if (kind==Courier::SendDocument) line.receive(body.mid(1));
                else if (kind==Courier::DocumentConsumed) waiting-=body.toLongLong();
            });
            QObject::connect(way,&Courier::closed,&door,[this]{line.setAble(false);line.setLive(false);});
            VisitInfo visit;
            visit.key=name.toUtf8().leftJustified(32,'.');visit.name=name;
            visit.cfg.screens.append({"one","One",{0,0,640,360},{640,360}});
            way->send(Courier::Started,visit.pack());
        });
        QObject::connect(&line,&DocLine::send,&door,[this](const QByteArray &m,bool){if (way) {waiting+=m.size();way->send(Courier::DocumentReceived,m);}});
        line.setLive(true);
        window.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        window.start(QCoreApplication::applicationFilePath(),{"-platform","offscreen","--visit",id});
    }
    ~Visit() {
        if (way) {way->disconnect();way->close();}
        window.disconnect();
        if (!window.waitForFinished(2000)) {window.kill();window.waitForFinished(2000);}
    }
    bool runs() const {return window.state()==QProcess::Running;}
    // The service ends the visit. What the window does then is up to it.
    void end() {way->close();line.setAble(false);line.setLive(false);}
    QByteArray ask(const QByteArray &what) {
        window.readAllStandardOutput();
        window.write(what+'\n');
        check(until(8000,[&]{return window.canReadLine() || !runs();}),"the window of a visit does not answer");
        return window.readLine().trimmed();
    }
    bool keeps() {return ask("state").contains("here");}
    bool shows() {return ask("state").contains("open");}
    SharedDoc *doc() {return docs.latest(&line);}
};
bool same(SharedDoc *a,SharedDoc *b) {return a && b && a->live() && b->live() && !a->loading() && !b->loading() && a->text()==b->text();}
bool sees(SharedDoc *doc,const QString &name) {
    if (doc) for (const auto &p:doc->people()) if (p.name==name) return true;
    return false;
}

void meet() {
    auto anna=std::make_unique<Visit>("Anna"),ben=std::make_unique<Visit>("Ben");
    check(until(20000,[&]{return anna->line.ready() && ben->line.ready();}),"the visitors do not get to the documents");
    check(anna->keeps()!=ben->keeps(),"not exactly one program has the documents");
    auto *hers=anna->docs.create("plan.md","one\n");
    anna->docs.share(hers,&anna->line,true);
    check(until(8000,[&]{return same(hers,ben->doc());}),"what one visitor shares does not reach the other one");
    auto *his=ben->doc();
    hers->look(true);his->look(true); // Both have it open, so it stays when nobody is connected.
    his->edit(his->size(),0,"two\n");
    check(until(8000,[&]{return hers->text()=="one\ntwo\n";}),"what the other visitor writes does not come back");
    check(until(3000,[&]{return sees(hers,"Ben") && sees(his,"Anna");}),"the visitors do not see each other");
    check(until(3000,[&]{return !anna->waiting && !ben->waiting;}),"something is never dealt with");

    // The program that has the documents crashes, in the middle of something.
    auto &keeper=anna->keeps()?anna:ben;auto &other=&keeper==&anna?ben:anna;
    auto *left=&other==&anna?hers:his;
    const auto saved=[&]{return SharedDocs::read(SharedDocs::here().path(left->id));};
    check(until(5000,[&]{return saved()==left->text();}),"the documents are not saved");
    left->edit(0,0,QString(200000,'x')+'\n');
    keeper->window.kill();
    check(until(12000,[&]{return other->keeps();}),"nobody takes over the documents");
    left->edit(0,0,"zero\n");
    check(until(12000,[&]{return left->live() && saved()==left->text();}),"the documents do not go on in the other program");
    check(until(3000,[&]{return !other->waiting;}),"what the crashed program had is never dealt with");
    check(left->text().startsWith("zero\nxxx") && left->text().endsWith("one\ntwo\n"),"something was lost");

    // FluxDesk itself opens, and has them from then on.
    auto app=std::make_unique<DocDesk>(&SharedDocs::here(),true);
    check(until(12000,[&]{return app->here() && !other->keeps() && same(left,SharedDocs::here().latest(nullptr));}),"FluxDesk does not get the documents");
    Visit cleo("Cleo");
    check(until(20000,[&]{return same(left,cleo.doc()) && sees(left,"Cleo");}),"a later visitor does not join them");
    check(!CodeWindow::now(),"a window opens by itself");
    cleo.ask("window");
    check(until(5000,[&]{return CodeWindow::now() && CodeWindow::now()->doc() && CodeWindow::now()->doc()->text()==left->text();}) && !cleo.shows(),
          "Shared code in the window of a visit does not open it where the documents are");
    // What a workspace forbids on this computer counts for the visitors of the other programs too.
    SharedDocs::here().setAllowed(false);
    check(until(5000,[&]{return !cleo.line.ready();}),"A rule of this computer does not count for everyone");
    until(2500,[]{return false;}); // Long enough that everyone has saved and put away what they have.
    SharedDocs::here().setAllowed(true);
    check(until(8000,[&]{return same(left,cleo.doc());}),"it does not go on after that");
    cleo.doc()->edit(0,0,"minus one\n");
    check(until(5000,[&]{return CodeWindow::now()->editor()->toPlainText().startsWith("minus one\nzero");}),"the window does not show what a visitor writes");
    CodeWindow::now()->close();

    // It quits, and one of the others has them again.
    app.reset();
    check(until(12000,[&]{return other->keeps()!=cleo.keeps() && same(left,cleo.doc());}),"the documents do not outlive FluxDesk");
}

// Whoever writes when a visit ends keeps the window.
void stay() {
    auto dora=std::make_unique<Visit>("Dora");
    check(until(20000,[&]{return dora->line.ready();}) && dora->keeps(),"the only program does not have the documents");
    auto *doc=dora->docs.create("last.txt","word");
    dora->docs.share(doc,&dora->line,true);
    check(until(8000,[&]{return doc->live();}),"the document did not arrive");
    dora->ask("window");
    check(until(5000,[&]{return dora->shows();}),"the window does not open");
    dora->end();
    until(1500,[]{return false;});
    check(dora->runs() && dora->shows(),"the window goes along with the visit");
    // Someone else comes while it is open, and FluxDesk itself opens.
    Visit emil("Emil");
    check(until(20000,[&]{return emil.line.ready();}) && !emil.keeps(),"the window that is left does not take the next visitor");
    auto app=std::make_unique<DocDesk>(&SharedDocs::here(),true);
    check(until(12000,[&]{return CodeWindow::now() && CodeWindow::now()->doc() && CodeWindow::now()->doc()->text()=="word";}),"the open document does not move to FluxDesk");
    check(until(5000,[&]{return !dora->runs();}),"the program of the visit that is over stays without a window");
    CodeWindow::now()->close();
    app.reset();
    check(until(12000,[&]{return emil.keeps();}),"nobody has the documents");
    emil.ask("window");
    check(until(5000,[&]{return emil.shows();}),"the window does not open");
    emil.end();
    check(emil.ask("close")=="closed" && until(5000,[&]{return !emil.runs();}),"closing the window does not end its program");
}

// One that cannot be talked to, for example of an earlier version.
void alone() {
    QTemporaryDir folder;
    QLockFile theirs(folder.filePath("desk.lock"));
    check(theirs.tryLock(0),"no lock");
    SharedDocs docs(folder.path());
    DocDesk desk(&docs,false);
    check(!desk.here(),"it takes what somebody else has");
    check(until(8000,[&]{return desk.here();}),"it waits for ever for one that does not answer");
    check(QDir(folder.path()).exists("desk.lock"),"it takes the lock away from the other one");
    // One that answers takes its place. This one goes there, and has them again after it.
    theirs.unlock();
    SharedDocs others(folder.path());
    auto second=std::make_unique<DocDesk>(&others,false);
    check(second->here(),"a new one does not take what nobody has");
    check(until(15000,[&]{return !desk.here();}) && second->here(),"two programs keep the same documents for ever");
    second.reset();
    check(until(5000,[&]{return desk.here() && !QLockFile(folder.filePath("desk.lock")).tryLock(0);}),"it does not become the one when the other is gone");
}

// The process of a visit: what the app does with --companion, and it does what this test says.
int visit(QApplication &app,const QString &id) {
    std::thread([]{
        std::string line;
        while (std::getline(std::cin,line)) QMetaObject::invokeMethod(qApp,[line]{
            Companion *visit=nullptr;
            for (auto *w:QApplication::topLevelWidgets()) if (auto *c=qobject_cast<Companion *>(w)) visit=c;
            QByteArray answer=line=="close"?"closed":"yes";
            if (line=="window" && visit) visit->findChild<QPushButton *>("sharedCode")->click();
            if (line=="close" && CodeWindow::now()) CodeWindow::now()->close();
            if (line=="state") {
                answer=CodeWindow::now()?"open ":"shut ";
                if (visit && visit->findChild<DocDesk *>()->here()) answer+="here";
            }
            std::cout<<answer.constData()<<std::endl;
        },Qt::QueuedConnection);
    }).detach();
    // The thread above keeps the input for itself, and exit() would wait for that on Linux.
    std::_Exit(runCompanion(app,id));
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QStandardPaths::setTestModeEnabled(true);
    const bool service=app.arguments().value(1)!="--visit";
    if (service) qputenv("FLUX_DESK_TEST",QByteArray::number(app.applicationPid()));
    app.setOrganizationName("FluxDeskTest");app.setApplicationName("Desk-"+qEnvironmentVariable("FLUX_DESK_TEST"));
    if (!service) return visit(app,app.arguments().value(2));
    DocDesk::alsoElevated=true;
    int result=0;
    const auto only=app.arguments().value(1);
    try {
        if (only.isEmpty() || only=="meet") meet();
        if (only.isEmpty() || only=="stay") stay();
        if (only.isEmpty() || only=="alone") alone();
        qInfo().noquote()<<"Documents of several programs passed";
    } catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    delete CodeWindow::now();
    const auto place=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (place.contains("Desk-"+qEnvironmentVariable("FLUX_DESK_TEST"))) QDir(place).removeRecursively();
    QSettings().clear();
    return result;
}
