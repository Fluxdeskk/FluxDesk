// What FluxDesk offers a saved device by itself, from the permission to the
// windows: a terminal, the files of both computers, ports and Remote Desktop.
// Door and viewer run in this process and meet over the network of this
// computer. No SSH server is needed. Settings, files and the configuration of
// the shell are in a folder of this check.
#include "design.h"
#include "errands.h"
#include "mcptools.h"
#include "secretstore.h"
#include "shelldoor.h"
#include "sshdesktop.h"
#include "sshwindow.h"
#include "terminal.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFrame>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QDropEvent>
#include <QNetworkInterface>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <csignal>
#include <cstdlib>

using namespace flux;
namespace {
QString pictures;
void check(bool ok,const QString &what) {
    if (ok) return;
    qCritical().noquote()<<"FAILED:"<<what;
    for (auto *w:QApplication::topLevelWidgets()) if (w->isVisible()) for (auto *l:w->findChildren<QLabel *>()) if (l->isVisible() && !l->text().isEmpty()) qInfo().noquote()<<"  "<<l->text().left(200);
    for (auto *w:QApplication::topLevelWidgets()) if (auto *q=w->findChild<QTableWidget *>("sshQueue"))
        for (int r=0;r<q->rowCount();++r) qInfo().noquote()<<"   copy"<<q->item(r,0)->text()<<"·"<<q->item(r,2)->text();
    std::_Exit(1);
}
bool wait(const std::function<bool()> &done,int ms=15000) {
    QElapsedTimer t;t.start();
    while (!done()) {
        if (t.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(2);
    }
    return true;
}
bool write(const QString &path,const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);return f.open(QIODevice::WriteOnly) && f.write(data)==data.size();
}
QByteArray read(const QString &path) {QFile f(path);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();}
void shoot(QWidget *w,const QString &name) {
    if (pictures.isEmpty()) return;
    wait([]{return false;},150);
    w->grab().save(pictures+"/"+name+".png");
}
template<class T> T *dialog(const QString &name={}) {
    T *found=nullptr;
    wait([&]{for (auto *w:QApplication::topLevelWidgets()) if (auto *d=qobject_cast<T *>(w);d && d->isVisible() && (name.isEmpty() || d->objectName()==name)) found=d;return found!=nullptr;},8000);
    return found;
}
void press(QWidget *d,const QString &text) {
    for (auto *b:d->findChildren<QPushButton *>()) if (b->text().remove('&')==text) {b->click();return;}
    check(false,"no button "+text);
}
int rowOf(QTableWidget *t,const QString &name) {
    for (int r=0;r<t->rowCount();++r) if (t->item(r,0)->text()==name) return r;
    return -1;
}
void choose(QTableWidget *t,const QString &name) {
    t->window()->activateWindow();
    check(wait([&]{return rowOf(t,name)>=0;}),name+" is listed");
    t->setFocus();t->setCurrentCell(rowOf(t,name),0);t->selectRow(rowOf(t,name));
}

struct Host {
    QByteArray desk,viewer;
    Saved::Device guest;
    ShellDoor door;
    SshHost open(const QHostAddress &here) {
        desk=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
        viewer=Saved::publicKey(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),desk));
        guest.key=viewer;guest.name="Laptop";guest.local=true;guest.displays={"1|Main|x|0,0,1,1,1,1"};
        // Neither control nor the permission alone is enough.
        QSettings().setValue("sshDoor",false);
        for (const auto &[control,terminal]:{std::pair(false,false),std::pair(true,false),std::pair(false,true)}) {
            guest.control=control;guest.terminal=terminal;
            check(Saved::save(guest,true),"keeping a device");
            door.update(true,RelayAccess::Disabled);
            check(door.keyFor(true).isEmpty(),"no door without both");
        }
        guest.control=guest.terminal=true;
        check(Saved::save(guest,true),"allowing it");
        door.update(false,RelayAccess::Disabled);
        check(door.keyFor(true).isEmpty(),"none under team rules");
        door.update(true,RelayAccess::Disabled);
        check(ShellDoor::answers() && door.keyFor(true).size()==32,"a door with the SSH server turned off");
        // Someone else for whom it stays open.
        auto other=guest;other.key=Saved::publicKey(QByteArray(32,'o'));other.name="Desk";
        check(Saved::save(other,true),"another device");
        const auto computer=Saved::fromHost(Saved::hostInfo(desk,true,{here}));
        check(Saved::save(computer,false),"saving the computer");
        check(!SshHosts::device(desk,true) && !SshHosts::device(desk,false),"nothing before it was told");
        check(Saved::setOwnShell(desk,door.keyFor(true),"anna",2),"keeping the offer");
        const auto own=SshHosts::device(desk,true);
        check(own && !SshHosts::device(desk,false) && own->own && own->user=="anna" && own->system==2,"only what was offered");
        // With an SSH server beside it, then without this again.
        check(Saved::setShell(desk,door.keyFor(true),"anna") && SshHosts::devices().size()==2,"both ways");
        check(Saved::setOwnShell(desk,{},{},0) && !SshHosts::device(desk,true) && SshHosts::device(desk,false),"taken back");
        check(Saved::setOwnShell(desk,door.keyFor(true),"anna",1),"offered again");
        const auto block=SshHosts::configBlock(*SshHosts::device(desk,true));
        check(block.contains(" shell\n") && block.contains("-shell\n") && !SshHosts::configBlock(*SshHosts::device(desk,false)).contains("shell"),"each way for other programs: "+block);
        check(!Saved::setOwnShell(QByteArray(32,'x'),door.keyFor(true),"anna",1),"not for a stranger");
        return *SshHosts::device(desk,true);
    }
    void permit(bool on) {
        guest.terminal=on;
        check(Saved::save(guest,true),"changing the permission");
        door.update(true,RelayAccess::Disabled);
    }
};
void terminal(const SshHost &host) {
    auto *w=SshWindow::open(host);
    check(w && wait([&]{return w->ready();}),"the way in without a question");
    check(QApplication::activeModalWidget()==nullptr,"nobody is asked");
    check(wait([&]{return w->terminal() && w->terminal()->running();}),"a shell");
    auto *t=w->terminal();
    w->session()->type(t->id(),"echo answer:$((6*7)) lang:$LANG\r");
    check(wait([&]{return t->everything().contains("answer:42 lang:") && t->everything().contains("UTF-8");}),"a shell that answers: "+t->everything());
    shoot(w,"shell-terminal");
    w->session()->type(t->id(),"exit\r");
    // A shell that ended at once stays to be read, so its window is closed here.
    check(wait([&]{return !t->running();}),"its end");
    w->close();
    check(wait([]{return SshWindow::windows().isEmpty();}),"the window goes");
}
void files(const SshHost &host,const QString &home) {
    const auto here=QDir(home).canonicalPath()+"/here",there=QDir(home).canonicalPath()+"/there";
    QByteArray big(30*1024*1024,0);
    for (qsizetype i=0;i<big.size();++i) big[i]=char((i*7)>>3^(i>>11));
    write(here+"/big.bin",big);write(here+"/note.txt","new");write(here+"/tree/deep/a.txt","a");write(here+"/.secret","x");
    write(there+"/note.txt","old there");QDir().mkpath(there);
    auto *w=SshWindow::open(host,nullptr,SshWindow::First::Files);
    check(w && wait([&]{return w->ready();}),"files without a terminal");
    auto *f=w->findChild<SshFiles *>();
    auto *ours=w->findChild<QTableWidget *>("sshHereTable"),*theirs=w->findChild<QTableWidget *>("sshFileTable"),*queue=w->findChild<QTableWidget *>("sshQueue");
    check(!w->terminal() && wait([&]{return !f->folder().isEmpty();}),"their home");
    f->openHere(here);f->open(there);
    check(wait([&]{return f->folder()==there && f->folderHere()==here && ours->rowCount()==3 && theirs->rowCount()==1;}),"both folders");
    w->resize(1100,640);
    check(ours->isVisible() && theirs->isVisible(),"side by side");
    // By keyboard: choose, copy, answer for all, go over, make and rename.
    choose(ours,"note.txt");
    QTest::keyClick(ours,Qt::Key_F5);
    auto *box=dialog<QMessageBox>();
    check(box && box->informativeText().contains("9 bytes"),"what is there and what comes: "+(box?box->informativeText():QString()));
    shoot(box,"shell-exists");
    press(box,"Keep both");
    check(wait([&]{return !f->busy() && theirs->rowCount()==2;}) && read(there+"/note (2).txt")=="new" && read(there+"/note.txt")=="old there","keeping both");
    ours->selectAll();QTest::keyClick(ours,Qt::Key_F5);
    box=dialog<QMessageBox>();
    check(box,"asked again");
    box->findChild<QCheckBox *>()->setChecked(true);press(box,"Replace");
    check(wait([&]{return !f->busy();},30000) && read(there+"/note.txt")=="new" && read(there+"/big.bin")==big && read(there+"/tree/deep/a.txt")=="a","folders and all");
    check(queue->isVisible() && queue->rowCount()==4,"what was copied is listed");
    shoot(w,"shell-files");
    QTest::keyClick(ours,Qt::Key_Right);
    check(w->focusWidget()==theirs,"over to the other side");
    QTest::keyClick(theirs,Qt::Key_F7);
    auto *ask=dialog<QInputDialog>();
    check(ask,"a name for a folder");ask->setTextValue("été");ask->accept();
    check(wait([&]{return QDir(there+"/été").exists() && rowOf(theirs,"été")>=0;}),"a new folder there");
    choose(theirs,"été");QTest::keyClick(theirs,Qt::Key_F2);
    ask=dialog<QInputDialog>();check(ask,"another name");ask->setTextValue("a/b");ask->accept();
    box=dialog<QMessageBox>();check(box && !QFile::exists(there+"/a"),"no slash in a name");box->accept();
    choose(theirs,"été");QTest::keyClick(theirs,Qt::Key_F2);
    ask=dialog<QInputDialog>();ask->setTextValue("winter");ask->accept();
    check(wait([&]{return rowOf(theirs,"winter")>=0;}),"renamed");
    choose(theirs,"winter");QTest::keyClick(theirs,Qt::Key_Return);
    check(wait([&]{return f->folder()==there+"/winter";}),"into it");
    QTest::keyClick(theirs,Qt::Key_Backspace);
    check(wait([&]{return f->folder()==there;}) && theirs->item(theirs->currentRow(),0)->text()=="winter","and back to where one was");
    choose(theirs,"winter");QTest::keyClick(theirs,Qt::Key_Delete);
    box=dialog<QMessageBox>();check(box,"asked before it is gone");press(box,"Delete");
    check(wait([&]{return !QDir(there+"/winter").exists() && rowOf(theirs,"winter")<0;}),"deleted there");
    // Here too, and hidden files on each side by themselves.
    QTest::keyClick(theirs,Qt::Key_Left);check(w->focusWidget()==ours,"back here");
    QTest::keyClick(ours,Qt::Key_F7);ask=dialog<QInputDialog>();ask->setTextValue("box");ask->accept();
    check(wait([&]{return rowOf(ours,"box")>=0;}),"a new folder here");
    w->activateWindow();wait([&]{return w->isActiveWindow();},2000);ours->setFocus();
    QTest::keyClick(ours,Qt::Key_H,Qt::ControlModifier);
    check(wait([&]{return rowOf(ours,".secret")>=0;}) && rowOf(theirs,".secret")<0,"hidden files here only");
    QTest::keyClick(ours,Qt::Key_H,Qt::ControlModifier);
    // Dragged from one side to the other, and from another program.
    const auto drop=[&](QWidget *on,const QMimeData &data){
        QDragEnterEvent over(QPoint(20,20),Qt::CopyAction,&data,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(on,&over);
        if (!over.isAccepted()) return false;
        QDropEvent e(QPointF(20,20),Qt::CopyAction,&data,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(on,&e);
        return e.isAccepted();
    };
    QMimeData rows,urls;
    rows.setData(FilePane::mime(),"there");rows.setData("application/x-fluxdesk-paths",(there+"/note (2).txt").toUtf8());
    rows.setData(FilePane::whose(),w->findChild<FilePane *>("paneThere")->computer());
    urls.setUrls({QUrl::fromLocalFile(here+"/tree/deep/a.txt")});
    auto *left=w->findChild<FilePane *>("paneHere"),*right=w->findChild<FilePane *>("paneThere");
    check(!drop(right,rows) && !drop(left,urls),"nothing onto its own side");
    check(drop(left,rows),"rows are taken here");
    check(wait([&]{return !f->busy() && read(here+"/note (2).txt")=="new";}),"dragged here: "+queue->item(queue->rowCount()-1,2)->text());
    check(drop(right,urls) && wait([&]{return !f->busy() && read(there+"/a.txt")=="a";}),"dropped there");
    // A copy that is stopped goes on from there, and one that was cut off by itself.
    QFile::remove(there+"/big.bin");
    f->upload({here+"/big.bin"});
    const auto parts=[&]{return QDir(there).entryList({".*.fluxpart"},QDir::Files|QDir::Hidden).size();};
    check(wait([&]{return parts()==1;}),"it begins under a name of its own");
    int lost=0;
    QObject::connect(w->session(),&SshSession::stateChanged,w,[&lost](const QString &state){lost+=state=="lost";});
    w->session()->reconnect();
    check(wait([&]{return lost>0;}) && wait([&]{return w->ready() && !f->busy();},15000) && read(there+"/big.bin")==big && !parts(),"it goes on by itself: "+QString::number(w->ready())+" "+queue->item(queue->rowCount()-1,2)->text()+" "+QString::number(parts())+" "+QString::number(read(there+"/big.bin").size()));
    const int last=queue->rowCount()-1;
    check(queue->item(last,2)->text().startsWith("1 file"),"and says so: "+queue->item(last,2)->text());
    press(w,"Clear list");
    check(!queue->isVisible(),"a clean list");
    // A small window shows one side at a time.
    w->resize(520,480);
    check(wait([&]{return ours->isVisible()!=theirs->isVisible();}),"one side at a time");
    shoot(w,"shell-files-small");
    theirs->setFocus();QTest::keyClick(theirs,Qt::Key_Left);
    check(ours->isVisible() && !theirs->isVisible(),"the other one by keyboard");
    w->close();
    check(wait([]{return SshWindow::windows().isEmpty();}),"closed without a question");
}
void ports(const SshHost &host) {
    QTcpServer web;
    check(web.listen(QHostAddress::LocalHost),"a service");
    QObject::connect(&web,&QTcpServer::newConnection,&web,[&]{auto *s=web.nextPendingConnection();QObject::connect(s,&QTcpSocket::readyRead,s,[s]{s->write("you said "+s->readAll());});});
    const auto talks=[](quint16 port){QTcpSocket s;s.connectToHost(QHostAddress::LocalHost,port);s.write("hello");QByteArray all;wait([&]{all+=s.readAll();return all=="you said hello";},5000);return all=="you said hello";};
    auto *w=SshWindow::open(host,nullptr,SshWindow::First::Ports);
    check(w && wait([&]{return w->ready();}),"ports without a terminal");
    auto *d=dialog<QDialog>("sshTunnel");
    check(d,"asked which one");
    auto *usual=d->findChildren<QComboBox *>().value(1);
    usual->setCurrentIndex(usual->findData(5900));emit usual->activated(usual->currentIndex());
    QSpinBox *to=nullptr;
    for (auto *s:d->findChildren<QSpinBox *>()) if (s->accessibleName()=="Port on that computer") to=s;
    check(to && to->value()==5900,"a common one");
    shoot(d,"shell-port");
    to->setValue(web.serverPort());
    press(d,"Open port");
    auto *t=w->findChild<SshTunnels *>();
    auto *table=t->findChild<QTableWidget *>();
    check(wait([&]{return t->count()==1 && t->describe(0)=="Open";}),"it is open: "+t->describe(0));
    const auto port=table->item(0,0)->text().section(QRegularExpression("[^0-9]+"),0,-1,QString::SectionSkipEmpty);
    int here=0;
    for (const auto &m:QRegularExpression("[0-9]{4,5}").globalMatch(table->item(0,0)->text())) if (m.captured().toInt()!=web.serverPort()) here=m.captured().toInt();
    check(here && talks(quint16(here)),"through it: "+table->item(0,0)->text()+port);
    shoot(w,"shell-ports");
    w->close();
    auto *box=dialog<QMessageBox>();check(box,"asked before the ports close");press(box,"Yes");
    check(wait([]{return SshWindow::windows().isEmpty();}),"closed");
    // Remote Desktop: a port that stays the same, and a client on it.
    SshDesktop::service=web.serverPort();
    QStringList said;
    quint16 came=0;
    const auto open=[&]{
        auto *r=SshDesktop::open(host);
        r->client=[&](quint16 p){came=p;return QString();};
        QObject::connect(r,&SshDesktop::said,r,[&](const QString &text,bool){said<<text;});
        return QPointer(r);
    };
    auto r=open();
    check(wait([&]{return came!=0;}) && r && said.size()==2,"a client is started: "+said.join(" | "));
    check(came>=20000 && came<32008 && came>=SshDesktop::usualPort(host.device) && talks(came),"on a port of its own");
    check(SshDesktop::open(host)==r && SshDesktop::all().size()==1,"one for each computer");
    delete r;
    const auto first=std::exchange(came,0);
    r=open();
    check(wait([&]{return came!=0;}) && came==first,"the same port again");
    delete r;
    came=0;said.clear();web.close();
    r=open();
    check(wait([&]{return r.isNull();}) && !came && said.last().contains("does not answer to Remote Desktop"),"nothing there: "+said.join(" | "));
}
// Access for a while ends when the time is over, whatever happens until then.
void expiry(Host &host) {
    ShellDoor door;
    const auto all=Saved::devices(true);
    for (const auto &d:all) Saved::remove(d,true);
    auto brief=host.guest;brief.until=QDateTime::currentSecsSinceEpoch()+2;
    check(Saved::save(brief,true),"access for a while");
    door.update(true,RelayAccess::Disabled);
    check(door.keyFor(true).size()==32 && wait([&]{return door.keyFor(true).isEmpty();},8000),"the door outlives the access");
}
void ending(Host &host,const SshHost &own) {
    auto *w=SshWindow::open(own);
    check(w && wait([&]{return w->ready() && w->terminal() && w->terminal()->running();}),"once more");
    host.permit(false);
    auto *notice=w->findChild<QFrame *>("sshNotice");
    check(wait([&]{return !w->ready() && notice->isVisible() && notice->findChild<QLabel *>()->text().contains("does not allow this computer a terminal");}),"taken back in the middle");
    shoot(w,"shell-refused");
    host.permit(true);
    press(notice,"Connect again");
    check(wait([&]{return w->ready();}),"and allowed again");
    w->close();
    wait([]{return SshWindow::windows().isEmpty();});
}
}
#ifndef Q_OS_WIN // Its commands are for the shells of the others.
// What AI agents do there, called the way they call it, without a window.
void agents(const SshHost &own,const QString &home) {
    // The offer above said Windows, for the other parts of this check.
    for (const auto &d:Saved::devices(false)) if (d.key==own.device) {
#ifdef Q_OS_MACOS
        const int system=2;
#else
        const int system=3;
#endif
        check(Saved::setOwnShell(d.key,d.shell,d.account,system),"what runs there");
    }
    McpTools tools(nullptr); // These need no window.
    const auto call=[&](const char *name,QJsonObject args,bool *failed=nullptr) {
        QString said;bool done=false;
        tools.call(name,args,[&](QJsonObject reply){
            done=true;said=reply["content"].toArray().at(0).toObject()["text"].toString();
            if (failed) *failed=reply["isError"].toBool();
        });
        check(QTest::qWaitFor([&]{return done;},30000),QString("%1 answers").arg(name));
        return said;
    };
    const auto place=home+"/a b'c";
    check(QDir().mkpath(place) && QDir().mkpath(home+"/inbox"),"folders");
    bool failed=false;
    auto said=call("run_command",{{"command","pwd; cat; echo oops >&2; exit 4"},{"folder",place},{"input","given ü\n"}},&failed);
    check(!failed && said.contains(own.title()) && said.contains("exit code 4") && said.contains("a b'c\ngiven ü") && said.contains("Errors:\noops"),"a command: "+said);
    check(call("run_command",{{"computer","nobody"},{"command","true"}},&failed).contains("No computer is called exactly nobody") && failed,"another computer");
    // What is meant for one computer never runs on another one with a similar name.
    {
        const auto trace=home+"/wrong-computer";
        const auto refused=[&](const QString &name,const char *words) {
            const auto answer=call("run_command",{{"computer",name},{"command","touch '"+trace+"'"}},&failed);
            check(failed && answer.contains(words) && !QFileInfo::exists(trace),QString("%1 is not that computer: %2").arg(name,answer));
        };
        refused(own.title().left(own.title().size()-1),"No computer is called exactly");
        auto other=Saved::fromHost(Saved::hostInfo(QByteArray(32,'y'),true,{QHostAddress("192.168.1.2")}));
        other.name="Office";
        check(Saved::save(other,false),"another computer is saved");
        Saved::setNickname(own.device,"Office 2");
        refused("Office","does not let this computer do that");
        Saved::setNickname(own.device,"Office");
        refused("Office","2 computers are called Office");
        const auto id=QString::fromLatin1(own.device.left(4).toHex().toUpper());
        check(call("run_command",{{"computer",id.toLower()},{"command","echo right"}},&failed).contains("right") && !failed,"its ID finds it all the same");
        Saved::setNickname(own.device,{});Saved::remove(other,false);
    }
    // A password in front of a command is not in the list of jobs, which is what the log has.
    call("run_command",{{"command","SECRET='very hidden' true"}});
    check(call("job",{}).contains("runs a command on") && !call("job",{}).contains("hidden"),"the log would have a password: "+call("job",{}));
    // Every shell that an account can have reads a quoted text as it is.
    const QString odd="a b'c\\'; $HOME `id` \\\\ \"x\" %PATH% & ! ü";
    for (const char *shell:{"sh","bash","zsh","dash","ksh","tcsh","fish"}) {
        const auto program=QStandardPaths::findExecutable(shell);
        if (program.isEmpty()) continue;
        QProcess run;
        run.start(program,{"-c","/usr/bin/printf %s "+Errands::quoted(odd,false)});
        // Qt takes letters such as ü apart when it starts a program on a Mac.
        check(run.waitForFinished(10000) && QString::fromUtf8(run.readAllStandardOutput()).normalized(QString::NormalizationForm_C)==odd,
              QString("%1 reads a quoted text as something else").arg(shell));
    }
    const auto strange=home+"/x\\'; echo broken; '";
    check(QDir().mkpath(strange),"a folder with an odd name");
    said=call("run_command",{{"command","pwd"},{"folder",strange}},&failed);
    check(!failed && said.contains("exit code 0") && said.contains("x\\'; echo broken; '\n") && !said.contains("\nbroken"),"an odd folder: "+said);
    // A folder that looks like an option is not the home folder.
    check(!call("run_command",{{"command","pwd"},{"folder","-P"}}).contains("exit code 0"),"a folder called -P");
    // The same for Windows, whose shell has no way to write some signs.
    QString why;
    check(Errands::line("dir",QString("C:\\a b"),true,&why).endsWith("cd /d \"C:\\a b\" || exit 1 & dir") && Errands::line("echo %PATH%",{},true,&why).endsWith("& echo %PATH%"),"a command for Windows");
    for (const char *folder:{"C:\\%CMDCMDLINE:~-1% & calc & rem","C:\\a\" & calc","C:\\a\ncalc"})
        check(Errands::line("dir",folder,true,&why).isEmpty() && why.contains("folder"),QString("a folder that is a command on Windows: %1").arg(folder));
    check(Errands::line("echo one\r\necho two",{},true,&why).isEmpty() && why.contains("one line"),"half of a command on Windows");
    check(call("run_command",{{"command","cd /nowhere-at-all && echo there"}}).contains("exit code 1"),"a failure");
    // One that takes longer than anyone waits is a job. Others go on beside it.
    said=call("run_command",{{"command","echo begun; sleep 40"},{"wait_seconds",1}});
    const auto number=QRegularExpression("with number (\\d+)").match(said).captured(1).toInt();
    check(number>0 && said.contains("still runs") && said.contains("begun"),"a job: "+said);
    check(call("run_command",{{"command","echo beside"}}).contains("beside"),"another one meanwhile");
    said=call("job",{{"number",number},{"wait_seconds",0}});
    check(said.contains("still runs") && !said.contains("begun"),"news are told once: "+said);
    check(call("job",{}).contains(QString::number(number)),"the list of jobs");
    said=call("job",{{"number",number},{"stop",true}},&failed);
    check(!failed && said.contains("ended by TERM"),"stopping it: "+said);
    check(call("job",{{"number",999}},&failed).contains("no job 999") && failed,"a job that never was");
    // Files there and back.
    write(home+"/one.txt","first");
    said=call("copy_files",{{"direction","to"},{"paths",QJsonArray{home+"/one.txt"}},{"folder",home+"/inbox"}},&failed);
    check(!failed && said.contains("copied 1 file,") && read(home+"/inbox/one.txt")=="first","a file goes there: "+said);
    write(home+"/one.txt","second");
    said=call("copy_files",{{"direction","to"},{"paths",QJsonArray{home+"/one.txt"}},{"folder",home+"/inbox"},{"existing","skip"}});
    check(said.contains("Not copied (1)") && read(home+"/inbox/one.txt")=="first","a taken name is left alone: "+said);
    call("copy_files",{{"direction","to"},{"paths",QJsonArray{home+"/one.txt"}},{"folder",home+"/inbox"}});
    check(read(home+"/inbox/one.txt")=="first" && QDir(home+"/inbox").entryList(QDir::Files).size()==2,"or both are kept");
    call("copy_files",{{"direction","to"},{"paths",QJsonArray{home+"/one.txt"}},{"folder",home+"/inbox"},{"existing","replace"}});
    check(read(home+"/inbox/one.txt")=="second","or it is replaced");
    said=call("copy_files",{{"direction","from"},{"paths",QJsonArray{home+"/inbox"}},{"folder",home+"/back/here"}},&failed);
    check(!failed && read(home+"/back/here/inbox/one.txt")=="second","a folder comes here: "+said);
    check(call("copy_files",{{"direction","from"},{"paths",QJsonArray{"~"}}},&failed).contains("not a whole home folder") && failed,"not everything at once");
    said=call("list_folder",{{"folder",home+"/inbox"}},&failed);
    check(!failed && said.contains("one.txt") && said.contains("           6  one.txt"),"a list: "+said);
    call("list_folder",{{"folder",home+"/never"}},&failed);check(failed,"a folder that is not there");
    // Two of the same name at once: neither is lost, and nobody is asked.
    check(QDir().mkpath(home+"/left") && QDir().mkpath(home+"/right") && QDir().mkpath(home+"/twins"),"folders");
    write(home+"/left/same.txt","left");write(home+"/right/same.txt","right");
    for (const char *rule:{"keep","replace"}) {
        said=call("copy_files",{{"direction","to"},{"paths",QJsonArray{home+"/left/same.txt",home+"/right/same.txt"}},{"folder",home+"/twins"},{"existing",rule}},&failed);
        QSet<QByteArray> texts;
        for (const auto &f:QDir(home+"/twins").entryInfoList(QDir::Files)) texts<<read(f.filePath());
        check(!failed && said.contains("copied 2 files") && texts==QSet<QByteArray>{"left","right"},QString("two of one name, %1: %2").arg(rule,said));
    }
    // The agent there. It gets the task on its input, as that can be long.
    write(home+"/agent","#!/bin/sh\nprintf '{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"%s|%s|%s\",\"session_id\":\"0123-abcd\"}\\n' \"$(cat)\" \"$*\" \"${PWD##*/}\"\n");
    QFile::setPermissions(home+"/agent",QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
    Errands::program=Errands::quoted(home+"/agent",false);
    said=call("ask_agent",{{"task","it's $HOME; done?"},{"folder",place},{"may_edit_files",true},{"allowed_tools",QJsonArray{"Bash(git *)","WebFetch"}},{"conversation","0123-abcd"}},&failed);
    check(!failed && said.startsWith("it's $HOME; done?|-p --output-format json --setting-sources user --permission-mode acceptEdits --allowedTools Bash(git *),WebFetch --resume 0123-abcd|a b'c") &&
          said.contains("conversation 0123-abcd"),"a task: "+said);
    // What a folder brings along counts only where the person trusts it.
    check(!call("ask_agent",{{"task","x"},{"folder",place},{"trust_folder",true}}).contains("setting-sources"),"a folder that is trusted");
    for (const char *odd:{"1; rm -rf x","--dangerously-skip-permissions"})
        check(call("ask_agent",{{"task","x"},{"conversation",odd}},&failed).contains("conversation is the number") && failed,"a conversation that is something else");
    for (const auto &missing:{QString("no-such-agent"),Errands::quoted(home+"/no-such-agent",false)}) {
        Errands::program=missing;
        said=call("ask_agent",{{"task","x"}},&failed);
        check(said.contains("not found on") && failed,"without an agent there: "+said);
    }
    // Turning AI agents off ends what they began there, also what does not want to end.
    const auto mark=home+"/still-there";
    call("run_command",{{"command","trap '' TERM HUP; echo $$ > '"+mark+"'; while :; do sleep 1; done"},{"wait_seconds",0}});
    check(QTest::qWaitFor([&]{return read(mark).trimmed().toInt()>0;},10000) && tools.working(),"a job that goes on");
    const auto process=pid_t(read(mark).trimmed().toInt());
    tools.halt();
    check(QTest::qWaitFor([&]{return ::kill(process,0)!=0;},9000),"turning AI agents off leaves a command running");
    // The news of its end still has a way to go, and after five seconds it counts as over without them.
    check(QTest::qWaitFor([&]{const auto list=call("job",{});return list.contains("ended") && !list.contains(" runs  ");},9000),"a job that is over still counts");
    check(call("run_command",{{"command","echo again"}},&failed).contains("again") && !failed,"nothing works after turning them on again");
}
#endif

int main(int argc,char **argv) {
    // As ssh starts it, for scp and rsync against this door. See --serve.
    if (argc>=4 && !qstrcmp(argv[1],"--proxy")) {
        const auto home=QString::fromLocal8Bit(argv[2]);
        QCoreApplication::setOrganizationName("FluxDeskCheck");QCoreApplication::setApplicationName(QString::fromUtf8(read(home+"/name")));
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home);
        char word[]="shell";char *rest[]{argv[0],argv[1],argv[3],word,nullptr};
        return SshHosts::proxy(4,rest);
    }
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME",(home.path()+"/config").toUtf8());qputenv("XDG_DATA_HOME",(home.path()+"/data").toUtf8());
    qputenv("ZDOTDIR",home.path().toUtf8()); // Not what this person set up for zsh.
    write(home.path()+"/.zshrc","PS1='$ '\n");
    QCoreApplication::setOrganizationName("FluxDeskCheck");QCoreApplication::setApplicationName("Shell check "+QString::number(QCoreApplication::applicationPid()));
    write(home.path()+"/name",QCoreApplication::applicationName().toUtf8());
    QApplication app(argc,argv);
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home.path());
    Secrets::setFolder(home.path()+"/secrets");
    styleApp();
    const auto arguments=app.arguments();
    if (const int at=int(arguments.indexOf("--pictures"));at>0) pictures=arguments.value(at+1);
    if (arguments.contains("--dark")) {QSettings().setValue("darkMode",true);ui::setDarkMode(true);styleApp();}
    QHostAddress here;
    for (const auto &a:QNetworkInterface::allAddresses()) if (a.protocol()==QAbstractSocket::IPv4Protocol && a.isPrivateUse()) here=a;
    if (here.isNull() || !ShellDoor::answers()) {qInfo("SKIPPED: no private network here, or this runs as root.");return 77;}
    QSettings().setValue("publicRelays",false);QSettings().setValue("sshDownloads",home.path());
    Host host;
    const auto own=host.open(here);
    qInfo("The permission and the offer passed");
    if (arguments.contains("--serve")) {
        qInfo().noquote()<<"HOME"<<home.path()<<"\n"<<SshHosts::configBlock(own);
        return app.exec();
    }
    QTimer::singleShot(100000,&app,[]{check(false,"done in time");});
    qInstallMessageHandler([](QtMsgType,const QMessageLogContext &,const QString &text){std::fprintf(stderr,"%6.1f %s\n",double(QDateTime::currentMSecsSinceEpoch()%1000000)/1000,qPrintable(text));});
    terminal(own);qInfo("The terminal passed");
    files(own,home.path());qInfo("The files passed");
#ifndef Q_OS_WIN
    agents(own,home.path());qInfo("The tools of agents passed");
#endif
    ports(own);qInfo("The ports passed");
    ending(host,own);qInfo("The end of the permission passed");
    host.door.update(false,RelayAccess::Disabled);
    expiry(host);qInfo("Access for a while passed");
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    return 0;
}
