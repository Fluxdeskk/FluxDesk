#pragma once
// Keeps a viewer's picture in step with a host's display.
//
// The host never queues frames. It knows what the display shows now and what
// the viewer already has, and each packet closes the most useful part of that
// gap at the moment it is sent. A slow connection therefore falls behind in
// sharpness, never in time, and typing is not stuck behind a large picture.
// When the display rests every pixel becomes exact.
#include "weave.h"

namespace weave {
struct Allowance {
    std::size_t room=std::size_t(-1);  // Most bytes for this packet.
    std::size_t soon=std::size_t(-1);  // What the connection carries in a tenth of a second.
    bool polish=true;                  // Leftover room may sharpen photographs.
    bool film=true;                    // Moving pictures may be updated, or any beside someone's work.
    // Most new text in one packet, counted in pixels unlike their neighbors,
    // and most tiles of new pictures. The viewer can draw the first part of a
    // large update while the host prepares the next.
    int text=1<<30,tiles=1<<30;
    // Most tiles of a film in one packet while someone works beside it, so that
    // the next letter never waits until all of the film is drawn.
    int scene=1<<30;
    // Processors that may share a large update. Each one after the first costs
    // some compression, so this pays off on fast connections only.
    int pens=1;
    // The processor is what takes long, not the connection. Settle for the first
    // good way to draw something, which takes a little more of the connection.
    bool brisk=false;
    // No picture of a film is sharper than this step while it moves. Nobody sees
    // the difference, but both computers take longer for it.
    int finest=10;
};
struct Progress {
    bool whole=true;                   // Every place that changed shows its new content.
    bool exact=true;                   // And every pixel is final.
    bool film=false;                   // This packet carried a moving picture.
    bool working=false;                // Someone seems to type or point beside it.
    int copied=0,text=0,photo=0,polished=0,step=0;
};
class HostScreen {
public:
    // `finer` sends pictures that aren't exact yet in the newer way, which takes
    // about a third less and follows motion. Only for viewers that know it.
    HostScreen(int width,int height,bool finer=false);
    ~HostScreen();
    // The same, if that becomes known only later. Before the first packet.
    void refine();
    // `partial` means only the pixels inside `damage` can be read. An empty
    // list means anything may have changed. Times are in microseconds.
    void update(View frame,std::span<const Box> damage,bool partial,std::int64_t now);
    // The host itself leaves this much time between two pictures, to spare the
    // processor. A film then changes less often, and still is one.
    void pace(std::int64_t apart);
    // Where the person is working. Changes near it go first.
    void focus(int x,int y);
    // Empty when there is nothing worth sending yet.
    Bytes next(const Allowance &allowance,std::int64_t now);
    // Bookkeeping that can wait until a packet is on its way.
    void tidy();
    // Something still differs from the display.
    bool behind() const;
    Progress progress() const;
    // For tests: whether the viewer's picture equals the display.
    bool matches() const;
private:
    struct State;
    std::unique_ptr<State> s;
};
class ViewerScreen {
public:
    ViewerScreen(int width,int height);
    ~ViewerScreen();
    using Sink=void(*)(void *context,Box area,const Pixel *pixels,int stride);
    // Draws one packet, in either way. Throws on a damaged one, which ends the stream.
    Progress decode(std::span<const Byte> bytes,void *context,Sink sink);
private:
    struct State;
    std::unique_ptr<State> s;
};
}
