#pragma once
// Steers the pointer with the first finger of a hand.
//
// The tip of that finger moves the pointer, and no other finger does. Slow
// movements are finer than fast ones, as with a mouse. The thumb clicks: it
// touches the first finger for the left button, the middle finger for the
// right one and the ring finger for a double click. Two fingers up turn the
// wheel, and a fist lets the hand move without the pointer.
//
// Times are seconds of a clock that never goes back. Lengths of the hand are
// meters. The pointer uses whatever the screens are measured in.
#include "tracker.h"
#include <deque>

namespace hand {
struct Area {
    double x=0,y=0,width=0,height=0;
    bool has(Point p) const {return p.x>=x && p.y>=y && p.x<x+width && p.y<y+height;}
    Point inside(Point p) const;
};
struct Habits {
    double reach=.12;       // How far the finger moves for the width of a screen, at a normal speed.
    double calm=.5;         // From quick at 0 to steady at 1.
    double touch=.5;        // From fingers that really touch at 0 to fingers that come near at 1.
    bool rightClick=true,doubleClick=true,scroll=true;
    bool reversed=false;    // Up turns the page down.
    bool mirrored=false;    // The camera already gives a picture as in a mirror.
};
// What the fingers do. Lengths are centimeters.
struct Pose {
    double index=0,middle=0,ring=0; // From the tip of the thumb to the last part of that finger, in the picture.
    // How far each finger stretches away from the wrist, from the first to the
    // little one. Stretched it is 1.27 or more, rolled up 1.05 or less.
    std::array<double,4> reach{};
    double curl=0;          // Of the first finger: from its root to its tip, as a part of its length. In a fist below .6.
    // Of the palm, in the picture. A hand that points at the camera shows
    // little of it, and then nobody can tell a stretched finger from a bent one.
    double palm=0;
    double up=0;            // From 1 for a hand that points up to -1 for down.
    double sure=0;
    bool first=false,open=false,two=false,fist=false; // Which fingers are up.
    static Pose of(const Hand &hand);
};
// Where a finger is and how fast, from pictures that shake. It goes on as it
// went unless they say otherwise, so it does not fall behind while it moves.
// The faster it is, the more its picture is blurred, and the less one counts.
struct Motion {
    Point at,speed;
    void begin(Point where);
    void see(Point where,double dt,double calm);
private:
    struct Doubt {double at=0,both=0,speed=0;} along,across; // In the direction it goes, and sideways.
};
class Pilot {
public:
    enum class State : std::uint8_t { Nobody, Arriving, Moving, Holding, Clicked, Scrolling, Resting, Yielding };
    struct Deed {
        enum Kind : std::uint8_t { Press, Release, Wheel } kind=Press;
        int button=1;       // Left or right.
        double x=0,y=0;     // Of the wheel, in notches to the right and down.
        bool again=false;   // The second press of a double click, however long the first one is ago.
    };
    struct Turn {
        std::optional<Point> move; // Comes before the deeds.
        std::vector<Deed> deeds;
        double next=0;             // When to ask again. Later if nothing moves until the next picture.
    };
    void adapt(const Habits &habits) {wish=habits;}
    void screens(std::vector<Area> areas,double tick=.008); // `tick` is how often a moving pointer goes on.
    // The next picture and the hand in it, if there was one. `taken` is when
    // the camera took it, since pictures arrive less evenly than they are taken.
    void see(double now,double taken,const std::optional<Hand> &hand,Point picture);
    // What the pointer does now. `real` is where it is.
    Turn turn(double now,Point real);
    // Lets go of everything, also of a button. Its release comes with the next turn.
    void leave();
    State state() const {return mood;}
    double beat() const {return pace;} // Seconds between pictures.
private:
    enum class Finger : std::uint8_t { None, Index, Middle, Ring };
    struct Past {
        double at=0;
        Point pointer,place; // Of the pointer, and of the hand in meters.
        Pose pose;
        bool clear=false,whole=false; // The first finger and the thumb can be seen well, and the others are in the picture too.
        double gap(Finger f) const {return f==Finger::Middle?pose.middle:f==Finger::Ring?pose.ring:pose.index;}
    };
    void lose(double now);
    void arrive(double now,const Pose &pose);
    void move(double dt,const Hand &hand,const Pose &pose,Point picture,bool found);
    void fingers(double now);
    void whileDown(double now);
    bool rest(double now,const Pose &pose);
    bool wheels(double now,const Pose &pose);
    bool meets(Finger finger,const Past &p) const;
    bool closed(Finger finger) const;
    double hurry() const;
    void press(double now,Finger finger);
    void release(double now);
    void hold(double now,Point where,double longest);
    void go() {held=false;}
    void aim(double now);
    double near() const;
    Point shown(double now) const;
    Point shownSpeed(double now) const;
    Point confined(Point from,Point to) const;
    Point pixel(Point p) const;
    Point before(Finger finger,bool closing) const;
    Point ago(double now,double time) const;
    void stay(Point where);
    Habits wish;
    std::vector<Area> areas;
    double across=1920,tick=.008; // The width of a screen that `reach` stands for.
    State mood=State::Nobody;
    // The hand, in the picture and in meters: as seen, steadied, and how fast.
    double seenAt=-1,takenAt=0,lookedAt=-1,readySince=0,pace=1/30.,scale=1,raisedAt=0,lead=0,stretch=0;
    Point root,tip,path,stillPath,place;
    Motion motion;
    bool strange=false;        // The last picture had it where it cannot be.
    std::deque<Past> past;
    // The fingers.
    Finger closing=Finger::None,down=Finger::None;
    double closingAt=0,closest=0,downAt=0,seenDownAt=0,openAt=-1,releasedAt=-1,poseSince=-1,poseEnded=-1,restSince=-1;
    bool dragging=false,held=false,rightHand=true;
    bool brief=false,paired=false; // The last click was a short one, so another may make it a double click. It already is one.
    Point heldPath,wheelFrom,clicked; // Where the hand was when the pointer stopped and when the wheel began, and where the last click went.
    double heldUntil=0;
    // The pointer: where it should be, the way there, and where it was put lately.
    Point goal,velocity,from,to,fromSpeed,toSpeed,set,lastReal;
    double glideAt=0,glideEnd=0,yieldUntil=-1,turnedAt=-1;
    bool fresh=false,known=false;
    std::deque<std::pair<double,Point>> sets;
    std::vector<Deed> waiting;
    Point wheel;               // Notches a second.
};
}
