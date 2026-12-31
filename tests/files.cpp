// Files between computers: several in one go, dragged out of a session, and
// passed on to another one. Everything here runs in one process, with real
// windows drawn into memory and made-up folders under the pointer.
#include "bundle.h"
#include "dragcatcher.h"
#include "collaboration.h"
#include "filedrag.h"
#include "filewindow.h"
#include "folder.h"
#include "home.h"
#include "sessionrecorder.h"
#include "copiedfiles.h"
#include "localclipboard.h"
#include "saveddevices.h"
#include "rescue.h"
#include "virtualscreen.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDirIterator>
#include <QDrag>
#include <QDragEnterEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QLabel>
#include <QMimeData>
#include <QEventLoop>
#include <QMessageBox>
#include <QDir>
#include <QTextStream>
#include <QTimer>
#include <QWidget>
#include <QMouseEvent>
#include <QNetworkInterface>
#include <QProcess>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <QRandomGenerator>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QtEndian>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <stdexcept>
#ifdef Q_OS_MACOS
#include <ApplicationServices/ApplicationServices.h>
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xrandr.h>
#undef None
#undef Bool
#undef Status
#undef Unsorted
#undef KeyPress
#undef KeyRelease
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <cstring>
using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        QThread::msleep(1);
    }
    return true;
}
void wait(const std::function<bool()> &ready,const char *why,int ms=20000) {check(until(ms,ready),why);}
QByteArray sample(qsizetype size,quint32 seed=7) {
    QByteArray data(size,Qt::Uninitialized);
    QRandomGenerator random(seed);
    for (auto &c:data) c=char(random.bounded(256));
    return data;
}
void put(const QString &path,const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    check(file.open(QIODevice::WriteOnly) && file.write(data)==data.size(),"sample file");
}
QByteArray contents(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray("<missing>");
}
// Nothing half finished may stay in a folder that people look at.
bool clean(const QString &folder) {
    return QDir(folder).entryList({".fluxdesk*"},QDir::AllEntries|QDir::Hidden|QDir::System).isEmpty();
}
QByteArray packed(const BundlePlan &plan) {
    BundleSource source(plan);
    check(source.start(),"bundle does not open");
    QByteArray all,part;
    // Odd sizes cut through every header.
    for (int n=1;!(part=source.read(n)).isEmpty();n=n*3%4099+1) all+=part;
    return all;
}
bool unpack(const QString &into,const QByteArray &data,BundleSink *&sink,int step) {
    sink=new BundleSink(into);
    for (qsizetype at=0;at<data.size();at+=step) if (!sink->write(QByteArrayView(data).sliced(at,qMin<qsizetype>(step,data.size()-at)))) return false;
    return sink->complete();
}
void bundles() {
    QTemporaryDir dir;
    const QDir in(dir.filePath("in"));
    const auto large=sample(300001);
    put(in.filePath("Trip/photo.raw"),large);
    put(in.filePath("Trip/notes/day one.txt"),"sun");
    put(in.filePath("Trip/notes/\u00e9t\u00e9.txt"),"accents");
    put(in.filePath("Trip/empty.txt"),{});
    put(in.filePath("Trip/.hidden"),"secret");
    QDir().mkpath(in.filePath("Trip/nothing/here"));
    put(in.filePath("tool.sh"),"#!/bin/sh\n");
    put(in.filePath("last.bin"),sample(70000,3));
#ifndef Q_OS_WIN
    QFile::setPermissions(in.filePath("tool.sh"),QFile::permissions(in.filePath("tool.sh"))|QFileDevice::ExeOwner);
    check(QFile::link(in.filePath("last.bin"),in.filePath("Trip/way out")),"sample link");
    put(in.filePath("Trip/a:b?.txt"),"odd name");put(in.filePath("Trip/Same?/x.txt"),"folder");put(in.filePath("Trip/same_"),"file");
#endif
    // Too long for some systems. What is in the middle goes, never half a character.
    const auto smiles=QString::fromUcs4(U"\U0001F600").repeated(58)+".txt";
    put(in.filePath("Trip/"+smiles),"smiles");
#ifdef Q_OS_LINUX
    put(in.filePath("Trip/"+QString(214,'a')+".txt"),"small");put(in.filePath("Trip/"+QString(214,'A')+".txt"),"large");
#endif
    const auto then=QDateTime(QDate(2024,2,29),QTime(12,30));
    {QFile f(in.filePath("last.bin"));check(f.open(QIODevice::ReadWrite) && f.setFileTime(then,QFileDevice::FileModificationTime),"sample time");}
    const auto plan=planBundle({in.filePath("Trip"),in.filePath("tool.sh"),in.filePath("last.bin"),in.filePath("gone.txt")});
    check(plan.error.isEmpty() && plan.chosen==3 && plan.first=="Trip","plan");
#ifndef Q_OS_WIN
    check(plan.left==2,"the link and the missing file must stay behind");
#endif
    const auto data=packed(plan);
    check(data.size()==plan.total,"the announced size is wrong");
    for (int step:{1,19,4096,1<<20}) {
        const auto out=dir.filePath(QString("out%1").arg(step));
        QDir().mkpath(out);put(out+"/last.bin","mine");
        BundleSink *sink=nullptr;
        const bool whole=unpack(out,data,sink,step);
        const std::unique_ptr<BundleSink> held(sink);
        check(whole && !sink->damaged && sink->places.size()==3,"bundle did not arrive");
        check(contents(out+"/Trip/photo.raw")==large && contents(out+"/Trip/notes/day one.txt")=="sun" &&
              contents(out+"/Trip/notes/\u00e9t\u00e9.txt")=="accents" && contents(out+"/Trip/empty.txt").isEmpty(),"files in a folder");
        check(QFileInfo(out+"/Trip/nothing/here").isDir(),"empty folder");
        check(!QFileInfo::exists(out+"/Trip/.hidden") && !QFileInfo::exists(out+"/Trip/way out"),"hidden file or link was sent");
        check(contents(out+"/last.bin")=="mine" && contents(out+"/last (1).bin")==sample(70000,3),"an existing file was replaced");
        check(QFileInfo(out+"/last (1).bin").lastModified()==then,"the time of a file was lost");
#ifndef Q_OS_WIN
        check(QFileInfo(out+"/tool.sh").isExecutable() && !QFileInfo(out+"/last (1).bin").isExecutable(),"program flag");
        check(contents(out+"/Trip/a_b_.txt")=="odd name","a name that not every system can save");
        // A file and a folder whose names are one elsewhere both arrive.
        const auto kept=QDir(out+"/Trip").entryInfoList({"same_*"},QDir::AllEntries|QDir::NoDotAndDotDot);
        check(kept.size()==2 && contents((kept[0].isDir()?kept[1]:kept[0]).filePath())=="file" &&
              contents((kept[0].isDir()?kept[0]:kept[1]).filePath()+"/x.txt")=="folder","a file and a folder of one name");
        const auto cut=QDir(out+"/Trip").entryList({QString::fromUcs4(U"\U0001F600")+"*.txt"},QDir::Files);
        check(cut.size()==1 && cut[0].toUtf8().size()<=220 && contents(out+"/Trip/"+cut[0])=="smiles","a very long name");
#ifdef Q_OS_LINUX
        QStringList alike;
        for (const auto &f:QDir(out+"/Trip").entryInfoList({"aaa*","AAA*"},QDir::Files)) alike.append(contents(f.filePath()));
        alike.sort();check(alike==QStringList({"large","small"}),"two long names that differ in case");
#endif
        QDir().mkpath(out+"/ordinary");
        check(QFileInfo(out+"/Trip").permissions()==QFileInfo(out+"/ordinary").permissions(),"others cannot open the folder that arrived");
#endif
        check(clean(out),"temporary files left behind");
    }
    {
        // The way of version 1.0.0, with an archive.
        const auto out=dir.filePath("archive");QDir().mkpath(out+"/ordinary");
        const auto archive=packFolder(in.filePath("Trip/notes"));
        QBuffer zip;zip.setData(archive.zip);check(zip.open(QIODevice::ReadOnly) && archive.error.isEmpty(),"archive");
        check(unpackFolder(zip,out,"notes")==QDir(out).filePath("notes") && contents(out+"/notes/day one.txt")=="sun" && clean(out),"a folder in an archive");
        check(QFileInfo(out+"/notes").permissions()==QFileInfo(out+"/ordinary").permissions(),"others cannot open a folder that arrived in an archive");
    }
    // Cut off anywhere: what was complete stays, and nothing half finished does.
    for (qsizetype cut:{qsizetype(5),data.size()/3,data.size()-40000,data.size()-1}) {
        const auto out=dir.filePath(QString("cut%1").arg(cut));QDir().mkpath(out);
        BundleSink *sink=nullptr;
        const bool whole=unpack(out,data.first(cut),sink,5000);
        delete sink;
        check(!whole && clean(out),"a bundle that was cut off counts as complete or left something behind");
    }
}
// One entry as BundleSource writes it, with every field under control.
QByteArray entry(int kind,const QByteArray &path,qint64 size=0,const QByteArray &data={},bool truthful=true) {
    QByteArray b(20,0);
    b[0]=char(kind);
    qToBigEndian(quint16(path.size()),b.data()+2);qToBigEndian(size,b.data()+4);
    b+=path+data;
    if (kind==1) {Sha256 h;h.addData(data);b+=truthful?h.result():QByteArray(32,'x');}
    return b;
}
void hostile() {
    for (const char *name:{"con.txt","CON","con .txt","COM\xc2\xb9.txt","lpt9 .a","a.","b ",".c","x:y"}) check(!portable(QString::fromUtf8(name)),"a name that Windows cannot save");
    for (const char *name:{"conto .txt","com10.txt","\xc2\xb9.txt","console","a .txt"}) check(portable(QString::fromUtf8(name)),"an ordinary name");
    QTemporaryDir dir;
    const auto out=dir.filePath("out");QDir().mkpath(out);
    const QByteArray end(1,0);
    int n=0;
    for (const auto &path:{QByteArray("../up.txt"),QByteArray("a/../../up.txt"),QByteArray("/etc/x"),QByteArray("a//b"),QByteArray("C:\\x"),QByteArray("a/con"),
                           QByteArray("a/b."),QByteArray(".profile"),QByteArray("a/.ssh"),QByteArray("a\0b",3),QByteArray("\xff\xfe"),QByteArray(4100,'a'),QByteArray()}) {
        BundleSink sink(out);
        const bool taken=sink.write(entry(1,path,1,"x")+end);
        check(!taken && !sink.error.isEmpty(),"an unsafe path was accepted");++n;
    }
    for (const auto &bad:{entry(7,"x"),entry(2,"folder",5),entry(1,"x",-1),entry(1,"x",qint64(1)<<50)}) {
        BundleSink sink(out);
        check(!sink.write(bad+end),"a malformed entry was accepted");
    }
    check(QDir(out).isEmpty(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot) && !QFileInfo::exists(dir.filePath("up.txt")),"a refused bundle wrote something");
    {
        // No more than what was announced, and so agreed to.
        BundleSink sink(dir.filePath("few"),1);QDir().mkpath(dir.filePath("few"));
        check(!sink.write(entry(1,"one.txt",1,"1")+entry(1,"two.txt",1,"2")+end) && !QFileInfo::exists(dir.filePath("few/two.txt")),"more files than announced were accepted");
    }
    {
        // A file with a wrong digest is not kept, the rest is.
        BundleSink sink(out);
        check(sink.write(entry(1,"good.txt",2,"ok")+entry(1,"bad.txt",3,"bad",false)+entry(2,"Box")+entry(1,"Box/worse.txt",1,"x",false)+entry(1,"Box/fine.txt",1,"y")+end) &&
              sink.complete() && sink.damaged==2 && sink.places.size()==2,"damaged files");
        check(!sink.write("more"),"data after the end was accepted");
    }
    check(contents(out+"/good.txt")=="ok" && !QFileInfo::exists(out+"/bad.txt") && contents(out+"/Box/fine.txt")=="y" && !QFileInfo::exists(out+"/Box/worse.txt") && clean(out),"damaged files were kept");
    {
        // Names that are one on some systems do not replace each other.
        BundleSink sink(out);
        check(sink.write(entry(1,"Twins/a.txt",1,"1")+entry(1,"Twins/A.txt",1,"2")+end) && sink.complete(),"names that differ in case");
        QStringList both;
        for (QDirIterator it(out+"/Twins",QDir::Files);it.hasNext();) both.append(contents(it.next()));
        both.sort();
        check(both==QStringList({"1","2"}),"one of two names that differ in case was lost");
    }
    // A file that vanishes after the plan was made arrives as damaged.
    put(dir.filePath("in/one.txt"),"one");put(dir.filePath("in/two.txt"),"two");put(dir.filePath("in/three.txt"),"three");
    const auto plan=planBundle({dir.filePath("in/one.txt"),dir.filePath("in/two.txt"),dir.filePath("in/three.txt")});
    QFile::remove(dir.filePath("in/two.txt"));put(dir.filePath("in/three.txt"),"3");
    const auto later=dir.filePath("later");QDir().mkpath(later);
    BundleSink *sink=nullptr;
    check(unpack(later,packed(plan),sink,999) && sink->damaged==2 && contents(later+"/one.txt")=="one" &&
          QDir(later).entryList(QDir::Files).size()==1,"a file that changed was kept");
    delete sink;
}
// The window follows the line: it fills a long fast one and does not pile up on a slow one.
void windows() {
    // Bytes per microsecond, and the round trip in microseconds.
    struct Line {double rate,trip;double most;} lines[]{{12.5,60000,0},{37.5,150000,0},{110,1000,0},{.25,40000,0}};
    for (auto &line:lines) {
        FileWindow window(true);
        std::int64_t sent=0,acked=0;
        double now=0,free=0;
        std::deque<std::pair<std::int64_t,double>> way;
        double busy=0;
        constexpr double span=20e6;
        while (now<span) {
            while (sent-acked<window.bytes()) {
                sent+=FileWindow::chunk;window.sent(sent,std::int64_t(now)+1);
                free=std::max(free,now)+FileWindow::chunk/line.rate;
                way.push_back({sent,free+line.trip});
            }
            now=way.front().second;
            acked=way.front().first;way.pop_front();
            window.acknowledged(acked,sent,std::int64_t(now)+1);
            if (now>span/2) line.most=std::max(line.most,free-now);
        }
        busy=double(acked)/(line.rate*(span-line.trip));
        qInfo()<<"Line of"<<line.rate*8<<"Mbit/s and"<<line.trip/1000<<"ms: used"<<qRound(busy*100)<<"%, longest queue"<<qRound(line.most/1000)<<"ms";
        check(busy>.9,"a line is not used");
        // On a slow line even the fewest blocks take a while.
        check(line.most<std::max(300000.,6*FileWindow::chunk/line.rate),"files pile up on a line");
        window.restart();
    }
    FileWindow small;
    check(small.bytes()==4*FileWindow::chunk,"a window for version 1.0.0 starts as before");
}
// Where the windows of a screen that goes away end up.
void homes() {
    const QRect leaving(1920,0,2560,1440),home(0,30,1920,1050);
    check(Rescue::place({2020,100,800,600},leaving,home)==QRect(100,130,800,600),"a window keeps its distance from the corner");
    check(Rescue::place({4000,1300,800,600},leaving,home)==QRect(1120,480,800,600),"a window that would hang over the edge");
    check(Rescue::place({1920,0,2560,1440},leaving,home)==home,"a window as large as its screen");
    check(Rescue::place({1700,-50,400,300},leaving,home)==QRect(0,30,400,300),"a window that began beside its screen");
    for (int i=0;i<500;++i) {
        auto *r=QRandomGenerator::global();
        const QRect w(r->bounded(1000,5000),r->bounded(-500,1500),r->bounded(1,3000),r->bounded(1,2000));
        check(home.contains(Rescue::place(w,leaving,home)),"a window that is not on the main display");
    }
}
struct Tools {
    Link here,there;
    Collaboration viewer{&here,false},host{&there,true};
    QStringList offers,notices;
    bool old=false; // The other side is version 1.0.0, which says nothing about its skills.
    int from=0;
    explicit Tools(bool old=false):old(old) {
        QObject::connect(&viewer,&Collaboration::outgoing,&host,[this](QByteArray b){if (keep(b)) there.toolReceived(b);},Qt::QueuedConnection);
        QObject::connect(&host,&Collaboration::outgoing,&viewer,[this](QByteArray b){if (keep(b)) here.toolReceived(b);},Qt::QueuedConnection);
        QObject::connect(&viewer,&Collaboration::notice,&viewer,[this](const QString &text){notices.append(text);});
        QObject::connect(&host,&Collaboration::notice,&host,[this](const QString &text){notices.append("host: "+text);});
    }
    bool keep(const QByteArray &b) {
        if (b.size()>10 && b[0]==Files && b[1]=='O') offers.append(QString::fromUtf8(b.mid(18)));
        return !old || !b.startsWith("\x04Z3");
    }
    void allow() {for (auto *link:{&here,&there}) {link->extendedTools();link->toolsChanged(Files);}QCoreApplication::processEvents();}
};
void drop(QWidget *on,const QStringList &paths) {
    QMimeData mime;QList<QUrl> urls;
    for (const auto &p:paths) urls.append(QUrl::fromLocalFile(p));
    mime.setUrls(urls);
    QDragEnterEvent enter({4,4},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(on,&enter);
    QDropEvent event({4,4},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(on,&event);
    check(event.isAccepted(),"drop refused");
}
void selections() {
    for (bool old:{false,true}) {
        QTemporaryDir dir;
        Tools tools(old);
        const auto saved=dir.filePath("saved");
        tools.host.setSaveFolder(saved);tools.viewer.setSaveFolder(dir.filePath("back"));
        QWidget target,window;
        tools.viewer.attachDropTarget(&target);tools.host.attachDropTarget(&window);
        tools.allow();
        QStringList paths;
        for (int i=0;i<30;++i) {put(dir.filePath(QString("in/f%1.txt").arg(i)),QByteArray::number(i));paths.append(dir.filePath(QString("in/f%1.txt").arg(i)));}
        put(dir.filePath("in/Box/deep/er.txt"),"deeper");paths.append(dir.filePath("in/Box"));
        drop(&target,paths);
        wait([&]{return contents(saved+"/f29.txt")=="29" && contents(saved+"/Box/deep/er.txt")=="deeper";},"a selection did not arrive");
        for (int i=0;i<30;++i) check(contents(saved+QString("/f%1.txt").arg(i))==QByteArray::number(i),"a file of a selection is missing");
        check(tools.offers.size()==(old?31:1),old?"version 1.0.0 got something it does not know":"a selection takes more than one offer");
        wait([&]{return tools.viewer.fileAction().startsWith("Send");},"the transfer does not end");
        check(clean(saved),"temporary files left behind");
        // Both sides at the same moment.
        const auto one=dir.filePath("in/one.bin"),two=dir.filePath("in/two.bin");
        put(one,sample(200000,1));put(two,sample(200000,2));
        if (!old) for (int round=0;round<6;++round) {
            drop(&target,{one});drop(&window,{two});
            const auto name=[round](const char *base){return round?QString("/%1 (%2).bin").arg(base).arg(round):QString("/%1.bin").arg(base);};
            wait([&]{return contents(saved+name("one"))==sample(200000,1) && contents(dir.filePath("back")+name("two"))==sample(200000,2);},
                 "two transfers that began at the same moment did not both arrive");
        }
        // For someone who wants to be asked, one window for all of them.
        if (!old) {
            QSettings().setValue("askWhereToSave",true);
            const auto chosen=dir.filePath("chosen");QDir().mkpath(chosen);
            drop(&target,{one,two});
            QFileDialog *pick=nullptr;
            wait([&]{return (pick=tools.host.findChild<QFileDialog *>("incomingFolder"))!=nullptr;},"nobody was asked");
            QSettings().remove("askWhereToSave");
            pick->setDirectory(chosen);
            pick->findChild<QWidget *>("fileNameEdit")->setProperty("text",chosen);
            QMetaObject::invokeMethod(pick,"accept");
            wait([&]{return contents(chosen+"/two.bin")==sample(200000,2);},"the chosen folder was not used");
        }
    }
    qInfo()<<"Selections go in one offer, or one by one to version 1.0.0, also when both sides begin at once";
}
}
struct Still final : Capture {
    QImage image;int n=0;
    explicit Still(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(40,90,140));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,1,2));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
// A computer and the session with it, connected for real.
struct Computer {
    struct Hit {QPoint at;Input event;};
    QList<Hit> hits;
    Link host{[](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[this](const flux::Display &d,Input e){
        hits.append({{d.bounds.x()+qRound((d.bounds.width()-1)*e.x/65535.),d.bounds.y()+qRound((d.bounds.height()-1)*e.y/65535.)},e});
    }};
    Link link;
    ViewingSession session{&link,"Local",nullptr};
    Collaboration there{&host,true};
    Collaboration *here=nullptr;
    int frames=0;
    explicit Computer(const QString &saved,int tools=Files) {
        for (auto *w:QApplication::topLevelWidgets()) if (auto *c=qobject_cast<Collaboration *>(w);c && c!=&there && !c->property("known").toBool()) here=c;
        check(here,"viewer tools");here->setProperty("known",true);there.setProperty("known",true);
        there.setSaveFolder(saved);
        QObject::connect(&session,&ViewingSession::input,&session,[this](int id,Input e){session.deliver(id,e);});
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&link,&Link::join);
        QObject::connect(&link,&Link::started,&session,[this](Config c){session.start(c,1);});
        QObject::connect(&link,&Link::frame,&session,[this]{++frames;});
        Config cfg;cfg.control=true;cfg.mode=Mode::Weave;cfg.fps=20;cfg.options.tools=tools;
        cfg.screens.append({"a","a",{0,0,400,300},{400,300}});
        host.host(cfg,QHostAddress::LocalHost,0);
        wait([&]{return frames>0 && !session.windows().isEmpty() && here->canFetch() && (!(tools&Clipboard) || here->canPasteFiles());},"no session");
    }
    Viewer *window() {return session.windows().first();}
    QWidget *canvas() {return window()->findChild<QWidget *>("desktop");}
    int count(Action action) const {return int(std::count_if(hits.begin(),hits.end(),[action](const Hit &h){return h.event.action==action;}));}
    ~Computer() {link.stop();host.stop();}
};
void mouse(QWidget *w,QEvent::Type type,QPointF at,Qt::MouseButton button,Qt::MouseButtons held) {
    QMouseEvent e(type,at,w->mapToGlobal(at),button,held,Qt::NoModifier);
    QApplication::sendEvent(w,&e);
}
QWidget *catcher() {
    for (auto *w:QApplication::topLevelWidgets()) if (w->objectName()=="dragCatcher" && w->isVisible()) return w;
    return nullptr;
}
QString hint() {
    for (auto *w:QApplication::topLevelWidgets()) if (w->objectName()=="fileDrag" && w->isVisible()) {
        QStringList lines;for (auto *l:w->findChildren<QLabel *>()) lines.append(l->text());
        return lines.join(" | ");
    }
    return {};
}
void outside() {
    // The machines of GitHub are shared, and now and then very slow.
    const int slow=qEnvironmentVariableIsSet("GITHUB_ACTIONS")?6:1;
    QTemporaryDir dir;
    const auto large=sample(700000,5);
    put(dir.filePath("there/report.pdf"),large);put(dir.filePath("there/Pictures/a/b.txt"),"b");
    for (auto name:{"desktop","open"}) QDir().mkpath(dir.filePath(name));
    Computer a(dir.filePath("a")),b(dir.filePath("b"));
    a.here->setSaveFolder(dir.filePath("downloads"));
    // What lies under the pointer here, and on the other computer.
    a.here->setFolderLookup([&](QPoint p){return p.x()<700?dir.filePath("desktop"):QString();});
    b.there.setFolderLookup([&](QPoint p){return p.x()<200?dir.filePath("open"):QString();});
    a.window()->showNormal();b.window()->showNormal();
    a.window()->setGeometry(20,40,340,255);b.window()->setGeometry(20,420,340,255);
    until(100,[]{return false;});
    auto *canvas=a.canvas();
    QMimeData files;files.setUrls({QUrl::fromLocalFile(dir.filePath("there/report.pdf")),QUrl::fromLocalFile(dir.filePath("there/Pictures"))});
    const auto at=[&](QPoint global){return canvas->mapFromGlobal(global);};
    const auto press=[&]{mouse(canvas,QEvent::MouseButtonPress,{100,100},Qt::LeftButton,Qt::LeftButton);wait([&]{return a.count(Action::Down)>0;},"the button did not go down");};
    const auto moveTo=[&](QPoint global){mouse(canvas,QEvent::MouseMove,at(global),Qt::NoButton,Qt::LeftButton);};
    const auto release=[&](QPoint global){mouse(canvas,QEvent::MouseButtonRelease,at(global),Qt::LeftButton,Qt::NoButton);};
    // As the system there does it when a drag gets over a window.
    const auto enter=[&](const QMimeData &what){
        QWidget *w=nullptr;
        wait([&]{return (w=catcher())!=nullptr;},"nothing looks at the drag");
        QDragEnterEvent e(w->rect().center(),Qt::CopyAction|Qt::MoveAction,&what,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(w,&e);
        return w;
    };
    const auto fall=[&](QWidget *w,const QMimeData &what){
        QDropEvent e(w->rect().center(),Qt::CopyAction|Qt::MoveAction,&what,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(w,&e);
        check(e.isAccepted() && e.dropAction()==Qt::CopyAction,"the files would be moved instead of copied");
    };
    // 1. Onto the desktop here.
    press();moveTo({500,150});
    auto *w=enter(files);
    wait([&]{return hint().contains("2 items") && hint().contains("this computer");},"nothing says what is being dragged");
    until(120*slow,[]{return false;});
    const auto resting=a.hits.size();
    moveTo({520,190});moveTo({560,230});until(60,[]{return false;});
    check(a.hits.size()==resting,"the pointer of the other computer moved while files were dragged here");
    release({560,230});
    wait([&]{return a.count(Action::Up)==1;},"the button did not come up there");
    fall(w,files);
    wait([&]{return contents(dir.filePath("desktop/report.pdf"))==large && contents(dir.filePath("desktop/Pictures/a/b.txt"))=="b";},"files dragged out did not arrive on the desktop");
    check(hint().isEmpty() && clean(dir.filePath("desktop")) && QFileInfo::exists(dir.filePath("there/report.pdf")),"after a drag out");
    check(a.count(Action::KeyDown)==0,"Escape was pressed for no reason");
    // 2. Where there is no folder: the folder for received files.
    a.hits.clear();press();moveTo({800,150});w=enter(files);
    wait([&]{return !hint().isEmpty();},"no hint");until(120,[]{return false;});
    release({800,150});wait([&]{return a.count(Action::Up)==1;},"no release");fall(w,files);
    wait([&]{return contents(dir.filePath("downloads/report.pdf"))==large;},"files without a folder under the pointer were lost");
    // 3. Into the window of another session, into the folder that is open there.
    wait([&]{return a.here->fileAction().startsWith("Send");},"still busy");
    a.hits.clear();press();
    const auto in=b.canvas()->mapToGlobal(QPoint(60,b.canvas()->height()/2));
    moveTo(in);w=enter(files);
    wait([&]{return hint().contains("Copy to");},"no hint over another session");until(120,[]{return false;});
    release(in);wait([&]{return a.count(Action::Up)==1;},"no release");fall(w,files);
    wait([&]{return contents(dir.filePath("open/report.pdf"))==large && contents(dir.filePath("open/Pictures/a/b.txt"))=="b";},"files did not get to the other session");
    check(b.count(Action::Down)==0,"the other session was clicked");
    // 4. Released at once, before anything is known about the drag.
    wait([&]{return a.here->fileAction().startsWith("Send") && b.here->fileAction().startsWith("Send");},"still busy");
    a.hits.clear();press();moveTo({600,150});release({600,150});
    mouse(canvas,QEvent::MouseMove,{50,50},Qt::NoButton,Qt::NoButton); // Moves on, and must not take the files along.
    const auto moves=a.hits.size();
    w=enter(files);
    check(a.count(Action::Up)==0 && a.hits.size()<=moves+2,"the button came up before the files were safe");
    wait([&]{return a.count(Action::Up)==1;},"a quick drag was not released");fall(w,files);
    wait([&]{return contents(dir.filePath("desktop/report (1).pdf"))==large;},"a quick drag was lost");
    // 5. A drag without files ends as it always did, at the edge, and soon.
    wait([&]{return a.here->fileAction().startsWith("Send");},"still busy");
    a.hits.clear();press();moveTo({600,150});
    wait([&]{return catcher()!=nullptr;},"nobody looked");
    release({600,150});
    QElapsedTimer clock;clock.start();
    wait([&]{return a.count(Action::Up)==1;},"a drag without files hangs");
    check(clock.elapsed()<700*slow && a.count(Action::KeyDown)==0,"a drag without files took long to end");
    check(a.hits.last().at.x()>=390 || a.count(Action::Up)==1,"the end of a drag is elsewhere");
    // 6. Out and back in again: nothing is copied, and the drag goes on there.
    a.hits.clear();press();moveTo({600,150});w=enter(files);
    wait([&]{return !hint().isEmpty();},"no hint");
    moveTo(canvas->mapToGlobal(QPoint(120,120)));
    check(hint().isEmpty(),"the hint stays inside of the window");
    wait([&]{return !catcher();},"the window there stays");
    release(canvas->mapToGlobal(QPoint(120,120)));
    wait([&]{return a.count(Action::Up)==1;},"no release inside");
    until(200,[]{return false;});
    check(!QFileInfo::exists(dir.filePath("desktop/report (2).pdf")),"files were copied although they went back");
    // 7. The drag there has left again before anything called it safe: it is
    // ended with Escape instead of a drop. It counts as lost after 300 ms, and
    // a computer that takes longer to notice the hint has another turn.
    QDragLeaveEvent leave;
    for (int turn=0;;++turn) {
        a.hits.clear();press();moveTo({600,150});w=enter(files);
        QApplication::sendEvent(w,&leave);
        const bool hinted=until(1000,[&]{return !hint().isEmpty();});
        release({600,150});
        wait([&]{return a.count(Action::Up)==1;},"a lost drag hangs");
        if (hinted) break;
        check(turn<5,"no hint");
    }
    const auto when=[&](Action action){return std::find_if(a.hits.begin(),a.hits.end(),[action](const Computer::Hit &h){return h.event.action==action;})-a.hits.begin();};
    check(a.count(Action::KeyDown)==1 && when(Action::KeyDown)<when(Action::Up),"a lost drag was dropped instead of ended");
    // 8. Something else than files, or files that would be moved: the window
    // over there refuses them and is out of the way at once.
    const auto refused=[&](const QMimeData &what,Qt::DropActions how){
        a.hits.clear();press();moveTo({600,150});
        QWidget *eye=nullptr;
        wait([&]{return (eye=catcher())!=nullptr;},"nothing looks at the drag");
        QDragEnterEvent in(eye->rect().center(),how,&what,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(eye,&in);
        QDragMoveEvent on(eye->rect().center(),how,&what,Qt::LeftButton,Qt::NoModifier);on.ignore();QApplication::sendEvent(eye,&on);
        QDropEvent down(eye->rect().center(),how,&what,Qt::LeftButton,Qt::NoModifier);down.ignore();QApplication::sendEvent(eye,&down);
        check(!in.isAccepted() && !on.isAccepted() && !down.isAccepted(),"a drag was accepted that is none of ours");
        check(until(200*slow,[]{return !catcher();}),"the window stays in the way");
        moveTo(canvas->mapToGlobal(QPoint(90,90)));release(canvas->mapToGlobal(QPoint(90,90)));
        wait([&]{return a.count(Action::Up)==1;},"no release");
        check(a.count(Action::KeyDown)==0 && hint().isEmpty(),"an ordinary drag was disturbed");
    };
    QMimeData words;words.setText("only words");
    refused(words,Qt::CopyAction|Qt::MoveAction);refused(files,Qt::MoveAction);
    // 9. Another button goes down meanwhile. The left one still ends the drag.
    wait([&]{return a.here->fileAction().startsWith("Send");},"still busy");
    const auto arrived=[&]{return QDir(dir.filePath("desktop")).entryList({"report*.pdf"},QDir::Files).size();};
    auto before=arrived();
    a.hits.clear();press();moveTo({600,150});w=enter(files);
    wait([&]{return !hint().isEmpty();},"no hint");
    mouse(canvas,QEvent::MouseButtonPress,at({600,150}),Qt::RightButton,Qt::LeftButton|Qt::RightButton);
    mouse(canvas,QEvent::MouseButtonRelease,at({600,150}),Qt::LeftButton,Qt::RightButton);
    const auto lifted=[&]{return std::any_of(a.hits.begin(),a.hits.end(),[](const Computer::Hit &h){return h.event.action==Action::Up && h.event.code==1;});};
    wait(lifted,"the left button stays down");fall(w,files);
    mouse(canvas,QEvent::MouseButtonRelease,at({600,150}),Qt::RightButton,Qt::NoButton);
    wait([&]{return a.count(Action::Up)==2;},"the right button stays down");
    wait([&]{return a.here->fileAction().startsWith("Send") && arrived()==before+1;},"the files were lost");
    // 10. The drag there has just left the window: the release waits until it is
    // back, and the files go once.
    for (int turn=0;;++turn) {
        before=arrived();
        a.hits.clear();press();moveTo({600,150});w=enter(files);
        wait([&]{return !hint().isEmpty();},"no hint");until(150*slow,[]{return false;});
        int told=0;
        const auto listening=QObject::connect(a.here,&Collaboration::dragFound,a.here,[&]{++told;});
        QElapsedTimer gone;gone.start();
        QApplication::sendEvent(w,&leave);
        const bool heard=until(280,[&]{return told>0;});
        QObject::disconnect(listening);
        release({600,150});until(60,[]{return false;});
        if (gone.elapsed()<290) {
            check(heard,"nobody says that the files are not safe any more");
            check(a.count(Action::Up)==0,"the button came up while the files were not safe");
            break;
        }
        // Lost by now, as this took too long. Another turn.
        check(turn<5,"nobody says in time that the files are not safe any more");
        wait([&]{return a.count(Action::Up)==1;},"a drag that took long hangs");
        until(400,[]{return false;});wait([&]{return a.here->fileAction().startsWith("Send");},"still busy");
    }
    w=enter(files);
    wait([&]{return a.count(Action::Up)==1;},"the release was lost");fall(w,files);
    check(a.count(Action::KeyDown)==0,"the drag was ended although it came back");
    wait([&]{return a.here->fileAction().startsWith("Send") && arrived()==before+1;},"the files were lost");
    until(400,[]{return false;});
    check(arrived()==before+1,"the files came twice");
    // 11. Files are no longer allowed after the button came up here, and before
    // it did there: Escape goes first.
    {
        auto *other=b.canvas();
        b.hits.clear();mouse(other,QEvent::MouseButtonPress,{100,100},Qt::LeftButton,Qt::LeftButton);
        wait([&]{return b.count(Action::Down)>0;},"the button did not go down");
        mouse(other,QEvent::MouseMove,other->mapFromGlobal(QPoint(600,150)),Qt::NoButton,Qt::LeftButton);
        mouse(other,QEvent::MouseButtonRelease,other->mapFromGlobal(QPoint(600,150)),Qt::LeftButton,Qt::NoButton);
        wait([]{return catcher()!=nullptr;},"nobody looked");
        b.host.revokeTools();
        wait([&]{return b.count(Action::Up)==1;},"the button stays down");
        const auto first=std::find_if(b.hits.begin(),b.hits.end(),[](const Computer::Hit &h){return h.event.action==Action::Up || h.event.action==Action::KeyDown;});
        check(first->event.action==Action::KeyDown && b.count(Action::KeyDown)==1,"the files were dropped before the drag was ended");
    }
    // 12. Files are no longer allowed while some are on their way out.
    a.hits.clear();press();moveTo({600,150});enter(files);
    wait([&]{return !hint().isEmpty();},"no hint");
    a.host.revokeTools();
    wait([&]{return hint().isEmpty() && !QApplication::overrideCursor();},"the hint stays after files were turned off");
    wait([&]{return a.count(Action::KeyDown)==1;},"the drag there goes on");
    release({600,150});wait([&]{return a.count(Action::Up)==1;},"the button stays down");
    qInfo()<<"Files dragged out of a session arrive on the desktop, in Downloads and in another session";
}
// The session ends while someone chooses a file to send. A dialog of macOS then
// reports that it was cancelled, in the middle of the destructor of its window.
// Copied in the window of one session, pasted in the window of another.
void copied() {
    QTemporaryDir dir;
    const auto large=sample(900000,8);
    put(dir.filePath("there/report.pdf"),large);put(dir.filePath("there/Pictures/a/b.txt"),"b");
    for (auto name:{"one","two","three","four"}) QDir().mkpath(dir.filePath(name));
    Computer a(dir.filePath("a"),Files|Clipboard),b(dir.filePath("b"),Files|Clipboard);
    QString open;
    b.there.setFolderLookup([&](QPoint){return open;});
    a.window()->showNormal();b.window()->showNormal();
    a.window()->setGeometry(20,40,340,255);b.window()->setGeometry(20,420,340,255);
    // There is one clipboard in this process. The second host hears nothing of it.
    LocalClipboard::shared().disconnect(&b.there);
    const auto front=[](Computer &c){
        c.window()->activateWindow();
        wait([&]{return c.window()->isActiveWindow();},"a window does not come to the front");
        QCursor::setPos(c.canvas()->mapToGlobal(QPoint(60,60)));
    };
    const auto copy=[&]{
        front(a);
        auto *m=new QMimeData;m->setUrls({QUrl::fromLocalFile(dir.filePath("there/report.pdf")),QUrl::fromLocalFile(dir.filePath("there/Pictures"))});
        qApp->clipboard()->setMimeData(m);
        wait([&]{return !a.here->copiesAction().isEmpty();},"the copy is not known here");
    };
    const auto paste=[](Computer &c){
        c.hits.clear();
        for (const auto &[type,code]:std::initializer_list<std::pair<QEvent::Type,int>>{{QEvent::KeyPress,Qt::Key_Control},{QEvent::KeyPress,Qt::Key_V},{QEvent::KeyRelease,Qt::Key_V},{QEvent::KeyRelease,Qt::Key_Control}}) {
            QKeyEvent e(type,code,code==Qt::Key_Control && type==QEvent::KeyRelease?Qt::NoModifier:Qt::ControlModifier);QApplication::sendEvent(c.window(),&e);
        }
    };
    const auto pressed=[](Computer &c){return std::any_of(c.hits.begin(),c.hits.end(),[](const Computer::Hit &h){return h.event.action==Action::KeyDown && h.event.code==Qt::Key_V;});};
    const auto there=[&](const QString &folder){return contents(folder+"/report.pdf")==large && contents(folder+"/Pictures/a/b.txt")=="b";};
    const auto quiet=[&]{wait([&]{return a.here->fileAction().startsWith("Send") && b.here->fileAction().startsWith("Send") && !a.here->copiesUnderway();},"still busy");};
    // 1. Pasted at once. The files come here, and go on from here.
    copy();open=dir.filePath("one");
    front(b);paste(b);
    wait([&]{return there(dir.filePath("one"));},"files did not get from one session to the other");
    check(!pressed(b),"the key went along");quiet();
    const auto *now=qApp->clipboard()->mimeData();
    check(now->urls().size()==2 && now->urls().first().toLocalFile().contains("/copied/files-"),"they cannot be pasted here as well");
    // 2. Once more, now that they are here.
    open=dir.filePath("two");paste(b);
    wait([&]{return there(dir.filePath("two"));},"files that are here did not go to the other session");quiet();
    // 3. Too large to come by themselves: they only pass through.
    a.here->setFetchLimit(1000,0);
    copy();open=dir.filePath("three");
    front(b);wait([&]{return a.here->copiesAction().contains('(') && !a.here->copiesUnderway();},"large files came by themselves");quiet();
    paste(b);
    wait([&]{return there(dir.filePath("three"));},"large files did not pass through");
    check(!pressed(b) && qApp->clipboard()->mimeData()->urls().isEmpty(),"large files are on the clipboard here");quiet();
    // 4. They are gone before they come. The other computer must not paste something older instead.
    copy();QDir(dir.filePath("there")).removeRecursively();
    front(b);wait([&]{return a.here->copiesAction().isEmpty();},"nobody says that the files are gone");
    open=dir.filePath("four");paste(b);
    until(300,[]{return false;});
    check(!pressed(b) && QDir(open).isEmpty(),"something older was pasted");
    qInfo()<<"Files copied in one session are pasted in another";
    qApp->clipboard()->setText("x");
    until(200,[]{return false;});
    QDir(CopiedFolder::home()).removeRecursively();
}
struct LikeMac final : QObject {
    bool eventFilter(QObject *dialog,QEvent *e) override {
        if (e->type()==QEvent::Hide) QMetaObject::invokeMethod(dialog,"finished",Qt::DirectConnection,Q_ARG(int,0));
        return false;
    }
};
void choosing(bool real) {
    QTemporaryDir dir;
    LikeMac mac;
    for (const bool host:{true,false}) {
        auto computer=std::make_unique<Computer>(dir.filePath("in"));
        auto *tools=host?&computer->there:computer->here;
        tools->sendFile();
        wait([&]{return !tools->findChildren<QFileDialog *>().isEmpty();},"no dialog to choose a file");
        if (real) until(1500,[]{return false;});
        else for (auto *d:tools->findChildren<QFileDialog *>()) d->installEventFilter(&mac);
        computer.reset();
        until(200,[]{return false;});
    }
    qInfo()<<"A session may end while someone chooses a file";
}
// A window closes while a question in it is open. The question waits in a loop
// of its own, and the code that asked goes on in that window afterwards.
void questions() {
    styleApp();
    bool early=true,late=true,answered=false;
    QEventLoop app;
    QTimer::singleShot(0,&app,[&]{
        auto *window=new QDialog;
        window->setAttribute(Qt::WA_DeleteOnClose);window->show();
        const QPointer<QDialog> there(window);
        QTimer::singleShot(40,window,&QDialog::close);
        {
            QMessageBox ask(QMessageBox::Question,"Question","Is it still there?",QMessageBox::Yes,window);
            QTimer::singleShot(160,&ask,[&]{early=!there;ask.accept();});
            ask.exec();
            answered=bool(there);
        }
        QTimer::singleShot(700,&app,[&,there]{late=bool(there);app.quit();});
    });
    app.exec();
    check(!early && answered,"a window was deleted under a question that was still open");
    check(!late,"a window that was closed under a question never goes");
    qInfo()<<"A window waits for the answer to its question before it goes";
}
// The app ended with a session open, one of its two windows on a virtual
// screen. Then it starts again, and nobody touches anything.
void restart() {
    const auto secret=[]{QByteArray value(32,Qt::Uninitialized);for (auto &c:value) c=char(QRandomGenerator::system()->generate());return value;};
    const auto hostKey=secret(),hostId=Saved::publicKey(hostKey);
    const auto viewer=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),hostId);
    auto contact=Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses()));
    QSettings probe;probe.setValue("probe",1);probe.sync();
    check(probe.status()==QSettings::NoError,qPrintable("settings cannot be written to "+probe.fileName()));
    if (contact.routes.isEmpty()) {qInfo()<<"Skipped the restart: it needs a private IPv4 address";return;}
    contact.name="OFFICE";contact.local=true;contact.key=hostId;
    check(Saved::save(contact,false),"could not save the computer");
    Config shared;shared.control=true;
    shared.screens.append({"first","First",{0,0,400,300},{400,300}});
    const auto grant=Saved::fromViewer(Saved::viewerInfo(viewer,"test"),"test",true,shared);
    const auto stored=[]{return QSettings().value("openSessions").toString();};
    const auto open=[]{QList<Viewer *> list;for (auto *w:QApplication::topLevelWidgets()) if (auto *v=qobject_cast<Viewer *>(w)) list.append(v);
        std::sort(list.begin(),list.end(),[](Viewer *a,Viewer *b){return a->displayIndex()<b->displayIndex();});return list;};
    int made=0;
    QList<bool> refusals; // The next attempts to add a screen fail, some because a person says no.
    const auto computer=[&](int tools=0){
        std::unique_ptr<Link> host(new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[](const flux::Display &,Input){}));
        host->enableVirtualScreen([&](const CancelScreen &){
            ++made;
            if (!refusals.isEmpty()) return VirtualScreen::failed("Not now.",refusals.takeFirst());
            VirtualScreen v;v.display={"extra","Virtual screen",{400,0,640,480},{640,480}};v.display.virtualScreen=true;
            v.lease=std::shared_ptr<void>(new int,[](void *p){delete static_cast<int *>(p);});
            return v;
        });
        auto *l=host.get();
        QObject::connect(l,&Link::returning,l,[l,shared,tools]{auto cfg=shared;cfg.options.tools=tools;cfg.mode=Mode::Weave;cfg.fps=20;cfg.relays=RelayAccess::Disabled;l->acceptSaved(cfg);});
        QObject::connect(l,&Link::virtualScreenRequested,l,[l]{l->answerVirtualScreen(true);});
        l->openSaved(Saved::port(hostId),hostKey,grant.key,RelayAccess::Disabled);
        return host;
    };
    const QRect first(60,70,420,330),second(500,90,360,280);
    const auto place=[](const QRect &r,bool extra){return QString(R"({"x":%1,"y":%2,"w":%3,"h":%4,"shown":true,"full":false,"max":false,"extra":%5,"pw":640,"ph":480})")
        .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()).arg(extra?"true":"false");};
    QSettings().setValue("openSessions",QString(R"([{"key":"%1","privacy":false,"windows":[%2,%3]}])").arg(QString::fromLatin1(hostId.toBase64()),place(first,false),place(second,true)));
    {
        // The other computer is not there yet when the app starts.
        Home home;home.show();
        home.reopenSessions();
        until(2500,[]{return false;});
        check(open().isEmpty() && home.isVisible() && !stored().isEmpty(),"waiting for a computer blocks the app or forgets the session");
        auto host=computer();
        wait([&]{return open().size()==2;},"the session did not open again with its virtual screen",30000);
        const auto windows=open();
        wait([&]{return windows[0]->geometry()==first && windows[1]->geometry()==second;},"the windows are not where they were");
        check(made==1,"another number of virtual screens");
        // It is moved, and the app ends without a word.
        windows[1]->setGeometry(520,120,360,280);
        if (!until(8000,[&]{return stored().contains("\"x\":520");})) {
            qInfo().noquote()<<stored()<<windows[1]->geometry()<<windows[1]->place().area;
            throw std::runtime_error("the new place was not written down");
        }
        QEvent quit(QEvent::Quit);QCoreApplication::sendPostedEvents();home.eventFilter(qApp,&quit);
        for (auto *w:windows) w->close();
        until(300,[]{return false;});
        check(stored().contains("\"x\":520"),"closing the windows on the way out forgot the session");
        host->stop();
    }
    {
        // The next start, and this time the person ends the session. Meanwhile
        // someone types in another window, and the first screen does not work.
        Home home;home.show();home.reopenSessions();
        QWidget typing;typing.setGeometry(10,400,200,100);typing.show();typing.activateWindow();
        wait([&]{return QApplication::activeWindow()==&typing;},"no other window");
        made=0;refusals={false};
        auto host=computer();
        wait([&]{return open().size()==1;},"the second start did not open the session",30000);
        until(200,[]{return false;});
        check(QApplication::activeWindow()==&typing,"a session that came back took the keyboard");
        check(stored().contains("\"extra\":true"),"a screen that is still to come was forgotten");
        wait([&]{return open().size()==2;},"the screen was not asked for again",15000);
        check(made==2,"another number of attempts");
        const auto windows=open();
        wait([&]{return windows[1]->geometry().topLeft()==QPoint(520,120);},"the later place was lost");
        emit windows[0]->ended();
        wait([&]{return stored().isEmpty();},"a session that was ended would open again");
        host->stop();
    }
    {
        // Somebody there says no to the screen. Nobody asks them again.
        QSettings().setValue("openSessions",QString(R"([{"key":"%1","privacy":false,"windows":[%2,%3]}])").arg(QString::fromLatin1(hostId.toBase64()),place(first,false),place(second,true)));
        Home home;home.show();home.reopenSessions();
        made=0;refusals={true};
        auto host=computer();
        wait([&]{return made==1;},"no screen was asked for",30000);
        until(9000,[&]{return made>1;});
        check(made==1 && open().size()==1,"a person who said no was asked again");
        for (auto *w:open()) emit w->ended();
        wait([&]{return stored().isEmpty();},"a session that was ended would open again");
        host->stop();
    }
    const auto again=[&]{QSettings().setValue("openSessions",QString(R"([{"key":"%1","privacy":false,"windows":[%2]}])").arg(QString::fromLatin1(hostId.toBase64()),place(first,false)));};
    const auto said=[](Home &home){QStringList all;for (auto *l:home.findChildren<QLabel *>()) if (l->isVisibleTo(&home)) all.append(l->text());return all.join('\n');};
    {
        // It is turned away each time, as while a question is open there. That
        // is tried less and less often, and leaves this window alone.
        again();
        Home home;home.show();home.reopenSessions();
        check(said(home).contains("Opens again"),"nothing says what is still to come");
        int turned=0;
        std::unique_ptr<Link> host;
        const auto listen=[&]{
            host.reset(new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[](const flux::Display &,Input){}));
            auto *l=host.get();
            QObject::connect(l,&Link::returning,l,[&turned,l]{++turned;l->stop();});
            l->openSaved(Saved::port(hostId),hostKey,grant.key,RelayAccess::Disabled);
        };
        listen();
        wait([&]{return turned==1;},"it was never asked",15000);
        until(300,[]{return false;});listen();
        until(5000,[]{return false;});
        check(turned==1 && open().isEmpty() && !stored().isEmpty(),"it asks again right away, or gave up after once");
        check(said(home).contains("Opens again"),"the notice is gone while it still waits");
        wait([&]{return turned==2;},"it does not ask again",15000);
        host->stop();
    }
    {
        // The window is closed while an attempt is under way.
        again();
        Home home;home.show();home.reopenSessions();
        int asked=0,ended=0;
        std::unique_ptr<Link> host(new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[](const flux::Display &,Input){}));
        QObject::connect(host.get(),&Link::returning,&home,[&]{++asked;});
        QObject::connect(host.get(),&Link::finished,&home,[&]{++ended;});
        host->openSaved(Saved::port(hostId),hostKey,grant.key,RelayAccess::Disabled);
        wait([&]{return asked==1;},"it was never asked",15000);
        bool quits=false;
        const auto watch=QObject::connect(qApp,&QCoreApplication::aboutToQuit,&home,[&]{quits=true;});
        home.close();
        wait([&]{return ended==1;},"the attempt goes on without a window");
        until(300,[]{return false;});
        QObject::disconnect(watch);
        // The app quits in the middle of an attempt: the window must not object.
        host.reset(new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Still>(d);},{},[](const flux::Display &,Input){}));
        QObject::connect(host.get(),&Link::returning,&home,[&]{++asked;});
        host->openSaved(Saved::port(hostId),hostKey,grant.key,RelayAccess::Disabled);
        home.showNormal();
        wait([&]{return asked==2;},"it was not asked again",20000);
        QEvent quit(QEvent::Quit);home.eventFilter(qApp,&quit);
        check(home.close(),"the window keeps the app from quitting");
        check(!quits && stored().contains(QString::fromLatin1(hostId.toBase64())),"closing the window forgot the session");
        host->stop();
    }
    {
        // Removed from the list before it answers.
        again();
        Home home;home.show();home.reopenSessions();
        auto gone=Saved::devices(false);
        check(gone.size()==1 && Saved::remove(gone.first(),false),"could not remove the computer");
        wait([&]{return stored().isEmpty() && !said(home).contains("Opens again");},"a computer that was removed is still waited for",12000);
        auto host=computer();
        until(4000,[]{return false;});
        check(open().isEmpty() && Saved::devices(false).isEmpty(),"a computer that was removed came back");
        host->stop();
    }
    {
        // The other computer goes away while someone records it by hand, and
        // comes back. That goes on, and what someone ended stays so.
        QTemporaryDir films;
        QSettings().setValue("recordingFolder",films.path());
        check(Saved::save(contact,false),"could not save the computer again");
        again();
        Home home;home.show();home.reopenSessions();
        auto host=computer(Chat|Recording);
        const auto recorder=[]()->SessionRecorder * {
            for (auto *w:QApplication::topLevelWidgets()) if (auto *c=qobject_cast<Collaboration *>(w);c && c->recordings() && c->recordings()->allowed()) return c->recordings();
            return nullptr;
        };
        const auto record=[&]{wait([&]{return recorder() && recorder()->start(0);},"nothing is recorded",30000);until(700,[]{return false;});};
        const auto end=[&]{recorder()->stop(0);wait([&]{return !recorder()->any();},"the recording does not end");};
        const auto lose=[&]{
            until(700,[]{return false;});
            host->leave();
            wait([&]{return !recorder();},"the session goes on without the other computer");
            host.reset();host=computer(Chat|Recording);
            wait([&]{return recorder() && open().size()==1;},"the session did not come back",30000);
        };
        record();lose();
        wait([&]{return recorder()->active(0);},"a recording by hand ended with the connection");
        Recordings::setAutomatic(true);
        lose();
        wait([&]{return recorder()->active(0);},"not every session is recorded");
        end();lose();
        until(2500,[]{return false;});
        check(!recorder()->any(),"a recording that was ended began again with the connection");
        record();lose();
        wait([&]{return recorder()->active(0);},"one that was started by hand after that ended with the connection");
        until(500,[]{return false;});end();
        Recordings::setAutomatic(false);
        check(QDir(films.path()).entryList(QDir::Files).size()==5,"another number of files");
        for (auto *w:open()) emit w->ended();
        wait([&]{return stored().isEmpty();},"a session that was ended would open again");
        host->stop();
        QSettings().remove("recordingFolder");
    }
    qInfo()<<"Sessions open again after a restart, with their windows and virtual screens";
}
// Saved access when the displays it was given for are gone.
void otherDisplays() {
    Config shared;shared.control=true;
    shared.screens={{"a","A",{0,0,800,600},{800,600}},{"b","B",{800,0,640,480},{640,480}}};
    auto device=Saved::fromViewer(Saved::viewerInfo(Saved::viewerSecret(QByteArray(32,'v'),QByteArray(32,'h')),"test"),"test",true,shared);
    check(device.key.size()==32 && device.control && device.displays.size()==2,"sample device");
    Config cfg;
    const flux::Display laptop{"c","C",{0,0,1024,768},{1024,768}};
    check(!device.restore(cfg,{laptop}) && device.settle(cfg,{laptop}) && cfg.screens.size()==1 && cfg.screens[0].id=="c" && cfg.control,"another display takes the place");
    check(device.settle(cfg,{laptop,shared.screens[1]}) && cfg.screens.size()==2 && cfg.screens[0].id=="b","a display that is still there comes first");
    check(!device.settle(cfg,{}),"nothing to show was accepted");
    auto watching=device;watching.control=false;
    check(!watching.settle(cfg,{laptop}),"someone who may only watch saw a display that was never allowed");
}
#ifdef Q_OS_MACOS
// Opt-in, as it changes the displays: two windows of the Finder on a new
// virtual screen, one of them in full screen, which then goes away and returns.
struct Outside {
    static CFTypeRef get(AXUIElementRef e,CFStringRef name) {CFTypeRef v=nullptr;AXUIElementCopyAttributeValue(e,name,&v);return v;}
    static AXUIElementRef window(const QString &title) {
        const auto ids=[]{QProcess p;p.start("pgrep",{"-x","Finder"});p.waitForFinished();return p.readAllStandardOutput().trimmed().toInt();}();
        const auto app=AXUIElementCreateApplication(ids);
        const auto list=CFArrayRef(get(app,kAXWindowsAttribute));
        for (CFIndex i=0;list && i<CFArrayGetCount(list);++i) {
            const auto w=AXUIElementRef(CFArrayGetValueAtIndex(list,i));
            const auto name=CFStringRef(get(w,kAXTitleAttribute));
            if (name && QString::fromCFString(name)==title) return AXUIElementRef(CFRetain(w));
        }
        return nullptr;
    }
    static QRect frame(AXUIElementRef w) {
        CGPoint p{};CGSize s{};
        if (const auto v=get(w,kAXPositionAttribute)) AXValueGetValue(AXValueRef(v),kAXValueTypeCGPoint,&p);
        if (const auto v=get(w,kAXSizeAttribute)) AXValueGetValue(AXValueRef(v),kAXValueTypeCGSize,&s);
        return {int(p.x),int(p.y),int(s.width),int(s.height)};
    }
    static bool full(AXUIElementRef w) {const auto v=get(w,CFSTR("AXFullScreen"));return v && CFBooleanGetValue(CFBooleanRef(v));}
    static void move(AXUIElementRef w,QPoint to) {
        CGPoint p=CGPointMake(to.x(),to.y());
        AXUIElementSetAttributeValue(w,kAXPositionAttribute,AXValueCreate(kAXValueTypeCGPoint,&p));
    }
    static void close(AXUIElementRef w) {if (const auto b=get(w,kAXCloseButtonAttribute)) AXUIElementPerformAction(AXUIElementRef(b),kAXPressAction);}
};
void realRescue() {
    QTemporaryDir dir("/tmp/FluxHome-XXXXXX");
    for (auto name:{"Plain","Filling"}) {QDir().mkpath(dir.filePath(name));QProcess::execute("open",{"-g",dir.filePath(name)});}
    AXUIElementRef plain=nullptr,filling=nullptr;
    wait([&]{return (plain=Outside::window("Plain")) && (filling=Outside::window("Filling"));},"the Finder did not open the folders");
    const auto done=qScopeGuard([&]{if (Outside::full(filling)) AXUIElementSetAttributeValue(filling,CFSTR("AXFullScreen"),kCFBooleanFalse);until(1500,[]{return false;});Outside::close(plain);Outside::close(filling);});
    const auto add=[]{
        auto future=QtConcurrent::run([]{return createVirtualScreen(std::make_shared<std::atomic_bool>(false));});
        wait([&]{return future.isFinished();},"no virtual screen",25000);
        check(bool(future.result().lease),"no virtual screen");
        return future.result();
    };
    const auto main=[]{return displays().first().bounds;};
    auto extra=add();
    const auto area=extra.display.bounds;
    Outside::move(plain,area.topLeft()+QPoint(150,160));Outside::move(filling,area.topLeft()+QPoint(60,90));
    until(500,[]{return false;});
    AXUIElementSetAttributeValue(filling,CFSTR("AXFullScreen"),kCFBooleanTrue);
    wait([&]{return Outside::full(filling);},"no full screen");until(1200,[]{return false;});
    qInfo()<<"On the virtual screen"<<area<<"plain"<<Outside::frame(plain)<<"full screen"<<Outside::frame(filling);
    check(area.contains(Outside::frame(plain).center()) && area.contains(Outside::frame(filling).center()),"the windows did not get there");
    QElapsedTimer clock;clock.start();
    extra={};
    wait([&]{return !Outside::full(filling) && main().contains(Outside::frame(plain).center()) && main().contains(Outside::frame(filling).center());},"a window stays behind",9000);
    qInfo()<<"Home after"<<clock.elapsed()<<"ms: plain"<<Outside::frame(plain)<<"was full screen"<<Outside::frame(filling)<<"on"<<main();
    until(5500,[]{return false;});
    check(main().contains(Outside::frame(plain).center()) && main().contains(Outside::frame(filling).center()),"a window left the main display");
    extra=add();
    if (!until(14000,[&]{return extra.display.bounds.contains(Outside::frame(plain).center()) && extra.display.bounds.contains(Outside::frame(filling).center());})) {
        qInfo()<<extra.display.bounds<<Outside::frame(plain)<<Outside::frame(filling)<<Outside::full(filling);
        throw std::runtime_error("the windows did not return");
    }
    until(3000,[]{return false;}); // It may go on to full screen, or not.
    qInfo()<<"Back on"<<extra.display.bounds<<"plain"<<Outside::frame(plain)<<"full screen"<<Outside::frame(filling);
    extra={};
    const bool again=until(9000,[&]{return !Outside::full(filling) && main().contains(Outside::frame(plain).center()) && main().contains(Outside::frame(filling).center());});
    qInfo()<<"Home again: plain"<<Outside::frame(plain)<<"was full screen"<<Outside::frame(filling)<<Outside::full(filling)<<"on"<<main();
    check(again,"a window stays behind the second time");
    // One is asked for while another one still leaves.
    extra=add();
    qint64 longest=0;
    for (int i=0;i<5;++i) {
        extra={};
        clock.restart();extra=add();
        longest=qMax(longest,clock.elapsed());
    }
    qInfo()<<"Five times a new one right after the last: at most"<<longest<<"ms";
    extra={};
    until(4500,[]{return false;});
}
#endif
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
// Opt-in, needs an X server: another program drags a file, and the small
// window learns which one and takes the drop.
class DragSource final : public QWidget {
    const QString path;
    void mouseMoveEvent(QMouseEvent *) override {
        auto *drag=new QDrag(this);auto *mime=new QMimeData;
        mime->setUrls({QUrl::fromLocalFile(path)});drag->setMimeData(mime);
        const auto how=drag->exec(Qt::CopyAction|Qt::MoveAction,Qt::MoveAction);
        printf("%s\n",how==Qt::CopyAction?"copied":how==Qt::MoveAction?"moved":"nothing");fflush(stdout);
        qApp->quit();
    }
public:
    explicit DragSource(QString p):path(std::move(p)) {setGeometry(100,100,200,150);}
};
void realDrag(const QString &self) {
    QTemporaryDir dir;put(dir.filePath("report.pdf"),"x");
    QProcess other;other.start(self,{"--drag-source",dir.filePath("report.pdf")});
    check(other.waitForStarted(),"the other program did not start");
    until(1500,[]{return false;});
    auto *x=XOpenDisplay(nullptr);
    check(x,"no X server");
    const auto to=[x](int px,int py){XTestFakeMotionEvent(x,-1,px,py,0);XFlush(x);until(20,[]{return false;});};
    to(200,170);XTestFakeButtonEvent(x,1,True,0);XFlush(x);until(60,[]{return false;});
    for (int i=0;i<=30;++i) to(200+15*i,170+8*i);
    DragCatcher catcher;
    bool found=false,ready=false;
    QObject::connect(&catcher,&DragCatcher::found,&catcher,[&]{found=true;});
    QObject::connect(&catcher,&DragCatcher::ready,&catcher,[&]{ready=true;});
    QElapsedTimer clock;clock.start();
    catcher.look();
    wait([&]{return found;},"nothing was found");
    const auto after=clock.elapsed();
    check(catcher.paths()==QStringList{dir.filePath("report.pdf")},"another file, or none, was found");
    wait([&]{return ready;},"the window is not ready for the drop");
    XTestFakeButtonEvent(x,1,False,0);XFlush(x);
    check(until(4000,[&]{return other.state()==QProcess::NotRunning;}),"the drag goes on in the other program");
    const auto said=other.readAllStandardOutput().trimmed();
    XCloseDisplay(x);
    qInfo()<<"A real drag on X11: found after"<<after<<"ms, and the other program says"<<said;
    check(said=="copied" && QFileInfo::exists(dir.filePath("report.pdf")),"the file would have been moved");
}
// Opt-in, needs an X server of its own: every monitor is off, as with a closed
// lid, when a saved device comes to visit this computer.
void noMonitor() {
    auto *x=XOpenDisplay(nullptr);
    check(x,"no X server");
    auto *r=XRRGetScreenResourcesCurrent(x,DefaultRootWindow(x));
    for (int i=0;i<r->ncrtc;++i) XRRSetCrtcConfig(x,r,r->crtcs[i],CurrentTime,0,0,0,RR_Rotate_0,nullptr,0);
    XRRFreeScreenResources(r);XSync(x,False);
    wait([]{return displays().isEmpty();},"a monitor is still on");
    const auto hostId=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto viewer=Saved::viewerSecret(QByteArray(32,'v'),hostId);
    const auto contact=Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses()));
    Config shared;shared.control=true;
    shared.screens.append({"DP-9","A monitor that is off",{0,0,1440,900},{1440,900}});
    auto grant=Saved::fromViewer(Saved::viewerInfo(viewer,"laptop"),"laptop",true,shared);
    const auto visit=[&](bool leaves){
        Link link;
        int frames=0;bool started=false,ended=false;Config seen;QString why;
        QObject::connect(&link,&Link::started,&link,[&](Config c){started=true;seen=c;});
        QObject::connect(&link,&Link::frame,&link,[&]{++frames;});
        QObject::connect(&link,&Link::finished,&link,[&](QString m){ended=true;why=m;});
        QElapsedTimer clock;clock.start();
        link.openSaved(0,viewer,hostId+contact.routes,RelayAccess::Disabled);
        if (leaves) {
            // Gone again before there was anything to see.
            until(1800,[]{return false;});link.stop();
        } else {
            until(40000,[&]{return ended || (started && frames>0);});
            check(started && !ended,qPrintable("no visit without a monitor: "+why));
            check(seen.screens.size()==1 && displays().size()==1,"not one display");
            qInfo()<<"Without a monitor the visitor sees"<<seen.screens.first().pixels<<"after"<<clock.elapsed()<<"ms";
            until(500,[]{return false;});link.stop();
        }
        wait([]{return displays().isEmpty();},"the virtual screen stays after the visit",15000);
        until(2500,[]{return false;});
        check(displays().isEmpty(),"a virtual screen came after the visit");
    };
    check(Saved::save(grant,true),"could not save the device");
    Home home;home.show();
    until(1500,[]{return false;});
    visit(false);visit(true);visit(false);
    // Someone who may only watch gets nothing that was never allowed.
    grant.control=false;
    check(Saved::save(grant,true),"could not save the device");
    Link link;
    bool started=false,ended=false;
    QObject::connect(&link,&Link::started,&link,[&]{started=true;});QObject::connect(&link,&Link::finished,&link,[&]{ended=true;});
    link.openSaved(0,viewer,hostId+contact.routes,RelayAccess::Disabled);
    until(9000,[&]{return ended;});
    check(!started && displays().isEmpty(),"a device that may only watch got a virtual screen");
    link.stop();
    XCloseDisplay(x);
}
#endif
// Quitting closes the window, and closing the window quits. The second request
// must not come in the middle of the first: a Mac then ends the process on the
// spot, with whoever is connected and everything that has yet to be put back.
void leaving() {
    struct Watch:QObject {
        bool inside=false;int all=0,within=0;
        bool eventFilter(QObject *o,QEvent *e) override {
            if (o==qApp && e->type()==QEvent::Quit) {++all;within+=inside;}
            return false;
        }
    };
    const bool last=QApplication::quitOnLastWindowClosed();
    QApplication::setQuitOnLastWindowClosed(false);
    for (const bool quits:{true,false}) {
        QCoreApplication::sendPostedEvents(); // What the turn before left behind.
        Watch watch;
        Home home;home.show();
        qApp->installEventFilter(&watch);
        bool asked=false;
        QTimer::singleShot(100,&home,[&]{
            asked=watch.inside=true;
            if (quits) qApp->quit();else home.close();
            watch.inside=false;
        });
        QTimer::singleShot(8000,&home,[]{QCoreApplication::exit(9);});
        check(!QApplication::exec() && asked && watch.all,"the app does not end with its window");
        check(watch.within==(quits?1:0),"the window asks to quit in the middle of quitting");
    }
    QApplication::setQuitOnLastWindowClosed(last);
}
#ifdef Q_OS_WIN
// Another program with a window, as Rescue::fetch() leaves those of its own alone.
int strayWindow(const QString &how) {
    QWidget window;window.setWindowTitle("FluxDesk stray window");window.resize(420,260);window.show();
    const HWND w=reinterpret_cast<HWND>(window.winId());
    SetWindowPos(w,nullptr,-9000,-9000,420,260,SWP_NOZORDER|SWP_NOACTIVATE);
    if (how=="minimized") ShowWindow(w,SW_MINIMIZE);
    QTextStream(stdout)<<quintptr(w)<<Qt::endl;
    QTimer::singleShot(30000,qApp,&QCoreApplication::quit);
    return QApplication::exec();
}
// Runs this program once more with fewer rights. Says how it ended, or -1.
int withLessRights(const QStringList &arguments) {
    HANDLE own=nullptr,token=nullptr;
    BYTE sid[SECURITY_MAX_SID_SIZE];DWORD size=sizeof sid;
    PROCESS_INFORMATION process{};STARTUPINFOW start{};start.cb=sizeof start;
    DWORD code=DWORD(-1);
    auto line=("\""+QDir::toNativeSeparators(QCoreApplication::applicationFilePath())+"\" "+arguments.join(' ')).toStdWString();
    if (OpenProcessToken(GetCurrentProcess(),TOKEN_DUPLICATE|TOKEN_QUERY|TOKEN_ASSIGN_PRIMARY|TOKEN_ADJUST_DEFAULT,&own)
        && DuplicateTokenEx(own,0,nullptr,SecurityImpersonation,TokenPrimary,&token) && CreateWellKnownSid(WinLowLabelSid,nullptr,sid,&size)) {
        TOKEN_MANDATORY_LABEL label{};label.Label.Attributes=SE_GROUP_INTEGRITY;label.Label.Sid=sid;
        if (SetTokenInformation(token,TokenIntegrityLevel,&label,sizeof label+GetLengthSid(sid))
            && CreateProcessAsUserW(token,nullptr,line.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&start,&process)) {
            WaitForSingleObject(process.hProcess,30000);
            GetExitCodeProcess(process.hProcess,&code);
            CloseHandle(process.hThread);CloseHandle(process.hProcess);
        } else qWarning()<<"No program with fewer rights:"<<GetLastError();
    }
    for (auto h:{own,token}) if (h) CloseHandle(h);
    return int(code);
}
// A window that is on no display comes to the main one, and keeps its size.
void fetching(const QString &program) {
    const auto begin=[&](QProcess &other,const QString &how) {
        other.start(program,{"--stray-window",how});
        check(other.waitForStarted(20000) && other.waitForReadyRead(20000),"the other program did not start");
        return other.readLine().trimmed().toULongLong();
    };
    const auto place=[](quintptr window) {
        RECT r{};GetWindowRect(reinterpret_cast<HWND>(window),&r);
        return QRect(int(r.left),int(r.top),int(r.right-r.left),int(r.bottom-r.top));
    };
    MONITORINFO info{};info.cbSize=sizeof info;
    GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&info);
    const QRect home(int(info.rcMonitor.left),int(info.rcMonitor.top),int(info.rcMonitor.right-info.rcMonitor.left),int(info.rcMonitor.bottom-info.rcMonitor.top));
    {
        QProcess other;const auto window=quintptr(begin(other,"normal"));
        check(Rescue::open().contains(window) && !Rescue::barred(window),"a window that is open and takes input");
        // For a program with fewer rights it takes none.
        check(withLessRights({"--barred",QString::number(window)})==3,"Windows keeps input away, and nobody notices");
        const auto before=place(window);
        check(window && !home.intersects(before),"the window did not start out of sight");
        check(Rescue::fetch(window,home),"the window did not come");
        check(home.contains(place(window)) && place(window).size()==before.size(),"the window came to another place or in another size");
        other.kill();other.waitForFinished();
    }
    {
        QProcess other;const auto window=quintptr(begin(other,"minimized"));
        check(!Rescue::open().contains(window),"a minimised window counts as open");
        check(!Rescue::fetch(window,home) && IsIconic(reinterpret_cast<HWND>(window)),"a minimised window was opened");
        other.kill();other.waitForFinished();
    }
    check(!Rescue::fetch(1,home),"a window that is not there came");
    // Whatever is in front on this computer, looking at it works. No window of this program counts.
    QWidget own;own.show();QCoreApplication::processEvents();
    const auto now=Rescue::front();
    check(now.window!=quintptr(own.winId()) && (!now.window || !now.area.isEmpty()),"a look at the window in front");
    qInfo()<<"A window on no display came to the main one";
}
#endif
// Opt-in, as it watches the real screen for a moment: the app quits while
// somebody is connected.
void leavingVisitor() {
    static bool ended=false;
    std::atexit([]{if (!ended) {std::fputs("FAILED: the process ended on the spot\n",stderr);std::_Exit(1);}});
    QApplication::setQuitOnLastWindowClosed(false);
    const auto hostId=Saved::publicKey(Saved::seed(Saved::Identity::LocalHost,true));
    const auto viewer=Saved::viewerSecret(QByteArray(32,'v'),hostId);
    const auto contact=Saved::fromHost(Saved::hostInfo(hostId,true,QNetworkInterface::allAddresses()));
    Config shared;shared.screens=displays();
    check(!shared.screens.isEmpty(),"no display");
    check(Saved::save(Saved::fromViewer(Saved::viewerInfo(viewer,"laptop"),"laptop",true,shared),true),"could not save the device");
    auto home=std::make_unique<Home>();
    home->setWindowOpacity(0);home->setAttribute(Qt::WA_ShowWithoutActivating);home->show();
    Link link;
    int frames=0;bool over=false;QString why;
    QElapsedTimer clock;
    QObject::connect(&link,&Link::frame,&link,[&]{if (++frames==1) QTimer::singleShot(1500,qApp,[&]{clock.start();qApp->quit();});});
    QObject::connect(&link,&Link::finished,&link,[&](QString m){over=true;why=m;if (!clock.isValid()) QCoreApplication::exit(9);});
    QTimer::singleShot(1500,&link,[&]{link.openSaved(0,viewer,hostId+contact.routes,RelayAccess::Disabled);});
    QTimer::singleShot(30000,&link,[&]{if (!clock.isValid()) QCoreApplication::exit(8);});
    const int code=QApplication::exec();
    check(!code,qPrintable(QString("no visit, code %1, %2 pictures: %3").arg(code).arg(frames).arg(why)));
    const auto loop=clock.elapsed();
    home.reset();
    const auto gone=clock.elapsed();
    check(until(6000,[&]{return over;}),"the visitor does not hear that it ended");
    qInfo()<<"Quit with a visitor: the main loop ended after"<<loop<<"ms, everything was closed after"<<gone<<"ms, and the visitor read:"<<why;
    check(gone<6000,"closing takes too long");
    ended=true;
}
int main(int argc,char **argv) {
#ifdef Q_OS_WIN
    // Before anything that needs more rights than this one has.
    if (argc==3 && !std::strcmp(argv[1],"--barred")) return Rescue::barred(quintptr(std::strtoull(argv[2],nullptr,10)))?3:4;
#endif
    QApplication app(argc,argv);
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (const int at=int(app.arguments().indexOf("--drag-source"));at>0) {DragSource w(app.arguments().at(at+1));w.show();return app.exec();}
    if (app.arguments().contains("--real-drag")) {
        try {realDrag(app.applicationFilePath());} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
#endif
#ifdef Q_OS_MACOS
    if (app.arguments().contains("--real-dialog")) {
        try {choosing(true);} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
    if (app.arguments().contains("--real-rescue")) {
        try {realRescue();} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
#endif
#ifdef Q_OS_WIN
    if (app.arguments().value(1)=="--stray-window") return strayWindow(app.arguments().value(2));
    if (app.arguments().contains("--fetch")) {
        try {fetching(app.applicationFilePath());} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
#endif
    QCoreApplication::setOrganizationName("FluxDesk");QCoreApplication::setApplicationName("FluxFilesCheck");
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,settings.path());
    if (app.arguments().contains("--real-quit")) {
        try {leavingVisitor();} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (app.arguments().contains("--no-monitor")) {
        try {noMonitor();} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
#endif
    // Two tests, which can run side by side. Without a choice, both.
    const bool files=app.arguments().contains("--files"),sessions=app.arguments().contains("--sessions");
    try {
        if (files || !sessions) {
            bundles();hostile();
            qInfo()<<"Bundles arrive whole, and unsafe or damaged ones leave nothing behind";
            windows();homes();selections();outside();copied();choosing(false);questions();
        }
        if (sessions || !files) {leaving();otherDisplays();restart();}
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
