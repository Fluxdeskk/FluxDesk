#pragma once
// Text and pens for X11 hosts. The rules here are plain C++, so that tests
// run them on every platform. linuxinput.cpp applies them with XTest and
// uinput.
#include "model.h"
#include <algorithm>
#include <cmath>
#include <vector>
#ifdef __linux__
struct _XDisplay; // Xlib's Display.
#endif

namespace flux {
// The X keysym for one Unicode character. Latin-1 keeps its number, and X11
// reserves a range for everything else.
constexpr quint32 keysymFor(char32_t c) {
    return (c>=0x20 && c<=0x7e) || (c>=0xa0 && c<=0xff) ? quint32(c) : 0x01000000u|quint32(c);
}
// Key codes that the layout leaves empty, from the highest down, as
// XGetKeyboardMapping lists them: `per` keysyms for each code from `first`.
template<class Sym> std::vector<int> spareKeycodes(const Sym *syms,int first,int count,int per,size_t most) {
    std::vector<int> spare;
    for (int i=count-1;i>=0 && spare.size()<most && per>0;--i)
        if (std::all_of(syms+i*per,syms+(i+1)*per,[](Sym s){return !s;})) spare.push_back(first+i);
    return spare;
}
// The key that makes a character by itself or with Shift, from the same list.
// The first two keysyms of a key are those of the first layout.
struct PlainKey {
    int key=0;
    bool shift=false;
};
template<class Sym> PlainKey plainKey(const Sym *syms,int first,int count,int per,Sym wanted) {
    if (wanted) for (int level=0;level<2 && level<per;++level)
        for (int i=0;i<count;++i) if (syms[i*per+level]==wanted) return {first+i,level==1};
    return {};
}
// A character that no key here makes goes to a spare key for a while. A
// program reads a key press with the layout that it has at that moment, so a
// key keeps its character for `settle` after the last press. Keys that have
// not been used for `keep` get their empty mapping back.
class ScratchKeys {
public:
    static constexpr qint64 settle=100000,keep=1000000; // Microseconds.
    struct Use {int key=0;bool remap=false;qint64 wait=0;};
    void reset(const std::vector<int> &spare) {
        spares.clear();
        for (int key:spare) spares.push_back({key});
    }
    bool empty() const {return spares.empty();}
    bool has(quint32 sym) const {return std::any_of(spares.begin(),spares.end(),[sym](const Slot &s){return s.sym==sym;});}
    bool idle() const {return std::none_of(spares.begin(),spares.end(),[](const Slot &s){return s.sym;});}
    Use pick(quint32 sym,qint64 now) const {
        if (spares.empty()) return {};
        for (const auto &s:spares) if (s.sym==sym) return {s.key,false,0};
        for (const auto &s:spares) if (!s.sym) return {s.key,true,0};
        const auto oldest=std::min_element(spares.begin(),spares.end(),[](const Slot &a,const Slot &b){return a.at<b.at;});
        return {oldest->key,true,std::max<qint64>(0,oldest->at+settle-now)};
    }
    void used(int key,quint32 sym,qint64 now) {
        for (auto &s:spares) if (s.key==key) {s.sym=sym;s.at=now;}
    }
    // How long until every mapped key may change.
    qint64 unsettled(qint64 now) const {
        qint64 wait=0;
        for (const auto &s:spares) if (s.sym) wait=std::max(wait,s.at+settle-now);
        return wait;
    }
    // Keys to empty again now. All of them that have settled, or the ones
    // nobody used for a while.
    std::vector<int> expired(qint64 now,bool all) {
        std::vector<int> keys;
        for (auto &s:spares) if (s.sym && now-s.at>=(all?settle:keep)) {keys.push_back(s.key);s.sym=0;}
        return keys;
    }
private:
    struct Slot {int key=0;quint32 sym=0;qint64 at=0;};
    std::vector<Slot> spares;
};
// Every new character changes the layout for all programs, so a viewer may
// type in bursts of `burst` characters and `rate` each second after that.
struct TextBudget {
    static constexpr double burst=40,rate=30;
    double tokens=burst;
    qint64 at=0;
    bool take(qint64 now) {
        if (at) tokens=std::min(burst,tokens+std::max<qint64>(0,now-at)*rate/1e6);
        at=now;
        if (tokens<1) return false;
        tokens-=1;
        return true;
    }
};
// One frame of the virtual tablet: which end of the pen is near, where it is
// on the whole X screen, and the rest of the pen.
struct TabletReport {
    bool pen=false,rubber=false,touch=false,stylus=false;
    int x=0,y=0,pressure=0,tiltX=0,tiltY=0;
    bool near_() const {return pen || rubber;}
    bool operator==(const TabletReport &) const=default;
};
constexpr int tabletRange=32767;
// libinput counts a touch only above a few percent of the pressure range.
constexpr int lightestTouch=4000;
inline TabletReport tabletReport(const PenState &p,QPoint at,QSize desktop) {
    TabletReport r;
    if (!(p.flags&PenState::Near)) return r;
    (p.flags&PenState::Eraser?r.rubber:r.pen)=true;
    r.touch=p.flags&PenState::Touching;
    r.stylus=p.flags&PenState::Barrel;
    const auto scale=[](int v,int size){return size>1?std::clamp(int(std::lround(double(v)*tabletRange/(size-1))),0,tabletRange):0;};
    r.x=scale(at.x(),desktop.width());r.y=scale(at.y(),desktop.height());
    r.pressure=r.touch?std::max<int>(p.pressure,lightestTouch):0;
    r.tiltX=std::clamp<int>(p.tiltX,-90,90);r.tiltY=std::clamp<int>(p.tiltY,-90,90);
    return r;
}
// The frames that take the tablet from `last` to `next`. One end of the pen
// leaves before the other arrives, and a tip arrives above the surface first.
inline std::vector<TabletReport> tabletSteps(const TabletReport &last,const TabletReport &next) {
    std::vector<TabletReport> steps;
    auto from=last;
    if (from.near_() && (!next.near_() || from.pen!=next.pen)) {
        from.touch=from.stylus=from.pen=from.rubber=false;from.pressure=0;
        steps.push_back(from);
    }
    if (next.near_() && !from.near_() && next.touch) {
        auto above=next;
        above.touch=false;above.pressure=0;
        steps.push_back(above);
    }
    if (next.near_() || from.near_()) steps.push_back(next);
    return steps;
}
#ifdef __linux__
// For the X11 code in linux.cpp. Each function uses the X connection given.
bool textReady(::_XDisplay *x);
void typeText(::_XDisplay *x,qint32 scalar);
void settleText(::_XDisplay *x,bool all);
bool tabletReady();
void moveTablet(QPoint at,QSize desktop,const PenState &pen);
void settleTablet(bool lift);
#endif
}
