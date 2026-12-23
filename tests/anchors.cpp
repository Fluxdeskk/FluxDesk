// The tracker behind anchored camera guidance, on its own: a synthetic textured
// scene filmed by a camera that moves, turns and zooms with known amounts and
// sensor noise, an object that gets covered and uncovered, plain walls, late
// marks and the limits. Prints accuracy and time per frame.
#include "anchors.h"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <numbers>
#include <random>
#include <vector>

using flux::AnchorTracker;
using State=AnchorTracker::State;
namespace {
constexpr double pi=std::numbers::pi;
constexpr int width=480,height=270; // what FluxDesk sends and follows
int failures=0;
void expect(bool ok,const char *what) {
    if (!ok) {std::printf("FAILED: %s\n",what);++failures;}
}
// std::mt19937 is the same everywhere. The standard distributions are not.
struct Random {
    std::mt19937 engine;
    explicit Random(unsigned seed) : engine(seed) {}
    double uniform() {return (double(engine())+.5)/4294967296.0;}
    double uniform(double a,double b) {return a+(b-a)*uniform();}
    double gauss() {const double u=uniform(),v=uniform();return std::sqrt(-2*std::log(u))*std::cos(2*pi*v);}
};
struct Point {double x=0,y=0;};
// A wide scene of shapes with many corners. Parts can be plain.
struct Scene {
    int w=1600,h=1200;
    std::vector<float> px;
    explicit Scene(unsigned seed) : px(std::size_t(w)*h,128.f) {
        Random r(seed);
        for (int i=0;i<2600;++i) {
            const double x=r.uniform(0,w),y=r.uniform(0,h),size=r.uniform(4,26),level=r.uniform(20,235);
            const bool disc=r.uniform()<.4;
            for (int yy=std::max(0,int(y-size));yy<std::min(h,int(y+size)+1);++yy)
                for (int xx=std::max(0,int(x-size));xx<std::min(w,int(x+size)+1);++xx)
                    if (!disc || std::hypot(xx-x,yy-y)<=size) px[std::size_t(yy)*w+xx]=float(level);
        }
        smooth();
    }
    void smooth() {
        auto copy=px;
        for (int y=1;y<h-1;++y) for (int x=1;x<w-1;++x) {
            float s=0;
            for (int j=-1;j<=1;++j) for (int i=-1;i<=1;++i) s+=copy[std::size_t(y+j)*w+x+i];
            px[std::size_t(y)*w+x]=s/9;
        }
    }
    // Identical keys in rows, as on a keyboard, where several places match.
    void keys(int x0,int y0,int x1,int y1) {
        flat(x0,y0,x1,y1,55);
        for (int y=y0+4;y+32<y1;y+=38) for (int x=x0+4;x+32<x1;x+=38) {
            flat(x,y,x+32,y+32,205);
            flat(x+5,y+5,x+27,y+25,150);
            flat(x+13,y+12,x+19,y+16,40);
        }
        smooth();
    }
    void flat(double x0,double y0,double x1,double y1,float level) {
        for (int y=int(y0);y<int(y1);++y) for (int x=int(x0);x<int(x1);++x) px[std::size_t(y)*w+x]=level;
    }
    float at(double x,double y) const {
        x=std::clamp(x,0.,w-1.001);y=std::clamp(y,0.,h-1.001);
        const int ix=int(x),iy=int(y);
        const double fx=x-ix,fy=y-iy;
        const float *r=px.data()+std::size_t(iy)*w+ix;
        return float((r[0]*(1-fx)+r[1]*fx)*(1-fy)+(r[w]*(1-fx)+r[w+1]*fx)*fy);
    }
};
// Where the camera looks in the scene: the scene point in the middle of the
// frame, the zoom and the turn.
struct Camera {
    double cx=800,cy=600,scale=1,angle=0;
    Point toFrame(Point s) const {
        const double dx=s.x-cx,dy=s.y-cy,c=std::cos(angle),n=std::sin(angle);
        return {width/2.+scale*(c*dx-n*dy),height/2.+scale*(n*dx+c*dy)};
    }
    Point toScene(Point f) const {
        const double dx=(f.x-width/2.)/scale,dy=(f.y-height/2.)/scale,c=std::cos(angle),n=std::sin(angle);
        return {cx+c*dx+n*dy,cy-n*dx+c*dy};
    }
};
struct Cover {double x0=0,y0=0,x1=0,y1=0;float level=-1;};
std::vector<std::uint8_t> film(const Scene &scene,const Camera &k,Random &r,double noise,const Cover &cover={}) {
    std::vector<std::uint8_t> frame(std::size_t(width)*height);
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        double v;
        if (cover.level>=0 && x>=cover.x0 && x<cover.x1 && y>=cover.y0 && y<cover.y1) v=cover.level;
        else {const auto s=k.toScene({double(x),double(y)});v=scene.at(s.x,s.y);}
        if (noise>0) v+=noise*r.gauss();
        frame[std::size_t(y)*width+x]=std::uint8_t(std::clamp(std::lround(v),0L,255L));
    }
    return frame;
}
const AnchorTracker::Pose *pose(const std::vector<AnchorTracker::Pose> &all,int id) {
    for (const auto &p:all) if (p.id==id) return &p;
    return nullptr;
}
// Where a point of a mark goes: anchor + scale·R(angle)·(point − anchor as placed).
Point carry(const AnchorTracker::Pose &p,Point anchor,Point point) {
    const double dx=point.x-anchor.x,dy=point.y-anchor.y,c=std::cos(p.angle),n=std::sin(p.angle);
    return {p.x+p.scale*(c*dx-n*dy),p.y+p.scale*(n*dx+c*dy)};
}
double distance(Point a,Point b) {return std::hypot(a.x-b.x,a.y-b.y);}
struct Stats {
    double sum=0,most=0;int count=0,lost=0;
    void add(double e) {sum+=e;most=std::max(most,e);++count;}
    double mean() const {return count?sum/count:0;}
};
// Processor time per frame, so that a busy computer does not count.
std::vector<double> times;

// Marks placed on frame 5 must stay on their scene points for 150 frames.
void motion(const char *name,unsigned seed,double noise,double limit,Camera (*path)(int)) {
    Scene scene(seed);
    Random r(seed*7+1);
    AnchorTracker tracker;
    const Point spots[]={{180,110},{300,150},{240,100},{205,175},{330,95},{150,160},{270,190},{240,135}};
    constexpr int marks=8,placedAt=5,frames=155;
    Point scenePoint[marks],sceneTail[marks],anchor[marks],tail[marks];
    Stats center,end;
    for (int f=0;f<frames;++f) {
        const auto k=path(f);
        const auto frame=film(scene,k,r,noise);
        const auto start=std::clock();
        tracker.push(frame.data(),width,height,width,std::uint16_t(f));
        times.push_back(double(std::clock()-start)*1000/CLOCKS_PER_SEC);
        if (f==placedAt) for (int i=0;i<marks;++i) {
            anchor[i]=spots[i];tail[i]={spots[i].x+30,spots[i].y-22};
            scenePoint[i]=k.toScene(anchor[i]);sceneTail[i]=k.toScene(tail[i]);
            expect(tracker.add(i+1,std::uint16_t(f),float(anchor[i].x),float(anchor[i].y),
                float(anchor[i].x-32),float(anchor[i].y-32),float(anchor[i].x+32),float(anchor[i].y+32)),"a mark was refused");
        }
        if (f<=placedAt) continue;
        const auto all=tracker.poses();
        for (int i=0;i<marks;++i) {
            const auto *p=pose(all,i+1);
            if (!p || p->state!=State::Following) {++center.lost;continue;}
            center.add(distance({p->x,p->y},k.toFrame(scenePoint[i])));
            end.add(distance(carry(*p,anchor[i],tail[i]),k.toFrame(sceneTail[i])));
        }
    }
    std::printf("%-22s anchor error mean %.2f px, max %.2f px; 37 px away mean %.2f px, max %.2f px; lost %d of %d\n",
        name,center.mean(),center.most,end.mean(),end.most,center.lost,center.count+center.lost);
    expect(!center.lost,"a mark was lost while in plain view");
    expect(center.most<=limit && end.most<=limit+1.5,"a mark left its object");
}
Camera still(int) {return {};}
Camera pan(int f) {return {800+90*std::sin(2*pi*f/90),600+45*std::sin(2*pi*f/70),1,0};}
Camera fast(int f) {return {800+70*std::sin(2*pi*f/28),600+25*std::sin(2*pi*f/36),1,0};}
Camera turn(int f) {return {800,600,1,.012*f};}
Camera zoom(int f) {return {800,600,std::exp(.38*std::sin(2*pi*f/140)),0};}
Camera everything(int f) {
    return {800+70*std::sin(2*pi*f/110),600+35*std::sin(2*pi*f/80),std::exp(.3*std::sin(2*pi*f/130)),.5*std::sin(2*pi*f/150)};
}

// A hand covers the object and moves away again.
void occlusion(bool textured) {
    Scene scene(11);
    Random r(5);
    AnchorTracker tracker;
    const Point at{240,135};
    Point scenePoint{};
    int lostAt=-1,backAt=-1;
    bool wrong=false;
    Stats after;
    for (int f=0;f<110;++f) {
        Camera k{800+1.5*std::sin(f*.3),600+std::cos(f*.4),1,0};
        Cover cover;
        // It slides in over three frames, stays for twenty and leaves at once.
        if (f>=40 && f<63) {
            const double reach=std::min(1.,(f-39)/3.);
            cover={175,60,175+130*reach,210,textured?-1.f:80.f};
        }
        auto frame=film(scene,k,r,3,cover);
        if (textured && f>=40 && f<63) {
            // Another part of the scene, as on a patterned sleeve.
            Camera elsewhere=k;elsewhere.cx+=420;elsewhere.cy-=260;
            const auto other=film(scene,elsewhere,r,3);
            for (int y=int(cover.y0);y<int(cover.y1);++y) for (int x=int(cover.x0);x<int(cover.x1);++x)
                frame[std::size_t(y)*width+x]=other[std::size_t(y)*width+x];
        }
        tracker.push(frame.data(),width,height,width,std::uint16_t(f));
        if (f==10) {
            scenePoint=k.toScene(at);
            expect(tracker.add(1,std::uint16_t(f),float(at.x),float(at.y),float(at.x-32),float(at.y-32),float(at.x+32),float(at.y+32)),"occlusion mark refused");
        }
        if (f<=10) continue;
        const auto p=tracker.poses().front();
        const double error=distance({p.x,p.y},k.toFrame(scenePoint));
        if (p.state==State::Following && error>4) wrong=true;
        if (f>=40 && f<63 && p.state==State::Lost && lostAt<0) lostAt=f;
        if (f>=63 && p.state==State::Following && backAt<0) backAt=f;
        if (backAt>=0 && p.state==State::Following) after.add(error);
    }
    std::printf("occlusion (%s): lost at frame %d (covered from 40), found again at frame %d (uncovered at 63), error afterwards mean %.2f px, max %.2f px\n",
        textured?"patterned":"plain",lostAt,backAt,after.mean(),after.most);
    expect(lostAt>=40 && lostAt<=46,"a covered mark was not reported lost");
    expect(!wrong,"a mark was shown on something else");
    expect(backAt>=63 && backAt<=68,"an uncovered mark did not come back");
    expect(after.count>=35 && after.most<=3,"a recovered mark is off its object");
}
// The view moves far while the object is covered. The mark must stay lost
// instead of jumping onto something that looks a little alike.
void movedWhileHidden() {
    Scene scene(23);
    Random r(9);
    AnchorTracker tracker;
    bool shownWrong=false;
    for (int f=0;f<90;++f) {
        Camera k{f<40?800.:1010.,600,1,0};
        Cover cover;
        if (f>=30 && f<40) cover={170,60,310,210,90};
        const auto frame=film(scene,k,r,3,cover);
        tracker.push(frame.data(),width,height,width,std::uint16_t(f));
        if (f==5) tracker.add(1,5,240,135,208,103,272,167);
        if (f>=40 && tracker.poses().front().state==State::Following) shownWrong=true;
    }
    expect(!shownWrong,"a lost mark reappeared on another object");
}
// Marks leave the frame and come back. Out of view they are lost. Back in view
// they are found again or stay lost, but never land on something else.
void outOfView() {
    Scene scene(13);
    Random r(17);
    AnchorTracker tracker;
    const Point spots[]={{180,110},{300,150},{240,100},{205,175},{330,95},{150,160},{270,190},{240,135}};
    Point scenePoint[8];
    int wrong=0,shownOutside=0,back=0,left=0;
    bool gone[8]{};
    for (int f=0;f<160;++f) {
        const Camera k{800+150*std::sin(2*pi*f/60),600+20*std::sin(2*pi*f/45),1,0};
        const auto frame=film(scene,k,r,3);
        tracker.push(frame.data(),width,height,width,std::uint16_t(f));
        if (f==5) for (int i=0;i<8;++i) {
            scenePoint[i]=k.toScene(spots[i]);
            tracker.add(i+1,5,float(spots[i].x),float(spots[i].y),float(spots[i].x-32),float(spots[i].y-32),float(spots[i].x+32),float(spots[i].y+32));
        }
        if (f<=5) continue;
        const auto all=tracker.poses();
        for (int i=0;i<8;++i) {
            const auto *p=pose(all,i+1);
            const auto truth=k.toFrame(scenePoint[i]);
            const bool outside=truth.x<-8 || truth.x>width+8;
            if (outside && !gone[i]) {gone[i]=true;++left;}
            if (p->state!=State::Following) continue;
            if (distance({p->x,p->y},truth)>3) ++wrong;
            if (outside) ++shownOutside;
            if (gone[i]) {gone[i]=false;++back;}
        }
    }
    std::printf("out of view: %d times a mark left the frame, %d times it was found again, %d frames off its object\n",left,back,wrong);
    expect(left>=4,"the camera did not move marks out of view");
    expect(!wrong && !shownOutside,"a mark was shown off its object");
}
// Keys look alike. A covered key may come back only on the right key.
void keyboard() {
    Scene scene(19);
    scene.keys(300,250,1300,950);
    Random r(21);
    AnchorTracker tracker;
    Point scenePoint{};
    int wrong=0,lostAt=-1,backAt=-1;
    for (int f=0;f<100;++f) {
        const Camera k{800+40*std::sin(2*pi*f/50),600+10*std::sin(2*pi*f/35),1,0};
        Cover cover;
        if (f>=30 && f<46) cover={160,50,330,220,70};
        const auto frame=film(scene,k,r,3,cover);
        tracker.push(frame.data(),width,height,width,std::uint16_t(f));
        if (f==5) {
            scenePoint=k.toScene({245,135});
            expect(tracker.add(1,5,245,135,213,103,277,167),"a mark on a key was refused");
        }
        if (f<=5) continue;
        const auto p=tracker.poses().front();
        if (p.state==State::Following && distance({p.x,p.y},k.toFrame(scenePoint))>3) ++wrong;
        if (f>=30 && p.state==State::Lost && lostAt<0) lostAt=f;
        if (f>=46 && p.state==State::Following && backAt<0) backAt=f;
    }
    std::printf("keys: lost at frame %d (covered at 30), %s, %d frames off its key\n",lostAt,
        backAt<0?"stayed lost because several keys match":"found again",wrong);
    expect(lostAt>=30 && lostAt<=35 && !wrong,"a mark moved to another key");
}
// Nothing to follow on a plain wall, which the other side has to be told.
void plainWall() {
    Scene scene(31);
    scene.flat(600,450,1000,750,140);
    Random r(3);
    AnchorTracker tracker;
    const auto frame=film(scene,{},r,2);
    tracker.push(frame.data(),width,height,width,0);
    expect(tracker.add(4,0,240,135,200,95,280,175) && tracker.poses().front().state==State::Bare,"a plain wall was followed");
}
// A mark refers to the frame the helper saw several frames ago.
void lateMark() {
    Scene scene(41);
    Random r(4);
    AnchorTracker tracker;
    Camera k;
    Point scenePoint{};
    for (int f=0;f<12;++f) {
        k={800+6.*f,600-3.*f,1,0};
        const auto frame=film(scene,k,r,2);
        tracker.push(frame.data(),width,height,width,std::uint16_t(1000+f));
        if (f==4) scenePoint=k.toScene({240,135});
    }
    expect(tracker.add(2,1004,240,135,208,103,272,167),"a late mark was refused");
    const auto p=tracker.poses().front();
    const double error=distance({p.x,p.y},k.toFrame(scenePoint));
    std::printf("late mark: placed on a frame 7 frames old, %.2f px from its object in the newest\n",error);
    expect(p.state==State::Following && error<=2,"a late mark landed off its object");
}
void limits() {
    Scene scene(51);
    Random r(2);
    AnchorTracker tracker;
    expect(!tracker.add(1,0,100,100,90,90,110,110),"a mark without frames was accepted");
    const auto frame=film(scene,{},r,2);
    tracker.push(frame.data(),width,height,width,7);
    for (int i=1;i<=AnchorTracker::maxAnchors;++i)
        expect(tracker.add(i,7,float(52*i),120,float(52*i-20),100,float(52*i+20),140),"a mark within the limit was refused");
    expect(!tracker.add(99,7,200,100,180,80,220,120),"more marks than allowed");
    expect(tracker.add(3,7,250,200,230,180,270,220) && tracker.poses().size()==AnchorTracker::maxAnchors,"replacing a mark");
    tracker.remove(3);
    const float nan=std::nanf("");
    expect(!tracker.add(0,7,200,100,180,80,220,120) && !tracker.add(-5,7,200,100,180,80,220,120),"a mark without a valid id");
    expect(!tracker.add(20,7,nan,100,180,80,220,120) && !tracker.add(20,7,200,100,nan,80,220,120),"a mark at no number");
    expect(!tracker.add(20,7,-1,100,0,80,20,120) && !tracker.add(20,7,480,100,460,80,480,120) &&
           !tracker.add(20,7,100,270,80,250,120,270),"a mark outside the frame");
    expect(tracker.add(20,7,240,135,-1e30f,-1e30f,1e30f,1e30f),"a huge region is limited, not refused");
    const auto count=tracker.poses().size();
    tracker.push(nullptr,width,height,width,8);
    tracker.push(frame.data(),8,8,8,8);
    tracker.push(frame.data(),width,height,width-1,8);
    tracker.push(frame.data(),4096,1,4096,8);
    expect(tracker.poses().size()==count,"bad frames changed the marks");
    const auto half=film(scene,{},r,2);
    tracker.push(half.data(),240,height,width,9);
    bool following=false;
    for (const auto &p:tracker.poses()) following|=p.state==State::Following;
    expect(!following,"marks survived a new frame size");
    tracker.clear();
    expect(tracker.poses().empty() && !tracker.add(1,9,100,100,90,90,110,110),"clearing kept marks or frames");
}
}

int main() {
    motion("still camera",1,3,2,&still);
    motion("pan",2,3,3,&pan);
    motion("fast pan (16 px/frame)",3,3,3,&fast);
    motion("turn (0.7 deg/frame)",4,3,3,&turn);
    motion("zoom 0.68 to 1.46",5,3,3,&zoom);
    motion("pan, turn, zoom, noise",6,5,3.5,&everything);
    occlusion(false);
    occlusion(true);
    movedWhileHidden();
    outOfView();
    keyboard();
    plainWall();
    lateMark();
    limits();
    std::sort(times.begin(),times.end());
    if (!times.empty()) {
        double sum=0;
        for (double t:times) sum+=t;
        const double mean=sum/double(times.size()),p95=times[times.size()*95/100];
        std::printf("processor time per 480x270 frame with 8 marks: mean %.2f ms, 95%% %.2f ms, max %.2f ms (a frame every 125 ms)\n",
            mean,p95,times.back());
        expect(mean<15 && p95<40,"tracking is too slow for 8 fps");
    }
    if (failures) {std::printf("%d failures\n",failures);return 1;}
    std::printf("Anchor tracking passed\n");
    return 0;
}
