#pragma once
// Finds a hand in camera pictures and follows it.
//
// A first model looks for a palm in the whole picture. A second one reads 21
// points from the part with the hand. While that works, the points of one
// picture say where to look in the next, and the first model rests.
#include "lens.h"
#include "helpers.h"
#include "net.h"
#include <array>
#include <optional>

namespace hand {
// The points of a hand: the wrist, then four for each finger from the thumb
// on, from its root to its tip, which is Tip further.
constexpr int Wrist=0,Thumb=1,Index=5,Middle=9,Ring=13,Little=17,Tip=3,Marks=21;
struct Space {double x=0,y=0,z=0;};
struct Hand {
    std::array<Point,Marks> at;      // Pixels of the picture.
    std::array<Space,Marks> shape;   // The same in meters around the middle of the hand, turned like the picture.
    double sure=0;                   // That it is a hand, from 0 to 1. At .6 only its place is known, not its fingers.
    double right=0;                  // That it is a right hand, in a picture that is not mirrored.
    double scale=0;                  // Pixels in a meter, as far away as the hand is.
    // The tip of the first finger, and the middle of where the fingers begin.
    // Like those points, but far steadier from picture to picture.
    Point tip,root;
    void settle();                   // Takes both from the points.
};
class Tracker {
public:
    enum class Side : std::uint8_t { Either, Left, Right };
    explicit Tracker(std::span<const std::uint8_t> models);
    void prefer(Side side) {wanted=side;}
    // The hand in this picture, if there is one. No picture takes both models,
    // so a new hand shows up one picture after its palm. Looks for a new one
    // only when `search` is set.
    std::optional<Hand> look(const Picture &picture,bool search=true);
    bool following() const {return box.has_value();}
    bool guessing() const {return !palmsLeft.empty();} // It has places that the next picture is for.
    void forget() {box.reset();last.reset();detail.forget();palmsLeft.clear();carried=0;}
    // The parts, for tests.
    struct Palm {double sure=0;Box box;};
    std::vector<Palm> palms(const Picture &picture);
    Hand read(const Picture &picture,const Box &where);
    static Box around(const Hand &hand);
    float noise() const {return detail.noise();} // Of the camera where the hand is.
    int threads() const {return reading.threads;}
    void work(int threads) {finding.threads=reading.threads=threads;fixed=true;} // Otherwise as many as it takes.
private:
    bool fits(const Hand &hand) const;
    Hand points();
    std::vector<Palm> seek(const Picture &picture);
    // Each model has as many threads as it takes to be in time.
    struct Pace {double took=0,alone=0;int threads=1,trial=0,rest=0;};
    void run(Net &net,Pace &pace);
    void follow(const Hand &hand,Point moved);
    void steady(Hand &hand);
    std::optional<Hand> carry() const;
    std::vector<Palm> everywhere(const Picture &picture,bool always);
    Helpers helpers;
    bool fixed=false;
    Pace finding,reading;
    Net finder,reader;
    Lens overview,detail; // Of the whole picture, and of the hand.
    Side wanted=Side::Either;
    std::optional<Box> box;
    std::optional<Hand> last;
    Point drift;             // How far it moved from the picture before.
    struct Doubt {double xx=0,xy=0,yy=0;} tipDoubt,rootDoubt; // Of Hand::tip and Hand::root, squared pixels.
    int quiet=0,eager=0;     // Searches that saw nothing new, and those that do not care.
    int same=0,missed=0;     // Pictures in a row that showed nothing new, or no hand where it was.
    int carried=0;           // Those in which only the picture itself told where it went.
    std::vector<Palm> palmsLeft; // Places to look at, the most likely one last.
};
}
