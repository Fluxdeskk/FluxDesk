#pragma once
// The steps a packet is made of, and how each one changes the picture. The
// host and the viewer both run this code, so the host always knows exactly
// what the viewer is looking at.
#include "crew.h"
#include "film.h"
#include "letters.h"
#include "memory.h"
#include "pixels.h"
#include "wave.h"

namespace weave {
// A place on the current screen (age zero) or on an earlier one.
struct Source {
    int age=0,dx=0,dy=0;
    bool operator==(const Source &) const=default;
};
struct Move {
    enum Kind { Copy, Cut, Text, Photo };
    int id=0;
    Kind kind=Copy;
    Source from;           // Copy, and the first guide of the other kinds.
    Source rest;           // Cut: where the part past `cut` comes from.
    int cut=0;             // Rows above it, or with 32 added, columns left of it.
    bool led=false;        // Text: `from` is a useful guide.
    bool over=false;       // Text: so is whatever was in this place.
    enum Base { Border, Here, There } base=Border;
    int step=0;            // Photo: zero is exact.
    // The two parts of a cut tile.
    Box first(Box b) const {return cut<edge?Box{b.x,b.y,b.width,cut}:Box{b.x,b.y,cut-edge,b.height};}
    Box second(Box b) const {
        const Box f=first(b);
        return cut<edge?Box{b.x,b.y+f.height,b.width,b.height-f.height}:Box{b.x+f.width,b.y,b.width-f.width,b.height};
    }
};
// Everything one coder has learned. Small updates always use the first pen.
// Large ones may be shared out between several, each drawing its own part of
// the screen at the same time as the others.
struct Pen {
    explicit Pen(bool first=false) : first(first) {}
    const bool first;
    Pixels pixels;
    Wave wave;
    Film film;
    std::unique_ptr<Letters> letters;    // Only for the newer way.
    Tree<4> spans;
    Film::Plan plan;
    std::vector<int> filmed;   // Tiles of this packet that wait for the last touch.
    Source recent[4];
    Bit next[2],backward,recut[2],led[2],over[2],based[2],reuse[4][4];
    Tree<2> kinds[4];
    Tree<6> positions;
    Number gap[2],ages,far[2];
    Tree<4> steps;
    Tree<5> finer;
    Bit changed;
    int step=0;
    int last=-1,follows=0,previous=0,wasLed=0,wasOver=0,cuts[2]{1,2};
    // Room to work on one tile, with the pixels around it.
    static constexpr int wide=edge+16;
    Pixel block[wide*(edge+2)]{},hints[2][(edge+2)*(edge+1)]{};
};
class Canvas {
public:
    static constexpr int most=8;    // Pens that may share one packet.
    Canvas(int w,int h) : memory(w,h,tiles(w,h)),drawn(std::size_t(memory.count)),trails(std::size_t(memory.count)) {pens[0].reset(new Pen(true));}
    Memory memory;
    // Pictures that aren't exact yet are drawn by film.h, not wave.h. Both
    // computers have to know it, and must agree from the first packet on.
    bool finer=false;
    // This packet spells new colors the short way.
    bool quick=false;
    std::shared_ptr<Crew> crew=Crew::shared();
    // Tiles kept for one display: the screen, its successor and a handful of
    // earlier ones. Part of the format, since both sides must agree.
    static int tiles(int w,int h) {
        const int screen=((w+edge-1)/edge)*((h+edge-1)/edge);
        return std::max(3*screen,std::min(8*screen,16384));
    }
    Pen &pen(int i) {
        if (!pens[i]) pens[i].reset(new Pen);
        return *pens[i];
    }
    // Keep a copy of this screen. Every older one is now one step further back.
    void remember() {
        memory.remember();
        for (auto &p:pens) if (p) for (auto &s:p->recent) if (s.age) ++s.age;
    }
    // Start a packet. What was learned carries over from the one before.
    void start(int keep) {
        memory.forget(keep);
        memory.begin();
        waiting.clear();
        std::fill(drawn.begin(),drawn.end(),Byte(0));
    }
    // Code and draw one step on a tile from `from` up to `until`. Pens may do
    // this at the same time. Each sees only its own tiles as they are now and
    // the rest as they were before the packet, so who comes first never matters.
    // In the newer way text comes in runs of tiles side by side. `most` says how
    // many moves there are, for the writer all of one run. Returns how many
    // tiles were drawn.
    template<class C> int draw(C &c,Pen &p,Move *moves,int most,const Pixel *want,int wantStride,int from,int until) {
        Move &m=moves[0];
        place(c,p,m.id);
        // No tile is drawn twice in one packet.
        require(m.id>=from && m.id<until && !std::exchange(drawn[std::size_t(m.id)],Byte(1)));
        m.kind=Move::Kind(p.kinds[p.previous].code(c,m.kind));
        p.previous=m.kind;
        const Box b=memory.box(m.id);
        Pixel *to=memory.at(b.x,b.y);
        const int stride=memory.stride;
        if (m.kind<=Move::Cut) require(until-from==memory.count);
        else if (!waiting.empty()) flush();
        if (m.kind==Move::Copy) {
            source(c,p,m.from,0);
            inside(m.from,b);
            waiting.push_back(m);
            return 1;
        } else if (m.kind==Move::Cut) {
            // The edge of something that moved or opened. One straight line
            // separates two places that are both already known.
            int index=m.cut==p.cuts[0]?0:m.cut==p.cuts[1]?1:2;
            index=pick(c,p.recut[0],p.recut[1],index);
            m.cut=index<2?p.cuts[index]:p.positions.code(c,m.cut);
            if (index) {p.cuts[1]=p.cuts[0];p.cuts[0]=m.cut;}
            const int at=m.cut&(edge-1);
            require(at>0 && at<(m.cut<edge?b.height:b.width));
            source(c,p,m.from,1);source(c,p,m.rest,2);
            inside(m.from,m.first(b));inside(m.rest,m.second(b));
            waiting.push_back(m);
            return 1;
        } else if (m.kind==Move::Text && finer) {
            const int count=1+p.spans.code(c,most-1);
            require(count<=most && m.id%memory.cols+count<=memory.cols && m.id+count<=until);
            for (int i=1;i<count;++i) {
                moves[i].id=m.id+i;moves[i].kind=Move::Text;
                require(!std::exchange(drawn[std::size_t(m.id+i)],Byte(1)));
            }
            words(c,p,moves,count,want,wantStride,from,until);
            p.last=m.id+count-1;
            return count;
        } else if (m.kind==Move::Text) {
            Pixel *at=surround(p,b,m.id,from,until);
            if (!p.pixels.blank(c,at,Pen::wide,want,wantStride,b.width,b.height)) {
                Guide guides[2];
                m.led=c.bit(p.led[p.wasLed],m.led);p.wasLed=m.led;
                if (m.led) {
                    source(c,p,m.from,3);
                    guides[0]=guide(p.hints[0],m.from,b);
                }
                m.over=c.bit(p.over[p.wasOver],m.over);p.wasOver=m.over;
                if (m.over) guides[1]=guide(p.hints[1],{},b);
                p.pixels.code(c,at,Pen::wide,want,wantStride,b.width,b.height,guides[0],guides[1]);
            }
            carry(to,stride,at,Pen::wide,b.width,b.height);
        } else {
            if (finer) {
                if (c.bit(p.changed,m.step!=p.step)) p.step=p.finer.code(c,m.step);
                m.step=p.step;
                if (m.step) {film(c,p,m,want,wantStride,from,until);return 1;}
            }
            m.base=Move::Base(pick(c,p.based[0],p.based[1],m.base));
            if (!finer) m.step=p.steps.code(c,m.step);
            require(m.step<=Wave::coarsest);
            Pixel below[Memory::area];
            if (m.base==Move::There) {
                source(c,p,m.from,3);
                inside(m.from,b);
                memory.fetch(m.from.age,b.x+m.from.dx,b.y+m.from.dy,b.width,b.height,below,edge);
            } else if (m.base==Move::Here) carry(below,edge,to,stride,b.width,b.height);
            else std::fill_n(below,Memory::area,border(surround(p,b,m.id,from,until),Pen::wide,b));
            Waves waves,seen;
            if constexpr (C::writing) Wave::measure(waves,want,wantStride,below,edge,b.width,b.height);
            p.wave.code(c,waves,seen,m.step);
            Wave::apply(seen,to,stride,below,edge,b.width,b.height);
        }
        memory.store(m.id);
        return 1;
    }
    // Copies and cuts come from before the packet, so any number of them can be
    // drawn at once, in any order. They wait for this, or for the first step
    // that may look at them.
    void flush() {
        crew->split(waiting.size(),256,[&](std::size_t first,std::size_t end){
            for (auto i=first;i<end;++i) perform(waiting[i]);
        });
        waiting.clear();
    }
    // The last touch, once everything in a packet is drawn: soften the lines
    // between blocks of pictures that aren't exact, then store those tiles.
    // Nothing else is touched, and no line reaches into another.
    void finish() {
        // A tile that was planned anew may have become a cut after the others.
        flush();
        filmed.clear();
        for (auto &p:pens) if (p) {filmed.insert(filmed.end(),p->filmed.begin(),p->filmed.end());p->filmed.clear();}
        if (filmed.empty()) return;
        for (const bool below:{false,true}) crew->split(filmed.size(),96,[&](std::size_t first,std::size_t end){
            for (auto i=first;i<end;++i) {
                const int id=filmed[i];
                const Box b=memory.box(id);
                const bool edge=below?id<memory.cols:!(id%memory.cols);
                Film::soften(memory.at(b.x,b.y),memory.stride,trails[std::size_t(id)],
                             edge?nullptr:&trails[std::size_t(id-(below?memory.cols:1))],below,b.width,b.height);
            }
        });
        crew->split(filmed.size(),96,[&](std::size_t first,std::size_t end){for (auto i=first;i<end;++i) memory.store(filmed[i]);});
        for (int id:filmed) trails[std::size_t(id)].step=0;
    }
    // Light, orange and green of a tile that should be shown. A narrow one
    // continues past the edge of the display.
    static void separate(Field &to,const Pixel *from,int stride,Box b) {
        Pixel line[edge];
        for (int y=0;y<edge;++y) {
            const Pixel *at=from+std::ptrdiff_t(std::min(y,b.height-1))*stride;
            if (b.width<edge) {
                std::copy_n(at,b.width,line);
                std::fill_n(line+b.width,edge-b.width,at[b.width-1]);
                at=line;
            }
            for (int x=0;x<edge;x+=8) to.take(at+x,x,y);
        }
    }
    // What a tile would take as film at some steps, in 1/256 of a bit, if its
    // surroundings looked as they should. Changes nothing.
    template<std::size_t N> void price(Film &film,Film::Plan &plan,int id,const Pixel *want,int wantStride,const int (&steps)[N],std::uint64_t (&bits)[N]) {
        const Box b=memory.box(id);
        Field wish,shown;
        separate(wish,want,wantStride,b);
        beside(shown,b,[&](int,int,int x,int y,int w,int h,Pixel *to,int stride){
            carry(to,stride,want+std::ptrdiff_t(y)*wantStride+x,wantStride,w,h);
        });
        const auto old=[&](int x,int y,int w,int h,Pixel *to,int stride){memory.fetch(0,b.x+x,b.y+y,w,h,to,stride);};
        for (std::size_t i=0;i<N;++i) bits[i]+=film.price(plan,wish,shown,steps[i],old,trails[std::size_t(id)]);
    }
    // The average color along the left and top, a first guess at a new tile.
    static Pixel border(const Pixel *at,int stride,Box b) {
        int sum[3]{};
        for (int y=0;y<b.height;++y) add(sum,at[std::ptrdiff_t(y)*stride-1]);
        for (int x=0;x<b.width;++x) add(sum,at[x-stride]);
        const int n=b.width+b.height;
        return 0xff000000u|Pixel(sum[0]/n)<<16|Pixel(sum[1]/n)<<8|Pixel(sum[2]/n);
    }
private:
    static void add(int *sum,Pixel p) {sum[0]+=p>>16&255;sum[1]+=p>>8&255;sum[2]+=p&255;}
    // One of three choices. The first is the common one.
    template<class C> static int pick(C &c,Bit &other,Bit &third,int value) {
        return c.bit(other,value!=0)?1+c.bit(third,value==2):0;
    }
    void perform(const Move &m) {
        const Box b=memory.box(m.id);
        const auto bring=[&](const Source &s,Box part){
            memory.fetch(s.age,part.x+s.dx,part.y+s.dy,part.width,part.height,memory.at(part.x,part.y),memory.stride);
        };
        if (m.kind==Move::Cut) {bring(m.from,m.first(b));bring(m.rest,m.second(b));}
        else {
            bring(m.from,b);
            if (!m.from.dx && !m.from.dy) return memory.restore(m.from.age,m.id);
        }
        memory.store(m.id);
    }
    static void require(bool ok) {if (!ok) throw std::runtime_error("Invalid Weave update.");}
    void inside(const Source &s,Box b) const {
        require(s.age>=0 && s.age<=memory.screens() && b.x+s.dx>=0 && b.y+s.dy>=0 &&
                b.x+s.dx+b.width<=memory.width && b.y+s.dy+b.height<=memory.height);
    }
    // A tile's place in the pen's block, after bringing in what surrounds it:
    // two rows above, two columns to the left and one to the right.
    Pixel *surround(Pen &p,Box b,int id,int from,int until) {
        Pixel *at=p.block+2*Pen::wide+8;
        const Pixel *here=memory.at(b.x,b.y);
        const bool all=until-from==memory.count;
        const auto bring=[&](int across,int down,int x,int y,int w,int h){
            const int col=b.x/edge+across,row=b.y/edge+down,other=id+down*memory.cols+across;
            // Beyond the display everything is always black.
            if (all || col<0 || row<0 || col>=memory.cols || (other>=from && other<until))
                carry(at+std::ptrdiff_t(y)*Pen::wide+x,Pen::wide,here+std::ptrdiff_t(y)*memory.stride+x,memory.stride,w,h);
            else memory.fetch(0,b.x+x,b.y+y,w,h,at+std::ptrdiff_t(y)*Pen::wide+x,Pen::wide);
        };
        bring(-1,-1,-2,-2,2,2);bring(0,-1,0,-2,b.width,2);bring(1,-1,b.width,-2,1,2);
        bring(-1,0,-2,0,2,b.height);bring(1,0,b.width,0,1,b.height);
        return at;
    }
    // The line above a tile, twice as wide, and the one to its left. Beyond the
    // display they continue with whatever is nearest.
    // `bring` gets pixels of the tile that is so many across and down from here.
    template<class F> void beside(Field &to,Box b,F &&bring) const {
        constexpr int n=edge;
        const int col=b.x/n,row=b.y/n;
        Pixel top[2*n+8],side[n+8];
        const int wide=std::min(2*n,memory.width-b.x);
        if (row) {
            bring(0,-1,0,-1,std::min(n,wide),1,top+8,n);
            if (wide>n) bring(1,-1,n,-1,wide-n,1,top+8+n,n);
            std::fill_n(top+8+wide,2*n-wide,top[7+wide]);
        }
        if (col) {
            bring(-1,0,-1,0,1,b.height,side,1);
            std::fill_n(side+b.height,n-b.height,side[b.height-1]);
        }
        if (!row) std::fill_n(top+8,2*n,col?side[0]:0xff808080u);
        if (!col) std::fill_n(side,n,top[8]);
        top[7]=top[8];
        if (row && col) bring(-1,-1,-1,-1,1,1,top+7,1);
        std::fill_n(top,7,top[7]);
        for (int x=-8;x<2*n;x+=8) to.take(top+8+x,x,-1);
        Field left;
        for (int y=0;y<n;y+=8) {
            left.take(side+y,0,0);
            for (int p=0;p<3;++p) for (int i=0;i<8;++i) *to.at(p,-1,y+i)=*left.at(p,i,0);
        }
    }
    // Text on tiles side by side.
    template<class C> void words(C &c,Pen &p,Move *moves,int count,const Pixel *want,int wantStride,int from,int until) {
        if (!p.letters) p.letters.reset(new Letters(p.first));
        auto &l=*p.letters;
        l.quick=quick;
        const int id=moves[0].id;
        const Box b=memory.box(id);
        const bool all=until-from==memory.count;
        Pixel *at=l.at();
        // What lies around them, from the picture as it is now where this pen
        // may look, and from before the packet elsewhere.
        const auto bring=[&](int other,int x,int y,int w,int h){
            Pixel *to=at+std::ptrdiff_t(y)*Letters::wide+x;
            if (all || (other>=from && other<until)) carry(to,Letters::wide,memory.at(b.x+x,b.y+y),memory.stride,w,h);
            else memory.fetch(0,b.x+x,b.y+y,w,h,to,Letters::wide);
        };
        int width=0;
        for (int i=0;i<count;++i) {
            l.parts[i]={};
            l.parts[i].w=memory.box(id+i).width;
            bring(id+i-memory.cols,width,-2,l.parts[i].w,2);
            width+=l.parts[i].w;
        }
        // Beyond the display everything is black, and no tile's own.
        const bool leftmost=!b.x,rightmost=b.x+width>=memory.width;
        bring(leftmost?from:id-memory.cols-1,-2,-2,2,2);bring(leftmost?from:id-1,-2,0,2,b.height);
        bring(rightmost?from:id-memory.cols+count,width,-2,4,2);bring(rightmost?from:id+count,width,0,4,b.height);
        for (int i=0;i<count;++i) {
            auto &part=l.parts[i];
            Move &m=moves[i];
            const Box own=memory.box(m.id);
            const Pixel *wish=C::writing?want+i*edge:nullptr;
            part.empty=l.blank(c,at+i*edge,wish,wantStride,part.w,b.height,i && l.parts[i-1].empty);
            if (part.empty) continue;
            m.led=c.bit(p.led[p.wasLed],m.led);p.wasLed=m.led;
            if (m.led) {
                source(c,p,m.from,3);
                part.guides[0]=guide(l.hints[i][0],m.from,own);
            }
            m.over=c.bit(p.over[p.wasOver],m.over);p.wasOver=m.over;
            if (m.over) part.guides[1]=guide(l.hints[i][1],{},own);
        }
        l.code(c,want,wantStride,count,b.height);
        carry(memory.at(b.x,b.y),memory.stride,at,Letters::wide,width,b.height);
        for (int i=0;i<count;++i) memory.store(id+i);
    }
    template<class C> void film(C &c,Pen &p,const Move &m,const Pixel *want,int wantStride,int from,int until) {
        const Box b=memory.box(m.id);
        Field wish,shown;
        if constexpr (C::writing) separate(wish,want,wantStride,b);
        const bool all=until-from==memory.count;
        beside(shown,b,[&](int across,int down,int x,int y,int w,int h,Pixel *to,int stride){
            const int other=m.id+down*memory.cols+across;
            if (all || (other>=from && other<until)) carry(to,stride,memory.at(b.x+x,b.y+y),memory.stride,w,h);
            else memory.fetch(0,b.x+x,b.y+y,w,h,to,stride);
        });
        const auto old=[&](int x,int y,int w,int h,Pixel *to,int stride){memory.fetch(0,b.x+x,b.y+y,w,h,to,stride);};
        // Other pens may be busy with tiles before this pen's own.
        const auto near=[&](bool there,int id){return there && id>=from?&trails[std::size_t(id)]:nullptr;};
        auto &trail=trails[std::size_t(m.id)];
        p.film.code(c,p.plan,C::writing?&wish:nullptr,shown,m.step,old,near(m.id%memory.cols,m.id-1),near(true,m.id-memory.cols),trail);
        trail=p.plan.trail(m.step);
        p.filmed.push_back(m.id);
        Pixel line[edge];
        for (int y=0;y<b.height;++y) {
            Pixel *to=memory.at(b.x,b.y+y);
            if (b.width==edge) for (int x=0;x<edge;x+=8) shown.give(to+x,x,y);
            else {
                for (int x=0;x<edge;x+=8) shown.give(line+x,x,y);
                std::copy_n(line,b.width,to);
            }
        }
    }
    // A guide may hang over the edge of the display. It is only a hint.
    Guide guide(Pixel *hint,const Source &s,Box b) {
        require(s.age>=0 && s.age<=memory.screens() && std::abs(s.dx)<=8192 && std::abs(s.dy)<=8192);
        constexpr int wide=edge+2;
        memory.fetch(s.age,b.x+s.dx-1,b.y+s.dy-1,b.width+2,b.height+1,hint,wide);
        return {hint+wide+1,wide};
    }
    template<class C> void place(C &c,Pen &p,int &id) {
        // Tiles usually follow one another. A packet may also jump back, to
        // finish what matters most before the rest.
        const int expected=p.last+1;
        if (!c.bit(p.next[p.follows],id!=expected)) {id=expected;p.follows=0;}
        else {
            p.follows=1;
            const int back=c.bit(p.backward,id<expected);
            const auto distance=p.gap[back].code(c,std::uint32_t(back?expected-id-1:id-expected-1));
            require(distance<std::uint32_t(memory.count));
            id=back?expected-int(distance)-1:expected+1+int(distance);
        }
        require(id>=0 && id<memory.count);
        p.last=id;
    }
    template<class C> void source(C &c,Pen &p,Source &s,int use) {
        auto &again=p.reuse[use];
        auto &recent=p.recent;
        int index=0;
        if constexpr (C::writing) while (index<4 && !(recent[index]==s)) ++index;
        if (!c.bit(again[0],index!=0)) {s=recent[0];return;}
        if (!c.bit(again[1],index==4)) {
            index=1+pick(c,again[2],again[3],index-1);
            s=recent[index];
        } else {
            index=3;
            s.age=int(p.ages.code(c,std::uint32_t(s.age)));
            s.dx=shift(c,p.far[0],s.dx);s.dy=shift(c,p.far[1],s.dy);
        }
        for (;index;--index) recent[index]=recent[index-1];
        recent[0]=s;
    }
    template<class C> int shift(C &c,Number &far,int v) {
        const auto size=far.code(c,std::uint32_t(std::abs(v)));
        require(size<=8192);
        return size && c.raw(v<0,1)?-int(size):int(size);
    }
    std::unique_ptr<Pen> pens[most];
    std::vector<Move> waiting;
    std::vector<Byte> drawn;
    std::vector<Film::Trail> trails;
    std::vector<int> filmed;
};
}
