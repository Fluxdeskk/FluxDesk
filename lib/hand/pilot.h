#pragma once
// Steers the pointer with a hand.
//
// The roots of the four fingers move the pointer. They shake the least, and
// fingers that touch each other hardly move them. Slow movements are finer
// than fast ones, as with a mouse. Thumb and index finger together hold the
// left button, thumb and middle finger click the right one, two fingers up turn
// the wheel, and a fist lets the hand move without the pointer.
//
// Times are seconds of a clock that never goes back. Lengths of the hand are
// meters. The pointer uses whatever the screens are measured in.
#include "tracker.h"
#include <deque>

namespace hand {
struct Area {
    double x=0,y=0,width=0,height=0;
    bool has(Point p) const {return p.x>=x && p.y>=y && p.x<=x+width-1 && p.y<=y+height-1;}
    Point inside(Point p) const;
};
struct Habits {
    double reach=.25;       // How far the hand moves for the width of a screen, at a normal speed.
    double calm=.5;         // From quick at 0 to steady at 1.
    double touch=.5;        // From fingers that really touch at 0 to fingers that come near at 1.
    bool rightClick=true,scroll=true;
    bool reversed=false;    // The page moves against the hand.
    bool mirrored=false;    // The camera already gives a picture as in a mirror.
};
// What the fingers do, in centimeters.
struct Pose {
    double index=0,middle=0; // From the tip of the thumb to the last part of that finger.
    bool indexOut=false,middleOut=false; // Not curled into the palm, where the thumb rests on it.
    double up=0;             // From 1 for a hand that points up to -1 for down.
    double wide=0;           // Across the roots of the fingers. Little when seen from the side.
    bool open=false,one=false,two=false,fist=false; // How many fingers are up.
    bool palm=false;         // It faces the camera.
    static Pose of(const Hand &hand);
};
class Pilot {
public:
    enum class State : std::uint8_t { Nobody, Arriving, Moving, Holding, Clicked, Scrolling, Resting, Yielding };
    struct Deed {
        enum Kind : std::uint8_t { Press, Release, Wheel } kind=Press;
        int button=1;       // Left or right.
        double x=0,y=0;     // Of the wheel, in notches to the right and down.
    };
    struct Turn {
        std::optional<Point> move; // Comes before the deeds.
        std::vector<Deed> deeds;
        double next=0;             // When to ask again. Later if nothing moves until the next picture.
    };
    void adapt(const Habits &habits) {wish=habits;}
    void screens(std::vector<Area> areas,double tick=.008); // `tick` is how often a moving pointer goes on.
    // The next picture and the hand in it, if there was one.
    void see(double now,const std::optional<Hand> &hand,Point picture);
    // What the pointer does now. `real` is where it is.
    Turn turn(double now,Point real);
    // Lets go of everything, also of a button. Its release comes with the next turn.
    void leave();
    State state() const {return mood;}
    double beat() const {return pace;} // Seconds between pictures.
private:
    enum class Finger : std::uint8_t { None, Index, Middle };
    struct Past {
        double at=0;
        Point pointer;
        double index=0,middle=0;
        bool indexOut=false,middleOut=false;
        double gap(Finger f) const {return f==Finger::Middle?middle:index;}
        bool out(Finger f) const {return f==Finger::Middle?middleOut:indexOut;}
    };
    void lose(double now);
    void arrive(double now,const Pose &pose);
    void move(double dt,Point here,Point picture);
    void fingers(double now,const Pose &pose);
    void whileDown(double now,const Pose &pose);
    void press(double now,Finger finger,double gap);
    void release(double now);
    void hold(double now,Point where);
    void go() {held=false;}
    void aim(double now);
    Point shown(double now) const;
    Point shownSpeed(double now) const;
    Point confined(Point from,Point to) const;
    Point before(Finger finger,bool closing) const;
    Point ago(double now,double time) const;
    void stay(Point where);
    Habits wish;
    std::vector<Area> areas;
    double across=1920,tick=.008; // The width of a screen that `reach` stands for.
    State mood=State::Nobody;
    // The hand, in the picture and in meters: as seen, steadied, and how fast.
    double seenAt=-1,lookedAt=-1,readySince=0,pace=1/30.,scale=1,raisedAt=0,speed=0;
    Point root,path,calmPath,rate;
    std::deque<Past> past;
    // The fingers.
    Finger closing=Finger::None,down=Finger::None;
    double closingAt=0,closingFrom=0,closest=0,downAt=0,openAt=-1,releasedAt=-1,poseSince=-1,poseEnded=-1;
    bool dragging=false,held=false,rightHand=true;
    Point heldPath,wheelPath;  // Where the hand was when the pointer stopped, and at the last turn of the wheel.
    double holdUntil=0;        // After a click, so that a second one hits the same spot.
    // The pointer: where it should be, the way there, and where it was put lately.
    Point goal,velocity,from,to,fromSpeed,toSpeed,set,lastReal;
    double glideAt=0,glideEnd=0,yieldUntil=-1,turnedAt=-1;
    bool fresh=false,known=false;
    std::deque<std::pair<double,Point>> sets;
    std::vector<Deed> waiting;
    Point wheel;               // Notches still to come.
};
}
