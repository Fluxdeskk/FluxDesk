// Several sessions with several displays each, all at once on one computer.
// Someone works on the first display of the first session while the others keep
// changing. Measures how long that work takes to appear in the window here, how
// often the other windows change, and the processor time of every kind of thread,
// which is what a slow computer runs out of.
//
//   SESSIONS, DISPLAYS   how many (1 and 3)
//   WORK                 typing or scroll
//   BESIDE               still, log, film or mixed
//   SECONDS              how long (12)
//   SLOW=1               as a slow processor: efficiency cores at a low clock (macOS)
//   HIDDEN=1             minimizes all windows but the first
#include "desk.h"
#include "link.h"
#include "viewingsession.h"
#include <QApplication>
#include <QThread>
#include <QTimer>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#ifdef Q_OS_MACOS
#include <libproc.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>
#elif defined(Q_OS_LINUX)
#include <QDir>
#include <sys/syscall.h>
#include <unistd.h>
#endif
using namespace flux;
namespace {
struct Stage {
    std::mutex mutex;
    std::condition_variable changed;
    std::unique_ptr<Desk> desk;
    QImage picture;             // Shown instead of the desk when not null.
    std::vector<weave::Box> areas;
    bool all=true;
    std::atomic<int> taken{0};  // Pictures the host looked at.
    const QImage &now() const {return picture.isNull()?desk->frame():picture;}
};
std::vector<std::vector<std::unique_ptr<Stage>>> stages;    // By session and display.
quint64 threadNow() {
#ifdef Q_OS_MACOS
    return pthread_mach_thread_np(pthread_self());
#elif defined(Q_OS_LINUX)
    return quint64(syscall(SYS_gettid));
#else
    return 0;
#endif
}
std::mutex rolesGuard;
std::map<quint64,QString> roles;    // Threads that this program knows by their work.
void playing(const QString &role) {std::lock_guard lock(rolesGuard);roles[threadNow()]=role;}
class StageCapture final : public Capture {
    Stage &stage;
    std::unique_lock<std::mutex> lock{stage.mutex,std::defer_lock};
    std::vector<weave::Box> areas;
    bool known=false;
public:
    explicit StageCapture(Stage &shown):stage(shown) {}
    bool acquire(int timeout) override {
        if (!std::exchange(known,true)) playing("host: capture and encode");
        lock.lock();
        if (!stage.changed.wait_for(lock,std::chrono::milliseconds(timeout),[this]{return stage.all || !stage.areas.empty();})) {
            lock.unlock();return false;
        }
        areas=stage.all?std::vector<weave::Box>{}:stage.areas;
        stage.all=false;stage.areas.clear();
        ++stage.taken;
        return true;
    }
    QImage pixels() override {return stage.now();}
    bool nativeDamage() const override {return true;}
    std::span<const weave::Box> damage() const override {return areas;}
    void release() override {if (lock.owns_lock()) lock.unlock();}
};
// Processor time of each thread so far, in microseconds, by kind.
std::map<QString,double> spent() {
    std::map<QString,double> all;
    auto kind=[](quint64 id,QString name){
        std::lock_guard lock(rolesGuard);
        if (const auto known=roles.find(id);known!=roles.end()) return known->second;
        if (name.startsWith("Display ") || name.startsWith("Virtual ")) return QString("viewer: decode");
        if (name.startsWith("FluxDesk QUIC")) return QString("network");
        return name.isEmpty()?QString("helpers"):name;
    };
#ifdef Q_OS_MACOS
    thread_act_array_t list;mach_msg_type_number_t count=0;
    if (task_threads(mach_task_self(),&list,&count)!=KERN_SUCCESS) return all;
    for (unsigned i=0;i<count;++i) {
        thread_extended_info_data_t info;mach_msg_type_number_t size=THREAD_EXTENDED_INFO_COUNT;
        if (thread_info(list[i],THREAD_EXTENDED_INFO,thread_info_t(&info),&size)==KERN_SUCCESS)
            all[kind(list[i],QString::fromUtf8(info.pth_name))]+=double(info.pth_user_time+info.pth_system_time)/1000;
        mach_port_deallocate(mach_task_self(),list[i]);
    }
    vm_deallocate(mach_task_self(),vm_address_t(list),count*sizeof(thread_act_t));
#elif defined(Q_OS_LINUX)
    const double tick=1e6/double(sysconf(_SC_CLK_TCK));
    for (const auto &id:QDir("/proc/self/task").entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        QFile file("/proc/self/task/"+id+"/stat");
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto text=file.readAll();
        const auto open=text.indexOf('('),close=text.lastIndexOf(')');
        const auto rest=text.mid(close+2).split(' ');
        if (rest.size()>13) all[kind(id.toULongLong(),QString::fromUtf8(text.mid(open+1,close-open-1)))]+=(rest[11].toDouble()+rest[12].toDouble())*tick;
    }
#endif
    return all;
}
// Instructions so far, in millions. Unlike time, this does not depend on which
// kind of core did the work.
double instructions() {
#ifdef Q_OS_MACOS
    rusage_info_v4 info{};
    if (!proc_pid_rusage(getpid(),RUSAGE_INFO_V4,reinterpret_cast<rusage_info_t *>(&info))) return double(info.ri_instructions)/1e6;
#endif
    return 0;
}
struct Probe {
    qint64 at;
    QRect area;
    QImage pixels;
    quint32 with=0;             // The picture that brought it.
    qint64 seen=0;
};
bool equal(const QImage &a,const Probe &p) {
    for (int y=0;y<p.area.height();++y)
        if (memcmp(a.constScanLine(p.area.y()+y)+4*p.area.x(),p.pixels.constScanLine(y),size_t(p.area.width())*4)) return false;
    return true;
}
int number(const char *name,int usual) {bool ok=false;const int v=qEnvironmentVariableIntValue(name,&ok);return ok?v:usual;}
}
int main(int argc,char **argv) {
    // Three monitors, so that the windows open as they would in life.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QCoreApplication::setOrganizationName("FluxDesk test");QCoreApplication::setApplicationName("Crowd");
    QApplication app(argc,argv);
    playing("viewer: interface");
    const QString label=argc>1?argv[1]:"",root=argc>2?QString::fromLocal8Bit(argv[2]):".";
    const QString work=qEnvironmentVariable("WORK","typing"),beside=qEnvironmentVariable("BESIDE","mixed");
    const int sessions=qBound(1,number("SESSIONS",1),8),displays=qBound(1,number("DISPLAYS",3),8),seconds=qMax(2,number("SECONDS",12));
#ifdef Q_OS_MACOS
    if (number("SLOW",0)) setpriority(PRIO_DARWIN_PROCESS,0,PRIO_DARWIN_BG);
#endif
    QSslSocket::setActiveBackend("openssl");
    QThread::currentThread()->setPriority(QThread::HighPriority);
    const QSize size(1920,1080);
    const QRect movie(240,120,1440,810);
    // A film is drawn beforehand: that is not work of this program.
    std::vector<QImage> film;
    if (beside=="film" || beside=="mixed") {
        Desk desk(size,root);
        for (int i=0;i<24;++i) {desk.video(2*i,movie);film.push_back(desk.frame().copy(movie));}
    }
    auto act=[&](int s,int d){
        if (beside=="mixed") return QStringList{"film","log","still"}[(s*displays+d-1+3)%3];
        return beside;
    };
    for (int s=0;s<sessions;++s) {
        auto &row=stages.emplace_back();
        for (int d=0;d<displays;++d) {
            auto stage=std::make_unique<Stage>();
            stage->desk=std::make_unique<Desk>(size,root);
            if (!s && !d && work=="typing") stage->desk->startTyping();
            if ((s || d) && act(s,d)=="film") stage->picture=stage->desk->frame().copy();
            stage->desk->takeDamage();
            row.push_back(std::move(stage));
        }
    }
    struct Pair {
        QThread hostThread,viewerThread;
        Link *host=nullptr,*viewer=nullptr;
        std::unique_ptr<ViewingSession> session;
        std::vector<int> shown;     // Pictures of each display.
        std::vector<int> filmed;    // Those that brought another picture of its film.
        std::vector<std::array<QRgb,64>> last;
        bool open=false;
    };
    std::deque<Pair> pairs(static_cast<size_t>(sessions));
    std::deque<Probe> probes;
    QString failed;
    std::mutex probesGuard;std::deque<Probe> fresh;
    auto gather=[&]{std::lock_guard guard(probesGuard);for (auto &p:fresh) probes.push_back(std::move(p));fresh.clear();};
    // A place shows a later state too, which settles the earlier ones.
    auto arrived=[&](const Picture &p){
        gather();
        const auto now=p.image();
        for (int i=int(probes.size())-1;i>=0 && !probes[size_t(i)].with;--i) {
            if (!equal(now,probes[size_t(i)])) continue;
            for (int k=i;k>=0 && !probes[size_t(k)].with;--k) if (probes[size_t(k)].area==probes[size_t(i)].area) probes[size_t(k)].with=p.sequence;
        }
    };
    auto painted=[&](quint32 sequence){
        const auto t=micros();
        for (int i=int(probes.size())-1;i>=0 && !probes[size_t(i)].seen;--i)
            if (probes[size_t(i)].with && probes[size_t(i)].with<=sequence) probes[size_t(i)].seen=t;
    };
    for (int s=0;s<sessions;++s) {
        auto &pair=pairs[size_t(s)];
        pair.shown.assign(size_t(displays),0);pair.filmed=pair.shown;pair.last.resize(size_t(displays));
        pair.host=new Link([](const flux::Display &d,int,Sound)->std::unique_ptr<Capture>{
                return std::make_unique<StageCapture>(*stages[size_t(d.id.toInt()/100)][size_t(d.id.toInt()%100)]);
            },{},
            [](const flux::Display &,Input){});
        pair.viewer=new Link;
        pair.hostThread.setObjectName("host: link");pair.viewerThread.setObjectName("viewer: link");
        pair.host->moveToThread(&pair.hostThread);pair.viewer->moveToThread(&pair.viewerThread);
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=60;cfg.control=true;cfg.relays=RelayAccess::Disabled;cfg.automaticNetwork=true;
        for (int d=0;d<displays;++d) cfg.screens.append({QString::number(100*s+d),"Desk",{QPoint(1920*d,0),size},size});
        // Before the session does, whose window may paint at once.
        QObject::connect(pair.viewer,&Link::frame,&app,[&,s](int id,Picture p){
            auto &to=pairs[size_t(s)];
            ++to.shown[size_t(id)];
            if (s || id) {
                // Grain makes every picture of a film differ in the middle.
                const auto now=p.image();
                std::array<QRgb,64> some;
                std::copy_n(reinterpret_cast<const QRgb *>(now.constScanLine(movie.center().y()))+movie.center().x(),some.size(),some.begin());
                if (std::exchange(to.last[size_t(id)],some)!=some) ++to.filmed[size_t(id)];
            }
            if (!s && !id) arrived(p);
        });
        pair.session=std::make_unique<ViewingSession>(pair.viewer,"Test",&app);
        auto *session=pair.session.get();
        QObject::connect(session,&ViewingSession::input,&app,[session](int id,Input e){session->deliver(id,e);});
        QObject::connect(pair.host,&Link::invitation,pair.viewer,[to=pair.viewer](QString t){to->joinWithOptions(t,RelayAccess::Disabled);});
        QObject::connect(pair.host,&Link::pending,pair.host,&Link::approve);
        QObject::connect(pair.viewer,&Link::started,&app,[&,s,session](Config c,bool){
            session->start(c,s+1);
            const auto windows=session->windows();
            for (int d=0;d<windows.size();++d) {
                windows[d]->resize(size);
                if ((s || d) && number("HIDDEN",0)) windows[d]->showMinimized();
            }
            if (!s) QObject::connect(windows.first(),&Viewer::displayed,&app,painted);
            pairs[size_t(s)].open=true;
        });
        for (auto *l:{pair.host,pair.viewer}) QObject::connect(l,&Link::finished,&app,[&](QString why){if (!why.isEmpty()) failed=why;});
        pair.hostThread.start();pair.viewerThread.start();
        QMetaObject::invokeMethod(pair.host,[h=pair.host,cfg]{h->hostInternet(cfg);});
    }
    // Few timers of our own: near each one Qt's event loop here spins.
    auto wait=[&](int ms,const std::function<bool()> &done){
        QEventLoop loop;QTimer end,look;
        QObject::connect(&end,&QTimer::timeout,&loop,&QEventLoop::quit);
        QObject::connect(&look,&QTimer::timeout,&loop,[&]{if (!failed.isEmpty() || done()) loop.quit();});
        end.start(ms);look.start(250);loop.exec();
        return done();
    };
    if (!wait(30000,[&]{return std::all_of(pairs.begin(),pairs.end(),[](auto &p){
            return p.open && std::all_of(p.shown.begin(),p.shown.end(),[](int n){return n>0;});});})) {
        fprintf(stderr,"%-10s no connection: %s\n",qPrintable(label),qPrintable(failed));return 2;
    }
    wait(2500,[]{return false;});
    // What people do there. On a thread of its own, which does not count.
    std::atomic_bool over{false};
    auto *director=QThread::create([&]{
        playing("(the made-up desktops)");
        const QString words="the quick brown fox jumps over the lazy dog while 42 remote pixels follow along quickly";
        const auto begun=micros();
        for (int beat=0;!over;++beat) {   // Every 1/60 s.
            for (int s=0;s<sessions;++s) for (int d=0;d<displays;++d) {
                auto &stage=*stages[size_t(s)][size_t(d)];
                std::unique_lock lock(stage.mutex,std::defer_lock);
                QRect area;
                if (!s && !d) {
                    if (work=="typing" && beat%7==0) {
                        lock.lock();
                        area=QRect(stage.desk->caret(),QSize(stage.desk->advance()-1,19));
                        stage.desk->type(words[beat/7%words.size()]);
                    } else if (work=="scroll") {
                        lock.lock();
                        area=QRect(300,400,700,300);
                        stage.desk->scroll(beat/90%2?-19:19);
                    } else continue;
                } else {
                    const auto what=act(s,d);
                    if (what=="film" && (beat+s+d)%2==0) {
                        lock.lock();
                        const auto &shot=film[size_t(beat/2+3*d+7*s)%film.size()];
                        for (int y=0;y<movie.height();++y)
                            memcpy(stage.picture.scanLine(movie.y()+y)+4*movie.x(),shot.constScanLine(y),size_t(shot.bytesPerLine()));
                        stage.areas.push_back({movie.x(),movie.y(),movie.width(),movie.height()});
                    } else if (what=="log" && (beat+3*d+s)%6==0) {
                        lock.lock();
                        stage.desk->scroll(beat/540%2?-19:19);
                    } else continue;
                }
                for (auto r:stage.desk->takeDamage()) stage.areas.push_back(r);
                if (!area.isEmpty()) {
                    std::lock_guard guard(probesGuard);
                    fresh.push_back({micros(),area,stage.now().copy(area)});
                }
                stage.changed.notify_all();
            }
            const auto next=begun+qint64(beat+1)*1000000/60;
            if (const auto left=next-micros();left>0) QThread::usleep(static_cast<unsigned long>(left));
        }
    });
    // The host learns from input which display is worked on.
    QTimer hands;
    QObject::connect(&hands,&QTimer::timeout,&app,[&]{pairs[0].session->deliver(0,{Action::KeyDown,0,0,Qt::Key_A});pairs[0].session->deliver(0,{Action::KeyUp,0,0,Qt::Key_A});});
    hands.start(120);
    const auto before=spent();
    const double steps=instructions();
    std::vector<std::vector<int>> start;
    for (auto &p:pairs) start.push_back(p.filmed);
    for (auto &row:stages) for (auto &stage:row) stage->taken=0;
    const auto begun=micros();
    director->start(QThread::TimeCriticalPriority);
    wait(seconds*1000,[]{return false;});
    const double lasted=double(micros()-begun)/1e6;
    const auto after=spent();
    const double stepped=(instructions()-steps)/lasted/1000;
    int others=0;double rate=0,slowest=1e9;
    for (int s=0;s<sessions;++s) for (int d=0;d<displays;++d) if ((s || d) && act(s,d)=="film") {
        const double per=(pairs[size_t(s)].filmed[size_t(d)]-start[size_t(s)][size_t(d)])/lasted;
        ++others;rate+=per;slowest=qMin(slowest,per);
    }
    over=true;director->wait();
    gather();
    wait(3000,[&]{return std::all_of(probes.begin(),probes.end(),[](auto &p){return p.seen;});});
    if (!failed.isEmpty()) {fprintf(stderr,"%-10s ended: %s\n",qPrintable(label),qPrintable(failed));return 3;}
    std::vector<double> delays;int missing=0;
    for (auto &p:probes) {if (p.seen) delays.push_back(double(p.seen-p.at)/1000);else ++missing;}
    std::sort(delays.begin(),delays.end());
    auto at=[&](double q){return delays.empty()?-1:delays[std::min(delays.size()-1,size_t(q*double(delays.size())))];};
    printf("%-10s %d x %d %s beside %s%s: painted after median %.1f  95%% %.1f  worst %.1f ms%s | films %.1f/s, slowest %.1f/s |",qPrintable(label),sessions,displays,
           qPrintable(work),qPrintable(beside),number("HIDDEN",0)?" (hidden)":"",at(.5),at(.95),at(1),missing?qPrintable(QString(" (%1 never)").arg(missing)):"",
           others?rate/others:0,others?slowest:0);
    double total=0;
    QString parts;
    for (const auto &[name,time]:after) {
        const auto old=before.find(name);
        const double used=(time-(old==before.end()?0:old->second))/1000/lasted;
        if (name.startsWith("(")) continue;
        total+=used;
        if (used>=1) parts+=QString("  %1 %2").arg(name).arg(used,0,'f',0);
    }
    printf(" %.2f G instructions, processor %.0f ms each second:%s\n",stepped,total,qPrintable(parts));
    fflush(stdout);
    // The sessions end here with the program. Closing them is not measured.
    std::_Exit(0);
}
