#include "pilot.h"
#include <algorithm>
#include <cmath>

namespace hand {
namespace {
// Measured on photos and webcam videos of some 250 people, see README.md.
constexpr double stretched=1.2,rolled=1; // Of Pose::reach.
constexpr double fisted=.62;             // Of Pose::curl.
constexpr double upright=6.8;            // Of Pose::palm. Below that the hand points at the camera.
constexpr double clearly=.8;             // Of Pose::sure. Below that the fingers are blurred.
// From 0 below `low` to 1 above `high`.
double ramp(double v,double low,double high) {
    const double t=std::clamp((v-low)/(high-low),0.,1.);
    return t*t*(3-2*t);
}
// How much of the way something goes in `dt` that needs `time` for most of it.
double share(double dt,double time) {return 1-std::exp(-dt/time);}
double dot(Point a,Point b) {return a.x*b.x+a.y*b.y;}
// From a point to the line between two others.
double gap(Point p,Point a,Point b) {
    const auto line=b-a,way=p-a;
    const double t=std::clamp(dot(way,line)/std::max(dot(line,line),1e-9),0.,1.);
    return (way-line*t).length();
}
double apart(const Space &a,const Space &b) {return std::sqrt((a.x-b.x)*(a.x-b.x)+(a.y-b.y)*(a.y-b.y)+(a.z-b.z)*(a.z-b.z));}
}
Point Area::inside(Point p) const {return {std::clamp(p.x,x,x+std::max(0.,width-1)),std::clamp(p.y,y,y+std::max(0.,height-1))};}
Pose Pose::of(const Hand &h) {
    Pose p;
    const double centimeters=100/std::max(h.scale,1e-6);
    const auto &a=h.at;
    const auto &s=h.shape;
    const auto thumb=[&](int finger){return gap(a[Thumb+Tip],a[finger+Tip-1],a[finger+Tip])*centimeters;};
    p.index=thumb(Index);p.middle=thumb(Middle);p.ring=thumb(Ring);
    const auto palm=a[Middle]-a[Wrist];
    p.palm=palm.length()*centimeters;
    p.up=-palm.y/std::max(palm.length(),1e-6);
    p.sure=h.sure;
    for (int i=0;i<4;++i) {const int root=Index+4*i;p.reach[i]=apart(s[Wrist],s[root+Tip])/std::max(apart(s[Wrist],s[root+1]),1e-9);}
    double length=0;
    for (int i=0;i<Tip;++i) length+=apart(s[Index+i],s[Index+i+1]);
    p.curl=apart(s[Index],s[Index+Tip])/std::max(length,1e-9);
    const auto &r=p.reach;
    p.first=r[0]>stretched;
    p.open=p.first && r[1]>1.15 && r[2]>1.15 && r[3]>1.1;
    p.two=p.first && r[1]>stretched && r[2]<1.08 && r[3]<1.15 && p.index>2.4;
    p.fist=r[0]<.95 && r[1]<.95 && r[2]<.95 && p.curl<fisted && p.palm>upright;
    return p;
}
void Motion::begin(Point where) {at=where;speed={};along=across={1e-6,0,1e-3};}
// A Kalman filter for each of the two directions. Its numbers come from what
// people do in webcam videos. It is nearly as good as any filter could be there.
void Motion::see(Point where,double dt,double calm) {
    const double fast=speed.length(),k=std::min(fast/.4,1.);
    const Point way=fast>.05?speed*(1/fast):Point{1,0},side{-way.y,way.x};
    const double slow=1.2*std::pow(.02,calm),push=slow+(2.5-slow)*k; // How hard it speeds up and slows down, in m/s2.
    const double shake=(.35+.4*calm+2.5*k)*1e-3;                     // How far off a picture is.
    at=at+speed*dt;
    speed=speed*std::exp(-dt*6*(1-k)); // A slow finger is about to stop.
    const auto off=where-at;
    const auto learn=[&](Doubt &d,Point u,double force) {
        const double f=force*force,e=dot(off,u);
        double a=d.at+2*dt*d.both+dt*dt*d.speed+f*dt*dt*dt*dt/4,b=d.both+dt*d.speed+f*dt*dt*dt/2,c=d.speed+f*dt*dt;
        // Further off than it should ever be, so it goes another way now.
        const double far=e*e/(9*(a+shake*shake));
        if (far>1) {a*=far;b*=far;c*=far;}
        const double g=a/(a+shake*shake),h=b/(a+shake*shake);
        at=at+u*(g*e);speed=speed+u*(h*e);
        d={(1-g)*a,(1-g)*b,c-h*b};
    };
    learn(along,way,push);learn(across,side,fast>.05?push*.7:push);
}
void Pilot::screens(std::vector<Area> all,double every) {
    std::erase_if(all,[](const Area &a){return a.width<1 || a.height<1;});
    areas=std::move(all);tick=std::clamp(every,.002,.02);
    // Two screens side by side need a longer way, but not twice as long.
    double left=1e18,right=-1e18,widest=0;
    for (const auto &a:areas) {left=std::min(left,a.x);right=std::max(right,a.x+a.width);widest=std::max(widest,a.width);}
    across=areas.empty()?1920:std::min(right-left,widest*1.4);
}
// Along the edge of the screen where nothing continues beyond it. Where the
// next screen begins higher or lower, the pointer slips over to it.
Point Pilot::confined(Point start,Point end) const {
    const Area *close=nullptr;
    double least=1e18;
    for (const auto &a:areas) {
        if (a.has(end)) return end;
        const double far=(a.inside(start)-start).length();
        if (far<least) {least=far;close=&a;}
    }
    if (!close) return end;
    const bool aside=end.x<close->x || end.x>close->x+close->width-1,over=end.y<close->y || end.y>close->y+close->height-1;
    for (const auto &a:areas) {
        const bool level=end.x>=a.x && end.x<=a.x+a.width-1,standing=end.y>=a.y && end.y<=a.y+a.height-1;
        if ((aside && level && a.y<close->y+close->height && close->y<a.y+a.height) || (over && standing && a.x<close->x+close->width && close->x<a.x+a.width)) return a.inside(end);
    }
    return close->inside(end);
}
// Where it shows, to half a pixel, and never beyond the last one of a screen.
Point Pilot::pixel(Point p) const {
    const Point round{std::round(p.x*2)/2,std::round(p.y*2)/2};
    for (const auto &a:areas) if (a.has(p)) return a.inside(round);
    return round;
}
void Pilot::stay(Point where) {
    goal=from=to=where;velocity=fromSpeed=toSpeed={};glideAt=glideEnd=0;
}
void Pilot::leave() {
    if (down==Finger::Index) waiting.push_back({Deed::Release,1});
    seenAt=-1;mood=State::Nobody;closing=down=Finger::None;dragging=held=strange=brief=false;
    openAt=poseSince=poseEnded=restSince=releasedAt=-1;heldUntil=0;wheel={};past.clear();yieldUntil=-1;
    stay(from); // Stops where it is.
}
void Pilot::see(double now,double taken,const std::optional<Hand> &hand,Point picture) {
    const double since=now-lookedAt;
    lookedAt=now;
    if (since>.004 && since<.2) pace+=(since-pace)*.08;
    // Of a blurred hand the model sees something, but mostly somewhere else.
    if (!hand || !(hand->scale>0) || hand->sure<.6) return lose(now);
    const auto pose=Pose::of(*hand);
    const auto here=hand->root,end=hand->tip-here;
    if (seenAt<0) {
        root=here;tip=end;scale=hand->scale;path=stillPath=place={};motion.begin({});lead=0;stretch=pose.reach[0];rightHand=hand->right>.5;
        seenAt=readySince=raisedAt=now;takenAt=taken;mood=State::Arriving;strange=false;
        return;
    }
    const double dt=std::max(taken-takenAt,.25*pace),far=(here-root).length()/std::max(scale,1.);
    const bool other=(hand->right>.5)!=rightHand && std::abs(hand->right-.5)>.3 && far>.05,again=dt>1.7*pace;
    // Another hand does not pull along what the first one holds.
    if (other) return leave();
    // No hand moves this fast, so the model was wrong for a moment. After a
    // break it may have come far, but then it has to look like one that steers.
    const double most=.07+(down==Finger::Index?1.5:2.5)*dt;
    const bool lost=far>most || (again && far>.1 && !(pose.sure>clearly && (pose.first || down!=Finger::None)));
    if (lost && !strange) {strange=true;return lose(now);}
    if (lost && down==Finger::Index) return leave();
    if (std::abs(hand->right-.5)>.3) rightHand=hand->right>.5;
    if (lost) {root=here;tip=end;}
    strange=false;seenAt=now;takenAt=taken;
    scale+=(hand->scale-scale)*share(dt,.3);
    move(dt,*hand,pose,picture,again);
    if (mood==State::Arriving) return arrive(now,pose);
    if (pose.up>-.2) raisedAt=now;
    if (now-raisedAt>.3) return leave(); // It went down to the desk.
    if (mood==State::Yielding) return;
    // Where the picture ends the model makes up the rest of the hand.
    const auto inside=[&](int from,int to){return std::all_of(hand->at.begin()+from,hand->at.begin()+to,[&](Point p){return p.x>=0 && p.y>=0 && p.x<=picture.x && p.y<=picture.y;});};
    past.push_back({taken,goal,place,pose,pose.sure>clearly && inside(Thumb,Middle+1),inside(Middle+1,Marks)});
    while (past.size()>2 && taken-past.front().at>.9) past.pop_front();
    fingers(now);
    aim(now);
}
void Pilot::lose(double now) {
    if (seenAt<0) return;
    // A fast hand is a blur, and often back in a moment.
    const double gone=now-seenAt;
    if (gone>.12) wheel={};
    if (gone>=(mood==State::Arriving?.15:.45)) leave();
}
// A hand steers once its first finger is up for a moment, so that nobody moves
// the pointer with a cup in the hand or while typing.
void Pilot::arrive(double now,const Pose &pose) {
    const bool sees=pose.first && pose.up>0,may=pose.palm<upright && pose.up>.3; // Perhaps it points at the camera.
    if (pose.sure<.7 || !(sees || may)) {readySince=now;return;}
    if (now-readySince<(sees && pose.up>.4?.1:.35)) return;
    mood=State::Moving;fresh=true;velocity={};
}
void Pilot::move(double dt,const Hand &hand,const Pose &pose,Point picture,bool found) {
    const double k=1/std::max(scale,1.);
    const auto here=hand.root,end=hand.tip-here;
    // The tip leads while its finger is stretched. A finger that bends or
    // straightens does so for a click, and one that points at the camera is
    // only guessed. There the hand below it goes on.
    const bool closes=!past.empty() && past.back().clear && pose.index<7.5 && (past.back().pose.index-pose.index)/dt>14; // The thumb comes.
    const double led=pose.sure>.65 && !closes?ramp(pose.reach[0],1.08,1.2)*(1-ramp(std::abs(pose.reach[0]-stretch),.05,.1)):0;
    if (pose.sure>.65) stretch+=(pose.reach[0]-stretch)*share(dt,.25);
    auto bend=(end-tip)*k;
    if (bend.length()>(found?.2:.05)) bend={}; // Not even a finger is as fast as that.
    auto step=(here-root)*k+bend*std::min(led,lead);
    if (!wish.mirrored) step.x=-step.x; // The camera looks at the person.
    place=place+(here-root)*k;
    root=here;tip=end;lead=led;path=path+step;
    const double calm=std::clamp(wish.calm,0.,1.);
    const auto was=stillPath;
    if (found) {motion.begin(path);stillPath=path;} // Where it went meanwhile, all at once.
    else {
        motion.see(path,dt,calm);
        // What still trembles is less than this, and moves nothing at all.
        const double slack=(.0004+.0016*calm)*(1-ramp(motion.speed.length(),.045,.13));
        const auto off=motion.at-stillPath;
        if (off.length()>slack) stillPath=stillPath+off*(1-slack/off.length());
    }
    const auto moved=stillPath-was;
    const double speed=found?moved.length()/dt:motion.speed.length();
    if (mood==State::Arriving || mood==State::Nobody) return;
    // Slow is fine work, fast is a long way.
    const double usual=across/std::clamp(wish.reach,.03,1.);
    const double gain=usual*(.28+.72*ramp(speed,.02,.14)+.7*ramp(speed,.3,.9));
    // The pointer gets to the edge of the screens before the hand gets to the
    // edge of the picture, wherever the hand started.
    double left=1e18,right=-1e18,top=1e18,bottom=-1e18;
    for (const auto &a:areas) {left=std::min(left,a.x);right=std::max(right,a.x+a.width);top=std::min(top,a.y);bottom=std::max(bottom,a.y+a.height);}
    const auto enough=[&](double by,double toLow,double toHigh,double roomLow,double roomHigh) {
        const double rest=by<0?toLow:toHigh,room=std::max((by<0?roomLow:roomHigh)*k,.01);
        return gain+std::max(0.,std::min(rest/room,1.8*usual)-gain)*ramp(speed,.08,.25);
    };
    const double side=.05*scale,over=.1*scale,under=.07*scale;
    const double before=here.x-side,beyond=picture.x-side-here.x;
    const Point by{moved.x*enough(moved.x,goal.x-left,right-goal.x,wish.mirrored?before:beyond,wish.mirrored?beyond:before),
                   moved.y*enough(moved.y,goal.y-top,bottom-goal.y,here.y-over,picture.y-under-here.y)};
    const auto last=velocity;
    velocity={};
    if (held) return;
    goal=confined(goal,goal+by);
    if (found) return;
    // The speed goes on until the next picture. Less while it slows down, so
    // that the pointer does not shoot past the end.
    velocity=motion.speed*(moved.length()>1e-9?by.length()/moved.length():0)*ramp(speed,.02,.08);
    const double fast=dot(last,last);
    if (fast>1) velocity=velocity*std::clamp(dot(velocity,last)/fast,0.,1.);
}
double Pilot::near() const {return 1.5+1.1*std::clamp(wish.touch,0.,1.);}
// Where the pointer was before the thumb and the finger came together or went
// apart. The hand jumps a little when they do, and a click belongs where people aimed.
Point Pilot::before(Finger finger,bool close) const {
    const double now=past.back().at;
    double most=past.back().gap(finger);
    for (const auto &p:past) if (p.clear && now-p.at<.35) most=close?std::max(most,p.gap(finger)):std::min(most,p.gap(finger));
    // A picture before the last one in which they were still as they had been.
    for (auto p=past.rbegin();p!=past.rend() && now-p->at<.35;++p) if (p->clear && (close?most-p->gap(finger):p->gap(finger)-most)<.4) return (p+1!=past.rend()?p+1:p)->pointer;
    return past.back().pointer;
}
Point Pilot::ago(double now,double time) const {
    for (auto p=past.rbegin();p!=past.rend();++p) if (now-p->at>=time) return p->pointer;
    return past.empty()?goal:past.front().pointer;
}
void Pilot::hold(double now,Point where,double longest) {
    held=true;heldPath=stillPath;heldUntil=now+longest;goal=where;velocity={};
}
// Whether the thumb touches this finger, as far as one picture can say.
bool Pilot::meets(Finger finger,const Past &p) const {
    const auto &q=p.pose;
    const auto up=[&](int i){return q.reach[i]>1.15;};
    if (!p.clear || p.gap(finger)>near()) return false;
    // When people point, the thumb rests on the middle finger, and when they
    // hold up two it rests on the ring finger. So the others have to be up.
    switch (finger) {
    case Finger::Index: return q.curl>fisted;
    case Finger::Middle: return wish.rightClick && p.whole && q.first && up(2) && up(3) && q.index>near()+1;
    case Finger::Ring: return wish.doubleClick && p.whole && q.first && up(1) && up(3) && q.index>near()+1 && q.middle>near()+1;
    default: return false;
    }
}
// How fast the hand itself moves, in meters a second.
double Pilot::hurry() const {
    const auto &now=past.back();
    for (auto p=past.rbegin();p!=past.rend();++p) if (now.at-p->at>.09 || p+1==past.rend()) return (now.place-p->place).length()/std::max(now.at-p->at,.03);
    return 0;
}
// Whether the finger came to the thumb and stopped there. A hand that turns to
// the camera also looks as if they met, one that becomes a fist does not stop,
// and one that comes into the picture may hold something.
bool Pilot::closed(Finger finger) const {
    const auto &now=past.back(),&last=past.size()>1?past[past.size()-2]:now;
    const auto up=[&](int i){return now.pose.reach[i]>1.15;};
    const bool sign=int(up(1))+up(2)+up(3)>1; // The others are up, so it can be nothing else.
    if (hurry()>(sign?.7:.35)) return false;
    if (!sign && now.pose.palm<7 && !(now.pose.palm>5.2 && now.pose.sure>.97 && hurry()<.12)) return false;
    if (last.clear && last.gap(finger)-now.gap(finger)>.8) return false; // Still on its way.
    if (last.clear && last.pose.curl-now.pose.curl>.08 && !sign) return false;
    for (auto p=past.rbegin();p!=past.rend() && now.at-p->at<.6;++p) {
        if (!p->clear) {if (sign || now.at-p->at>.12) continue;return false;}
        if (p->gap(finger)<near()+2.3) continue;
        return sign || (now.pose.palm>.85*p->pose.palm && p->pose.curl>.8 && (now.place-p->place).length()<.04);
    }
    return false;
}
void Pilot::press(double now,Finger finger) {
    if (!held) hold(now,before(finger,true),0);
    wheel={};poseSince=poseEnded=restSince=-1;
    // A second click right after the first one is meant for the same place.
    const bool again=finger==Finger::Index && brief && now-releasedAt<.35 && now-downAt<.65 && (goal-clicked).length()<across*.015;
    if (again) goal=clicked;
    paired=again;clicked=goal;heldPath=stillPath;
    closing=Finger::None;down=finger;downAt=seenDownAt=now;closest=past.back().gap(finger);openAt=-1;dragging=false;
    if (finger==Finger::Index) {waiting.push_back({Deed::Press,1,0,0,again});mood=State::Holding;return;}
    const int button=finger==Finger::Middle?2:1;
    waiting.push_back({Deed::Press,button});waiting.push_back({Deed::Release,button});
    if (finger==Finger::Ring) {waiting.push_back({Deed::Press,1,0,0,true});waiting.push_back({Deed::Release,1});}
    mood=State::Clicked;
}
void Pilot::release(double now) {
    if (down==Finger::Index) waiting.push_back({Deed::Release,1});
    brief=down==Finger::Index && !dragging && !paired && now-downAt<.5;
    hold(now,held?goal:before(down,false),.2);
    down=Finger::None;dragging=false;openAt=-1;releasedAt=now;mood=State::Moving;
}
void Pilot::whileDown(double now) {
    const auto &p=past.back();
    // A blur does not let go. But when the fingers cannot be seen well for
    // longer, a guess has to do, and in the end nothing stays pressed.
    if (p.clear) seenDownAt=now;
    else if (now-seenDownAt>2) return release(now);
    else if (now-seenDownAt<.4 || p.pose.sure<.65) return;
    // How far apart they seem while they touch depends on where the camera
    // looks from. They are open once most of the last three pictures say so.
    const double gap=p.gap(down),limit=std::max(near()+.9,closest+1.2);
    double middle=gap;
    if (past.size()>2) {
        const double a=past[past.size()-2].gap(down),b=past[past.size()-3].gap(down);
        middle=std::max(std::min(gap,a),std::min(std::max(gap,a),b));
    }
    if (gap<limit) closest+=(std::min(gap,near()+1.2)-closest)*share(std::min(p.at-(past.size()>1?past[past.size()-2].at:p.at),.1),1);
    // Those two are over with the click. When the other fingers go down, the
    // thumb lies where it touched, and that means nothing any more.
    if (down!=Finger::Index) {
        const auto up=[&](const Past &q){return q.pose.reach[3]>1.12 && q.pose.reach[down==Finger::Middle?2:1]>1.12;};
        if (!up(p) && past.size()>1 && !up(past[past.size()-2])) return release(now);
        if (held && now-downAt>.45) go();
    }
    if (middle>limit || gap>limit+2.5) return release(now);
    if (gap>limit) {if (openAt<0) {openAt=now;if (!held) hold(now,before(down,false),1);}}
    else if (openAt>=0) {openAt=-1;if (dragging) go();}
    // It only drags once the hand has clearly moved. Fingers that meet move it a little too.
    if (openAt<0 && down==Finger::Index && !dragging && (stillPath-heldPath).length()>(now-downAt<.15?.012:.006)) {dragging=true;go();}
}
// A fist, or any hand without a stretched first finger, moves nothing. While
// it points at the camera nobody can tell, so then it goes on.
bool Pilot::rest(double now,const Pose &pose) {
    const bool rests=pose.sure>clearly && pose.palm>upright && pose.reach[0]<(mood==State::Resting?1.12:rolled) && (pose.curl<fisted || pose.index>near()+1.5);
    if (mood==State::Resting) {
        if (rests) poseEnded=-1;else if (poseEnded<0) poseEnded=now;
        if (poseEnded<0 || now-poseEnded<.05) return true;
        mood=State::Moving;poseEnded=restSince=-1;hold(now,goal,.05);
        return false;
    }
    if (!rests) {restSince=-1;return false;}
    if (restSince<0) restSince=now;
    if (now-restSince<.15) return false;
    if (!held) hold(now,ago(now,.2),0);
    mood=State::Resting;closing=Finger::None;poseEnded=-1;
    return true;
}
// Two fingers up are like a stick: the further from where they came up, the faster it turns.
bool Pilot::wheels(double now,const Pose &pose) {
    if (mood==State::Scrolling) {
        // It takes less to go on than to begin, and nobody can tell while the hand points at the camera.
        const bool on=pose.two || pose.sure<clearly || pose.palm<5.5 || (pose.reach[0]>1.08 && pose.reach[1]>1.08 && pose.reach[2]<1.18);
        if (on) poseEnded=-1;else if (poseEnded<0) poseEnded=now;
        const auto way=stillPath-wheelFrom;
        const auto turns=[&](double by){const double far=std::max(0.,std::abs(by)-.007);return (by<0?-1:1)*std::min(350*far+12000*far*far,40.);};
        const bool aside=std::abs(way.x)>1.8*std::abs(way.y) && std::abs(way.x)>.012;
        wheel=aside?Point{turns(way.x),0}:Point{0,turns(way.y)*(wish.reversed?-1:1)};
        if (poseEnded<0 || now-poseEnded<.09) return true;
        mood=State::Moving;wheel={};poseEnded=poseSince=-1;hold(now,goal,.12);
        return false;
    }
    if (!wish.scroll || !pose.two || pose.sure<clearly) {poseSince=-1;return false;}
    if (poseSince<0) poseSince=now;
    if (now-poseSince<.08) return false;
    hold(now,held?goal:ago(now,.15),0);
    mood=State::Scrolling;wheelFrom=stillPath;closing=Finger::None;poseEnded=-1;
    return true;
}
void Pilot::fingers(double now) {
    const auto &p=past.back();
    if (down!=Finger::None) return whileDown(now);
    const auto &last=past.size()>1?past[past.size()-2]:p;
    const double dt=std::max(p.at-last.at,.001);
    // Two pictures have to agree, unless they come slowly.
    for (const auto finger:{Finger::Index,Finger::Middle,Finger::Ring}) if (meets(finger,p) && closed(finger) && (meets(finger,last) || dt>.055)) return press(now,finger);
    if (rest(now,p.pose) || wheels(now,p.pose)) return;
    // The pointer waits as soon as they are on their way to each other.
    if (closing==Finger::None && p.clear && last.clear) for (const auto finger:{Finger::Index,Finger::Middle,Finger::Ring}) {
        const auto &q=p.pose;
        if (finger!=Finger::Index && !(q.first && q.reach[3]>1.15 && q.reach[finger==Finger::Middle?2:1]>1.15)) continue;
        if (p.gap(finger)>near()+3 || (last.gap(finger)-p.gap(finger))/dt<18 || q.palm<.9*last.pose.palm || q.palm<upright) continue;
        closing=finger;closingAt=now;closest=p.gap(finger);
        if (!held) hold(now,before(finger,true),.25);
        break;
    }
    if (closing!=Finger::None && closingAt<now) {
        closest=std::min(closest,p.gap(closing));
        if (p.gap(closing)>closest+.6 || now-closingAt>.25) closing=Finger::None; // They did not mean it.
    }
    if (held && closing==Finger::None && (now>=heldUntil || (stillPath-heldPath).length()>.008)) go();
}
// Plans the way to where the pointer should be when the next picture comes.
void Pilot::aim(double now) {
    if (fresh) return;
    const auto at=shown(now),going=shownSpeed(now);
    const double time=std::clamp(pace,.008,.1);
    from=at;fromSpeed=going;glideAt=now;glideEnd=now+time;
    to=confined(goal,goal+velocity*time);toSpeed=velocity;
    // No faster at the end than the way allows, or it would swing.
    const double most=1.5*(to-from).length()/time,end=toSpeed.length(),start=fromSpeed.length();
    if (end>most) toSpeed=toSpeed*(end>0?most/end:0);
    if (start>2*most) fromSpeed=fromSpeed*(2*most/start);
}
// A picture that comes late does not stop it at once.
constexpr double coast=.6;
Point Pilot::shown(double now) const {
    const double t=glideEnd-glideAt;
    if (t<=0) return to;
    if (now>=glideEnd) return to+toSpeed*(coast*t*(1-std::exp((glideEnd-now)/(coast*t))));
    const double u=std::clamp((now-glideAt)/t,0.,1.),v=u*u,w=v*u;
    return from*(2*w-3*v+1)+fromSpeed*((w-2*v+u)*t)+to*(3*v-2*w)+toSpeed*((w-v)*t);
}
Point Pilot::shownSpeed(double now) const {
    const double t=glideEnd-glideAt;
    if (t<=0) return {};
    if (now>=glideEnd) return toSpeed*std::exp((glideEnd-now)/(coast*t));
    const double u=std::clamp((now-glideAt)/t,0.,1.),v=u*u;
    return (from*(6*v-6*u)+to*(6*u-6*v))*(1/t)+fromSpeed*(3*v-4*u+1)+toSpeed*(3*v-2*u);
}
Pilot::Turn Pilot::turn(double now,Point real) {
    Turn t;
    t.next=now+3600;
    const double dt=turnedAt<0?0:std::clamp(now-turnedAt,0.,.05);
    turnedAt=now;
    const bool active=mood!=State::Nobody && mood!=State::Arriving;
    if (fresh) {fresh=false;stay(real);set=lastReal=real;known=true;sets.clear();}
    if (active) {
        // The mouse goes first. What we did ourselves shows with a small delay.
        std::erase_if(sets,[&](const auto &s){return now-s.first>.3 && s.second.x!=set.x;});
        const auto close=[&](Point p){return std::abs(p.x-real.x)<=3 && std::abs(p.y-real.y)<=3;};
        const bool ours=!known || close(lastReal) || close(set) || std::any_of(sets.begin(),sets.end(),[&](const auto &s){return close(s.second);});
        if (!ours) {
            if (down==Finger::Index) waiting.push_back({Deed::Release,1});
            down=closing=Finger::None;dragging=held=false;wheel={};poseSince=poseEnded=restSince=-1;
            yieldUntil=now+.6;mood=State::Yielding;
        }
        if (mood==State::Yielding) {
            stay(real);set=real;sets.clear();past.clear();
            if (now>=yieldUntil) mood=State::Moving;
        }
    }
    lastReal=real;known=true;
    if (active && mood!=State::Yielding) {
        // Nothing may still be on its way when a button goes down.
        if (!waiting.empty()) {from=to=goal;fromSpeed=toSpeed={};glideEnd=glideAt=now;}
        const auto at=confined(goal,shown(now));
        if (std::abs(at.x-set.x)>=.5 || std::abs(at.y-set.y)>=.5) {
            set=pixel(at);
            t.move=set;sets.push_back({now,set});
        }
        if (now<glideEnd+(toSpeed.length()>20?.1:0)) t.next=now+tick;
    }
    t.deeds=std::move(waiting);waiting.clear();
    if (mood==State::Scrolling && (wheel.x!=0 || wheel.y!=0)) {
        t.deeds.push_back({Deed::Wheel,0,wheel.x*dt,wheel.y*dt});
        t.next=now+tick;
    }
    return t;
}
}
