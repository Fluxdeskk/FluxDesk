#include "pilot.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace hand {
namespace {
constexpr double pi=std::numbers::pi;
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
Space between(const Space &a,const Space &b) {return {b.x-a.x,b.y-a.y,b.z-a.z};}
double size(const Space &a) {return std::sqrt(a.x*a.x+a.y*a.y+a.z*a.z);}
// From 1 for a straight finger to -1 for one that points back.
double straight(const Hand &h,int finger) {
    const auto a=between(h.shape[finger],h.shape[finger+1]),b=between(h.shape[finger+2],h.shape[finger+3]);
    return (a.x*b.x+a.y*b.y+a.z*b.z)/std::max(size(a)*size(b),1e-9);
}
}
Point Area::inside(Point p) const {return {std::clamp(p.x,x,x+std::max(0.,width-1)),std::clamp(p.y,y,y+std::max(0.,height-1))};}
Pose Pose::of(const Hand &h) {
    Pose p;
    const double centimeters=100/std::max(h.scale,1e-6);
    const auto &a=h.at;
    p.index=gap(a[Thumb+Tip],a[Index+Tip-1],a[Index+Tip])*centimeters;
    p.middle=gap(a[Thumb+Tip],a[Middle+Tip-1],a[Middle+Tip])*centimeters;
    const auto palm=a[Middle]-a[Wrist],first=a[Index]-a[Wrist],last=a[Little]-a[Wrist];
    p.up=-palm.y/std::max(palm.length(),1e-6);
    p.wide=(a[Index]-a[Little]).length()*centimeters;
    // A right hand that shows its palm has the index finger on the right side of the picture.
    p.palm=(first.x*last.y-first.y*last.x<0)==(h.right>.5);
    const double index=straight(h,Index),middle=straight(h,Middle),ring=straight(h,Ring),little=straight(h,Little);
    // A finger that touches the thumb is bent, but its tip stays away from its
    // root by three quarters of its length or more. In a fist it is two thirds at most.
    const auto out=[&](int finger) {
        double length=0;
        for (int i=0;i<Tip;++i) length+=size(between(h.shape[finger+i],h.shape[finger+i+1]));
        return size(between(h.shape[finger],h.shape[finger+Tip]))>.7*length;
    };
    p.indexOut=out(Index);p.middleOut=out(Middle);
    p.fist=middle<0 && ring<0 && !p.indexOut;
    p.one=index>.2 && middle<0 && ring<0 && p.indexOut && p.index>4;
    p.two=index>0 && middle>.4 && ring<-.1 && little<.4 && p.index>3.5 && p.middle>3;
    p.open=index>0 && middle>.3 && ring>.3 && p.index>3;
    return p;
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
    const Area *near=nullptr;
    double least=1e18;
    for (const auto &a:areas) {
        if (a.has(end)) return end;
        const double far=(a.inside(start)-start).length();
        if (far<least) {least=far;near=&a;}
    }
    if (!near) return end;
    const bool aside=end.x<near->x || end.x>near->x+near->width-1,over=end.y<near->y || end.y>near->y+near->height-1;
    for (const auto &a:areas) {
        const bool level=end.x>=a.x && end.x<=a.x+a.width-1,upright=end.y>=a.y && end.y<=a.y+a.height-1;
        if ((aside && level && a.y<near->y+near->height && near->y<a.y+a.height) || (over && upright && a.x<near->x+near->width && near->x<a.x+a.width)) return a.inside(end);
    }
    return near->inside(end);
}
void Pilot::stay(Point where) {
    goal=from=to=where;velocity=fromSpeed=toSpeed={};glideAt=glideEnd=0;
}
void Pilot::leave() {
    if (down==Finger::Index) waiting.push_back({Deed::Release,1});
    seenAt=-1;mood=State::Nobody;closing=down=Finger::None;dragging=held=false;
    openAt=poseSince=poseEnded=-1;holdUntil=0;wheel={};past.clear();yieldUntil=-1;
    glideEnd=glideAt;to=from; // Stops where it is.
}
void Pilot::see(double now,const std::optional<Hand> &hand,Point picture) {
    const double since=now-lookedAt;
    lookedAt=now;
    if (since>.004 && since<.2) pace+=(since-pace)*.08;
    if (!hand || !(hand->scale>0)) return lose(now);
    const auto pose=Pose::of(*hand);
    Point here;
    for (const int finger:{Index,Middle,Ring,Little}) here=here+hand->at[finger]*.25;
    if (seenAt<0) {
        root=here;scale=hand->scale;path=calmPath=rate={};speed=0;rightHand=hand->right>.5;
        seenAt=readySince=raisedAt=now;mood=State::Arriving;
        return;
    }
    const double dt=std::max(now-seenAt,.001);
    seenAt=now;
    // No hand moves this fast. It was found again elsewhere, or it is another
    // one, which must not pull along what the first one holds.
    const double far=(here-root).length()/std::max(scale,1.);
    const bool other=(hand->right>.5)!=rightHand && far>.05;
    if (other || far>.08+4*dt) {
        if (other || down==Finger::Index) {
            leave();
            return;
        }
        root=here;
    }
    if (std::abs(hand->right-.5)>.3) rightHand=hand->right>.5;
    scale+=(hand->scale-scale)*share(dt,.3);
    move(dt,here,picture);
    if (mood==State::Arriving) return arrive(now,pose);
    if (pose.up>-.1) raisedAt=now;
    if (now-raisedAt>.25) return leave(); // It went down to the desk.
    past.push_back({now,goal,pose.index,pose.middle,pose.indexOut,pose.middleOut});
    while (past.size()>2 && now-past.front().at>.5) past.pop_front();
    fingers(now,pose);
    aim(now);
}
void Pilot::lose(double now) {
    if (seenAt<0) return;
    // It is often back in the next picture. What it drags waits longer.
    const double gone=now-seenAt;
    if (gone>=(mood==State::Arriving?.1:down==Finger::Index?.45:.25)) leave();
}
// A hand steers once it is held up, open and for a moment, so that nobody
// moves the pointer with a cup in the hand or while typing.
void Pilot::arrive(double now,const Pose &pose) {
    if (!(pose.open || (pose.one && pose.palm)) || pose.up<.35 || pose.wide<2.5) {readySince=now;return;}
    if (now-readySince<(pose.open && pose.palm?.12:.4)) return;
    mood=State::Moving;fresh=true;velocity={};path=calmPath={};
}
void Pilot::move(double dt,Point here,Point picture) {
    auto step=(here-root)*(1/std::max(scale,1.));
    if (!wish.mirrored) step.x=-step.x; // The camera looks at the person.
    root=here;path=path+step;
    // Steady while the hand is slow, and quick when it is fast.
    rate=rate+(step*(1/dt)-rate)*share(dt,.05);
    const double calm=std::clamp(wish.calm,0.,1.);
    const double cut=1.9*std::pow(.3,calm)+(38-24*calm)*rate.length();
    const auto was=calmPath;
    calmPath=calmPath+(path-calmPath)*share(dt,1/(2*pi*cut));
    const auto moved=calmPath-was;
    speed+=(moved.length()/dt-speed)*share(dt,.04);
    if (mood==State::Arriving || mood==State::Nobody) return;
    // Slow is fine work, fast is a long way.
    const double usual=across/std::clamp(wish.reach,.05,1.);
    const double gain=usual*(.3+.7*ramp(speed,.015,.16)+.8*ramp(speed,.25,.9));
    // The pointer gets to the edge of the screens before the hand gets to the
    // edge of the picture, wherever the hand started.
    double left=1e18,right=-1e18,top=1e18,bottom=-1e18;
    for (const auto &a:areas) {left=std::min(left,a.x);right=std::max(right,a.x+a.width);top=std::min(top,a.y);bottom=std::max(bottom,a.y+a.height);}
    const auto enough=[&](double by,double toLow,double toHigh,double roomLow,double roomHigh) {
        const double rest=by<0?toLow:toHigh,room=std::max((by<0?roomLow:roomHigh)/std::max(scale,1.),.004);
        return gain+std::max(0.,std::min(rest/room,3*usual)-gain)*ramp(speed,.06,.2);
    };
    const double side=.055*scale,over=.085*scale,under=.065*scale;
    const double before=here.x-side,beyond=picture.x-side-here.x;
    const Point by{moved.x*enough(moved.x,goal.x-left,right-goal.x,wish.mirrored?before:beyond,wish.mirrored?beyond:before),
                   moved.y*enough(moved.y,goal.y-top,bottom-goal.y,here.y-over,picture.y-under-here.y)};
    const auto last=velocity;
    velocity=held?Point{}:by*(1/dt);
    if (held) return;
    goal=confined(goal,goal+by);
    // How much of the speed goes on. Less while it slows down, so that the
    // pointer does not shoot past the end.
    const double before2=dot(last,last);
    if (before2>1) velocity=velocity*std::clamp(dot(velocity,last)/before2,0.,1.);
}
// Where the pointer was before the finger began to close or to open. A hand
// jumps a little when fingers meet, and a click belongs where people aimed.
Point Pilot::before(Finger finger,bool close) const {
    size_t i=past.size()-1;
    for (;i>0 && past.back().at-past[i-1].at<.3;--i) {
        const double change=past[i-1].gap(finger)-past[i].gap(finger);
        if ((close?change:-change)<.12) break;
    }
    return past[i].pointer;
}
Point Pilot::ago(double now,double time) const {
    for (auto p=past.rbegin();p!=past.rend();++p) if (now-p->at>=time) return p->pointer;
    return past.empty()?goal:past.front().pointer;
}
void Pilot::hold(double,Point where) {
    if (!held) heldPath=calmPath;
    held=true;goal=where;velocity={};
}
void Pilot::press(double now,Finger finger,double gap) {
    if (!held) hold(now,before(finger,true));
    heldPath=calmPath;
    closing=Finger::None;down=finger;downAt=now;closest=gap;openAt=-1;dragging=false;
    if (finger==Finger::Index) {waiting.push_back({Deed::Press,1});mood=State::Holding;return;}
    waiting.push_back({Deed::Press,2});waiting.push_back({Deed::Release,2});mood=State::Clicked;
}
void Pilot::release(double now) {
    if (down==Finger::Index) waiting.push_back({Deed::Release,1});
    if (!held) hold(now,before(down,false));
    heldPath=calmPath;holdUntil=now+.35;
    down=Finger::None;dragging=false;openAt=-1;releasedAt=now;mood=State::Moving;
}
void Pilot::whileDown(double now,const Pose &pose) {
    const double near=1.4+1.2*std::clamp(wish.touch,0.,1.),gap=down==Finger::Index?pose.index:pose.middle;
    // How far apart they seem while they touch depends on where the camera
    // looks from. They are open once most of the last three pictures say so.
    const double limit=std::max(near+.9,closest+1.2);
    double middle=gap;
    if (past.size()>2) {
        const double a=past[past.size()-2].gap(down),b=past[past.size()-3].gap(down);
        middle=std::max(std::min(gap,a),std::min(std::max(gap,a),b));
    }
    if (gap<limit) closest+=(std::min(gap,near+1.2)-closest)*.25;
    if (middle>limit || gap>limit+3) return release(now);
    if (gap>limit) {if (openAt<0) {openAt=now;if (!held) hold(now,before(down,false));}}
    else if (openAt>=0) {openAt=-1;if (dragging) go();}
    // It only drags once the hand has clearly moved. Fingers that meet move it a little too.
    if (openAt<0 && down==Finger::Index && !dragging && (calmPath-heldPath).length()>(now-downAt<.15?.014:.007)) {dragging=true;go();}
}
void Pilot::fingers(double now,const Pose &pose) {
    if (down!=Finger::None) return whileDown(now,pose);
    // A fist and two fingers count once they stay, and end once they are gone for a moment.
    const auto wanted=pose.fist?State::Resting:wish.scroll && pose.two?State::Scrolling:State::Moving;
    if (mood==State::Resting || mood==State::Scrolling) {
        if (wanted==mood) poseEnded=-1;
        else if (poseEnded<0) poseEnded=now;
        if (mood==State::Scrolling && wanted==mood) {
            const auto by=calmPath-wheelPath;
            wheelPath=calmPath;
            // Up and down, or sideways if it is clearly that. Faster turns further.
            const double turns=95*(1+1.6*ramp(speed,.1,.6))*(wish.reversed?1:-1);
            if (std::abs(by.x)>1.8*std::abs(by.y)) wheel.x+=by.x*turns;else wheel.y+=by.y*turns;
        }
        if (poseEnded<0 || now-poseEnded<.09) return;
        mood=State::Moving;poseEnded=poseSince=-1;holdUntil=now+.15;heldPath=calmPath;
        return;
    }
    if (wanted!=State::Moving) {
        if (poseSince<0) poseSince=now;
        if (now-poseSince>=.09) {
            if (!held) hold(now,ago(now,.15));
            mood=wanted;wheelPath=calmPath;closing=Finger::None;poseEnded=-1;
            return;
        }
    } else poseSince=-1;
    const double near=1.4+1.2*std::clamp(wish.touch,0.,1.);
    const auto &last=past.size()>1?past[past.size()-2]:past.back();
    const double dt=std::max(now-last.at,.001);
    auto touching=Finger::None;
    if (wish.rightClick && pose.middleOut && pose.middle<near && pose.index>near+1.5 && now-releasedAt>.3 && closing!=Finger::Index) touching=Finger::Middle;
    else if (pose.indexOut && pose.index<near) touching=Finger::Index;
    // Fingers that close quickly and then stop have met, also where the camera
    // sees them a little apart.
    else if (closing==Finger::Index && pose.indexOut && closingFrom>near+2.5 && pose.index<near+1.6 && (pose.index<near+.4 || last.index-pose.index<.4)) touching=closing;
    if (touching!=Finger::None) {
        const double gap=touching==Finger::Index?pose.index:pose.middle;
        // One picture is enough when they were on their way to each other. A
        // right click takes two, since the thumb passes other fingers too.
        if (touching==Finger::Middle?last.middle<near:closing==touching || last.index<near+1) return press(now,touching,gap);
        closing=touching;closingAt=now;closest=gap;closingFrom=last.gap(touching);
        if (!held) hold(now,before(touching,true));
        return;
    }
    // On their way to each other? The index finger counts first, also when the
    // middle finger came near before it.
    for (const auto finger:{Finger::Index,Finger::Middle}) {
        if (closing==finger || (finger==Finger::Middle && closing!=Finger::None)) break;
        const double gap=finger==Finger::Index?pose.index:pose.middle;
        if (finger==Finger::Middle && (!pose.middleOut || !last.middleOut || !wish.rightClick || pose.index<near+1.5 || now-releasedAt<.3)) continue;
        if (gap>near+3.2 || (last.gap(finger)-gap)/dt<18) continue;
        closing=finger;closingAt=now;closest=gap;closingFrom=last.gap(finger);
        if (!held) hold(now,before(finger,true));
        break;
    }
    if (closing!=Finger::None && closingAt<now) {
        const double gap=closing==Finger::Index?pose.index:pose.middle;
        closest=std::min(closest,gap);
        if (gap>closest+.6 || now-closingAt>.3) closing=Finger::None; // They did not mean it.
    }
    if (held && closing==Finger::None && (now>=holdUntil || (calmPath-heldPath).length()>.012)) go();
}
// Plans the way to where the pointer should be when the next picture comes.
void Pilot::aim(double now) {
    if (fresh) return;
    const auto at=shown(now),going=shownSpeed(now);
    const double time=std::clamp(pace,.008,.1)*1.05,ahead=held?0:time*.85*ramp(speed,.04,.25);
    from=at;fromSpeed=going;glideAt=now;glideEnd=now+time;
    to=confined(goal,goal+velocity*ahead);toSpeed=held?Point{}:velocity;
    // No faster at the end than the way allows, or it would swing.
    const double most=1.5*(to-from).length()/time,end=toSpeed.length(),start=fromSpeed.length();
    if (end>most) toSpeed=toSpeed*(end>0?most/end:0);
    if (start>2*most) fromSpeed=fromSpeed*(2*most/start);
}
Point Pilot::shown(double now) const {
    if (now>=glideEnd || glideEnd<=glideAt) return to;
    const double t=glideEnd-glideAt,u=std::clamp((now-glideAt)/t,0.,1.),v=u*u,w=v*u;
    return from*(2*w-3*v+1)+fromSpeed*((w-2*v+u)*t)+to*(3*v-2*w)+toSpeed*((w-v)*t);
}
Point Pilot::shownSpeed(double now) const {
    if (now>=glideEnd || glideEnd<=glideAt) return {};
    const double t=glideEnd-glideAt,u=std::clamp((now-glideAt)/t,0.,1.),v=u*u;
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
        const auto near=[&](Point p){return std::abs(p.x-real.x)<=3 && std::abs(p.y-real.y)<=3;};
        const bool ours=!known || near(lastReal) || near(set) || std::any_of(sets.begin(),sets.end(),[&](const auto &s){return near(s.second);});
        if (!ours) {
            if (down==Finger::Index) waiting.push_back({Deed::Release,1});
            down=closing=Finger::None;dragging=held=false;wheel={};
            yieldUntil=now+.7;mood=State::Yielding;
        }
        if (mood==State::Yielding) {
            stay(real);set=real;sets.clear();past.clear();past.push_back({now,real,9,9});
            if (now>=yieldUntil) mood=State::Moving;
        }
    }
    lastReal=real;known=true;
    if (active && mood!=State::Yielding) {
        // Nothing may still be on its way when a button goes down.
        if (!waiting.empty()) {from=to=goal;fromSpeed=toSpeed={};glideEnd=glideAt=now;}
        const auto at=confined(goal,shown(now));
        if (std::abs(at.x-set.x)>=.5 || std::abs(at.y-set.y)>=.5) {
            set={std::round(at.x*2)/2,std::round(at.y*2)/2};
            t.move=set;sets.push_back({now,set});
        }
        if (now<glideEnd) t.next=now+tick;
    }
    t.deeds=std::move(waiting);waiting.clear();
    if (std::abs(wheel.x)>1e-3 || std::abs(wheel.y)>1e-3) {
        const auto part=wheel*(dt>0?share(dt,.03):.2);
        wheel=wheel-part;
        if (std::abs(wheel.x)<.01 && std::abs(wheel.y)<.01) wheel={};
        t.deeds.push_back({Deed::Wheel,0,part.x,part.y});
        t.next=now+tick;
    }
    return t;
}
}
