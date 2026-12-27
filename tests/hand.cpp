// Hand control without a camera: the loops of the engine against plain ones,
// the steering with hands made of numbers and the noise of a real camera, and
// the download of the model from a server in this process.
#include "handcontrol.h"
#include "handmodel.h"
#include "handmouse.h"
#include "handpage.h"
#include "design.h"
#include "helpers.h"
#include "kernels.h"
#include "model.h"
#include "pilot.h"
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QVideoFrame>
#include <QVideoFrameFormat>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>
using namespace hand;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
// ---- The engine
void loops() {
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> any(-1,1);
    const auto fill=[&](std::vector<float> &v){for (auto &x:v) x=any(rng);};
    std::vector<const Kernels *> all{&plainKernels,&kernels()};
    for (const auto *k:all) {
        for (const auto [pixels,depth,channels]:{std::array{7,27,24},{13,40,240},{5,3,6},{6,1152,36}}) {
            const int panel=k->panel?k->panel:channels,wide=(channels+panel-1)/panel*panel;
            std::vector<float> in(size_t(pixels)*depth),out(size_t(pixels)*channels),w(size_t(wide)*(depth+1));
            fill(in);fill(w);
            for (int at=0;at<pixels;at+=k->rows) {
                const int rows=std::min(k->rows,pixels-at);
                std::vector<const float *> from;std::vector<float *> to;
                for (int r=0;r<rows;++r) {from.push_back(&in[size_t(at+r)*depth]);to.push_back(&out[size_t(at+r)*channels]);}
                k->mix(from.data(),rows,depth,w.data(),to.data(),channels,0,6);
            }
            for (int p=0;p<pixels;++p) for (int c=0;c<channels;++c) {
                const float *part=&w[size_t(c/panel)*panel*(depth+1)];
                double sum=part[c%panel];
                for (int d=0;d<depth;++d) sum+=double(in[size_t(p)*depth+d])*part[size_t(d+1)*panel+c%panel];
                check(std::abs(std::clamp(sum,0.,6.)-out[size_t(p)*channels+c])<2e-3,"A pixel is not the sum of its inputs.");
            }
        }
        for (const int size:{3,5}) for (const int stride:{1,2}) for (const int channels:{8,24,64,144}) {
            const int width=11,wide=width*stride+size;
            std::vector<float> in(size_t(size)*wide*channels),w(size_t(channels)*(size*size+1)),out(size_t(width)*channels);
            fill(in);fill(w);
            const float *rows[5];
            for (int i=0;i<size;++i) rows[i]=&in[size_t(i)*wide*channels];
            k->blur(rows,size,stride,width,channels,w.data(),out.data(),-9,9);
            const float *part=w.data();
            for (int from=0;from<channels;) {
                const int block=nextBlock(channels-from,k->block);
                for (int x=0;x<width;++x) for (int c=0;c<block;++c) {
                    double sum=part[c];
                    for (int i=0;i<size;++i) for (int j=0;j<size;++j) sum+=double(rows[i][size_t(x*stride+j)*channels+from+c])*part[size_t(i*size+j+1)*block+c];
                    check(std::abs(sum-out[size_t(x)*channels+from+c])<1e-4,"A pixel is not the sum of its neighbors.");
                }
                part+=size_t(block)*(size*size+1);from+=block;
            }
        }
    }
    // Everything once, each step after the one before, however many help.
    Helpers helpers(4);
    for (int round=0;round<3000;++round) {
        helpers.use(1+round%4);
        const std::vector<int> parts{5,1,12,3,8};
        std::array<std::atomic<int>,5> done{};
        std::atomic<bool> early{false};
        helpers.run(parts,[&](int step,int,int thread){
            if (thread<0 || thread>=Helpers::most || (step && done[size_t(step-1)]!=parts[size_t(step-1)])) early=true;
            ++done[size_t(step)];
        });
        check(!early,"A step began too early.");
        for (size_t i=0;i<parts.size();++i) check(done[i]==parts[i],"A part ran twice or never.");
    }
    // Files that are not the model.
    std::vector<std::uint8_t> junk(5000);
    for (auto &b:junk) b=std::uint8_t(rng());
    for (const size_t size:{0,3,21,22,300,5000}) {
        bool refused=false;
        try {Model::parts({junk.data(),size});} catch (const std::runtime_error &) {refused=true;}
        check(refused,"Something else passed as the archive.");
        refused=false;
        try {Model::read({junk.data(),size});} catch (const std::runtime_error &) {refused=true;}
        check(refused,"Something else passed as a model.");
    }
}
// ---- A hand, from the mean of many photos: open, and with thumb and index finger together. Millimeters.
constexpr double openAt[21][2]{{8,80},{36,63},{56,38},{73,19},{88,7},{29,-4},{36,-37},{39,-57},{41,-74},{8,-7},{8,-42},{7,-65},{6,-83},{-10,-1},{-17,-33},{-20,-54},{-23,-71},{-27,12},{-41,-9},{-50,-21},{-57,-34}};
constexpr double pinchAt[21][2]{{8,82},{33,65},{53,43},{69,25},{74,9},{24,0},{43,-19},{57,-13},{66,1},{8,-7},{11,-44},{18,-69},{22,-89},{-9,-3},{-18,-39},{-20,-63},{-21,-84},{-24,9},{-41,-15},{-49,-31},{-54,-47}};
enum class Shape { Open, Pinch, Right, Two, Fist };
struct Theatre {
    double fps=30;
    std::mt19937 rng{7};
    Pilot pilot;
    Point pointer{960,540};
    double now=0,shown=-1;
    std::vector<std::pair<double,Pilot::Deed>> deeds;
    std::vector<Point> path;
    explicit Theatre(std::vector<Area> screens={{0,0,1920,1080}}) {pilot.screens(std::move(screens),.004);}
    static Hand made(Shape shape,double close,Point at,double scale,std::mt19937 &rng) {
        std::normal_distribution<double> noise(0,1);
        Hand h;h.sure=.99;h.right=.98;h.scale=scale*(1+.008*noise(rng));
        const Point jump{.00024*noise(rng),.00024*noise(rng)};
        for (int i=0;i<Marks;++i) {
            double x=openAt[i][0],y=openAt[i][1];
            const bool index=i>5 && i<=8,middle=i>9 && i<=12,rest=i>13 && i!=17,thumb=i>1 && i<=4;
            // A finger that bends to the thumb comes toward the camera.
            double z=0;
            if ((shape==Shape::Pinch && index) || (shape==Shape::Right && middle)) z=-20*(i%4==0?4:i%4-1)*close;
            if (shape==Shape::Pinch) {x+=(pinchAt[i][0]-x)*close;y+=(pinchAt[i][1]-y)*close;}
            // The thumb goes to the tip of the middle finger, which comes to meet it.
            if (shape==Shape::Right && middle) {const double t=(i-9)/3.;x+=(60-x)*close*t;y+=(-5-y)*close*t;}
            if (shape==Shape::Right && thumb) {const double t=(i-1)/3.;x+=(62-x)*close*t;y+=(3-y)*close*t;}
            const auto curl=[&](int root){const int k=i-root;x=openAt[root][0]*.8;y=openAt[root][1]+(k==1?-22:k==2?-8:10);z=-15;};
            if (shape==Shape::Fist && (index || middle || rest)) curl(i>17?17:i>13?13:i>9?9:5);
            if (shape==Shape::Two && rest) curl(i>17?17:13);
            if ((shape==Shape::Two || shape==Shape::Fist) && thumb) {x=36-8*(i-1);y=45-8*(i-1);}
            // The person's right is the picture's left.
            h.at[i]={320+(-at.x+jump.x+x*.001+.0003*noise(rng))*scale,240+(at.y+jump.y+y*.001+.0003*noise(rng))*scale};
            h.shape[i]={x*.001,y*.001,z*.001};
        }
        return h;
    }
    using Where=std::function<Point(double)>;
    // Plays `seconds`. `close` says how far the fingers are together.
    void play(double seconds,Shape shape,const Where &at,const std::function<double(double)> &close=[](double){return 1.;},bool visible=true,double scale=760) {
        const double from=now,until=now+seconds;
        double ask=now;
        for (;now<until;now+=.001) {
            bool woke=false;
            if (now-shown>=1/fps) {
                shown=now;woke=true;
                const double t=now-from;
                pilot.see(now,visible?std::optional(made(shape,close(t),at(t),scale,rng)):std::nullopt,{640,480});
            }
            if (!woke && now<ask) continue;
            const auto turn=pilot.turn(now,pointer);
            if (turn.move) {pointer=*turn.move;path.push_back(pointer);}
            for (const auto &d:turn.deeds) deeds.push_back({now,d});
            ask=turn.next;
        }
    }
    int count(Pilot::Deed::Kind kind,int button) const {return int(std::count_if(deeds.begin(),deeds.end(),[&](const auto &d){return d.second.kind==kind && d.second.button==button;}));}
};
double eased(double u) {u=std::clamp(u,0.,1.);return u*u*u*(10-15*u+6*u*u);}
const auto still=[](double){return Point{};};
void steering() {
    for (const double fps:{15.,30.,60.}) {
        // Rests within a pixel.
        Theatre t;t.fps=fps;
        t.play(1,Shape::Open,still);
        check(t.pilot.state()==Pilot::State::Moving,"An open hand does not take the pointer.");
        const auto rest=t.pointer;t.play(3,Shape::Open,still);
        for (const auto &p:t.path) check((p-rest).length()<3,"The pointer trembles.");
        check(t.deeds.empty(),"A resting hand clicks.");
        // Goes where the hand goes, evenly and without swinging past the end.
        const auto begun=t.pointer;t.path.clear();
        t.play(1.2,Shape::Open,[](double s){return Point{.06*eased(s/.5),0};});
        const double way=t.pointer.x-begun.x;
        check(way>250 && way<900 && std::abs(t.pointer.y-begun.y)<25,"The pointer does not follow the hand.");
        for (size_t i=1;i<t.path.size();++i) check(t.path[i].x>=t.path[i-1].x-2,"The pointer goes back and forth.");
        // A click lands where the pointer was, although the hand jumps with it.
        const auto aim=t.pointer;t.deeds.clear();
        const auto tap=[](double s){return eased(s/.1)*(1-eased((s-.22)/.12));};
        const auto jumping=[&](double s){return Point{.06+.0046*tap(s),.0046*tap(s)};};
        t.play(.45,Shape::Pinch,jumping,tap);
        t.play(.45,Shape::Pinch,jumping,tap);
        t.play(.4,Shape::Open,[](double){return Point{.06,0};});
        check(t.count(Pilot::Deed::Press,1)==2 && t.count(Pilot::Deed::Release,1)==2,"Two pinches are not two clicks.");
        check((t.pointer-aim).length()<4,"A click moved the pointer.");
        check(t.deeds[2].first-t.deeds[0].first<.5,"A double click takes too long.");
    }
    Theatre t;
    // Drags, and lets go at the end.
    t.play(1,Shape::Open,still);
    t.play(.3,Shape::Pinch,still,[](double s){return eased(s/.12);});
    const auto begun=t.pointer;
    t.play(1,Shape::Pinch,[](double s){return Point{.05*eased(s/.6),.02*eased(s/.6)};});
    check(t.count(Pilot::Deed::Press,1)==1 && !t.count(Pilot::Deed::Release,1),"The button did not stay down.");
    check(t.pointer.x-begun.x>100,"What it holds does not move along.");
    const auto end=t.pointer;
    t.play(.5,Shape::Pinch,[](double){return Point{.05,.02};},[](double s){return 1-eased(s/.12);});
    check(t.count(Pilot::Deed::Release,1)==1 && (t.pointer-end).length()<5,"It let go somewhere else.");
    // A hand that is gone in the middle of a drag lets go, but not at once.
    t.play(.4,Shape::Pinch,[](double){return Point{.05,.02};},[](double s){return eased(s/.12);});
    t.play(.2,Shape::Open,still,[](double){return 0.;},false);
    check(t.count(Pilot::Deed::Release,1)==1,"One lost moment ended the drag.");
    t.play(.6,Shape::Open,still,[](double){return 0.;},false);
    check(t.count(Pilot::Deed::Press,1)==t.count(Pilot::Deed::Release,1) && t.pilot.state()==Pilot::State::Nobody,"A button stayed down without a hand.");
    // Another hand, far from the first one, does not pull along what that one holds.
    {
        Theatre two;
        two.play(1,Shape::Open,still);
        two.play(.4,Shape::Pinch,still,[](double s){return eased(s/.12);});
        const auto was=two.pointer;
        two.play(.1,Shape::Pinch,[](double){return Point{.25,.02};});
        check((two.pointer-was).length()<5 && two.count(Pilot::Deed::Release,1)==1,"Another hand took over what the first one held.");
    }
    // Right click.
    t.deeds.clear();
    t.play(1,Shape::Open,still);
    t.play(.6,Shape::Right,still,[](double s){return eased(s/.12)*(1-eased((s-.3)/.12));});
    t.play(.4,Shape::Open,still);
    check(t.count(Pilot::Deed::Press,2)==1 && t.count(Pilot::Deed::Release,2)==1 && !t.count(Pilot::Deed::Press,1),"The middle finger does not click right.");
    // Two fingers turn the wheel and leave the pointer alone.
    t.deeds.clear();
    const auto before=t.pointer;
    t.play(.3,Shape::Two,still);
    t.play(1,Shape::Two,[](double s){return Point{0,-.08*eased(s/.7)};});
    double turned=0;
    for (const auto &[when,d]:t.deeds) {check(d.kind==Pilot::Deed::Wheel,"Two fingers click.");turned+=d.y;}
    check(turned>4 && turned<40,"The page does not follow the hand.");
    check((t.pointer-before).length()<40,"The pointer moves while scrolling.");
    // A fist moves without the pointer.
    t.play(.5,Shape::Open,[](double){return Point{0,-.08};});
    t.play(.3,Shape::Fist,[](double){return Point{0,-.08};});
    const auto parked=t.pointer;
    t.play(.8,Shape::Fist,[](double s){return Point{-.1*eased(s/.6),-.08};});
    check(t.pilot.state()==Pilot::State::Resting && (t.pointer-parked).length()<6,"A fist moves the pointer.");
    check(!t.count(Pilot::Deed::Press,1) && !t.count(Pilot::Deed::Press,2),"A fist clicks.");
    // The mouse goes first, and the hand goes on from there.
    t.play(.6,Shape::Open,[](double){return Point{-.1,-.08};});
    t.pointer={200,300};
    t.play(.3,Shape::Open,[](double s){return Point{-.1+.05*s,-.08};});
    check(t.pilot.state()==Pilot::State::Yielding && t.pointer.x==200 && t.pointer.y==300,"The hand fights with the mouse.");
    t.play(1.5,Shape::Open,[](double s){return Point{-.085+.06*eased((s-.7)/.6),-.08};});
    check(t.pilot.state()==Pilot::State::Moving && t.pointer.x>260 && t.pointer.x<1400,"The hand does not come back after the mouse.");
    // Nobody steers by typing, with a fist or with a cup in the hand.
    for (const auto shape:{Shape::Fist,Shape::Pinch,Shape::Two}) {
        Theatre idle;
        idle.play(2,shape,[](double s){return Point{.1*std::sin(3*s),0};});
        check(idle.path.empty() && idle.deeds.empty(),"A hand that is not open takes the pointer.");
    }
    // Every corner of two uneven screens can be reached, and nothing beyond.
    const std::vector<Area> two{{0,0,1920,1080},{1920,-200,2560,1440}};
    Theatre far(two);
    far.play(1,Shape::Open,still);
    for (const auto &[x,y]:{std::pair{.2,-.13},{-.22,.13},{.2,.13},{-.22,-.13}}) {
        far.play(1.2,Shape::Open,[x=x,y=y](double s){const double k=eased(s/.5)*(1-eased((s-.7)/.45));return Point{x*k,y*k};});
        for (const auto &p:far.path) check(two[0].has(p) || two[1].has(p),"The pointer left the screens.");
    }
    const auto [low,high]=std::minmax_element(far.path.begin(),far.path.end(),[](Point a,Point b){return a.x<b.x;});
    check(low->x<=1 && high->x>=1920+2560-3,"The far edges cannot be reached.");
}
// ---- The download
struct Server : QTcpServer {
    QByteArray file;
    qint64 most=-1;      // Bytes until it hangs up.
    int status=200,asked=0;
    bool resumes=true;
    QByteArray range;
    Server() {
        listen(QHostAddress::LocalHost);
        connect(this,&QTcpServer::newConnection,this,[this]{
            auto *s=nextPendingConnection();
            connect(s,&QTcpSocket::readyRead,s,[this,s]{
                const auto head=s->readAll();++asked;range.clear();
                for (const auto &line:head.split('\n')) if (line.toLower().startsWith("range: bytes=")) range=line.mid(13).trimmed();
                qint64 from=0;int code=status;
                if (!range.isEmpty() && resumes && code==200) {from=range.chopped(1).toLongLong();code=206;}
                auto body=file.mid(from);
                const auto length=body.size();
                if (most>=0) body=body.left(most);
                s->write("HTTP/1.1 "+QByteArray::number(code)+" x\r\nContent-Length: "+QByteArray::number(length)+"\r\nConnection: close\r\n\r\n"+(code>=400?QByteArray():body));
                s->disconnectFromHost();
            });
        });
    }
};
void download() {
    using S=flux::HandModel::State;
    QTemporaryDir folder;
    Server server;
    server.file=QByteArray(300000,'h');
    for (int i=0;i<server.file.size();i+=7) server.file[i]=char(i);
    const flux::HandModel::Source source{QString("http://127.0.0.1:%1/hand").arg(server.serverPort()),server.file.size(),
        QCryptographicHash::hash(server.file,QCryptographicHash::Sha256).toHex(),folder.filePath("deep/hand.task")};
    const auto settle=[](flux::HandModel &m){
        QElapsedTimer t;t.start();qint64 last=0;
        const auto watching=QObject::connect(&m,&flux::HandModel::changed,&m,[&]{check(m.received()<=m.size(),"More arrived than there is.");if (m.state()==S::Downloading) {check(m.received()>=last,"The progress goes back.");last=m.received();}});
        while ((m.state()==S::Downloading || m.state()==S::Checking) && t.elapsed()<8000) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,50);
        QObject::disconnect(watching);
    };
    flux::HandModel m(nullptr,source);
    check(m.state()==S::Missing && m.data().isEmpty(),"There is a model before the download.");
    // The connection ends early, and the next try goes on from there.
    server.most=100000;m.download();check(m.state()==S::Downloading,"The download did not begin.");settle(m);
    check(m.state()==S::Failed && m.received()==100000 && !m.problem().isEmpty(),"A broken download looks fine.");
    server.most=-1;m.download();settle(m);
    check(server.range=="100000-" && m.ready() && m.data()==server.file,"The download did not go on where it stopped.");
    check(flux::HandModel(nullptr,source).ready(),"It has to download again after a restart.");
    m.remove();check(m.state()==S::Missing && !QFileInfo::exists(source.path),"It could not be removed.");
    // A server that cannot go on in the middle starts over.
    server.most=1000;m.download();settle(m);
    server.most=-1;server.resumes=false;m.download();settle(m);
    check(m.ready() && m.data()==server.file,"Starting over failed.");
    m.remove();server.resumes=true;
    // Errors, other files and damaged ones never count.
    server.status=404;m.download();settle(m);check(m.state()==S::Failed && !m.received(),"A missing file looks fine.");
    server.status=200;
    const auto good=server.file;
    server.file[5]=char(server.file[5]+1);m.download();settle(m);
    check(m.state()==S::Failed && !m.received() && !QFileInfo::exists(source.path),"A changed file passed.");
    server.file=good+good;m.download();settle(m);check(m.state()==S::Failed && !QFileInfo::exists(source.path),"A page of something else passed.");
    server.file=good;m.download();m.cancel();check(m.state()==S::Missing,"It cannot be cancelled.");
    m.download();settle(m);check(m.ready(),"It does not download after a cancel.");
    // Somebody changed the file later.
    {QFile f(source.path);check(f.open(QIODevice::ReadWrite),"Cannot open the file.");f.seek(9);f.write("x");}
    check(m.data().isEmpty(),"A changed file is still used.");
}
// What people see in the settings while it downloads.
void page(const QString &picture) {
    using S=flux::HandControl::State;
    QTemporaryDir folder;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,folder.path());
    flux::styleApp();
    Server server;
    server.file=QByteArray(7819105,'m');
    const flux::HandModel::Source source{QString("http://127.0.0.1:%1/hand").arg(server.serverPort()),server.file.size(),
        QCryptographicHash::hash(server.file,QCryptographicHash::Sha256).toHex(),folder.filePath("hand.task")};
    flux::HandControl hands(nullptr,source);
    QWidget window;
    window.setObjectName("panel");window.resize(640,820);
    auto *c=new QVBoxLayout(&window);c->setSpacing(16);
    new flux::HandPage(&hands,c);c->addStretch();
    window.show();
    auto *power=window.findChild<QCheckBox *>("handControl");
    auto *bar=window.findChild<QProgressBar *>("handProgress");
    auto *title=window.findChild<QLabel *>("rowTitle");
    auto *action=window.findChild<QPushButton *>("handAction");
    check(power && bar && title && action,"The page lacks a part.");
    for (auto *l:window.findChildren<QLabel *>("rowTitle")) if (l->text()=="Off") title=l;
    check(!power->isChecked() && !bar->isVisible() && title->text()=="Off","It does not begin switched off.");
    const auto shoot=[&](const char *name){if (!picture.isEmpty()) window.grab().save(picture+"/hand-"+name+".png");};
    const auto until=[&](S state){QElapsedTimer t;t.start();while (hands.state()!=state && t.elapsed()<8000) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,20);check(hands.state()==state,"A state never came.");};
    // Stops at forty percent, and says so.
    int most=0;
    QObject::connect(bar,&QProgressBar::valueChanged,bar,[&](int v){check(v>=most || hands.state()!=S::Downloading,"The bar goes back.");most=v;});
    server.most=3127642;
    power->click();
    check(hands.state()==S::Downloading && bar->isVisible() && action->text()=="Cancel","Nothing shows that it downloads.");
    until(S::DownloadFailed);
    check(bar->isVisible() && bar->value()==400 && bar->text()=="40 %","The bar does not show what arrived.");
    check(action->isVisible() && action->text()=="Try again" && power->isChecked(),"There is no way to go on.");
    shoot("stopped");
    // It goes on from there. A changed file never counts, and the bar goes with it.
    server.file[7000000]='x';server.most=-1;
    action->click();until(S::DownloadFailed);
    check(!bar->isVisible() && hands.model()->received()==0,"A damaged download looks like progress.");
    // Switched off in the middle, nothing goes on.
    action->click();power->click();
    check(hands.state()==S::Off && !power->isChecked() && !flux::HandControl::wanted(),"It cannot be switched off while it downloads.");
    const int asked=server.asked;
    QElapsedTimer t;t.start();while (t.elapsed()<200) QCoreApplication::processEvents(QEventLoop::AllEvents,20);
    check(hands.state()==S::Off && server.asked<=asked+1 && !QFileInfo::exists(source.path),"It downloads although it is off.");
    if (picture.isEmpty()) return;
    server.file=QByteArray(7819105,'m');hands.model()->remove();server.most=5000000;power->click();
    while (hands.state()==S::Downloading && hands.model()->received()<4000000) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,5);
    shoot("downloading");
}
}
// FluxHandCheck --play MODEL CLIP WIDTH HEIGHT plays raw NV12 pictures at 30 a
// second as a camera would, and says what the pointer did and what it cost.
// Downloads the real model first if the file is not there.
int play(const QStringList &a) {
    auto source=flux::HandModel::official();
    source.path=a.at(2);
    flux::HandModel model(nullptr,source);
    if (!model.ready()) {
        QObject::connect(&model,&flux::HandModel::changed,&model,[&,last=-1]() mutable {if (const int p=int(10*model.received()/model.size());p!=last) std::printf("downloaded %d0%%\n",last=p);});
        model.download();
        while (model.state()==flux::HandModel::State::Downloading || model.state()==flux::HandModel::State::Checking) QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents,100);
        if (!model.ready()) throw std::runtime_error(model.problem().toStdString());
    }
    struct Log {std::mutex lock;QElapsedTimer t;int moves=0,presses=0,releases=0,rights=0;double turned=0;Point at{960,540};} log;
    struct Recorded final : flux::HandMouse {
        explicit Recorded(Log &l) : log(l) {}
        std::vector<Area> screens() override {return {{0,0,1920,1080}};}
        Point position() override {std::lock_guard g(log.lock);return log.at;}
        void move(Point to) override {std::lock_guard g(log.lock);log.at=to;++log.moves;}
        void button(int n,bool down) override {
            std::lock_guard g(log.lock);
            if (n==2) {log.rights+=down;return;}
            ++(down?log.presses:log.releases);
            std::printf("  %.2f %s at %.0f %.0f\n",log.t.elapsed()/1000.,down?"press":"release",log.at.x,log.at.y);
        }
        void wheel(double,double down) override {std::lock_guard g(log.lock);log.turned+=down;}
        Log &log;
    };
    flux::HandControl hands;
    const char *names[]{"off","needs model","downloading","checking","failed","not here","needs access","starting","no camera","denied","busy","broken","looking","following","holding","scrolling","resting","mouse in use"};
    QObject::connect(&hands,&flux::HandControl::changed,&hands,[&]{std::printf("  %.2f %s\n",log.t.elapsed()/1000.,names[int(hands.state())]);});
    log.t.start();
    hands.startWith({[&]{return std::make_unique<Recorded>(log);},model.data()});
    const int w=a.at(4).toInt(),h=a.at(5).toInt();
    QFile clip(a.at(3));check(clip.open(QIODevice::ReadOnly),"No such clip.");
    const auto begun=std::clock();
    QElapsedTimer t;t.start();int n=0;
    for (;;++n) {
        const auto bytes=clip.read(qint64(w)*h*3/2);
        if (bytes.size()<qint64(w)*h*3/2) break;
        QVideoFrame frame(QVideoFrameFormat({w,h},QVideoFrameFormat::Format_NV12));
        check(frame.map(QVideoFrame::WriteOnly),"No picture.");
        for (int p=0;p<2;++p) for (int y=0;y<(p?h/2:h);++y) std::copy_n(bytes.constData()+(p?w*h:0)+y*w,w,frame.bits(p)+y*frame.bytesPerLine(p));
        frame.unmap();
        while (t.elapsed()<n*1000/30) QCoreApplication::processEvents(QEventLoop::AllEvents,2),std::this_thread::sleep_for(std::chrono::milliseconds(1));
        hands.feed(frame);
    }
    const double took=t.elapsed()/1000.,cpu=double(std::clock()-begun)/CLOCKS_PER_SEC;
    std::lock_guard g(log.lock);
    std::printf("%d pictures in %.1f s, processor %.1f%% of one core, %d moves, %d presses, %d releases, %d right, wheel %.1f\n",n,took,100*cpu/took,log.moves,log.presses,log.releases,log.rights,log.turned);
    return 0;
}
int main(int argc,char **argv) {
    qputenv("QT_QPA_PLATFORM","offscreen"); // It opens a page, but not for anybody.
    QApplication app(argc,argv);
    // FluxHandCheck --camera uses the real camera for ten seconds and says what it gives. Nothing moves.
    if (app.arguments().value(1)=="--camera") {
        int pictures=0;
        std::mutex lock;
        const auto watch=flux::CameraFeed::shared().watch({},&app,[&](const QVideoFrame &){std::lock_guard g(lock);++pictures;},[](flux::CameraFeed::State state,const QString &name){
            const char *names[]{"off","starting","running","denied","missing","busy"};
            std::printf("%s %s\n",names[int(state)],qPrintable(name));
        });
        QTimer::singleShot(10000,&app,&QCoreApplication::quit);
        app.exec();
        std::lock_guard g(lock);
        std::printf("%d pictures\n",pictures);
        return 0;
    }
    if (app.arguments().value(1)=="--play") {
        try {return play(app.arguments());} catch (const std::exception &e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
    }
    try {
        loops();std::puts("engine ok");
        steering();std::puts("steering ok");
        download();std::puts("download ok");
        page(app.arguments().value(1)=="--pictures"?app.arguments().value(2):QString());std::puts("page ok");
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
