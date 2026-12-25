// How fast files get from one computer to another, and what that does to the
// rest of the session. Two real endpoints with their session tools talk over
// an emulated link (see net/src/emulate.rs) while someone types.
//
//   FluxHaul LABEL COUNT BYTES [up|down] [still]
//
// "down" sends from the host to the viewer, as after dragging files out of the
// session. "still" leaves the typing out.
#include "collaboration.h"
#include "desk.h"
#include "link.h"
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QMimeData>
#include <QDropEvent>
#include <QRandomGenerator>
#include <QSettings>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QtEndian>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <sys/resource.h>
#include <unistd.h>
using namespace flux;
namespace {
struct Stage {
    std::mutex mutex;
    std::condition_variable changed;
    Desk *desk=nullptr;
    std::vector<weave::Box> areas;
    bool all=true;
    void act(const std::function<void(Desk &)> &action) {
        std::lock_guard lock(mutex);
        action(*desk);
        for (auto r:desk->takeDamage()) areas.push_back(r);
        changed.notify_all();
    }
} stage;
class StageCapture final : public Capture {
    std::unique_lock<std::mutex> lock{stage.mutex,std::defer_lock};
    std::vector<weave::Box> areas;
public:
    bool acquire(int timeout) override {
        lock.lock();
        if (!stage.changed.wait_for(lock,std::chrono::milliseconds(timeout),[]{return stage.all || !stage.areas.empty();})) {
            lock.unlock();return false;
        }
        areas=stage.all?std::vector<weave::Box>{}:stage.areas;
        stage.all=false;stage.areas.clear();
        return true;
    }
    QImage pixels() override {return stage.desk->frame();}
    bool nativeDamage() const override {return true;}
    std::span<const weave::Box> damage() const override {return areas;}
    void release() override {if (lock.owns_lock()) lock.unlock();}
};
struct Probe {qint64 at;QRect area;QImage pixels;qint64 seen=0;};
bool equal(const QImage &a,const Probe &p) {
    for (int y=0;y<p.area.height();++y)
        if (memcmp(a.constScanLine(p.area.y()+y)+4*p.area.x(),p.pixels.constScanLine(y),size_t(p.area.width())*4)) return false;
    return true;
}
double cpu() {
    rusage u{};getrusage(RUSAGE_SELF,&u);
    return u.ru_utime.tv_sec+u.ru_stime.tv_sec+(u.ru_utime.tv_usec+u.ru_stime.tv_usec)/1e6;
}
double at(std::vector<double> list,double part) {
    if (list.empty()) return 0;
    std::sort(list.begin(),list.end());
    return list[size_t(part*double(list.size()-1))];
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QCoreApplication::setApplicationName("FluxHaul");
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    if (argc<4) {fprintf(stderr,"FluxHaul LABEL COUNT BYTES [up|down] [still]\n");return 2;}
    const QString label=argv[1];
    const int count=atoi(argv[2]);
    const qint64 size=atoll(argv[3]);
    const bool down=argc>4 && QString(argv[4])=="down",still=app.arguments().contains("still");
    QSslSocket::setActiveBackend("openssl");
    QTemporaryDir work;
    const QDir from(work.filePath("from")),to(work.filePath("to"));
    QDir().mkpath(from.path());
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,work.filePath("settings"));
    QStringList paths;
    // Every other block is random and the rest is text, about like documents.
    for (int i=0;i<count;++i) {
        QFile f(from.filePath(QString("file%1.bin").arg(i,4,10,QChar('0'))));
        if (!f.open(QIODevice::WriteOnly)) return 2;
        QByteArray block(1<<20,Qt::Uninitialized);
        QRandomGenerator random(quint32(i+1));
        for (qint64 left=size;left>0;left-=block.size()) {
            random.fillRange(reinterpret_cast<quint32 *>(block.data()),block.size()/4);
            f.write(block.constData(),qMin<qint64>(left,block.size()));
        }
        paths.append(f.fileName());
    }
    Desk desk({1920,1080},".",false);
    stage.desk=&desk;desk.startTyping();desk.takeDamage();
    QThread hostThread,viewerThread;
    hostThread.setObjectName("Host transport");viewerThread.setObjectName("Viewer transport");
    auto *host=new Link([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<StageCapture>();},{},[](const flux::Display &,Input){});
    auto *viewer=new Link;
    Collaboration there(host,true),here(viewer,false);
    there.setSaveFolder(to.path());here.setSaveFolder(to.path());
    host->moveToThread(&hostThread);viewer->moveToThread(&viewerThread);
    Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.relays=RelayAccess::Disabled;cfg.automaticNetwork=true;cfg.control=true;
    cfg.options.tools=Files;
    cfg.screens.append({"desk","Desk",{0,0,1920,1080},{1920,1080}});
    std::deque<Probe> probes;
    std::vector<double> before,during;
    QImage now;
    double trip=0;
    int frames=0;
    bool opened=false,ended=false;
    QObject::connect(viewer,&Link::frame,&app,[&](int,Picture p){
        ++frames;now=p.image();
        const auto t=micros();
        if (!opened && now==desk.frame()) opened=true;
        for (auto &probe:probes) if (!probe.seen && equal(now,probe)) probe.seen=t;
        QMetaObject::invokeMethod(viewer,[viewer,seq=p.sequence]{viewer->presented(0,seq);});
    });
    QObject::connect(viewer,&Link::ping,&app,[&](double ms){trip=ms;});
    QObject::connect(host,&Link::invitation,viewer,[viewer](QString text){viewer->joinWithOptions(text,RelayAccess::Disabled);});
    QObject::connect(host,&Link::pending,host,&Link::approve);
    for (auto *l:{host,viewer}) QObject::connect(l,&Link::finished,&app,[&](QString why){
        if (!ended && !why.isEmpty()) {fprintf(stderr,"ended: %s\n",qPrintable(why));ended=true;}
    });
    hostThread.start(QThread::HighestPriority);viewerThread.start(QThread::HighestPriority);
    QMetaObject::invokeMethod(host,[host,cfg]{host->hostInternet(cfg);});
    auto wait=[&](int ms,const std::function<bool()> &done){
        const auto until=micros()+ms*1000LL;
        bool ready=false;
        while (!(ready=done()) && !ended && micros()<until) {QApplication::processEvents(QEventLoop::AllEvents,2);QThread::usleep(300);}
        return ready;
    };
    // HAUL_TRACE shows the first messages of the transfer and when they left.
    if (qEnvironmentVariableIsSet("HAUL_TRACE")) for (auto *side:{&there,&here})
        QObject::connect(side,&Collaboration::outgoing,&app,[&,side](const QByteArray &m){
            static int shown=0;
            if (m[0]!=Files || ++shown>qEnvironmentVariableIntValue("HAUL_TRACE")) return;
            fprintf(stderr,"%10.3f %s %c %lld",micros()/1000.,side==&there?"host  ":"viewer",m[1],static_cast<long long>(m.size()));
            if (m[1]=='W') fprintf(stderr," up to %lld",static_cast<long long>(qFromBigEndian<qint64>(m.constData()+10)));
            fputc('\n',stderr);
        });
    if (qEnvironmentVariableIsSet("HAUL_TRACE")) for (auto *side:{&there,&here})
        QObject::connect(side,&Collaboration::notice,&app,[side,&there](const QString &text){fprintf(stderr,"%s says %s\n",side==&there?"host":"viewer",qPrintable(text));});
    auto *sender=down?&there:&here;
    QWidget target;
    sender->attachDropTarget(&target);
    if (!wait(20000,[&]{return opened && target.acceptDrops();})) {fprintf(stderr,"No connection\n");return 2;}
    const QString words="the quick brown fox jumps over the lazy dog while files go by";
    int typed=0;
    qint64 due=micros();
    auto type=[&]{
        if (still || micros()<due) return;
        due=micros()+120000;
        const QRect cell(desk.caret(),QSize(desk.advance()-1,19));
        stage.act([&](Desk &d){d.type(words[typed%words.size()]);});++typed;
        probes.push_back({micros(),cell,desk.frame().copy(cell),0});
    };
    auto collect=[&](std::vector<double> &list){
        for (auto &p:probes) list.push_back(p.seen?(p.seen-p.at)/1000.:9999);
        probes.clear();
    };
    wait(still?1500:4000,[&]{type();return false;});
    wait(1500,[&]{return std::all_of(probes.begin(),probes.end(),[](auto &p){return p.seen;});});
    collect(before);
    // The files arrive under their final name once they are complete.
    auto arrived=[&]{
        qint64 bytes=0;int files=0;
        for (QDirIterator it(to.path(),QDir::Files);it.hasNext();) {it.next();if (!it.fileName().startsWith('.')) {++files;bytes+=it.fileInfo().size();}}
        return files==count && bytes==count*size;
    };
    QMimeData mime;
    QList<QUrl> urls;
    for (const auto &p:paths) urls.append(QUrl::fromLocalFile(p));
    const double used=cpu();
    const auto start=micros();
    const int shown=frames;
    for (qsizetype i=0;i<urls.size();i+=96) {
        mime.setUrls(urls.mid(i,96));
        QDragEnterEvent enter({4,4},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&target,&enter);
        QDropEvent drop({4,4},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(&target,&drop);
        if (!drop.isAccepted()) {fprintf(stderr,"The drop was refused.\n");return 2;}
    }
    qint64 looked=0;
    const bool done=wait(qEnvironmentVariableIntValue("LIMIT")>0?qEnvironmentVariableIntValue("LIMIT")*1000:60000,[&]{
        type();
        if (micros()-looked<(count>50?20000:3000)) return false;
        const bool all=arrived();looked=micros();return all;
    });
    const double seconds=(micros()-start)/1e6,work_=cpu()-used;
    const int pictures=frames-shown;
    wait(1500,[&]{return std::all_of(probes.begin(),probes.end(),[](auto &p){return p.seen;});});
    collect(during);
    const double mib=double(count)*size/(1<<20);
    printf("%-22s %4d x %9lld %-4s %s %7.2f s %7.1f MiB/s %6.1f files/s | ping %4.0f ms | cpu %4.1f s | letters %4.0f/%4.0f ms alone, %4.0f/%4.0f ms with files (median/95 %%), %d pictures\n",
           qPrintable(label),count,static_cast<long long>(size),down?"down":"up",done?"ok  ":"LATE",seconds,mib/seconds,count/seconds,trip,work_,
           at(before,.5),at(before,.95),at(during,.5),at(during,.95),pictures);
    bool same=done;
    for (const auto &p:paths) {
        QFile a(p),b(to.filePath(QFileInfo(p).fileName()));
        same=same && a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly) && a.readAll()==b.readAll();
    }
    if (!same) printf("  the files differ\n");
    fflush(stdout);
    QMetaObject::invokeMethod(viewer,[viewer]{viewer->stop();},Qt::BlockingQueuedConnection);
    QMetaObject::invokeMethod(host,[host]{host->stop();},Qt::BlockingQueuedConnection);
    QMetaObject::invokeMethod(viewer,&QObject::deleteLater);QMetaObject::invokeMethod(host,&QObject::deleteLater);
    hostThread.quit();viewerThread.quit();hostThread.wait();viewerThread.wait();
    _exit(same?0:1);
}
