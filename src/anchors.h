#pragma once
// Keeps marks on objects in camera video. A mark follows the corners (Shi and
// Tomasi) of a small region around it. Pyramidal Lucas-Kanade optical flow
// moves them from frame to frame and checks each one backward. Per mark, a
// similarity (move, turn and size) fitted with RANSAC ignores corners that went
// elsewhere, and the region as it looked when placed confirms the fit. Plain
// C++ without a camera, so that it builds everywhere and tests can feed frames.
// Not thread-safe.
#include <cstdint>
#include <memory>
#include <vector>

namespace flux {
class AnchorTracker {
public:
    static constexpr int maxAnchors=8;
    // Recent frames. A mark refers to the frame the other person saw, which is
    // older than the newest one by the network delay. 2 s at 8 fps.
    static constexpr int history=16;
    static constexpr int largest=1024; // pixels on a side
    // Bare: too little detail around the mark to follow it.
    enum class State : std::uint8_t { Following=1, Lost=2, Bare=3 };
    // A point p of the mark as placed is now at (x,y) + scale·R(angle)·(p − anchor).
    // A positive angle turns clockwise on screen, where y points down.
    struct Pose {
        int id=0;
        State state=State::Lost;
        float x=0,y=0,scale=1,angle=0;
        float confidence=0; // 0 to 1
    };
    AnchorTracker();
    ~AnchorTracker();
    AnchorTracker(const AnchorTracker &)=delete;
    AnchorTracker &operator=(const AnchorTracker &)=delete;
    // A grayscale frame with one byte per pixel and `stride` bytes per row. All
    // marks follow it. `number` names it for add(). Other sizes than 16 to
    // `largest` pixels are ignored. A new size starts over and loses all marks.
    void push(const std::uint8_t *pixels,int width,int height,int stride,std::uint16_t number);
    // A mark with anchor (x,y) on frame `number`, which follows what lies in
    // the box. A number that is no longer kept means the newest frame. Replaces
    // a mark with the same id. False without frames, for an id below 1, a
    // point outside the frame or when maxAnchors marks exist already.
    bool add(int id,std::uint16_t number,float x,float y,float left,float top,float right,float bottom);
    void remove(int id);
    void clear(); // Marks and frames.
    std::vector<Pose> poses() const;
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
}
