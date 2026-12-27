#pragma once
// Shows a model the part of a camera picture that it asks for.
//
// The models were made for good light. In a dark room a webcam gives a dark
// picture full of noise, in which they find less than half of the hands. So
// the part gets brighter where that is needed, and the noise goes in three
// ways: where the camera has more pixels than a model wants, all of them count
// instead of a few. Where nothing moved, the pictures before count as well.
// And what is left is blurred a little.
#include <array>
#include <cstdint>
#include <vector>

namespace hand {
struct Point {
    double x=0,y=0;
    Point operator+(Point o) const {return {x+o.x,y+o.y};}
    Point operator-(Point o) const {return {x-o.x,y-o.y};}
    Point operator*(double k) const {return {x*k,y*k};}
    double length() const;
};
// A picture as the camera gives it. Only the part that is needed gets read.
struct Picture {
    enum class Layout : std::uint8_t { Rgb, TwoPlanes, ThreePlanes, Packed };
    Layout layout=Layout::Rgb;
    int width=0,height=0;
    const std::uint8_t *plane[3]{};  // Brightness first, then blue and red differences.
    int stride[3]{};
    int step=4;                      // Bytes from one pixel to the next, for Rgb.
    std::array<std::uint8_t,3> place{0,1,2}; // Where red, green and blue are. For the others, where Y, U and V start.
    bool wholeRange=false;           // Brightness from 0 to 255, not 16 to 235.
};
// A turned square of the picture, in pixels. Clockwise in radians.
struct Box {
    Point center;
    double side=0,turn=0;
};
class Lens {
public:
    // Takes what is in the box from the picture, for a square of `side` pixels.
    // What lies `around` the point of `aim` is to be seen well.
    void aim(const Picture &picture,const Box &box,int side,Point aim,double around);
    // Whether something changed since the last show(). Where nothing did, the
    // model would only say the same again.
    bool changed() const;
    // Fills the square in red, green and blue from 0 to 1, black beyond the picture.
    void show(float *out);
    void forget() {part.light.clear();cells.clear();} // The next picture shows something else.
    // Noise in the last part, from 0 to 1. Above about .015 it is dark.
    float noise() const {return grain;}
private:
    // What the box covers, smaller than the picture by a whole number. For
    // Rgb the three are red, green and blue.
    struct Part {
        int width=0,height=0,shrink=1,left=0,top=0;
        std::vector<float> light,blue,red;
    };
    void take(const Picture &picture,int shrink);
    void survey();
    void look(Point aim,double around);
    void remember();
    void color();
    void soften();
    void turn(float *out) const;
    float bright(size_t i) const; // From 0 to 1.
    template<class F> float rough(F &&value) const;
    Part part,before;
    Box box;
    int side=0;
    // Means of small fields, now and at the last show().
    static constexpr int field=6;
    struct Fields {int left=0,top=0,shrink=0,width=0;std::vector<float> light;void clear() {light.clear();}} fields,cells;
    bool rgb=false;
    float black=0,range=1,tint=1;        // Of the picture's numbers.
    float floor=0,gain=1,power=1,lift=1; // What makes it bright enough, and how much differences grow by it.
    float grain=0;
    std::vector<float> pixels,blurred,change; // Four numbers for each pixel, the last one unused.
};
}
