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
#include "lens.h"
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
#include <atomic>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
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
// ---- Hands, each the mean of some 200 photos of that gesture. Millimeters around the knuckles.
enum class Shape { Open, Point, Two, Ring, Middle, Ok, Fist, Pinch };
constexpr double hands[8][Marks][3]={
    /* open */ {{-1,83,11},{27,66,-2},{48,40,-3},{65,18,-8},{82,6,-3},{19,-1,3},{29,-34,-6},{33,-54,-13},{35,-70,-40},{-1,-4,3},{1,-40,-9},{1,-62,-30},{0,-80,-48},{-19,2,-5},{-23,-31,-17},{-25,-51,-34},{-26,-68,-50},{-35,13,-11},{-46,-8,-15},{-52,-24,-23},{-57,-38,-39}},
    /* point */ {{-1,80,26},{20,64,9},{34,34,-8},{26,8,-34},{8,-7,-45},{20,-6,1},{25,-42,-2},{28,-65,-9},{28,-84,-30},{-1,-3,4},{-3,-30,-27},{4,-4,-43},{6,15,-34},{-20,6,-4},{-22,-14,-34},{-11,13,-40},{-6,31,-27},{-37,19,-9},{-38,3,-29},{-26,20,-40},{-20,34,-31}},
    /* two */ {{-2,81,19},{20,64,1},{27,34,-19},{11,12,-41},{-10,-3,-48},{20,-4,0},{29,-40,-7},{34,-63,-13},{37,-82,-32},{-2,-4,3},{-6,-46,-6},{-7,-72,-22},{-10,-93,-37},{-20,4,-1},{-23,-17,-29},{-13,5,-39},{-7,23,-39},{-35,20,-7},{-36,4,-25},{-25,19,-36},{-18,34,-33}},
    /* ring */ {{-1,83,16},{18,66,-2},{26,37,-22},{10,12,-44},{-11,-1,-47},{19,-2,-2},{28,-38,-9},{33,-60,-15},{35,-78,-37},{-1,-4,4},{-3,-42,-7},{-2,-67,-23},{-3,-88,-40},{-18,2,0},{-23,-25,-23},{-17,-12,-40},{-13,2,-55},{-34,13,-5},{-48,-12,-12},{-55,-27,-22},{-61,-42,-39}},
    /* middle */ {{-1,85,13},{20,68,-2},{32,35,-14},{24,7,-37},{5,-7,-41},{20,-2,0},{26,-37,-6},{29,-60,-13},{30,-79,-38},{-1,-3,4},{-1,-36,-22},{1,-26,-47},{5,-11,-62},{-21,2,-3},{-27,-33,-20},{-30,-57,-36},{-32,-78,-54},{-38,14,-8},{-52,-9,-11},{-59,-24,-18},{-65,-40,-27}},
    /* ok */ {{-1,86,32},{23,68,13},{41,40,-4},{46,14,-31},{32,-1,-46},{20,0,0},{26,-29,-22},{29,-24,-40},{29,-10,-68},{-1,-4,3},{1,-43,-9},{2,-67,-27},{2,-89,-46},{-19,0,-2},{-24,-34,-12},{-27,-57,-27},{-27,-76,-43},{-38,13,-5},{-48,-11,-8},{-54,-28,-18},{-59,-43,-35}},
    /* fist */ {{-1,81,-9},{27,58,-20},{44,22,-21},{32,-8,-28},{10,-14,-29},{22,-6,0},{17,-29,-25},{20,-3,-32},{22,9,-20},{-1,-2,5},{-7,-23,-31},{1,9,-41},{4,17,-13},{-22,7,-2},{-29,-13,-36},{-17,18,-42},{-13,26,-17},{-43,17,-10},{-46,3,-29},{-36,23,-41},{-31,31,-28}},
    /* pinch */ {{-1,80,26},{24,62,14},{42,35,-3},{47,9,-30},{32,-6,-45},{20,-6,1},{26,-35,-21},{29,-30,-39},{29,-15,-67},{-1,-3,4},{-3,-30,-27},{4,-4,-43},{6,15,-34},{-20,6,-4},{-22,-14,-34},{-11,13,-40},{-6,31,-27},{-37,19,-9},{-38,3,-29},{-26,20,-40},{-20,34,-31}},
};
struct Theatre {
    double fps=30,shake=1;
    std::mt19937 rng{7};
    Pilot pilot;
    Point pointer{960,540};
    double now=0,shown=-1;
    std::vector<std::pair<double,Pilot::Deed>> deeds;
    std::vector<Point> path;
    explicit Theatre(std::vector<Area> screens={{0,0,1920,1080}}) {pilot.screens(std::move(screens),.004);}
    // What the camera sees: the hand at a place, on its way from one gesture to another.
    struct Pose {
        Shape from=Shape::Point,to=Shape::Point;
        double part=0;             // Of the way between the two.
        Point at,bend;             // Of the hand, and of the tip of its first finger alone. Meters to the right and down.
        double flat=1,sure=.99;    // How much of its length shows, and how sure the model is.
        bool seen=true,others=false; // Only the other fingers are on their way.
    };
    Hand made(const Pose &p) {
        constexpr double scale=760;
        std::normal_distribution<double> noise(0,.0004*shake);
        Hand h;h.sure=p.sure;h.right=.98;h.scale=scale;
        for (int i=0;i<Marks;++i) {
            const auto *a=hands[int(p.from)][i],*b=hands[int(p.others && i<9?p.from:p.to)][i];
            const Space q{(a[0]+(b[0]-a[0])*p.part)*.001,(a[1]+(b[1]-a[1])*p.part)*.001,(a[2]+(b[2]-a[2])*p.part)*.001};
            h.shape[size_t(i)]=q;
            const double k=i>5 && i<=8?(i-5)/3.:0;
            // The person's right is the picture's left.
            h.at[size_t(i)]={320+(-p.at.x-p.bend.x*k+q.x+noise(rng))*scale,260+(p.at.y+p.bend.y*k+q.y*p.flat+noise(rng))*scale};
        }
        h.settle();
        return h;
    }
    using Scene=std::function<Pose(double)>;
    void play(double seconds,const Scene &scene) {
        const double from=now,until=now+seconds;
        double ask=now;
        for (;now<until;now+=.001) {
            bool woke=false;
            if (now-shown>=1/fps) {
                shown=now;woke=true;
                const auto p=scene(now-from);
                pilot.see(now,now-.04,p.seen?std::optional(made(p)):std::nullopt,{640,480});
            }
            if (!woke && now<ask) continue;
            const auto turn=pilot.turn(now,pointer);
            if (turn.move) {pointer=*turn.move;path.push_back(pointer);}
            for (const auto &d:turn.deeds) deeds.push_back({now,d});
            ask=turn.next;
        }
    }
    void rest(double seconds,Shape shape=Shape::Point,Point at={}) {play(seconds,[=](double){return Pose{shape,shape,0,at};});}
    int count(Pilot::Deed::Kind kind,int button) const {return int(std::count_if(deeds.begin(),deeds.end(),[&](const auto &d){return d.second.kind==kind && d.second.button==button;}));}
    double wheel() const {double sum=0;for (const auto &d:deeds) if (d.second.kind==Pilot::Deed::Wheel) sum+=d.second.y;return sum;}
    double wander(Point from) const {double most=0;for (const auto &p:path) most=std::max(most,(p-from).length());return most;}
};
using Pose=Theatre::Pose;
double eased(double u) {u=std::clamp(u,0.,1.);return u*u*u*(10-15*u+6*u*u);}
// Fingers that meet after `close` seconds, stay for `hold` and part again.
double tapped(double s,double close=.11,double hold=.12) {return eased(s/close)*(1-eased((s-close-hold)/.12));}
void steering() {
    using D=Pilot::Deed;
    for (const double fps:{15.,30.,60.}) {
        // A finger that rests moves nothing, however its picture shakes. When
        // people point, the thumb lies on the middle finger, which is no click.
        Theatre t;t.fps=fps;
        t.rest(1);
        check(t.pilot.state()==Pilot::State::Moving,"A finger does not take the pointer.");
        const auto calm=t.pointer;t.path.clear();t.rest(4);
        check(t.wander(calm)<3,"The pointer trembles.");
        check(t.deeds.empty(),"A finger that points clicks.");
        // Goes where the finger goes, at once, evenly and without swinging past the end.
        auto begun=t.pointer;t.path.clear();
        t.play(.35,[](double s){return Pose{.at={.07*eased(s/.5),0}};});
        check(t.pointer.x-begun.x>250,"The pointer lags behind.");
        t.play(.9,[](double s){return Pose{.at={.07*eased((s+.35)/.5),0}};});
        const double way=t.pointer.x-begun.x;
        check(way>700 && way<1500 && std::abs(t.pointer.y-begun.y)<25,"The finger has to go too far, or not far enough.");
        for (size_t i=1;i<t.path.size();++i) check(t.path[i].x>=t.path[i-1].x-3,"The pointer goes back and forth.");
        // Slow is fine work: three millimeters stay within a few dozen pixels.
        t.rest(.4,Shape::Point,{.07,0});begun=t.pointer;
        t.play(1.5,[](double s){return Pose{.at={.07-.003*eased(s/1.2),0}};});
        check(begun.x-t.pointer.x>3 && begun.x-t.pointer.x<40,"Slow movements are not fine.");
        // Two quick touches are a double click where the pointer was.
        const auto aim=t.pointer;t.deeds.clear();t.path.clear();
        const auto touch=[](double s){const double k=tapped(s);return Pose{Shape::Point,Shape::Pinch,k,{.067+.004*k,.004*k}};};
        t.play(.45,touch);t.play(.45,touch);t.rest(.4,Shape::Point,{.067,0});
        check(t.count(D::Press,1)==2 && t.count(D::Release,1)==2,"Two touches are not two clicks.");
        check(t.deeds.size()==4 && t.deeds[2].second.again && !t.deeds[0].second.again,"Two quick touches are no double click.");
        check((t.pointer-aim).length()<5 && t.wander(aim)<(fps<20?120:20),"A click moves the pointer."); // A slow camera sees it too late.
        // Later, it is another click.
        t.deeds.clear();t.rest(.6,Shape::Point,{.067,0});t.play(.45,touch);
        check(t.count(D::Press,1)==1 && !t.deeds[0].second.again,"A single click became a double one.");
    }
    // Only the first finger moves the pointer: the tip of it alone does, and all others do not.
    {
        Theatre t;t.rest(1);
        const auto was=t.pointer;t.path.clear();
        t.play(3,[](double s){return Pose{.to=Shape::Open,.part=.5-.5*std::cos(4*s),.others=true};});
        check(t.wander(was)<40 && !t.count(D::Press,1) && !t.count(D::Press,2),"Other fingers move the pointer.");
        t.rest(.5);const auto before=t.pointer;
        t.play(1,[](double s){return Pose{.bend={.03*eased(s/.5),0}};});
        check(t.pointer.x-before.x>150,"The first finger alone does not move the pointer.");
    }
    // An open hand steers as well, and its gestures leave the pointer alone.
    {
        Theatre t;t.rest(1,Shape::Open);
        auto was=t.pointer;
        t.play(.9,[](double s){return Pose{Shape::Open,Shape::Open,0,{-.05*eased(s/.5),0}};});
        check(was.x-t.pointer.x>300,"An open hand does not steer.");
        const auto sign=[&](Shape shape){was=t.pointer;t.deeds.clear();t.play(.7,[=](double s){return Pose{Shape::Open,shape,tapped(s,.12,.2),{-.05,0}};});t.rest(.4,Shape::Open,{-.05,0});};
        sign(Shape::Middle);
        check(t.count(D::Press,2)==1 && t.count(D::Release,2)==1 && !t.count(D::Press,1),"The middle finger does not click right.");
        check((t.pointer-was).length()<15,"A right click moves the pointer.");
        sign(Shape::Ring);
        check(t.count(D::Press,1)==2 && t.count(D::Release,1)==2 && t.deeds.at(2).second.again && !t.count(D::Press,2),"The ring finger does not click twice.");
        check((t.pointer-was).length()<15,"A double click moves the pointer.");
        sign(Shape::Ok);
        check(t.count(D::Press,1)==1 && t.count(D::Release,1)==1,"The first finger does not click.");
        t.pilot.adapt({.rightClick=false,.doubleClick=false});
        sign(Shape::Middle);sign(Shape::Ring);check(t.deeds.empty(),"A gesture that is off still clicks.");
    }
    // Pointing at the camera itself looks like a fist in front of the thumb. It
    // goes on, and it clicks nothing.
    {
        Theatre t;t.rest(1);
        t.play(.4,[](double s){const double k=eased(s/.35);return Pose{Shape::Point,Shape::Fist,k,{},{},1-.6*k};});
        const auto was=t.pointer;
        t.play(1,[](double s){return Pose{Shape::Fist,Shape::Fist,0,{.05*eased(s/.5),0},{},.4};});
        check(t.pointer.x-was.x>200,"A finger that points at the camera moves nothing.");
        check(t.deeds.empty(),"A finger that points at the camera clicks.");
    }
    // A blur for a moment, and a model that is wrong for a moment.
    {
        Theatre t;t.rest(1);
        const auto was=t.pointer;t.path.clear();
        t.play(.5,[](double s){return Pose{.at={s>.1 && s<.17?.2:0,s>.3 && s<.34?-.1:0},.sure=(s>.1 && s<.17) || (s>.3 && s<.34)?.5:.99};});
        check(t.wander(was)<4,"A blurred picture moves the pointer.");
        t.play(.2,[](double){return Pose{.seen=false};});
        check(t.pilot.state()==Pilot::State::Moving,"It gives up at once.");
        t.rest(.4,Shape::Point,{-.06,0});
        check(was.x-t.pointer.x>300,"Where a fast hand went is forgotten.");
    }
    Theatre t;
    // Drags, and lets go at the end.
    t.rest(1);
    t.play(.3,[](double s){return Pose{Shape::Point,Shape::Pinch,eased(s/.12)};});
    const auto begun=t.pointer;
    t.play(1,[](double s){return Pose{Shape::Pinch,Shape::Pinch,0,{.05*eased(s/.6),.02*eased(s/.6)}};});
    check(t.count(D::Press,1)==1 && !t.count(D::Release,1),"The button did not stay down.");
    check(t.pointer.x-begun.x>100,"What it holds does not move along.");
    const auto end=t.pointer;
    t.play(.5,[](double s){return Pose{Shape::Pinch,Shape::Point,eased(s/.12),{.05,.02}};});
    check(t.count(D::Release,1)==1 && (t.pointer-end).length()<12,"It let go somewhere else.");
    // A hand that is gone in the middle of a drag lets go, but not at once.
    t.play(.4,[](double s){return Pose{Shape::Point,Shape::Pinch,eased(s/.12),{.05,.02}};});
    t.play(.2,[](double){return Pose{.seen=false};});
    check(t.count(D::Release,1)==1,"One lost moment ended the drag.");
    t.play(.6,[](double){return Pose{.seen=false};});
    check(t.count(D::Press,1)==t.count(D::Release,1) && t.pilot.state()==Pilot::State::Nobody,"A button stayed down without a hand.");
    // Fingers that open slowly let go as well, at any speed of the camera.
    for (const double fps:{15.,30.,60.}) {
        Theatre slow;slow.fps=fps;slow.rest(1);
        slow.play(.5,[](double s){return Pose{Shape::Point,Shape::Pinch,eased(s/.12)};});
        slow.play(1.2,[](double s){return Pose{Shape::Pinch,Shape::Point,.5*std::min(s/.35,1.)};});
        check(slow.count(D::Press,1)==1 && slow.count(D::Release,1)==1,"Fingers that open slowly do not let go.");
    }
    // After a right click the thumb often stays, and the finger points on.
    for (const auto shape:{Shape::Middle,Shape::Ring}) {
        Theatre on;on.rest(1,Shape::Open);
        on.play(.5,[=](double s){return Pose{Shape::Open,shape,eased(s/.12)};});
        on.play(.3,[=](double s){return Pose{shape,shape==Shape::Ring?Shape::Two:Shape::Point,eased(s/.15)};});
        on.play(.3,[=](double s){return Pose{shape==Shape::Ring?Shape::Two:Shape::Point,Shape::Point,eased(s/.15)};});
        const auto was=on.pointer;on.deeds.clear();
        on.play(.8,[](double s){return Pose{.at={.05*eased(s/.5),0}};});
        check(on.pointer.x-was.x>250,"The pointer is stuck after a click.");
        on.play(.5,[](double s){return Pose{Shape::Point,Shape::Pinch,tapped(s),{.05,0}};});
        check(on.count(D::Press,1)==1 && !on.count(D::Press,2),"No click after a right click.");
    }
    // Many clicks in a row are pairs at most, and with pauses they are single ones.
    {
        Theatre row;row.rest(1);
        const auto touch=[](double s){return Pose{Shape::Point,Shape::Pinch,tapped(s)};};
        for (int i=0;i<4;++i) row.play(.42,touch);
        std::string all;for (const auto &d:row.deeds) if (d.second.kind==D::Press) all+=d.second.again?'2':'1';
        check(all=="1212","Clicks in a row are paired wrongly.");
        row.rest(.6);row.deeds.clear();
        for (int i=0;i<3;++i) row.play(.75,touch);
        for (const auto &d:row.deeds) check(!d.second.again,"Clicks with pauses are double ones.");
        check(row.count(D::Press,1)==3,"A click got lost.");
    }
    // A hand that falls and comes back relaxed throws nothing.
    {
        Theatre fall;fall.rest(1);const auto was=fall.pointer;fall.path.clear();
        fall.play(.12,[](double){return Pose{.seen=false};});
        fall.play(.6,[](double){return Pose{.to=Shape::Fist,.part=.35,.at={.02,.13}};});
        check(fall.wander(was)<60,"A hand that falls throws the pointer.");
    }
    // Fingers that open where they cannot be seen well let go too, only later.
    {
        Theatre dim;dim.rest(1);
        dim.play(.4,[](double s){return Pose{Shape::Point,Shape::Pinch,eased(s/.12)};});
        dim.play(.3,[](double){return Pose{.from=Shape::Pinch,.to=Shape::Pinch,.sure=.7};});
        check(!dim.count(D::Release,1),"A blur let go.");
        dim.play(1,[](double s){return Pose{.from=Shape::Pinch,.to=Shape::Point,.part=eased(s/.12),.sure=.7};});
        check(dim.count(D::Release,1)==1,"A button stays pressed in dim light.");
        dim.rest(1);dim.play(.4,[](double s){return Pose{Shape::Point,Shape::Pinch,eased(s/.12)};});
        dim.play(3,[](double){return Pose{.from=Shape::Pinch,.to=Shape::Pinch,.sure=.62};});
        check(dim.count(D::Press,1)==2 && dim.count(D::Release,1)==2,"A button stays pressed for good.");
    }
    // Another hand, far from the first one, does not pull along what that one holds.
    {
        Theatre two;two.rest(1);
        two.play(.4,[](double s){return Pose{Shape::Point,Shape::Pinch,eased(s/.12)};});
        const auto was=two.pointer;
        two.play(.15,[](double){return Pose{Shape::Pinch,Shape::Pinch,0,{.3,.02}};});
        check((two.pointer-was).length()<5 && two.count(D::Release,1)==1,"Another hand took over what the first one held.");
    }
    // Two fingers turn the wheel while they are up, faster further away, and leave the pointer alone.
    {
        Theatre w;w.rest(1);
        const auto was=w.pointer;
        w.rest(.4,Shape::Two);check(w.pilot.state()==Pilot::State::Scrolling && w.deeds.empty(),"Two fingers that rest turn the wheel.");
        const auto up=[&](double by,double seconds){w.deeds.clear();w.play(seconds,[=](double){return Pose{Shape::Two,Shape::Two,0,{0,-by}};});return -w.wheel();};
        up(.02,.3);const double slow=up(.02,1);up(.05,.3);const double fast=up(.05,1);
        check(slow>2 && slow<20 && fast>2.5*slow && fast<90,"The wheel does not turn faster further away.");
        up(.15,.3);check(up(.15,1)<45,"The wheel turns too fast to read.");
        up(0,.3);check(std::abs(up(0,1))<.01,"The wheel turns on where it began.");
        up(-.03,.3);check(up(-.03,1)<-2,"Lower does not scroll down.");
        check(!w.count(D::Press,1) && !w.count(D::Press,2) && (w.pointer-was).length()<40,"The pointer moves while scrolling.");
    }
    // A fist moves without the pointer.
    {
        Theatre f;f.rest(1);
        f.play(.4,[](double s){return Pose{Shape::Point,Shape::Fist,eased(s/.15)};});
        const auto parked=f.pointer;f.path.clear();
        f.play(.8,[](double s){return Pose{Shape::Fist,Shape::Fist,0,{-.1*eased(s/.6),0}};});
        check(f.pilot.state()==Pilot::State::Resting && f.wander(parked)<6,"A fist moves the pointer.");
        check(!f.count(D::Press,1) && !f.count(D::Press,2),"A fist clicks.");
        f.play(.4,[](double s){return Pose{Shape::Fist,Shape::Point,eased(s/.15),{-.1,0}};});
        check(f.pilot.state()==Pilot::State::Moving && (f.pointer-parked).length()<60,"The pointer jumps after a fist.");
        // The mouse goes first, and the finger goes on from there.
        f.pointer={200,300};
        f.play(.3,[](double s){return Pose{.at={-.1+.05*s,0}};});
        check(f.pilot.state()==Pilot::State::Yielding && f.pointer.x==200 && f.pointer.y==300,"The finger fights with the mouse.");
        f.play(1.4,[](double s){return Pose{.at={-.085+.05*eased((s-.6)/.6),0}};});
        check(f.pilot.state()==Pilot::State::Moving && f.pointer.x>300 && f.pointer.x<1500,"The finger does not come back after the mouse.");
    }
    // Nobody steers with a fist, or with something in the hand.
    for (const auto shape:{Shape::Fist,Shape::Pinch,Shape::Ok}) {
        Theatre idle;
        idle.play(2,[=](double s){return Pose{shape,shape,0,{.1*std::sin(3*s),0}};});
        check(idle.path.empty() && idle.deeds.empty(),"A hand that does not point takes the pointer.");
    }
    // Every corner of two uneven screens can be reached, and nothing beyond.
    const std::vector<Area> two{{0,0,1920,1080},{1920,-200,2560,1440}};
    Theatre far(two);far.rest(1);
    for (const auto &[x,y]:{std::pair{.2,-.13},{-.22,.13},{.2,.13},{-.22,-.13}}) {
        far.play(1.2,[x=x,y=y](double s){const double k=eased(s/.5)*(1-eased((s-.7)/.45));return Pose{.at={x*k,y*k}};});
        for (const auto &p:far.path) check(two[0].has(p) || two[1].has(p),"The pointer left the screens.");
    }
    // A slow finger gets over to the next screen.
    Theatre edge(two);edge.fps=60;edge.shake=0;edge.pointer={1912,500};edge.rest(1);
    edge.play(5,[](double s){return Pose{.at={.005*s,0}};});
    check(edge.pointer.x>1925,"A slow finger sticks between two screens.");
    const auto [low,high]=std::minmax_element(far.path.begin(),far.path.end(),[](Point a,Point b){return a.x<b.x;});
    check(low->x<=1 && high->x>=1920+2560-3,"The far edges cannot be reached.");
}
// How exactly the picture tells where something went: a patch that moves in front of one that stays.
void moving() {
    constexpr int w=320,h=240;
    std::mt19937 rng(5);
    std::normal_distribution<double> noise(0,2.5);
    std::uniform_real_distribution<double> any(0,6.283);
    std::array<std::array<double,5>,24> waves{};
    for (auto &x:waves) x={any(rng)*.12-.35,any(rng)*.12-.35,any(rng),any(rng)*.12-.35,any(rng)};
    std::vector<std::uint8_t> a(size_t(w)*h),b(a.size()),colors(size_t(w)*h/2,128);
    const auto draw=[&](std::vector<std::uint8_t> &to,Point at) {
        for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
            const double u=x-160-at.x,v=y-120-at.y;
            const bool front=std::abs(u)<14 && std::abs(v)<34;
            double light=front?150:90;
            for (const auto &q:waves) light+=front?5*std::sin(q[0]*u+q[1]*v+q[2]):4*std::sin(q[3]*x+q[0]*y+q[4]);
            to[size_t(y)*w+x]=std::uint8_t(std::clamp(light+noise(rng),0.,255.));
        }
    };
    Picture p;p.layout=Picture::Layout::TwoPlanes;p.width=w;p.height=h;p.plane[1]=colors.data();p.stride[0]=p.stride[1]=w;p.place={0,0,1};
    const Point line[]{{160,92},{160,120},{160,148}};
    for (const auto by:{Point{0,0},Point{.4,-.3},Point{2.5,1.2},Point{-9,4}}) {
        Lens lens;
        draw(a,{});draw(b,by);
        p.plane[0]=a.data();lens.aim(p,{{160,120},200,0},224,{160,120},40);
        p.plane[0]=b.data();lens.aim(p,{{160,120},200,0},224,{160,120},40);
        const auto found=lens.shift(line,12,by+Point{.8,-.7});
        check(found && (found->by-by).length()<.2,"The picture does not tell where it went.");
    }
    std::fill(a.begin(),a.end(),std::uint8_t(120));
    Lens lens;p.plane[0]=a.data();
    lens.aim(p,{{160,120},200,0},224,{160,120},40);lens.aim(p,{{160,120},200,0},224,{160,120},40);
    const auto nothing=lens.shift(line,12,{3,0});
    check(!nothing || nothing->xx>1 || nothing->by.length()<4,"An empty wall tells where it went.");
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
    window.setObjectName("panel");window.resize(640,1240);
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
        void button(int n,bool down,bool) override {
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
    // FluxHandCheck --camera uses the real camera for ten seconds and says what
    // it gives, also while the window is busy. Nothing moves.
    if (app.arguments().value(1)=="--camera") {
        std::atomic<int> pictures{0};
        const auto open=[&]{return flux::CameraFeed::shared().watch({},&app,[&](const QVideoFrame &){++pictures;},[](flux::CameraFeed::State state,const QString &name){
            const char *names[]{"off","starting","running","denied","missing","busy"};
            std::printf("%s %s\n",names[int(state)],qPrintable(name));
        });};
        auto watch=open();
        QTimer::singleShot(6000,&app,[&]{
            const int before=pictures;
            std::this_thread::sleep_for(std::chrono::seconds(2));
            std::printf("%d pictures in two seconds with a busy window\n",pictures-before);
        });
        QTimer::singleShot(10000,&app,&QCoreApplication::quit);
        app.exec();
        std::printf("%d pictures\n",pictures.load());
        // Off and on again, also before it has begun.
        for (const int wait:{0,50,400,3000}) {
            watch.reset();QTimer::singleShot(200,&app,&QCoreApplication::quit);app.exec();
            const int before=pictures;
            watch=open();QTimer::singleShot(wait,&app,&QCoreApplication::quit);app.exec();
            std::printf("on for %d ms: %d pictures\n",wait,pictures-before);
        }
        return 0;
    }
    if (app.arguments().value(1)=="--play") {
        try {return play(app.arguments());} catch (const std::exception &e) {std::fprintf(stderr,"%s\n",e.what());return 1;}
    }
    try {
        loops();std::puts("engine ok");
        moving();std::puts("moving ok");
        steering();std::puts("steering ok");
        download();std::puts("download ok");
        page(app.arguments().value(1)=="--pictures"?app.arguments().value(2):QString());std::puts("page ok");
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr,"%s\n",e.what());
        return 1;
    }
}
