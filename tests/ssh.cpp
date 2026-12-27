// SSH: what the terminal sends for keys, the mouse and pasted text, OpenSSH's
// configuration and typed commands, then whole windows against the OpenSSH
// server of this system. It runs for this check only, as this account, on a
// free port of 127.0.0.1, with keys, files and settings in a folder of its
// own. Without /usr/sbin/sshd that part is left out.
#include "home.h"
#include "link.h"
#include "design.h"
#include "secretstore.h"
#include "shelldoor.h"
#include "sshwindow.h"
#include "terminal.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkInterface>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSemaphore>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <cstdlib>
#ifndef Q_OS_WIN
#include <pwd.h>
#include <unistd.h>
#endif

using namespace flux;
namespace {
QElapsedTimer clock_;
QProcess *running=nullptr;
void check(bool ok,const QString &what) {
    static qint64 last=0;
    // Where the time goes, if it goes anywhere.
    if (const auto now=clock_.isValid()?clock_.elapsed():0;now-last>1500) qInfo().noquote()<<"  took"<<now-last<<"ms:"<<what.left(60);
    last=clock_.isValid()?clock_.elapsed():0;
    if (ok) return;
    qCritical().noquote()<<"FAILED:"<<what;
    if (running) {running->kill();running->waitForFinished(2000);}
    std::exit(1);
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

void keys() {
    using T=TerminalView;
    const auto k=[](int key,const char *text="",bool shift=false,bool ctrl=false,bool alt=false,quint32 mode=0){
        return T::keyBytes(key,QString::fromUtf8(text),shift,ctrl,alt,mode);
    };
    check(k(Qt::Key_A,"a")=="a" && k(Qt::Key_A,"é")=="é" && k(Qt::Key_A,"a",false,false,true)=="\x1b""a","letters");
    check(k(Qt::Key_C,"\x03",false,true)==QByteArray("\x03") && k(Qt::Key_Space," ",false,true)==QByteArray(1,'\0') &&
          k(Qt::Key_BracketLeft,"",false,true)=="\x1b" && k(Qt::Key_Slash,"/",false,true)=="\x1f","control characters");
    check(k(Qt::Key_Up)=="\x1b[A" && k(Qt::Key_Up,"",false,false,false,T::AppCursor)=="\x1bOA" &&
          k(Qt::Key_Left,"",false,true)=="\x1b[1;5D" && k(Qt::Key_Right,"",true,false,true,T::AppCursor)=="\x1b[1;4C","arrows");
    check(k(Qt::Key_F1)=="\x1bOP" && k(Qt::Key_F1,"",true)=="\x1b[1;2P" && k(Qt::Key_F5)=="\x1b[15~" && k(Qt::Key_F12,"",false,true)=="\x1b[24;5~","function keys");
    check(k(Qt::Key_Home)=="\x1b[H" && k(Qt::Key_Delete)=="\x1b[3~" && k(Qt::Key_PageUp,"",false,true)=="\x1b[5;5~" && k(Qt::Key_Backspace,"\b")=="\x7f" &&
          k(Qt::Key_Backspace,"\x7f",false,false,true)=="\x1b\x7f" && k(Qt::Key_Backtab)=="\x1b[Z" && k(Qt::Key_Return,"\r")=="\r","editing keys");
    check(k(Qt::Key_Shift).isEmpty() && k(Qt::Key_CapsLock).isEmpty(),"keys that say nothing");
    check(T::mouseBytes(0,{4,2},true,false,{},T::Sgr)=="\x1b[<0;5;3M" && T::mouseBytes(0,{4,2},false,false,{},T::Sgr)=="\x1b[<0;5;3m" &&
          T::mouseBytes(65,{0,0},true,false,Qt::ShiftModifier,T::Sgr)=="\x1b[<69;1;1M" && T::mouseBytes(0,{4,2},true,true,{},T::Sgr)=="\x1b[<32;5;3M","mouse");
    check(T::mouseBytes(0,{4,2},true,false,{},0)=="\x1b[M %#" && T::mouseBytes(2,{4,2},false,false,{},0)=="\x1b[M#%#" && T::mouseBytes(0,{400,2},true,false,{},0).isEmpty(),"the old mouse form");
    // Pasted text must not be able to leave the brackets and run by itself.
    check(T::pasteBytes("a\r\nb\nc",false)=="a\rb\rc" && T::pasteBytes("x\x1b[201~rm\n",true)=="\x1b[200~x[201~rm\r\x1b[201~" &&
          T::pasteBytes(QString("a\u009b")+"b",false)=="ab","pasting");
    for (const bool dark:{true,false}) {
        const auto p=T::palette(dark);
        const auto light=[](QRgb c){return 0.2126*qRed(c)+0.7152*qGreen(c)+0.0722*qBlue(c);};
        check(p.size()==269,"palette");
        for (int i=1;i<8;++i) check(qAbs(light(p[i])-light(p[257]))>60,QString("color %1 is readable, dark %2").arg(i).arg(dark));
    }
}
// A folder with many files: how long it takes to show, to filter and to sort,
// and that what the filter hides is not chosen by accident.
void rows() {
    FilePane pane(true,"There");
    pane.resize(900,600);pane.setOnline(true);pane.show();
    QList<FilePane::Row> list;
    for (int i=0;i<5000;++i) list.append({QString("file %1.%2").arg(i*7919%5000,4,10,QChar('0')).arg(i%10?"txt":"log"),i%50?"file":"folder","someone",i*1234567LL,1700000000+i*86400LL,0644});
    auto *table=pane.findChild<QTableWidget *>("sshFileTable");
    QLineEdit *filter=nullptr;
    for (auto *e:pane.findChildren<QLineEdit *>()) if (e->accessibleName()=="Filter files") filter=e;
    QStringList took;
    const auto measure=[&](const QString &what,const std::function<void()> &run) {
        QElapsedTimer t;t.start();
        run();QCoreApplication::processEvents();
        took<<what+" "+QString::number(double(t.nsecsElapsed())/1e6,'f',1)+" ms";
    };
    measure("showing",[&]{pane.fill("/many",list);});
    for (const auto *text:{"1","12","12","1",""}) measure(QString("the filter \"%1\"").arg(text),[&]{filter->setText(text);});
    measure("sorting by name",[&]{table->sortByColumn(0,Qt::DescendingOrder);});
    measure("sorting by size",[&]{table->sortByColumn(1,Qt::AscendingOrder);});
    qInfo().noquote()<<"5000 rows:"<<took.join(", ");
    const auto shown=[&]{int n=0;for (int r=0;r<table->rowCount();++r) n+=!table->isRowHidden(r);return n;};
    const auto name=[&](int row){return table->item(row,0)->text();};
    list={{"b.txt","file","me",1,1700000000,0644},{"Zebra","folder","me",-1,1700000000,0755},{"a.log","file","me",30,1700000000,0644},{"É.log","file","you",2,1700000000,0644},
          {"f.log","file","me",3,1700000000,0644},{".hidden.log","file","me",3,1700000000,0644},{".a.0123.fluxpart","file","me",3,1700000000,0644}};
    // Unfinished copies never show. A file that only ends the same way does.
    {
        auto *dots=pane.findChild<QCheckBox *>();
        auto more=list;more.append({".a.0123456789abcdef-1f-2.fluxpart","file","me",3,1700000000,0644});more.append({".notes.fluxpart","file","me",3,1700000000,0644});
        dots->setChecked(true);pane.fill("/dots",more);
        QStringList seen;for (int r=0;r<table->rowCount();++r) seen<<name(r);
        check(seen.contains(".notes.fluxpart") && seen.contains(".hidden.log") && !seen.contains(".a.0123456789abcdef-1f-2.fluxpart"),"only what copies leave behind is hidden: "+seen.join(' '));
        dots->setChecked(false);
    }
    pane.fill("/few",list);table->sortByColumn(0,Qt::AscendingOrder);
    QStringList order;for (int r=0;r<table->rowCount();++r) order<<name(r);
    check(order==QStringList{"Zebra","a.log","b.txt","É.log","f.log"},"folders first, then by name: "+order.join(' '));
    filter->setText("LOG");
    check(table->rowCount()==5 && shown()==3,"the filter hides rows");
    table->selectAll();
    const auto all=pane.chosen();
    check(all.size()==3 && std::all_of(all.begin(),all.end(),[](const FilePane::Row &r){return r.name.endsWith(".log");}),"all that are shown, and no others");
    table->sortByColumn(1,Qt::DescendingOrder);
    check(shown()==3 && pane.chosen().size()==3 && pane.chosen().first().name.endsWith(".log"),"the same ones after sorting");
    for (int r=0;r<table->rowCount();++r) check(table->isRowHidden(r)==!name(r).endsWith(".log"),"hidden rows move along: "+name(r));
    filter->setText("a.");
    check(shown()==1 && pane.chosen().size()==1,"less of them stay chosen");
    filter->setText({});
    check(shown()==5 && pane.chosen().size()==1 && pane.chosen().first().name=="a.log","what comes back is not chosen");
    // What is chosen is what the next key deletes, so it never moves to other rows.
    const auto row=[](const QString &name){return FilePane::Row{name,"file","me",1,1700000000,0644};};
    const auto names=[&]{QStringList l;for (const auto &r:pane.chosen()) l<<r.name;l.sort();return l.join(' ');};
    const auto choose=[&](const QStringList &which) {
        table->clearSelection();
        for (int r=0;r<table->rowCount();++r) if (which.contains(name(r))) table->selectionModel()->select(table->model()->index(r,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
    };
    pane.fill("/five",{row("a"),row("b"),row("c"),row("d"),row("e")});
    choose({"b","c"});
    pane.fill("/five",{row("a"),row("d"),row("e")});
    check(names().isEmpty(),"nothing takes the place of what was deleted: "+names());
    choose({"d"});
    pane.fill("/five",{row("new"),row("a"),row("aa"),row("d"),row("e")});
    check(names()=="d","the same one stays chosen: "+names());
    pane.fill("/other",{row("a"),row("d"),row("z")});
    check(names().isEmpty(),"another folder begins with nothing: "+names());
    pane.fill("/few",list);
    filter->setText("nothing");
    check(!shown() && pane.chosen().isEmpty(),"nothing fits");
    filter->clear();
}
void hosts(const QString &folder) {
    const auto config=folder+"/config";
    write(folder+"/more.conf","Host deep\n  HostName deep.example.org\n");
    write(config,("Include "+folder+"/more.conf\n"
        "# comment\nHost web *.lab !bad.lab\n  HostName=%h.example.org\n  Port 2200\n  User deploy\n  IdentityFile \"~/.ssh/my key\"\n"
        "  LocalForward 8080 localhost:80\n  LocalForward [::1]:8443 db:443\n  RemoteForward 9000 127.0.0.1:3000\n  DynamicForward 1080\n"
        "  SetEnv A=1 B=\"two words\"\n  IdentitiesOnly yes\nHost web\n  Port 1\n  ProxyJump gate,me@other:2222\nMatch exec \"touch "+folder+"/ran\"\n  User evil\n"
        "Host proxied\n  ProxyCommand nc %h %p\nHost *\n  User everyone\n  Compression yes\n  ServerAliveInterval 40\n").toUtf8());
    const auto list=SshHosts::configured(config);
    QStringList names;for (const auto &h:list) names.append(h.name);
    check(names==QStringList{"deep","web","proxied"},"names in the configuration: "+names.join(' '));
    const auto web=list[1];
    check(web.host=="web.example.org" && web.port==2200 && web.user=="deploy" && web.jumps=="gate,me@other:2222" && web.compress && web.keepalive==40 && web.onlyKeys,"first value counts");
    check(web.keys==QStringList{QDir::homePath()+"/.ssh/my key"} && web.environment==QStringList{"A=1","B=two words"},"quotes in the configuration");
    check(web.tunnels.size()==4 && web.tunnels[0].toObject()["port"]==8080 && web.tunnels[1].toObject()["bind"]=="::1" && web.tunnels[3].toObject()["kind"]=="dynamic","tunnels in the configuration");
    check(SshHosts::resolve("one.lab",config).port==2200 && SshHosts::resolve("bad.lab",config).port==22 && SshHosts::resolve("x",config).user=="everyone","patterns");
    check(list[2].ignored.contains("ProxyCommand") && !QFile::exists(folder+"/ran"),"commands in the configuration never run");
    // Another way than the one asked for is worse than none.
    QString reason;
    check(list[2].settings(&reason).isEmpty() && reason.contains("ProxyCommand"),"no direct way around a ProxyCommand");
    write(folder+"/scoped.conf","Host inner\n  User inside\n");
    write(folder+"/ways",("Host outer\n  Include "+folder+"/scoped.conf\n  Port 2201\nHost inner\n  Port 2202\nHost api # my server\n  User api # who\n"
        "Match host *.corp,!dmz.corp\n  Port 2203\nHost short\n  HostName real.corp\nMatch host *.corp\n  User corp\n"
        "Host pinned\n  StrictHostKeyChecking yes\n  HostKeyAlias other\n").toUtf8());
    const auto way=[&](const QString &name){return SshHosts::resolve(name,folder+"/ways");};
    check(way("outer").port==2201 && way("inner").port==2202 && way("inner").user!="inside","settings after an Include stay with their own block");
    check(way("a.corp").port==2203 && way("dmz.corp").port==22 && way("short").user=="corp" && way("short").host=="real.corp","Match host looks at the real name");
    check(way("pinned").ignored==QStringList{"StrictHostKeyChecking","HostKeyAlias"},"what is not used is named: "+way("pinned").ignored.join(' '));
    QStringList listed;for (const auto &h:SshHosts::configured(folder+"/ways")) listed.append(h.name);
    check(listed==QStringList{"outer","inner","api","short","pinned"} && way("api").user=="api","comments are no names: "+listed.join(' '));
    const auto typed=[&](const QString &t){return SshHosts::typed(t,nullptr,config);};
    auto h=typed("ssh -p 2222 -i ~/k -J a,b -AC -L 1:x:2 me@box uptime -p");
    check(h && h->user=="me" && h->host=="box" && h->port==2222 && h->keys==QStringList{QDir::homePath()+"/k"} && h->jumps=="a,b" && h->forwardAgent && h->compress &&
          h->tunnels.size()==1 && h->command=="uptime -p","a typed command");
    h=typed("ssh root@203.0.113.7 -p 41022 -i ~/k -a");
    check(h && h->port==41022 && h->user=="root" && h->keys.size()==1 && h->command.isEmpty(),"options after the computer");
    h=typed("ssh me@box -- ls -l");check(h && h->command=="ls -l","a command after a mark");
    h=typed("ssh me@box ls -p 5");check(h && h->command=="ls -p 5" && h->port==22,"options of the command");
    h=typed("ssh -J gate -p 2222 ssh://me@box");check(h && h->jumps=="gate" && h->port==2222 && h->user=="me","options with a link");
    write(folder+"/lend","Host *\n  ForwardAgent yes\n");
    h=SshHosts::typed("ssh -a me@box",nullptr,folder+"/lend");check(h && !h->forwardAgent,"-a keeps the agent here");
    h=typed("ssh -p2222 web");check(h && h->port==2222 && h->host=="web.example.org" && h->user=="deploy","a name from the configuration");
    h=typed("me@box:2022");check(h && h->port==2022 && h->host=="box","an address");
    h=typed("ssh me@[::1]:2022");check(h && h->port==2022 && h->host=="::1","an IPv6 address");
    h=typed("ssh://me@box:2022/");check(h && h->port==2022 && h->user=="me","a link");
    for (const auto *no:{"flux://abc","hello","https://example.org","me@box/x","","box:22"}) {QString why;check(!SshHosts::typed(no,&why,config) && why.isEmpty(),QString("not SSH: ")+no);}
    for (const auto *bad:{"ssh","ssh -p 0 me@box","ssh -Z me@box","ssh -o ProxyCommand=x me@box","ssh -L 1:2 me@box","ssh me@bo;x"}) {QString why;check(!SshHosts::typed(bad,&why,config) && !why.isEmpty(),QString("refused: ")+bad);}
    check(!SshHosts::tunnel("local","80:host") && !SshHosts::tunnel("local","99999:h:1") && !SshHosts::tunnel("local","1:h h:1") && SshHosts::tunnel("dynamic","0"),"tunnel text");
    // Saving, changing and removing.
    SshHost own;own.name="Mine";own.host="box";own.user="me";own.tunnels=web.tunnels;own.keys={"/a b"};own.port=2022;
    check(SshHosts::save(own) && SshHosts::saved().size()==1,"saving");
    auto back=SshHosts::saved().first();
    check(back.address()=="me@box:2022" && back.tunnels==own.tunnels && back.keys==own.keys && !back.id.isEmpty(),"reading back");
    back.user="you";check(SshHosts::save(back) && SshHosts::saved().size()==1 && SshHosts::saved().first().user=="you","changing");
    check(!QString::fromUtf8(QSettings().value("sshHosts").toByteArray()).contains("password"),"no password in the settings");
    check(SshHosts::remove(back.id) && SshHosts::saved().isEmpty(),"removing");
    auto near_=own,far=own;near_.jumps="gate-a";far.jumps="gate-b";
    check(near_.account()!=far.account() && near_.account()!=own.account(),"a password belongs to one way");
    QString why;own.user="";check(own.settings(&why).isEmpty() && !why.isEmpty(),"no account");
}
// What a host tells a saved device, and what is made of it.
void doors() {
    const QByteArray door(32,'\x42');
    const auto routes=QByteArray::fromHex("c0a80a14d431");
    const auto local=Link::doorRoute(door,{},RelayAccess::Disabled);
    check(local.peer.isEmpty() && local.options==5,"local only without a route");
    const auto far=Link::doorRoute(door,routes,RelayAccess::Automatic);
    check(far.peer.left(32)==door && far.options==3,"over the internet");
    check(Link::doorRoute(door.left(31),routes,RelayAccess::Automatic).peer.isEmpty() && Link::doorRoute(door,"x",RelayAccess::Automatic).peer.isEmpty(),"damaged");
    Saved::Device d;d.key=Saved::publicKey(QByteArray(32,'\x07'));d.name="Studio";d.local=false;
    check(Saved::save(d,false) && SshHosts::devices().isEmpty(),"no SSH until the computer offers it");
    check(Saved::setShell(d.key,door,"anna") && !Saved::setShell(QByteArray(32,'x'),door,"anna"),"keeping the way");
    auto list=SshHosts::devices();
    check(list.size()==1 && list[0].user=="anna" && list[0].name=="Studio","a computer with SSH");
    check(Saved::save(d,false) && Saved::devices(false).first().shell==door,"a new invitation keeps it");
    const auto block=SshHosts::configBlock(list[0]);
    check(block.contains("Host studio\n") && block.contains("--ssh-proxy ") && block.contains("User anna"),"the block for other programs");
    check(ShellDoor::serverPort()>0,"port of the server here");
    ShellDoor none;none.update(true,RelayAccess::Disabled);
    check(none.keyFor(true).isEmpty() && none.keyFor(false).isEmpty(),"closed without allowed devices");
    check(Saved::remove(d,false),"cleaning up");
}

// Access that ends takes open connections along: at once, however busy this app
// is, and soon where nobody tells the door.
void ends() {
    QHostAddress here;
    for (const auto &a:QNetworkInterface::allAddresses()) if (a.protocol()==QAbstractSocket::IPv4Protocol && a.isPrivateUse()) here=a;
    if (here.isNull() || !ShellDoor::answers()) {qInfo("SKIPPED access that ends: no private network here, or this runs as root.");return;}
    QSettings().setValue("publicRelays",false);
    const auto desk=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    Saved::Device guest;guest.key=Saved::publicKey(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),desk));
    guest.name="Laptop";guest.local=guest.control=guest.terminal=true;guest.displays={"1|Main|x|0,0,1,1,1,1"};
    // As for one visit: a week, until its end is noted.
    guest.until=QDateTime::currentSecsSinceEpoch()+7*86400;
    ShellDoor door;
    check(Saved::save(guest,true),"allowing one visit");
    door.update(true,RelayAccess::Disabled);
    check(door.keyFor(true).size()==32,"a door for it");
    const auto computer=Saved::fromHost(Saved::hostInfo(desk,true,{here}));
    check(Saved::save(computer,false) && Saved::setOwnShell(desk,door.keyFor(true),"anna",1),"saving the computer");
    const auto visit=[&]{
        auto *w=SshWindow::open(*SshHosts::device(desk,true),nullptr,SshWindow::First::Files);
        check(w && wait([&]{return w->ready();}),"a visit");
        return w;
    };
    auto *w=visit();
    auto *look=door.findChild<QTimer *>();
    // Qt rounds long timers to whole seconds.
    check(look && look->isActive() && look->remainingTime()<=61000,"it looks again within a minute");
    guest.until=QDateTime::currentSecsSinceEpoch()+1;
    check(Saved::save(guest,true),"the end of it comes nearer");
    wait([]{return false;},2100);
    check(w->ready(),"nobody told the door");
    look->start(0);
    check(wait([&]{return !w->ready();},5000) && door.keyFor(true).isEmpty(),"it ended by itself");
    delete w;
    QThreadPool::globalInstance()->waitForDone();
    // The last device goes while no thread is free to close the door.
    guest.until=0;
    check(Saved::save(guest,true),"allowing it again");
    door.update(true,RelayAccess::Disabled);
    w=visit();
    QSemaphore busy;
    auto *pool=QThreadPool::globalInstance();
    const int all=pool->maxThreadCount();
    for (int i=0;i<all;++i) pool->start([&busy]{busy.acquire();});
    check(Saved::remove(guest,true),"taking it away");
    door.update(true,RelayAccess::Disabled);
    const bool cut=wait([&]{return !w->ready();},5000);
    busy.release(all);
    check(cut,"cut off while this app was busy");
    delete w;
    check(Saved::remove(computer,false),"cleaning up");
}

struct Server {
    QTemporaryDir folder{QDir::tempPath()+"/fluxdesk-sshd-XXXXXX"};
    QProcess process;
    int port=0;
    QString at(const QString &name) const {return folder.filePath(name);}
    bool start() {
        if (!QFile::exists("/usr/sbin/sshd")) return false;
        QTcpServer free;free.listen(QHostAddress::LocalHost);port=free.serverPort();free.close();
        for (const auto *key:{"host","user","locked"}) {
            QProcess make;
            make.start("ssh-keygen",{"-q","-t","ed25519","-N",QString(key)=="locked"?"open sesame":"","-f",at(key),"-C",key});
            if (!make.waitForFinished() || make.exitCode()) return false;
        }
        QString sftp;
        for (const auto *path:{"/usr/libexec/sftp-server","/usr/lib/openssh/sftp-server","/usr/lib/ssh/sftp-server","/usr/libexec/openssh/sftp-server"}) if (QFile::exists(path)) sftp=path;
        write(at("allowed"),read(at("user.pub"))+read(at("locked.pub")));
        write(at("sshd_config"),QString("Port %1\nListenAddress 127.0.0.1\nHostKey %2\nPidFile none\nAuthorizedKeysFile %3\nStrictModes no\nUsePAM no\n"
            "PasswordAuthentication no\nKbdInteractiveAuthentication no\nSubsystem sftp %4\nAllowTcpForwarding yes\nMaxAuthTries 20\nPrintMotd no\n"
            "SetEnv ZDOTDIR=%5 HISTFILE=%5/.history\n") // The server starts shells without the environment of this check.
            .arg(port).arg(at("host"),at("allowed"),sftp,qEnvironmentVariable("ZDOTDIR")).toUtf8());
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start("/usr/sbin/sshd",{"-D","-e","-f",at("sshd_config")});
        running=&process;
        return process.waitForStarted() && wait([this]{return answers();},10000);
    }
    // More than an open port: right after its start, a server can drop whoever comes.
    bool answers() const {
        QTcpSocket s;s.connectToHost(QHostAddress::LocalHost,quint16(port));
        return s.waitForConnected(500) && s.waitForReadyRead(3000) && s.readAll().startsWith("SSH-2.0");
    }
    SshHost host(const QString &key="user") const {
        SshHost h;h.host="127.0.0.1";h.port=port;h.user=SshHosts::userName();h.keys={at(key)};h.onlyKeys=true;h.agent=false;h.name="Test";
        return h;
    }
    ~Server() {running=nullptr;process.terminate();process.waitForFinished(3000);}
};
QString words(QWidget *w);
QDialog *dialog(const QString &what) {
    QDialog *found=nullptr;
    const bool asked=wait([&]{
        for (auto *w:QApplication::topLevelWidgets()) if (auto *d=qobject_cast<QDialog *>(w);d && d->isVisible()) found=d;
        return found!=nullptr;
    });
    QStringList there;
    if (!asked) for (auto *w:QApplication::topLevelWidgets()) if (w->isVisible()) there.append(words(w).simplified());
    if (!asked && running) qInfo().noquote()<<"The server said:"<<running->readAll().right(1500);
    check(asked,"a question: "+what+". Instead: "+there.join(" / "));
    return found;
}
void press(QDialog *d,const QString &text) {
    for (auto *b:d->findChildren<QPushButton *>()) if (b->text().remove('&')==text) {b->click();return;}
    check(false,"button "+text);
}
QString words(QWidget *w) {
    QString all;
    if (auto *box=qobject_cast<QMessageBox *>(w)) all=box->text()+box->informativeText();
    for (auto *l:w->findChildren<QLabel *>()) all+=l->text()+"\n";
    return all;
}
// The page in the main window, and the details of a connection.
void page(const QString &pictures) {
    SshHost h;h.name="Build server";h.host="build.example.org";h.user="deploy";h.group="Work";h.jumps="me@gate.example.org";
    h.tunnels={*SshHosts::tunnel("local","8080:intranet:80")};h.environment={"OPTS=-a -b \"c\"","A=1"};
    check(SshHosts::save(h),"saving for the page");
    Library library(Library::Ssh);
    library.resize(820,520);library.show();
    auto *table=library.findChild<QTableWidget *>();
    const auto rows=[&]{QStringList l;for (int i=0;i<table->rowCount();++i) l.append(table->item(i,0)->text());return l;};
    check(rows().contains("Build server"),"the page lists it: "+rows().join(','));
    check(Library::searchIndex(Library::Ssh).join('\n').contains("deploy@build.example.org"),"search finds it");
    if (!pictures.isEmpty()) {QCoreApplication::processEvents();library.grab().save(pictures+"/ssh-page.png");}
    auto saved=SshHosts::saved().first();
    bool seen=false;
    QTimer::singleShot(200,&library,[&]{
        auto *d=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        check(d && d->objectName()=="sshEdit","the editor");
        if (!pictures.isEmpty()) d->grab().save(pictures+"/ssh-edit.png");
        for (auto *e:d->findChildren<QLineEdit *>()) if (e->accessibleName()=="Computer") {e->setText("root@new.example.org:2022");seen=true;}
        press(d,"Save");
    });
    check(SshHosts::edit(&library,saved) && seen,"editing");
    const auto now=SshHosts::saved().first();
    check(now.address()=="root@new.example.org:2022" && now.tunnels==h.tunnels && now.jumps==h.jumps && now.environment==h.environment,"an address with everything in it: "+now.address());
    if (!pictures.isEmpty()) {
        // The page where it lives, at the usual and at the smallest size.
        Saved::Device d;d.key=Saved::publicKey(QByteArray(32,'\x09'));d.name="Studio Mac";d.local=false;d.shell=QByteArray(32,'\x42');d.account="anna";
        check(Saved::save(d,false),"a computer for the picture");
        Home home;home.show();
        for (auto *b:home.findChildren<QPushButton *>("library")) if (b->text()=="SSH") b->click();
        for (const auto &size:{QSize(1120,720),home.minimumSize()}) {
            home.resize(size);wait([]{return false;},200);
            home.grab().save(QString("%1/ssh-home-%2.png").arg(pictures).arg(size.width()));
        }
        for (int i=0;i<3;++i) {home.showPage(i);wait([]{return false;},120);home.resize(1120,720);wait([]{return false;},150);home.grab().save(QString("%1/home-%2.png").arg(pictures).arg(i));}
        for (auto *b:home.findChildren<QPushButton *>("library")) if (b->text()=="Computers") {b->click();wait([]{return false;},120);home.grab().save(pictures+"/home-computers.png");}
        check(Saved::remove(d,false),"removing it");
    }
    check(SshHosts::remove(now.id),"removing");
}
void windows(Server &server,const QString &pictures) {
    // A new computer: its key is shown, and asked about only once.
    auto *w=SshWindow::open(server.host());
    check(w,"window");
    if (!pictures.isEmpty()) {w->resize(920,600);QCoreApplication::processEvents();w->grab().save(pictures+"/ssh-connecting.png");}
    auto *d=dialog("host key");
    QProcess print;print.start("ssh-keygen",{"-l","-f",server.at("host.pub")});print.waitForFinished();
    const auto fingerprint=QString::fromUtf8(print.readAll()).section(' ',1,1);
    check(fingerprint.startsWith("SHA256:") && words(d).contains(fingerprint),"the key as ssh-keygen shows it");
    press(d,"Trust it");
    check(wait([&]{return w->ready() && w->terminal() && w->terminal()->running();}),"a terminal");
    auto *t=w->terminal();
    const auto type=[&](const QString &text){QTest::keyClicks(t,text);QTest::keyClick(t,Qt::Key_Return);};
    const auto shows=[&](const QString &text,int ms=10000){return wait([&]{return t->everything().contains(text);},ms);};
    type("PS1='$ '; echo $((6*7))x $TERM");
    check(shows("42x xterm-256color"),"a command: "+t->everything().right(300));
    type("stty size");
    const auto size=t->cells();
    check(shows(QString("%1 %2").arg(size.height()).arg(size.width())),"its size: "+t->everything().right(200));
    w->resize(w->width()-200,w->height()-120);
    check(wait([&]{return t->cells()!=size;}),"smaller");
    type("clear; stty size");
    check(shows(QString("%1 %2").arg(t->cells().height()).arg(t->cells().width())),"its new size");
    // Colors, wide letters and marks end up on the screen.
    type("clear; printf '\\033[41m \\033[0m \\033[1;32mbold\\033[0m \\346\\274\\242\\345\\255\\227 e\\314\\201 \\342\\226\\210\\n'");
    check(shows("漢字"),"wide letters");
    wait([]{return false;},150);
    const auto picture=t->viewport()->grab().toImage();
    if (!pictures.isEmpty()) w->grab().save(pictures+"/ssh-terminal.png");
    int red=0;
    for (int y=0;y<picture.height();y+=2) for (int x=0;x<picture.width()/3;x+=2) red+=picture.pixel(x,y)==TerminalView::palette(ui::darkMode())[1];
    check(red>=8,QString("a red cell, %1").arg(red));
    // Copying, a longer output with history, and finding.
    type("clear; seq 1 500");
    check(shows("\n500\n"),"five hundred lines");
    check(t->find("123",true) && t->hasSelection()==false,"finding");
    QTest::mouseDClick(t->viewport(),Qt::LeftButton,{},QPoint(10,10));
    t->copy();
    check(!QApplication::clipboard()->text().trimmed().isEmpty(),"copying a word");
    // An editor-like program: the other screen, application keys, and back.
    // The account's own shell can be any, so this names one.
    write(server.at("full.sh"),"printf '\\033[?1049h\\033[?1h\\033[Hfull'\nread -rsn3 k\nprintf '\\033[?1049l\\033[?1l'\nprintf %s \"$k\" | od -c | head -1\n");
    type("clear; bash "+server.at("full.sh"));
    check(wait([&]{return t->everything().startsWith("full");}),"the other screen");
    QTest::keyClick(t,Qt::Key_Up);
    check(shows("033   O   A"),"an arrow for the program: "+t->everything().right(200));
    // Into a file, as on the screen an answer can come in the middle of what is typed.
    const auto typed=server.at("typed.txt");
    type("cat > "+typed);
    check(shows("typed.txt\n"),"cat");wait([]{return false;},300);
    t->paste("one\ntwo",false);QTest::keyClick(t,Qt::Key_Return);
    check(wait([&]{return read(typed)=="one\ntwo\n";}),"pasting: "+t->everything().right(200));
#ifdef Q_OS_MACOS
    QTest::keyClick(t,Qt::Key_C,Qt::MetaModifier);
#else
    QTest::keyClick(t,Qt::Key_C,Qt::ControlModifier);
#endif
    check(shows("one\ntwo\n^C"),"interrupting: "+t->everything().right(200));
    // Ctrl+S does not stop the terminal for good, whatever is typed next or not.
#ifdef Q_OS_MACOS
    constexpr auto control=Qt::MetaModifier;
#else
    constexpr auto control=Qt::ControlModifier;
#endif
    type("clear; stty -a | grep -c -e -ixon");
    check(shows("1\n"),"no flow control: "+t->everything().right(300));
    type("clear; for i in 1 2 3 4 5 6 7 8; do echo tick$i; sleep 0.1; done; echo $((6*7))x");
    check(shows("tick2"),"a program that writes");
    QTest::keyClick(t,Qt::Key_S,control);
    check(shows("42x",4000),"Ctrl+S froze the terminal: "+t->everything().right(200));
    QTest::keyClick(t,Qt::Key_G,control); // Out of the search that Ctrl+S begins in some shells.
    // What a program left behind goes with a reset, and the text stays.
    type("clear; echo kept; printf '\\033[?1000h\\033[?25l\\033(0'");
    check(shows("kept"),"a program that leaves a mess");wait([]{return false;},200);
    t->reset();QTest::keyClick(t,Qt::Key_Return);type("echo $((6*7))y");
    check(shows("42y") && t->everything().contains("kept"),"a reset: "+t->everything().right(200));

#ifndef Q_OS_WIN
    // A server that does not answer is told apart from a terminal that hangs, and the
    // person need not wait for it. Its processes for this connection are stopped.
    QStringList serving;
    const std::function<void(const QString &)> below=[&](const QString &parent) {
        QProcess list;list.start("pgrep",{"-P",parent});list.waitForFinished(3000);
        for (const auto &child:QString::fromLatin1(list.readAll()).split('\n',Qt::SkipEmptyParts)) {
            QProcess name;name.start("ps",{"-o","comm=","-p",child});name.waitForFinished(3000);
            if (name.readAll().contains("sshd")) {serving<<child;below(child);}
        }
    };
    const auto stopped=[&](bool on){QProcess::execute("kill",QStringList{on?"-STOP":"-CONT"}+serving);};
    auto *notice=w->findChild<QFrame *>("sshNotice");
    below(QString::number(server.process.processId()));
    check(notice && notice->isHidden() && !serving.isEmpty(),"a quiet start");
    stopped(true);
    QTest::keyClicks(t,"echo lat");
    const bool told=wait([&]{return notice->isVisible();},8000);
    if (told && !pictures.isEmpty()) w->grab().save(pictures+"/ssh-silent.png");
    QTest::keyClicks(t,"er");
    stopped(false);
    check(told,"a silent server is not explained");
    check(wait([&]{return notice->isHidden();},5000) && shows("echo later"),"it goes on with what was typed: "+t->everything().right(200));
    QTest::keyClick(t,Qt::Key_Return);
    stopped(true);
    QTest::keyClicks(t,"x");
    const bool again=wait([&]{return notice->isVisible();},8000);
    // The state arrives here after the text is there already, so count.
    int opened=0;
    const auto counting=QObject::connect(w->session(),&SshSession::shellChanged,w,[&](quint32,const QJsonObject &news){opened+=news["state"].toString()=="open";});
    if (again) for (auto *b:notice->findChildren<QPushButton *>()) if (b->text()=="Connect again") b->click();
    const bool back=again && wait([&]{return opened>0 && w->ready() && t->running();},8000) && t->everything().contains("Connected again");
    QObject::disconnect(counting);
    stopped(false);
    check(back,"connecting again has to wait");
    type("PS1='$ '; clear; echo $((6*7))z");
    check(shows("42z"),"the new shell: "+t->everything().right(200));
#endif

    // Files, over the window's own panel.
    const auto there=server.at("there"),here=server.at("here");
    QDir().mkpath(there);QDir().mkpath(here);
    QByteArray big(3*1024*1024+17,'\0');
    for (int i=0;i<big.size();++i) big[i]=char((i*2654435761u)>>13);
    write(here+"/big.bin",big);
    auto *files=w->findChild<SshFiles *>();
    w->showFiles(true);
    check(wait([&]{return !files->folder().isEmpty();}),"the home folder");
    files->open(there);
    check(wait([&]{return files->folder()==QDir(there).canonicalPath();}),"another folder: "+files->folder());
    files->upload({here+"/big.bin"});
    auto *table=files->findChild<QTableWidget *>("sshFileTable");
    check(wait([&]{return !files->busy() && table->rowCount()==1;}) && read(there+"/big.bin")==big,"uploading");
    // The same name again asks first.
    files->upload({here+"/big.bin"});
    press(dialog("already there"),"Keep both");
    check(wait([&]{return !files->busy() && table->rowCount()==2;}) && read(there+"/big (2).bin")==big,"keeping both");
    if (!pictures.isEmpty()) {w->resize(1040,640);wait([]{return false;},150);w->grab().save(pictures+"/ssh-files.png");}
    // Copied once more, stopped and gone on with: what the first copy brought
    // is no part of that one, even if size and time are the same.
    {
        auto *queue=files->findChild<QTableWidget *>("sshQueue");
        const int row=queue->rowCount();
        const auto name=here+"/same.txt";
        const auto make=[&](const QByteArray &what){
            QFile f(name);
            return write(name,what) && f.open(QIODevice::ReadWrite) && f.setFileTime(QDateTime::fromSecsSinceEpoch(499162500),QFileDevice::FileModificationTime);
        };
        const auto again=[&]{
            queue->clearSelection();queue->selectRow(row);
            for (auto *b:files->findChildren<QPushButton *>()) if (b->text()=="Again") b->click();
        };
        QDir().mkpath(there+"/same");
        check(make("first"),"a file");
        files->upload({name},there+"/same");
        check(wait([&]{return !files->busy();}) && read(there+"/same/same.txt")=="first","the first one");
        check(make("other"),"another one that looks the same");
        again();press(dialog("already there"),"Stop");
        check(wait([&]{return !files->busy();}) && queue->item(row,2)->text().startsWith("Stopped"),"it is stopped: "+queue->item(row,2)->text());
        again();press(dialog("already there"),"Replace");
        check(wait([&]{return !files->busy();}) && read(there+"/same/same.txt")=="other","the other one: "+queue->item(row,2)->text());
        QDir(there+"/same").removeRecursively();
    }
    // Many are one order, and still each has its own line that says what became of it.
    {
        auto *queue=files->findChild<QTableWidget *>("sshQueue");
        const int before=queue->rowCount();
        QStringList many;
        for (int i=0;i<40;++i) {many<<here+QString("/many/%1.txt").arg(i);write(many.last(),QByteArray::number(i));}
        many.insert(7,here+"/many/missing.txt");
        QDir().mkpath(there+"/many");
        files->open(there+"/many");
        check(wait([&]{return files->folder().endsWith("/many");}),"a folder for many");
        int lists=0;
        const auto counting=QObject::connect(w->session(),&SshSession::filesDone,w,[&](quint32,const QJsonObject &reply){lists+=reply.contains("rows");});
        files->upload(many);
        check(files->busy() && wait([&]{return !files->busy();}) && queue->rowCount()==before+41,"many at once");
        for (int i=0;i<41;++i) {
            const auto said=queue->item(before+i,2)->text();
            check(said.startsWith("1 file")==(i!=7),QString("line %1: %2").arg(i).arg(said));
        }
        for (int i=0;i<40;++i) check(read(there+QString("/many/%1.txt").arg(i))==QByteArray::number(i),QString("file %1").arg(i));
        check(wait([&]{return table->rowCount()==40;}) && lists==1,QString("the folder is listed once, not %1 times").arg(lists));
        QObject::disconnect(counting);
        // One of them is stopped. The others go on.
        QFile large(here+"/many/large.bin");
        check(large.open(QIODevice::WriteOnly) && large.resize(90LL<<20),"a large file");large.close();
        quint32 running=0;
        const auto noting=QObject::connect(w->session(),&SshSession::filesProgress,w,[&](quint32 id,const QJsonObject &){running=id;});
        files->upload({here+"/many/large.bin",here+"/big.bin"});
        check(wait([&]{return queue->item(before+41,2)->text().contains(" of ");}),"it runs");
        QObject::disconnect(noting);
        // As if the file there were written over the old one: closing says what
        // that would leave, and stopping that this one is finished first.
        emit w->session()->filesProgress(running,{{"item",0},{"name","large.bin"},{"done",1},{"total",2},{"inPlace",1}});
        w->close();
        auto *asked=w->findChild<QMessageBox *>("sshClose");
        check(asked && asked->text().contains("half"),"closing says so: "+(asked?asked->text():QString()));
        asked->reject();
        queue->clearSelection();queue->selectRow(before+41);
        emit w->session()->filesProgress(running,{{"item",0},{"name","large.bin"},{"done",1},{"total",2},{"inPlace",1}});
        for (auto *b:files->findChildren<QPushButton *>()) if (b->text()=="Stop") b->click();
        check(queue->item(before+41,2)->text()=="Finishing this file…","stopping says so: "+queue->item(before+41,2)->text());
        check(wait([&]{return !files->busy();}) && queue->item(before+41,2)->text().startsWith("Stopped"),"one is stopped: "+queue->item(before+41,2)->text());
        check(queue->item(before+42,2)->text().startsWith("1 file") && read(there+"/many/big.bin")==big,"the other one arrived: "+queue->item(before+42,2)->text());
        for (const auto &left:QDir(there+"/many").entryList({".*.fluxpart"},QDir::Files|QDir::Hidden)) QFile::remove(there+"/many/"+left);
        large.remove();
        // The line goes while many are on their way. The window brings the rest by itself.
        const auto gone=[&]{w->session()->reconnect();check(wait([&]{return !w->ready();},3000) || true,"cut");};
        for (int turn=0;turn<4;++turn) {
            const auto to=there+QString("/cut%1").arg(turn);
            QDir().mkpath(to);
            QStringList sixty;for (int i=0;i<60;++i) {sixty<<here+QString("/cut/%1.bin").arg(i);if (!turn) write(sixty.last(),QByteArray(150000,char(i)));}
            files->upload(sixty,to);
            wait([]{return false;},15+turn*15);
            gone();
            check(wait([&]{return w->ready() && !files->busy();},20000),"it goes on");
            for (int i=0;i<60;++i) check(read(to+QString("/%1.bin").arg(i))==QByteArray(150000,char(i)),QString("cut %1: file %2, told as %3").arg(turn).arg(i).arg(queue->item(queue->rowCount()-60+i,2)->text()));
        }
        // Stopped, and the line goes right after that. It stays stopped.
        QFile again(here+"/many/large.bin");
        check(again.open(QIODevice::WriteOnly) && again.resize(90LL<<20),"a large file once more");again.close();
        files->upload({here+"/many/large.bin"},there+"/cut0");
        const int stoppedRow=queue->rowCount()-1;
        check(wait([&]{return queue->item(stoppedRow,2)->text().contains(" of ");}),"it runs too");
        queue->clearSelection();queue->selectRow(stoppedRow);
        for (auto *b:files->findChildren<QPushButton *>()) if (b->text()=="Stop") b->click();
        gone();
        check(wait([&]{return w->ready() && !files->busy();},20000) && queue->item(stoppedRow,2)->text().startsWith("Stopped"),"it stays stopped: "+queue->item(stoppedRow,2)->text());
        again.remove();QDir(there+"/cut0").removeRecursively();
        files->open(there);
        check(wait([&]{return files->folder()==QDir(there).canonicalPath();}),"back again");
    }
    // Dragged over from this list, but not into the window of another computer, whatever it is called.
    {
        auto elsewhere=server.host();
        elsewhere.host="localhost";elsewhere.name=w->host().title();
        auto *other=SshWindow::open(elsewhere,nullptr,SshWindow::First::Files);
        check(other && other->host().title()==w->host().title(),"another computer with the same name");
        press(dialog("host key"),"Trust it");
        auto *theirs=other->findChild<SshFiles *>();
        check(wait([&]{return other->ready() && !theirs->folder().isEmpty() && !theirs->folderHere().isEmpty();}),"its files");
        int row=-1;
        for (int r=0;r<table->rowCount();++r) if (table->item(r,0)->text()=="big (2).bin") row=r;
        const std::unique_ptr<QMimeData> rows(table->model()->mimeData({table->model()->index(row,0)}));
        const auto drop=[&](SshWindow *on) {
            auto *pane=on->findChild<FilePane *>("paneHere");
            QDragEnterEvent over(QPoint(20,20),Qt::CopyAction,rows.get(),Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(pane,&over);
            QDropEvent e(QPointF(20,20),Qt::CopyAction,rows.get(),Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(pane,&e);
            return over.isAccepted() && e.isAccepted();
        };
        QDir().mkpath(here+"/dragged");
        files->openHere(here+"/dragged");theirs->openHere(here+"/dragged");
        check(wait([&]{return files->folderHere()==here+"/dragged" && theirs->folderHere()==here+"/dragged";}),"a folder here");
        check(!drop(other) && !theirs->busy(),"not into the other window");
        check(drop(w) && wait([&]{return !files->busy() && read(here+"/dragged/big (2).bin")==big;}),"into its own");
        delete other;
    }
    // The question is about what was selected, even if another folder opens meanwhile.
    QDir().mkpath(there+"/sub");write(there+"/sub/note.txt","inner");write(there+"/note.txt","outer");
    files->open(there+"/sub");
    check(wait([&]{return files->folder().endsWith("/sub") && table->rowCount()==1;}),"the inner folder");
    table->selectRow(0);
    files->open(there);
    bool asked=false;
    QTimer::singleShot(0,w,[&]{
        check(wait([&]{return QApplication::activeModalWidget() && !files->folder().endsWith("/sub");}),"the other folder is open by now");
        asked=true;press(qobject_cast<QDialog *>(QApplication::activeModalWidget()),"Delete");
    });
    QTest::keyClick(table,Qt::Key_Delete);
    check(wait([&]{return asked && !QFile::exists(there+"/sub/note.txt");}) && read(there+"/note.txt")=="outer","deleting what was named");
    w->showFiles(false);

    // Tunnels: a port here that leads to a server there.
    QTcpServer web;check(web.listen(QHostAddress::LocalHost),"a server");
    QObject::connect(&web,&QTcpServer::newConnection,&web,[&]{auto *s=web.nextPendingConnection();QObject::connect(s,&QTcpSocket::readyRead,s,[s]{s->write("heard "+s->readAll());});});
    auto *tunnels=w->findChild<SshTunnels *>();
    int port=0;
    QObject::connect(w->session(),&SshSession::tunnelChanged,w,[&](quint32,const QJsonObject &o){if (o["port"].toInt()) port=o["port"].toInt();});
    tunnels->add(*SshHosts::tunnel("local","0:127.0.0.1:"+QString::number(web.serverPort())));
    check(wait([&]{return port>0;}),"a tunnel");
    QTcpSocket client;client.connectToHost(QHostAddress::LocalHost,quint16(port));client.write("hello");
    QByteArray heard;
    check(wait([&]{heard+=client.readAll();return heard=="heard hello";}),"through the tunnel");
    check(tunnels->describe(0).startsWith("Open"),"its state: "+tunnels->describe(0));
    w->showTunnels(true);
    check(wait([&]{return tunnels->isVisible() && tunnels->width()>150;}),"the tunnels panel");
    if (!pictures.isEmpty()) w->grab().save(pictures+"/ssh-tunnels.png");
    w->showTunnels(false);

    // A second terminal over the same connection, closed by its own shell.
    auto *tabs=w->findChild<QTabWidget *>("sshTabs");
    w->newTerminal();
    check(wait([&]{return tabs->count()==2 && w->terminal()!=t && w->terminal()->running();}),"a second terminal");
    w->terminal()->paste("exit 3\n",false);
    check(wait([&]{return !w->terminal()->running();}) && tabs->count()==2,"an error stays visible");
    emit tabs->tabCloseRequested(1);
    // A shell that ends while a question is open leaves everything where it is.
    w->newTerminal();
    check(wait([&]{return tabs->count()==2 && w->terminal()->running();}),"another terminal");
    auto *brief=w->terminal();
    brief->paste("sleep 5; exit\n",false);
    wait([]{return false;},400);
    bool answered=false;
    QTimer::singleShot(0,w,[&]{
        check(wait([&]{return QApplication::activeModalWidget()!=nullptr;}),"the paste question");
        check(wait([&]{return !brief->running();}),"the shell ends meanwhile");
        wait([]{return false;},200);answered=true;
        press(qobject_cast<QDialog *>(QApplication::activeModalWidget()),"Cancel");
    });
    brief->paste("one\rtwo");
    check(answered && tabs->count()==2,"the tab stays while a question is open");
    emit tabs->tabCloseRequested(1);
    check(tabs->count()==1 && w->terminal()==t,"closing a tab");
    delete w;QCoreApplication::processEvents();
    check(SshWindow::windows().isEmpty(),"gone");

    // A key with a passphrase, kept in the store for the next time.
    for (const bool first:{true,false}) {
        w=SshWindow::open(server.host("locked"));
        if (first) {
            d=dialog("passphrase");
            if (!pictures.isEmpty()) d->grab().save(pictures+"/ssh-passphrase.png");
            d->findChild<QLineEdit *>()->setText("wrong");press(d,"Unlock");
            check(wait([&]{d=dialog("again");return words(d).contains("not right");}),"a wrong passphrase");
            d->findChild<QLineEdit *>()->setText("open sesame");d->findChild<QCheckBox *>()->setChecked(true);press(d,"Unlock");
        }
        check(wait([&]{return w->ready();}),first?"unlocked":"without asking again");
        delete w;
    }
    // The account does not exist, so nothing it offers works.
    auto nobody=server.host();nobody.user="nobody-here";
    w=SshWindow::open(nobody);
    check(wait([&]{return words(w).contains("did not accept");}),"refused: "+words(w));
    if (!pictures.isEmpty()) {w->resize(920,600);wait([]{return false;},100);w->grab().save(pictures+"/ssh-refused.png");}
    delete w;
    // The computer has another key now.
    QFile::remove(server.at("host"));QFile::remove(server.at("host.pub"));
    server.process.terminate();server.process.waitForFinished();
    QProcess make;make.start("ssh-keygen",{"-q","-t","ed25519","-N","","-f",server.at("host")});make.waitForFinished();
    server.process.start("/usr/sbin/sshd",{"-D","-e","-f",server.at("sshd_config")});
    check(server.process.waitForStarted() && wait([&]{return server.answers();}),"the server again");
    w=SshWindow::open(server.host());
    d=dialog("changed key");
    check(words(d).contains("not the one on record"),"the warning");
    if (!pictures.isEmpty()) d->grab().save(pictures+"/ssh-changed.png");
    check(qobject_cast<QMessageBox *>(d)->defaultButton()->text().remove('&')=="Cancel","Cancel is the default");
    d->reject();
    check(wait([&]{return words(w).contains("was not trusted");}),"nothing without trust");
    delete w;
}
}
// Two computers in one process: the host's door and a viewer that saved it.
// Over the real network interface, without any relay.
void through(Server &server,const QString &home,const QString &pictures) {
    QHostAddress here;
    for (const auto &a:QNetworkInterface::allAddresses()) if (a.protocol()==QAbstractSocket::IPv4Protocol && a.isPrivateUse()) here=a;
    if (here.isNull()) {qInfo("SKIPPED the way through FluxDesk: no private network here.");return;}
    QSettings().setValue("sshServerPort",server.port);QSettings().setValue("publicRelays",false);
    const auto desk=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto viewer=Saved::publicKey(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),desk));
    // As the host keeps an allowed device.
    Saved::Device guest;guest.key=viewer;guest.name="Laptop";guest.local=true;guest.displays={"1|Main|x|0,0,1,1,1,1"};
    ShellDoor door;
    check(Saved::save(guest,true),"allowing a device");
    door.update(true,RelayAccess::Disabled);
    check(door.keyFor(true).isEmpty(),"no door for a device that may only watch");
    guest.control=true;
    check(Saved::save(guest,true),"allowing control");
    door.update(false,RelayAccess::Disabled);
    check(door.keyFor(true).isEmpty(),"no door under team rules");
    door.update(true,RelayAccess::Disabled);
    check(door.keyFor(true).size()==32 && door.keyFor(false).isEmpty(),"a door for the local network only");
    check(door.keyFor(true)!=desk,"an identity apart from the desktop's");
    // As the viewer keeps the computer.
    const auto info=Saved::hostInfo(desk,true,{here});
    auto computer=Saved::fromHost(info);
    check(Saved::save(computer,false) && Saved::setShell(desk,door.keyFor(true),SshHosts::userName()),"saving the computer");
    auto host=SshHosts::devices().value(0);
    check(host.device==desk,"it is listed");
    host.keys={server.at("user")};host.onlyKeys=true;host.agent=false;
    auto *w=SshWindow::open(host);
    check(w && wait([&]{return w->ready() && w->terminal() && w->terminal()->running();},30000),"through FluxDesk: "+(w?words(w):QString()));
    // Nobody was asked about the key. FluxDesk already proved which computer it is.
    QTest::keyClicks(w->terminal(),"echo $((6*7))y");QTest::keyClick(w->terminal(),Qt::Key_Return);
    check(wait([&]{return w->terminal()->everything().contains("42y");}),"a terminal through FluxDesk");
    if (!pictures.isEmpty()) w->grab().save(pictures+"/ssh-through.png");
    // Other programs on this computer: ssh and scp with FluxDesk as their way.
    const auto id=Launch::savedId(desk);
    const auto way="ProxyCommand=\""+QCoreApplication::applicationFilePath()+"\" --proxy \""+home+"\" "+id;
    const QStringList common{"-F","none","-o",way,"-o","StrictHostKeyChecking=no","-o","UserKnownHostsFile=/dev/null","-o","IdentitiesOnly=yes","-i",server.at("user"),"-o","LogLevel=ERROR"};
    const auto run=[&](const QString &program,const QStringList &rest) {
        QProcess p;p.setProcessChannelMode(QProcess::MergedChannels);p.start(program,common+rest);
        check(p.waitForStarted(),program);
        check(wait([&]{return p.state()==QProcess::NotRunning;},30000),program+" ends");
        const auto text=p.readAll();
        check(!p.exitCode(),program+" succeeds: "+QString::fromUtf8(text));
        return text;
    };
    check(run("ssh",{SshHosts::userName()+"@studio","echo from ssh"}).contains("from ssh"),"ssh through FluxDesk");
    QByteArray big(5*1024*1024+3,'\0');
    for (int i=0;i<big.size();++i) big[i]=char((i*2654435761u)>>11);
    write(server.at("sent.bin"),big);
    run("scp",{server.at("sent.bin"),SshHosts::userName()+"@studio:"+server.at("arrived.bin")});
    check(read(server.at("arrived.bin"))==big,"scp through FluxDesk");
    // Access that ends takes the open connection along.
    check(w->ready(),"still open");
    check(Saved::remove(guest,true),"taking access away");
    door.update(true,RelayAccess::Disabled);
    check(door.keyFor(true).isEmpty() && wait([&]{return !w->ready();},10000),"cut off");
    delete w;
    Saved::remove(computer,false);
}
int main(int argc,char **argv) {
    // Stands in for `FluxDesk --ssh-proxy <id>` with the settings of this check.
    if (argc==4 && !qstrcmp(argv[1],"--proxy")) {
        const auto home=QString::fromLocal8Bit(argv[2]);
        qputenv("XDG_CONFIG_HOME",(home+"/config").toUtf8());qputenv("XDG_DATA_HOME",(home+"/data").toUtf8());
        QCoreApplication::setOrganizationName("FluxDeskCheck");QCoreApplication::setApplicationName(QString::fromUtf8(read(home+"/name")));
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home);
        char *rest[]{argv[0],argv[1],argv[3],nullptr};
        return SshHosts::proxy(3,rest);
    }
#ifndef Q_OS_WIN
    // Every session has it, a command in a container does not.
    if (qEnvironmentVariableIsEmpty("USER")) if (const auto *person=::getpwuid(::geteuid())) qputenv("USER",person->pw_name);
#endif
    // Everything in a folder of its own, not in this account's settings.
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME",(home.path()+"/config").toUtf8());qputenv("XDG_DATA_HOME",(home.path()+"/data").toUtf8());
    QCoreApplication::setOrganizationName("FluxDeskCheck");QCoreApplication::setApplicationName("SSH check "+QString::number(QCoreApplication::applicationPid()));
    write(home.path()+"/name",QCoreApplication::applicationName().toUtf8());
    // What is typed here must not end up in the shell history of this person.
    qputenv("ZDOTDIR",home.path().toUtf8());qputenv("HISTFILE",(home.path()+"/.history").toUtf8());
    write(home.path()+"/.zshrc","# Without one, zsh asks a new user questions.\n");
    QApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home.path());
    Secrets::setFolder(home.path()+"/secrets");
    styleApp();
    QString pictures;
    if (const int at=int(app.arguments().indexOf("--pictures"));at>0) pictures=app.arguments().value(at+1);
    clock_.start();
    rows();
    if (app.arguments().contains("--rows")) return 0;
    keys();qInfo("Keys, mouse and pasting passed");
    hosts(home.path());qInfo("Configuration and typed commands passed");
    doors();qInfo("The way to saved computers passed");
    ends();qInfo("Access that ends passed");
    if (app.arguments().contains("--dark")) {QSettings().setValue("darkMode",true);ui::setDarkMode(true);styleApp();}
    page(pictures);qInfo("The page and the editor passed");
    Server server;
    if (!server.start()) {qInfo("SKIPPED the windows: no OpenSSH server could be started here.");return app.arguments().contains("--server")?77:0;}
    QTimer::singleShot(100000,&app,[]{check(false,"done in time");});
    through(server,home.path(),pictures);qInfo("SSH through FluxDesk passed");
    windows(server,pictures);
    qInfo("Windows against OpenSSH passed");
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    return 0;
}
