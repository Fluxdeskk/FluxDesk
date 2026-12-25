#include "screen.h"
#include "canvas.h"
#include "finder.h"
#include <cmath>

namespace weave {
namespace {
// Packet header: flags, remembered screens to keep, number of tiles. If pens
// shared the work, each adds its own bytes after the first, and a table at the
// very end says where each begins on the screen, its tiles and its bytes.
enum Flag : Byte { Remember=1, Whole=2, Exact=4, Shared=8, Finer=16, Quick=32 };
constexpr std::size_t head=4,entry=7;
constexpr Pixel opaque=0xff000000u;
// Copy pixels that changed, forcing the unused byte to a known value.
bool absorb(Pixel *to,const Byte *from,int n) {
    int i=0;
    bool changed=false;
#ifdef WEAVE_SSE2
    const auto full=_mm_set1_epi32(int(opaque));
    for (;i+4<=n;i+=4) {
        auto *p=reinterpret_cast<__m128i *>(to+i);
        const auto v=_mm_or_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(from+4*i)),full);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(v,_mm_loadu_si128(p)))!=0xffff) {_mm_storeu_si128(p,v);changed=true;}
    }
#elif defined(WEAVE_NEON)
    for (;i+4<=n;i+=4) {
        const auto v=vorrq_u32(vreinterpretq_u32_u8(vld1q_u8(from+4*i)),vdupq_n_u32(opaque));
        if (vminvq_u32(vceqq_u32(v,vld1q_u32(to+i)))!=~0u) {vst1q_u32(to+i,v);changed=true;}
    }
#endif
    for (;i<n;++i) {
        Pixel v;
        std::memcpy(&v,from+4*i,4);
        v|=opaque;
        if (to[i]!=v) {to[i]=v;changed=true;}
    }
    return changed;
}
// Which rows and which columns of two tiles agree, and how many pixels.
struct Match {
    std::uint32_t rows=0,columns=~0u;
    int pixels=0;
};
Match compare(const Pixel *a,int aStride,const Pixel *b,int bStride,int w,int h) {
    Match m;
    const auto all=leading(w);
    for (int y=0;y<h;++y,a+=aStride,b+=bStride) {
        const auto row=agree(a,b)&all;
        m.rows|=std::uint32_t(row==all)<<y;
        m.columns&=row;
        m.pixels+=std::popcount(row);
    }
    return m;
}
// Letters, however dense or colorfully smoothed, are drawn in a few dozen
// shades per tile. Photographs use hundreds. `fresh` counts pixels that neither
// repeat a neighbor nor continue a drawn gradient, `shades` the different
// colors among those up to `plenty`, and `novel` the ones where something
// changed since `before`. `steep` is how far some of them, one in every row,
// are from the nearest neighbor: a lot in letters, next to nothing in a sky.
// `edges` counts pixels unlike the one before or above, and `sharpest` is the
// largest step at some of those.
struct Texture {
    static constexpr int plenty=128;
    int fresh=0,shades=0,novel=0,steep=0,edges=0,sharpest=0;
};
// How different two colors look, four for every level of all channels.
int apart(Pixel a,Pixel b) {
    const auto c=[&](int s){return std::abs(int(a>>s&255)-int(b>>s&255));};
    return c(16)+2*c(8)+c(0);
}
Texture texture(const Pixel *p,int stride,const Pixel *before,int beforeStride,int w,int h) {
    Texture t;
    Pixel seen[256]{};
    const auto inside=leading(w)&~1u;
    int rows=0;
    for (int y=1;y<h;++y) {
        const Pixel *row=p+std::ptrdiff_t(y)*stride,*up=row-stride;
        const auto across=~agree(row,row-1)&inside,down=~agree(row,up)&inside;
        if (!(across|down)) continue;
        t.edges+=std::popcount(across|down);
        if (across) {const int x=std::countr_zero(across);t.sharpest=std::max(t.sharpest,apart(row[x],row[x-1]));}
        if (down) {const int x=std::countr_zero(down);t.sharpest=std::max(t.sharpest,apart(row[x],up[x]));}
        auto fresh=across&down&~agree(row,up-1);
        if (fresh) fresh&=~sloped(row,up);
        if (!fresh) continue;
        t.fresh+=std::popcount(fresh);
        const int x=std::countr_zero(fresh);
        t.steep+=std::min(apart(row[x],row[x-1]),apart(row[x],up[x]));++rows;
        t.novel+=std::popcount(fresh&~agree(row,before+std::ptrdiff_t(y)*beforeStride));
        for (;fresh && t.shades<Texture::plenty;fresh&=fresh-1) {
            const Pixel v=row[std::countr_zero(fresh)];
            std::uint32_t at=v*0x9e3779b1u>>24;
            while (seen[at] && seen[at]!=v) at=(at+1)&255;
            if (!seen[at]) {seen[at]=v;++t.shades;}
        }
    }
    t.steep/=std::max(1,rows);
    return t;
}
// Smoothed letters can show as many shades as a photograph. What sets them apart
// is a background of one color with steep edges on it.
enum class Lettering { No, Likely, Surely };
Lettering lettered(const Pixel *p,int stride,int w,int h) {
    // Any color that covers a fifth of the tile leads in a sample of it.
    Pixel sample[64];
    int count=0,best=0;
    for (int y=2;y<h;y+=4) for (int x=2;x<w;x+=4) sample[count++]=p[std::ptrdiff_t(y)*stride+x];
    Pixel paper=*p;
    for (int i=0;i<count;++i) {
        int same=0;
        for (int k=i;k<count;++k) same+=sample[k]==sample[i];
        if (same>best) {best=same;paper=sample[i];}
    }
    Pixel sheet[edge];
    std::fill_n(sheet,edge,paper);
    const auto inside=leading(w)&~1u;
    // Pixels in the middle of others unlike their neighbors are rare in letters.
    std::uint32_t above=0,middle=0;
    int common=std::popcount(agree(p,sheet)&leading(w)),fresh=0,inner=0,steep=0;
    for (int y=1;y<h;++y) {
        const Pixel *row=p+std::ptrdiff_t(y)*stride,*up=row-stride;
        common+=std::popcount(agree(row,sheet)&leading(w));
        const auto now=~(agree(row,row-1)|agree(row,up)|agree(row,up-1)|sloped(row,up))&inside;
        inner+=std::popcount(middle&now);
        middle=now&now<<1&now>>1&above;above=now;
        fresh+=std::popcount(now);
        for (auto left=now;left;left&=left-1) {
            const int x=std::countr_zero(left);
            steep+=std::min(apart(row[x],row[x-1]),apart(row[x],up[x]));
        }
    }
    const int total=w*h,step=steep/std::max(1,fresh);
    if (common*5>=total*2 && step>=100 && inner*3<=fresh) return Lettering::Surely;
    return (common*4>=total && step>=40 && (step>=56 || inner*20<=fresh*9)) || (common*11>=total*2 && step>=96)?Lettering::Likely:Lettering::No;
}
// How much fine detail a difference holds: the sum of steps along it.
int detail(const Pixel *a,int aStride,const Pixel *b,int bStride,int w,int h) {
    int total=0;
    for (int y=0;y<h;y+=2) {
        const Pixel *p=a+std::ptrdiff_t(y)*aStride,*q=b?b+std::ptrdiff_t(y)*bStride:nullptr;
        const auto at=[&](int x){return int(p[x]>>8&255)-(q?int(q[x]>>8&255):0);};
        int x=1;
        auto sum=four(0);
        for (;x+8<=w;x+=8) {
            auto step=channel(p+x,8)-channel(p+x-1,8);
            if (q) step=step-(channel(q+x,8)-channel(q+x-1,8));
            sum=sum+pairs(size(step),eight(1));
        }
        total+=weave::sum(sum);
        for (;x<w;++x) total+=std::abs(at(x)-at(x-1));
    }
    return total;
}
}
struct HostScreen::State {
    struct Cell {
        std::int64_t changed=0;
        std::uint8_t rush=0;  // Quick changes in a row. Video never stops at two.
        std::int64_t born=0;  // When the viewer's pixels first appeared anywhere.
        bool dirty=false;     // The viewer's pixels differ from the display.
        bool touched=false;   // That needs checking.
        bool painted=false;   // New content is in view, though not yet exact.
        bool planned=false;
        bool soft=false;      // The viewer's pixels approximate something.
        bool saved=false;     // They also exist on a remembered screen.
        std::int64_t drawn=0; // When this place was last updated.
        std::uint8_t step=0;
        std::uint8_t costly=0; // Updates in a row that were expensive for text.
        std::uint16_t fresh=0;
        Move move;
    };
    State(int w,int h) : canvas(w,h),memory(canvas.memory),want(std::size_t(memory.stride)*(h+2*Memory::margin),opaque),
        cells(std::size_t(memory.count)) {}
    Canvas canvas;
    Memory &memory;
    Crew &crew=*canvas.crew;
    std::vector<Pixel> want;
    std::vector<Cell> cells;
    // Where content is on the current screen, and where it was on remembered
    // ones. Newer sightings replace older ones, so the two are kept apart.
    Finder here,past;
    std::vector<int> drawn;         // Tiles not yet entered in `here`.
    bool archived=true;             // The newest remembered screen is in `past`.
    // What the search for one stretch of the screen has turned up.
    struct Plan {
        std::vector<Source> known;  // Places that explained a tile lately, best first.
        std::vector<Source> hints;  // Places that share some mark with a tile.
        int cut=0;                  // Where the last split tile was divided.
    } plan;
    // Tells what a tile would take as a picture, one for each helper. It never
    // learns, so its answers don't depend on what was drawn before.
    struct Judge {Film film;Film::Plan plan;};
    std::unique_ptr<Judge> judges[Crew::most];
    bool thorough=false;            // Slow connection. Every byte is worth a thought.
    std::uint32_t era=1;
    Progress done;
    bool first=true;
    int focusX=-1,focusY=-1;
    int layer=-1,goal=0;            // Sharpening from one step to the next.
    int paging=0,pageStep=0;        // Pictures left to show, and how finely.
    // How the last picture of a film was rounded, and when. What it left of its
    // share of the connection is saved for a sharper one.
    int filmStep=0;
    std::int64_t filmAt=0;
    double saved=0,filmPrice=0;     // The price is in bytes for each tile.
    bool worded=false;              // The last packet carried text.
    std::int64_t workedAt=-1000000; // When something new last showed where the person works.
    std::int64_t apart=0;           // Time that the host leaves between pictures.
    unsigned turn=0;                // Counts packets, to look closely at a film now and then.

    Pixel *at(int x,int y) {return want.data()+std::size_t(y+Memory::margin)*memory.stride+x+Memory::margin;}
    const Pixel *at(Box b) {return at(b.x,b.y);}
    bool holds(const Source &f,Box b) {
        return f.age<=memory.screens() && memory.same(f.age,b.x+f.dx,b.y+f.dy,at(b),memory.stride,b.width,b.height);
    }
    static void prefer(Plan &p,const Source &s) {
        auto it=std::find(p.known.begin(),p.known.end(),s);
        if (it==p.known.end()) {
            if (p.known.size()>=12) p.known.pop_back();
            p.known.insert(p.known.begin(),s);
        } else std::rotate(p.known.begin(),it,it+1);
    }
    // Decide how to draw these tiles, with help if there are many.
    template<class F> void decide(const std::vector<int> &ids,F &&choose) {
        const int helpers=ids.size()>=400?crew.size():1;
        if (helpers==1) {
            for (int id:ids) choose(plan,id,0);
            return;
        }
        std::vector<Plan> plans(std::size_t(helpers),plan);
        crew.run(helpers,[&](int k){
            const auto from=ids.size()*std::size_t(k)/std::size_t(helpers),until=ids.size()*std::size_t(k+1)/std::size_t(helpers);
            for (auto i=from;i<until;++i) choose(plans[std::size_t(k)],ids[i],k);
        });
        // Put the best of every stretch first.
        plan={};plan.cut=plans[0].cut;
        for (std::size_t i=0;i<12;++i) for (const auto &p:plans) {
            const auto add=[&](std::vector<Source> &to,const std::vector<Source> &from,std::size_t most){
                if (i<from.size() && to.size()<most && std::find(to.begin(),to.end(),from[i])==to.end()) to.push_back(from[i]);
            };
            add(plan.known,p.known,12);add(plan.hints,p.hints,8);
        }
    }
    bool recall(Plan &p,int id) {
        const Box b=memory.box(id);
        for (std::size_t i=0;i<p.known.size();++i) if (holds(p.known[i],b)) {
            const Source s=p.known[i];
            if (i) prefer(p,s);
            return copy(id,s);
        }
        return false;
    }
    bool copy(int id,const Source &s) {
        auto &c=cells[std::size_t(id)];
        c.move.id=id;c.move.kind=Move::Copy;c.move.from=s;c.move.rest={};c.planned=true;
        return true;
    }
    bool plain(Box b) {
        const Pixel *p=at(b);
        for (int y=0;y<b.height;++y) if (!uniform(p+std::ptrdiff_t(y)*memory.stride,*p,b.width)) return false;
        return true;
    }
    bool seek(Plan &p,int id) {
        if (recall(p,id)) return true;
        const Box b=memory.box(id);
        // An empty tile is cheaper to say than to find.
        if (plain(b)) return false;
        if (const int age=memory.recurs(id,at(b),memory.stride)) {
            const Source s{age,0,0};
            prefer(p,s);return copy(id,s);
        }
        Source tried[8];
        int tries=0,looks=0;
        bool found=false;
        Finder::marks(at(0,0),memory.stride,memory.width,memory.height,b,[&](int x,int y,std::uint64_t h){
            for (const Finder *finder:{&here,&past}) {
                Finder::Place at;
                if (!finder->look(h,at) || (finder==&past && era-at.era>std::uint32_t(memory.screens()))) continue;
                const Source s{finder==&here?0:int(era-at.era),at.x-x,at.y-y};
                if (std::find(tried,tried+tries,s)!=tried+tries) continue;
                tried[tries++]=s;
                if (holds(s,b)) {prefer(p,s);found=copy(id,s);return false;}
                // Not all of this tile came from there. Part of it may have.
                if (p.hints.size()<8 && std::find(p.hints.begin(),p.hints.end(),s)==p.hints.end()) p.hints.push_back(s);
                if (tries==8) return false;
            }
            return ++looks<24;
        });
        return found;
    }
    // Whether a tile is a picture rather than text. A rough picture of a
    // photograph takes a fraction of a bit for each of its pixels. Letters need
    // nearly as much that way as they do exactly. `follow` if it may have moved.
    bool pictured(int id,int fresh,int helper,bool follow) {
        auto &judge=judges[helper];
        if (!judge) judge.reset(new Judge);
        judge->film.anew=!follow;
        std::uint64_t bits[1]{};
        canvas.price(judge->film,judge->plan,id,at(memory.box(id)),memory.stride,{19},bits);
        return std::uint64_t(fresh)*7*128>bits[0]+30*256;
    }
    // A tile that isn't all in one place already. Two places split by a line
    // will do. Otherwise its pixels have to be sent.
    void paint(Plan &own,int id,int helper) {
        auto &c=cells[std::size_t(id)];
        const Box b=memory.box(id);
        const int w=b.width,h=b.height,total=w*h;
        auto &m=c.move;
        m={};m.id=id;m.kind=Move::Text;c.planned=true;c.fresh=0;
        if (plain(b)) return;
        // What this tile showed before is the first place to look.
        const Pixel *now=memory.at(b.x,b.y);
        constexpr int most=7;
        Source places[most];
        Match matches[most];
        int count=1,best=0;
        matches[0]=compare(at(b),memory.stride,now,memory.stride,w,h);
        Pixel other[Memory::area];
        for (const auto *list:{&own.known,&own.hints}) for (const auto &k:*list) {
            if (count==most) break;
            if (k.age>memory.screens() || std::find(places,places+count,k)!=places+count) continue;
            memory.fetch(k.age,b.x+k.dx,b.y+k.dy,w,h,other,edge);
            matches[count]=compare(at(b),memory.stride,other,edge,w,h);
            places[count]=k;
            if (!best || matches[count].pixels>matches[best].pixels) best=count;
            ++count;
        }
        for (int axis=0;axis<2;++axis) {
            // Leading lines from one place and trailing lines from the other.
            // Usually no two places reach far enough to meet.
            int lead=0,trail=0;
            for (int i=0;i<count;++i) {
                const auto same=axis?matches[i].columns:matches[i].rows;
                lead=std::max(lead,std::countr_one(same));
                trail=std::max(trail,std::countl_one(same<<(32-(axis?w:h))));
            }
            if (lead+trail<(axis?w:h)) continue;
            for (int i=0;i<count;++i) for (int j=0;j<count;++j) if (i!=j) {
                const int size=axis?w:h;
                const auto p=axis?matches[i].columns:matches[i].rows,q=(axis?matches[j].columns:matches[j].rows)<<(32-size);
                const int until=std::min(std::countr_one(p),size-1),since=std::max(size-std::countl_one(q),1);
                if (since>until) continue;
                const auto inside=[&](const Source &f,int x,int y,int cw,int ch){
                    return b.x+x+f.dx>=0 && b.y+y+f.dy>=0 && b.x+x+cw+f.dx<=memory.width && b.y+y+ch+f.dy<=memory.height;
                };
                // Keep to the line used last when it fits here too.
                const int before=own.cut-32*axis,at=before>=since && before<=until?before:until;
                if (axis?!inside(places[i],0,0,at,h) || !inside(places[j],at,0,w-at,h):
                         !inside(places[i],0,0,w,at) || !inside(places[j],0,at,w,h-at)) continue;
                m.kind=Move::Cut;m.from=places[i];m.rest=places[j];m.cut=own.cut=at+32*axis;
                prefer(own,m.from);prefer(own,m.rest);
                return;
            }
        }
        const int stays=matches[0].pixels,moved=best?matches[best].pixels:0;
        if (best) m.from=places[best];
        const auto look=texture(at(b),memory.stride,now,memory.stride,w,h);
        const bool crowded=(look.shades>=Texture::plenty && look.fresh*5>total) || look.fresh*9>total*4;
        const bool busy=c.rush>=2;
        const int changed=total-stays;
        // Soft light has few shades, but it takes a lot to send them exactly.
        // All the more if it never rests, like the sky in a film.
        const bool faint=look.sharpest<14 && look.edges*16>total;
        const bool gentle=(look.steep<10 && look.fresh*8>total) || (faint && busy);
        auto letters=Lettering::No;
        if (!gentle && !faint) letters=crowded || busy || thorough?lettered(at(b),memory.stride,w,h):Lettering::Surely;
        // A strip of video along the edge of a tile is still video. Judge what
        // keeps changing by itself, or it would be sent in full every frame.
        // Once sent as film a tile stays film for as long as it moves.
        const bool moving=busy && letters==Lettering::No &&
                          (c.soft || gentle || (changed*4>total && look.novel*2>changed && look.shades>=100));
        // Only what is new here has to be sent. The rest of the tile stays, or
        // came from somewhere else.
        bool natural=letters==Lettering::No && (gentle || crowded) && std::max(stays,moved)*2<total;
        const int news=look.novel+(faint?std::min(changed,look.edges)/12:0);
        if (thorough && !moving && letters!=Lettering::Surely && news*64>total && moved*2<total)
            natural=pictured(id,news,helper,busy && letters==Lettering::No);
        // Text that keeps changing, as while scrolling, stays cheap. Animated
        // drawings can look like it, and their price gives them away.
        const bool film=moving || (busy && c.costly>=3 && changed*12>total && look.novel*5>changed);
        c.fresh=std::uint16_t(look.fresh);
        if (natural || film) {
            m.kind=Move::Photo;
            int least=detail(at(b),memory.stride,nullptr,0,w,h)*7/8;
            const int here=detail(at(b),memory.stride,now,memory.stride,w,h);
            if (here<least) {least=here;m.base=Move::Here;}
            if (moved && b.x+m.from.dx>=0 && b.y+m.from.dy>=0 && b.x+m.from.dx+w<=memory.width && b.y+m.from.dy+h<=memory.height) {
                memory.fetch(m.from.age,b.x+m.from.dx,b.y+m.from.dy,w,h,other,edge);
                if (detail(at(b),memory.stride,other,edge,w,h)<least) m.base=Move::There;
            }
            return;
        }
        m.led=moved*3>total && moved>stays;
        m.over=stays*4>total;
    }
    // Content about to disappear that is stored nowhere else. Anything on
    // view for less than a sixth of a second is probably video.
    bool losing(const std::vector<int> &ids,std::int64_t now) {
        std::vector<Source> moves;
        for (int id:ids) {
            const auto &c=cells[std::size_t(id)];
            if (c.move.kind==Move::Copy && !c.move.from.age && (c.move.from.dx || c.move.from.dy) && moves.size()<4 &&
                std::find(moves.begin(),moves.end(),c.move.from)==moves.end()) moves.push_back(c.move.from);
        }
        int lost=0;
        for (int id:ids) {
            const auto &c=cells[std::size_t(id)];
            if (c.painted || c.soft || c.saved || memory.plain(id) || now-c.born<160000) continue;
            const Box b=memory.box(id);
            const bool stays=std::any_of(moves.begin(),moves.end(),[&](const Source &s){
                const int x=b.x+b.width/2-s.dx,y=b.y+b.height/2-s.dy;
                if (x<0 || y<0 || x>=memory.width || y>=memory.height) return false;
                const auto &d=cells[std::size_t(y/edge)*memory.cols+x/edge];
                return d.dirty && !d.painted && d.move.kind==Move::Copy && d.move.from==s;
            });
            if (!stays && ++lost>=8) return true;
        }
        return false;
    }
    void tidy() {
        auto enter=[](Finder &finder,const Pixel *picture,int stride,int width,int height,Box area,int dx,int dy,std::uint32_t era){
            int marks=0;
            Finder::marks(picture,stride,width,height,area,[&](int x,int y,std::uint64_t h){
                finder.learn(x+dx,y+dy,h,era);return ++marks<40;
            });
        };
        for (int id:drawn) if (!memory.plain(id))
            enter(here,memory.at(0,0),memory.stride,memory.width,memory.height,memory.box(id),0,0,era);
        drawn.clear();
        if (archived || !memory.screens()) return;
        archived=true;
        for (int id=0;id<memory.count;++id) if (!memory.plain(1,id)) {
            // One extra pixel on each side that a mark may read.
            constexpr int wide=edge+9;
            Pixel block[(edge+4)*wide];
            const Box b=memory.box(id);
            memory.fetch(1,b.x-1,b.y-1,wide,edge+4,block,wide);
            enter(past,block+wide+1,wide,std::min(edge+7,memory.width-b.x),std::min(edge+3,memory.height-b.y),
                  {0,0,b.width,b.height},b.x,b.y,era-1);
        }
    }
    // The finest step whose total fits, judged from a spread of the tiles.
    int affordable(const std::vector<int> &ids,std::size_t soon) {
        std::int64_t bits[Wave::coarsest+1]{};
        const std::size_t stride=ids.size()/64+1;
        std::int64_t seen=0;
        for (std::size_t i=0;i<ids.size();i+=stride,++seen) {
            auto &m=cells[std::size_t(ids[i])].move;
            const Box b=memory.box(m.id);
            Waves waves;
            Pixel below[Memory::area];
            // The screen it came from may have been dropped since.
            const Source from=m.base==Move::There && m.from.age<=memory.screens()?m.from:Source{};
            if (m.base==Move::Border) std::fill_n(below,Memory::area,Canvas::border(at(b),memory.stride,b));
            else memory.fetch(from.age,b.x+from.dx,b.y+from.dy,b.width,b.height,below,edge);
            Wave::measure(waves,at(b),memory.stride,below,edge,b.width,b.height);
            Wave::cost(waves,bits);
        }
        for (int step=0;step<Wave::coarsest;++step)
            if (double(bits[step])*double(ids.size())/double(seen)/8<=double(soon)) return step;
        return Wave::coarsest;
    }
    // The same for the newer way. Exact if there is room for that, or else the
    // step at which a sample of the tiles would fit. No finer than `least`.
    int fitting(const std::vector<int> &ids,std::size_t soon,int least=0) {
        // Hardly any picture is exact in less than two bits for each pixel.
        if (!least && soon/ids.size()>=256 && !affordable(ids,soon)) return 0;
        constexpr int steps[]{finest,13,20,27};
        auto &pen=canvas.pen(0);
        std::uint64_t bits[std::size(steps)]{};
        const std::size_t stride=ids.size()/32+1;
        std::size_t seen=0;
        for (std::size_t i=stride/2%ids.size();i<ids.size();i+=stride,++seen) {
            const int id=ids[i];
            canvas.price(pen.film,pen.plan,id,at(memory.box(id)),memory.stride,steps,bits);
        }
        // Bytes halve every few steps. Between two that were tried, so does this.
        const auto need=[&](int step){
            std::size_t i=1;
            while (i+1<std::size(steps) && step>steps[i]) ++i;
            const auto at=[&](std::size_t k){return std::log2((double(bits[k])/256/8+.1)*double(ids.size())/double(seen));};
            const double a=at(i-1),b=at(i);
            return std::exp2(a+(b-a)*(step-steps[i-1])/(steps[i]-steps[i-1]));
        };
        int step=std::max(least,int(finest));
        while (step<Film::coarsest && need(step)>double(soon)) ++step;
        return step;
    }
    // The step for the next picture of a film. Sharper ones cost the most when
    // they are new, so keep to one step until enough is saved for the next.
    // Never below `least`.
    int pace(const std::vector<int> &ids,std::size_t soon,std::int64_t now,int least,bool brisk) {
        // A thirtieth of a second.
        const double share=double(soon)*.3;
        if (!filmStep || filmStep<least || now-filmAt>std::max<std::int64_t>(400000,apart*2)) {
            saved=0;
            return fitting(ids,std::size_t(share),least);
        }
        saved=std::min(saved+share*double(now-filmAt)/33333,share*2);
        // Another scene may need far more. In a hurry, the last picture tells.
        int step=brisk && filmPrice*double(ids.size())<=share*3?filmStep:fitting(ids,std::size_t(share*3),filmStep);
        if (step>filmStep) saved=0;
        else if (saved>share) {step=std::max(filmStep-1,std::max(least,int(finest)));saved-=share*.7;}
        else if (saved<-share*1.5) {step=std::min(filmStep+1,Film::coarsest);saved+=share*.7;}
        return step;
    }
    static constexpr int finest=6;  // Closer than that, exact takes no more.
};
HostScreen::HostScreen(int width,int height,bool finer) : s(new State(width,height)) {s->canvas.finer=finer;}
HostScreen::~HostScreen()=default;
void HostScreen::refine() {if (s->first) s->canvas.finer=true;}
bool HostScreen::behind() const {
    return s->first || std::any_of(s->cells.begin(),s->cells.end(),[](const auto &c){return c.dirty;});
}
Progress HostScreen::progress() const {return s->done;}
bool HostScreen::matches() const {
    const auto &m=s->memory;
    for (int y=0;y<m.height;++y) if (std::memcmp(m.at(0,y),s->at(0,y),std::size_t(m.width)*4)) return false;
    return true;
}
void HostScreen::pace(std::int64_t apart) {s->apart=std::clamp<std::int64_t>(apart,0,1000000);}
void HostScreen::focus(int x,int y) {s->focusX=x;s->focusY=y;}
void HostScreen::update(View frame,std::span<const Box> damage,bool partial,std::int64_t now) {
    auto &m=s->memory;
    if (!frame.bits || frame.width!=m.width || frame.height!=m.height || frame.stride<m.width*4)
        throw std::runtime_error("The display size changed. Share it again.");
    const Box all{0,0,m.width,m.height};
    if (damage.empty() || !partial) damage={&all,1};
    std::int64_t pixels=0;
    for (const Box &r:damage) if (r.width>0 && r.height>0) {
        if (r.x<0 || r.y<0 || r.width>m.width-r.x || r.height>m.height-r.y) throw std::runtime_error("Invalid display update.");
        pixels+=std::int64_t(r.width)*r.height;
    }
    const auto quick=std::max<std::int64_t>(200000,s->apart*3/2+60000);
    // Rows of tiles from `first` up to `end`.
    auto take=[&](int first,int end){
        for (const Box &r:damage) for (int y=std::max(r.y,first*edge);y<std::min(r.y+r.height,end*edge);++y) {
            const Byte *from=frame.bits+std::ptrdiff_t(y)*frame.stride;
            Pixel *to=s->at(0,y);
            auto *row=&s->cells[std::size_t(y/edge)*m.cols];
            for (int x=r.x;x<r.x+r.width;) {
                const int stop=std::min((x/edge+1)*edge,r.x+r.width);
                if (absorb(to+x,from+std::ptrdiff_t(x)*4,stop-x)) {
                    auto &c=row[x/edge];
                    if (c.changed!=now) {
                        c.rush=std::uint8_t(c.changed && now-c.changed<quick?std::min(c.rush+1,9):0);
                        c.changed=now;
                    }
                    c.touched=c.dirty=true;
                    c.planned=c.painted=false;
                }
                x=stop;
            }
        }
    };
    const int helpers=pixels>=500000?std::min(s->crew.size(),m.rows):1;
    if (helpers==1) take(0,m.rows);
    else s->crew.run(helpers,[&](int k){take(m.rows*k/helpers,m.rows*(k+1)/helpers);});
}
Bytes HostScreen::next(const Allowance &allowance,std::int64_t now) {
    auto &m=s->memory;
    auto &cells=s->cells;
    std::vector<int> ids;
    for (int id=0;id<m.count;++id) {
        auto &c=cells[std::size_t(id)];
        if (!c.dirty) continue;
        if (c.touched) {
            c.touched=false;
            const Box b=m.box(id);
            bool same=true;
            for (int y=0;y<b.height && same;++y) same=!std::memcmp(s->at(b.x,b.y+y),m.at(b.x,b.y+y),std::size_t(b.width)*4);
            if (same) {c.dirty=false;c.soft=false;continue;}
        }
        ids.push_back(id);
    }
    if (ids.empty() && !s->first) return {};
    m.begin();
    s->plan.hints.clear();
    std::vector<int> fresh;
    // What was film a moment ago and changes in every picture still is. Asking
    // whether it became text takes longer than drawing it, so ask now and then.
    const bool swift=s->canvas.finer && (allowance.brisk || allowance.pens>1);
    ++s->turn;
    int waiting=0;
    for (int id:ids) {
        auto &c=cells[std::size_t(id)];
        if (c.painted) continue;
        const bool still=swift && c.soft && c.step && c.rush>=4 && (s->turn+unsigned(id))%8;
        // Nor does one that has to wait need a plan yet.
        if (still && !allowance.film) {++waiting;continue;}
        if (c.planned && c.move.kind>Move::Cut) continue;
        if (still) {
            c.move={};c.move.id=id;c.move.kind=Move::Photo;c.move.base=Move::Here;c.planned=true;
        } else fresh.push_back(id);
    }
    if (waiting) std::erase_if(ids,[&](int id){
        const auto &c=cells[std::size_t(id)];
        return !c.painted && c.soft && c.step && c.rush>=4 && (s->turn+unsigned(id))%8;
    });
    std::vector<int> open[Crew::most];
    s->decide(fresh,[&](State::Plan &p,int id,int k){if (!s->seek(p,id)) open[k].push_back(id);});
    // Places found late also explain tiles that were looked at early.
    fresh.clear();
    for (const auto &part:open) fresh.insert(fresh.end(),part.begin(),part.end());
    s->thorough=allowance.pens==1 && !allowance.brisk;
    s->decide(fresh,[&](State::Plan &p,int id,int k){if (!s->recall(p,id)) s->paint(p,id,k);});

    std::vector<int> copies,text,photos,rest;
    for (int id:ids) {
        auto &c=cells[std::size_t(id)];
        if (c.painted) {
            if (now-c.changed>=std::max<std::int64_t>(110000,s->apart*3/2+60000)) rest.push_back(id);
        } else (c.move.kind<=Move::Cut?copies:c.move.kind==Move::Text?text:photos).push_back(id);
    }
    // Video changes before a still picture would have settled.
    std::size_t moving=0;
    for (int id:photos) moving+=cells[std::size_t(id)].rush>=2;
    const bool finer=s->canvas.finer;
    // A few letters are someone at work, wherever that is. Part of a film that
    // looks like letters for once is not.
    int letters=0;
    bool near=false;
    for (int id:text) if (!cells[std::size_t(id)].soft) {
        const Box b=m.box(id);
        near|=s->focusX>=0 && std::abs(b.x+16-s->focusX)<=112 && std::abs(b.y+16-s->focusY)<=80;
        ++letters;
    }
    if (near || (letters && letters<=4)) s->workedAt=now;
    const bool working=finer && now-s->workedAt<700000;
    const bool film=moving*2>photos.size();
    // Pictures beside someone's work wait for their turn like those of a film.
    const bool held=((film || working) && !allowance.film && !photos.empty()) || waiting;
    if (held) photos.clear();
    const bool polish=copies.empty() && text.empty() && photos.empty() && !film && !held;
    if (photos.empty() && (film || !held)) s->paging=0;
    if (copies.empty() && text.empty() && photos.empty() && (!polish || rest.empty() || !allowance.polish) && !s->first) return {};
    const bool remember=!polish && s->losing(ids,now);
    if (remember) {
        if (!s->archived) s->tidy();
        s->canvas.remember();
        s->archived=false;
        for (auto &c:cells) {
            if (c.planned && c.move.from.age) ++c.move.from.age;
            if (c.planned && c.move.rest.age) ++c.move.rest.age;
            c.saved=true;
        }
        for (auto *list:{&s->plan.known,&s->plan.hints}) for (auto &k:*list) if (k.age) ++k.age;
        ++s->era;
    }
    int keep=std::min(m.screens(),Memory::deepest);
    for (m.forget(keep);keep && m.room()<=int(ids.size());m.forget(keep)) --keep;
    s->canvas.start(keep);
    Bytes out(head);
    RangeWriter c(out);
    for (auto *list:{&s->plan.known,&s->plan.hints}) std::erase_if(*list,[&](const Source &k){return k.age>keep;});
    s->done={};
    struct Origin {bool saved;std::int64_t born;};
    std::vector<Origin> origins(cells.size());
    for (std::size_t i=0;i<cells.size();++i) origins[i]={cells[i].saved,cells[i].born};
    // What is true of the content a tile was copied from.
    auto inherit=[&](State::Cell &cell,const Source &f,Box b){
        if (f.age) return;
        for (int y:{b.y+f.dy,b.y+f.dy+b.height-1}) for (int x:{b.x+f.dx,b.x+f.dx+b.width-1}) {
            const auto &o=origins[std::size_t(y/edge)*m.cols+x/edge];
            cell.saved&=o.saved;cell.born=std::max(cell.born,o.born);
        }
    };
    int count=0;
    std::int64_t news=0;
    for (int id:text) news+=cells[std::size_t(id)].fresh;
    // A few letters take no time either way.
    s->canvas.quick=finer && (allowance.pens>1 || (allowance.brisk && news>=4000));
    s->canvas.pen(0).film.brisk=allowance.brisk;
    // Pictures between words scroll with them.
    Film::Vector tips[2];
    int tip=0;
    for (const auto &k:s->plan.known) if (tip<2 && !k.age && (k.dx || k.dy) && std::abs(k.dx)<8000 && std::abs(k.dy)<8000)
        tips[tip++]={std::int16_t(k.dx*4),std::int16_t(k.dy*4)};
    const auto prepare=[&](Pen &p,bool still){
        p.film.careful=allowance.pens==1 && !allowance.brisk && !s->done.film;
        p.film.brisk=allowance.brisk;
        p.film.still=still;
        std::copy_n(tips,2,p.film.tips);
    };
    auto &pen=s->canvas.pen(0);
    pen.last=-1;
    auto limit=allowance.room;
    auto full=[&]{return c.size()+head>=limit;};
    // What follows from drawing a tile that took `price` bytes.
    auto settle=[&](int id,std::size_t price){
        auto &cell=cells[std::size_t(id)];
        // Letters take about three bits for each pixel unlike its neighbors.
        // Photographic grain takes eight or more.
        if (cell.move.kind==Move::Text && cell.rush && price>=110 && price*16>std::size_t(cell.fresh)*13)
            cell.costly=std::uint8_t(std::min(cell.costly+1,3));
        else if (cell.move.kind!=Move::Photo) cell.costly=0;
        cell.step=std::uint8_t(cell.move.kind==Move::Photo?cell.move.step:0);
        cell.painted=cell.soft=cell.step!=0;
        cell.dirty=cell.painted;
        cell.planned=false;
        cell.drawn=now;
        if (!cell.soft) s->drawn.push_back(id);
    };
    // Draw a tile, or in the newer way up to `most` tiles of text beginning there.
    // Returns how many.
    std::vector<Move> run(Letters::longest);
    const auto together=[&](std::vector<Move> &run,Pen &own,RangeWriter &w,const int *ids,int most,int from,int until,std::size_t *prices){
        int n=1;
        const int id=ids[0];
        if (finer && cells[std::size_t(id)].move.kind==Move::Text)
            while (n<std::min(most,Letters::longest) && ids[n]==id+n && (id+n)%m.cols && cells[std::size_t(id+n)].move.kind==Move::Text) ++n;
        for (int i=0;i<n;++i) {
            auto &move=cells[std::size_t(id+i)].move;
            // A guide from a screen that was dropped is found anew for the
            // first tile only.
            if (i && move.led && move.from.age>keep) move.led=false;
            run[std::size_t(i)]=move;
        }
        const Box b=m.box(id);
        const auto before=w.size();
        s->canvas.draw(w,own,run.data(),n,s->at(b.x,b.y),m.stride,from,until);
        // Each tile's part of the price goes by how much was new about it.
        std::size_t news=0;
        for (int i=0;i<n;++i) {cells[std::size_t(id+i)].move=run[std::size_t(i)];news+=cells[std::size_t(id+i)].fresh+1u;}
        for (int i=0;i<n;++i) prices[i]=n==1?w.size()-before:(w.size()-before)*(cells[std::size_t(id+i)].fresh+1u)/news;
        return n;
    };
    auto draw=[&](const int *ids,int most=1){
        const int id=ids[0];
        auto &cell=cells[std::size_t(id)];
        const Box b=m.box(id);
        // Old screens may have been dropped since this was planned. Copies and
        // cuts come from them, and so can the guide of text or a photo's base.
        const auto &planned=cell.move;
        const bool earlier=planned.kind<=Move::Cut || (planned.kind==Move::Text && planned.led) ||
                           (planned.kind==Move::Photo && planned.base==Move::There && !(finer && planned.step));
        if (earlier && (planned.from.age>keep || planned.rest.age>keep)) {
            const int step=planned.kind==Move::Photo?planned.step:s->pageStep;
            s->paint(s->plan,id,0);
            if (cell.move.kind==Move::Photo) cell.move.step=step;
        }
        const auto &move=cell.move;
        cell.saved=move.kind<=Move::Cut;
        cell.born=cell.saved?0:now;
        if (move.kind==Move::Copy) inherit(cell,move.from,b);
        if (move.kind==Move::Cut) {
            inherit(cell,move.from,move.first(b));
            inherit(cell,move.rest,move.second(b));
        }
        std::size_t prices[Letters::longest];
        const int n=together(run,pen,c,ids,most,0,m.count,prices);
        for (int i=0;i<n;++i) {
            if (i) {cells[std::size_t(id+i)].saved=false;cells[std::size_t(id+i)].born=now;}
            settle(id+i,prices[i]);
        }
        count+=n;
        return n;
    };
    // Share text or pictures out between pens, each with a stretch of the
    // screen of its own. Returns how many tiles were drawn.
    struct Part {int from,until,first,end,drawn=0;Bytes bytes={};};
    std::vector<Part> parts;
    auto share=[&](std::vector<int> ids,std::size_t most){
        std::sort(ids.begin(),ids.end());
        // Pixels unlike their neighbors take the time. Empty tiles take none.
        std::int64_t total=0,sum=0;
        auto weight=[&](int id){const auto &cell=cells[std::size_t(id)];return cell.move.kind==Move::Text?20+cell.fresh:1024;};
        for (int id:ids) total+=weight(id);
        const int pens=std::min(allowance.pens,Canvas::most);
        parts.push_back({0,m.count,0,int(ids.size())});
        for (int i=0;i<int(ids.size());++i) {
            if (int(parts.size())<pens && sum*pens>=total*std::int64_t(parts.size()) && i>parts.back().first) {
                parts.back().until=ids[std::size_t(i)];parts.back().end=i;
                parts.push_back({ids[std::size_t(i)],m.count,i,int(ids.size())});
            }
            sum+=weight(ids[std::size_t(i)]);
        }
        // Old screens may have been dropped since these were planned. Pens
        // cannot plan again, but a guide or a base from there is only a hint.
        for (int id:ids) {
            auto &move=cells[std::size_t(id)].move;
            if (move.kind==Move::Text && move.led && move.from.age>keep) move.led=false;
            if (move.kind==Move::Photo && move.base==Move::There && move.from.age>keep) move.base=Move::Here;
        }
        std::vector<std::size_t> prices(ids.size());
        // The size of a part travels in three bytes. Leave room for one more run.
        most=std::min<std::size_t>(most/parts.size(),(1u<<24)-(1u<<18));
        s->canvas.flush();
        s->crew.run(int(parts.size()),[&](int k){
            auto &part=parts[std::size_t(k)];
            auto &own=s->canvas.pen(k);
            own.last=part.from-1;
            prepare(own,polish);
            // If not all of it fits, the next packet carries on from there.
            const auto begin=ids.begin()+part.first,end=ids.begin()+part.end;
            std::rotate(begin,std::min_element(begin,end,[&](int a,int b){
                return cells[std::size_t(a)].drawn<cells[std::size_t(b)].drawn;
            }),end);
            RangeWriter w(part.bytes);
            std::vector<Move> run(Letters::longest);
            for (int i=part.first;i<part.end && w.size()<most;) {
                const int n=together(run,own,w,&ids[std::size_t(i)],part.end-i,part.from,part.until,&prices[std::size_t(i)]);
                for (int k=0;k<n;++k) {auto &cell=cells[std::size_t(ids[std::size_t(i+k)])];cell.saved=false;cell.born=now;}
                i+=n;part.drawn+=n;
            }
            w.finish();
        });
        int drawn=0;
        for (const auto &part:parts) {
            for (int i=0;i<part.drawn;++i) settle(ids[std::size_t(part.first+i)],prices[std::size_t(part.first+i)]);
            drawn+=part.drawn;
        }
        return drawn;
    };
    for (const int &id:copies) {draw(&id);++s->done.copied;}
    s->canvas.flush();
    if (!text.empty() && s->focusX>=0) {
        auto far=[&](int id){
            const Box b=m.box(id);
            return std::abs(b.x+16-s->focusX)>112 || std::abs(b.y+16-s->focusY)>80;
        };
        std::stable_partition(text.begin(),text.end(),[&](int id){return !far(id);});
    }
    // Rough pictures take little and say a lot. If words fill packet after
    // packet, every other one goes to pictures, unless the words are where the
    // person is working.
    s->done.working=working;
    // The edges of a film reach into tiles that are sent exactly. They belong
    // to its picture and go with it.
    const bool edges=film && finer && !photos.empty() && !s->worded && text.size()*8<photos.size() &&
                     std::all_of(text.begin(),text.end(),[&](int id){return cells[std::size_t(id)].rush>=4;});
    const bool pictures=finer && !photos.empty() && s->worded && s->workedAt!=now && !edges;
    if (pictures) text.clear();
    s->worded=!text.empty() && !edges;
    // As many words as fit, going by how much is new about them.
    std::size_t expected=c.size();
    int words=0,heavy=0;
    for (int id:text) {
        if (heavy>=allowance.text || expected>=limit) break;
        const int news=cells[std::size_t(id)].fresh;
        expected+=std::size_t(news)/4+1;heavy+=news;++words;
    }
    // Only one kind of tile is shared out in a packet.
    if (allowance.pens>1 && heavy>=8000 && !edges) {
        text.resize(std::size_t(words));
        s->done.text=share(text,std::size_t(-1));
    } else while (s->done.text<words && !full()) {
        s->done.text+=draw(&text[std::size_t(s->done.text)],words-s->done.text);
    }
    // Edges that fill a packet by themselves take turns with the film.
    if (edges && s->done.text<int(text.size())) s->worded=true;
    // Words come first. Pictures follow in the next packet unless this one
    // had nothing else to carry.
    if (!photos.empty() && (text.empty() || (edges && s->done.text==int(text.size()))) && (copies.empty() || finer) && !full()) {
        const auto soon=film?allowance.soon/4:allowance.soon;
        const auto before=c.size();
        s->done.film=film;
        prepare(pen,false);
        // Judge a page of pictures once, when its first part is sent.
        if (film && finer) {
            // Without a limit every picture has to be exact.
            const int least=allowance.soon==std::size_t(-1)?0:allowance.finest;
            s->pageStep=s->filmStep=s->pace(photos,working?allowance.soon/2:allowance.soon,now,least,allowance.brisk);s->filmAt=now;
        }
        else if (film || s->paging<int(photos.size())) s->pageStep=finer?s->fitting(photos,soon):s->affordable(photos,soon);
        s->paging=int(photos.size());
        const int step=s->pageStep;
        s->done.step=finer?(step+2)/4:step;
        // A frame of video belongs together. If one doesn't fit, the next
        // carries on where it stopped, so no part of it is left behind. While
        // someone types beside it, the next letter must not wait for all of it.
        if (film && !working) limit=std::max(limit,soon+soon/4);
        const auto oldest=std::min_element(photos.begin(),photos.end(),[&](int a,int b){
            return cells[std::size_t(a)].drawn<cells[std::size_t(b)].drawn;
        });
        std::rotate(photos.begin(),oldest,photos.end());
        const int most=!film?allowance.tiles:working?allowance.scene:1<<30;
        if (int(photos.size())>most) photos.resize(std::size_t(most));
        for (int id:photos) cells[std::size_t(id)].move.step=step;
        if (allowance.pens>1 && photos.size()>=48) s->done.photo=share(photos,limit);
        else for (const int &id:photos) {
            if (full()) break;
            draw(&id);++s->done.photo;
        }
        if (film && finer) {
            double price=double(c.size()-before);
            for (const auto &part:parts) price+=double(part.bytes.size());
            s->saved-=price;
            s->filmPrice=price/std::max(1,s->done.photo);
        }
    }
    // Sharpen the whole picture evenly, a layer at a time, or at once if the
    // connection is fast enough.
    int coarse=0;
    for (int id:rest) coarse=std::max(coarse,int(cells[std::size_t(id)].step));
    if (polish && !rest.empty()) {
        std::erase_if(rest,[&](int id){return cells[std::size_t(id)].step!=coarse;});
        for (int id:rest) {
            auto &move=cells[std::size_t(id)].move;
            move={};move.id=id;move.kind=Move::Photo;move.base=Move::Here;
        }
        if (coarse!=s->layer) {
            s->layer=coarse;
            // Two or three times is all it takes to get there.
            s->goal=finer?std::min(coarse>14?coarse-9:0,s->fitting(rest,allowance.soon)):
                          std::min(coarse>3?coarse-2:0,s->affordable(rest,allowance.soon));
        }
        for (int id:rest) cells[std::size_t(id)].move.step=s->goal;
        s->done.step=finer?(s->goal+2)/4:s->goal;
        prepare(pen,true);
        if (allowance.pens>1 && rest.size()>=48) s->done.polished=share(rest,limit);
        else for (const int &id:rest) {
            if (full()) break;
            draw(&id);++s->done.polished;
        }
    } else s->layer=-1;
    c.finish();
    s->canvas.finish();
    s->first=false;
    for (const auto &cell:cells) if (cell.dirty) {
        s->done.exact=false;
        if (!cell.painted) {s->done.whole=false;break;}
    }
    for (const auto &part:parts) out.insert(out.end(),part.bytes.begin(),part.bytes.end());
    for (const auto &part:parts) {
        const auto size=part.bytes.size();
        for (auto v:{std::size_t(part.from),std::size_t(part.drawn)}) {out.push_back(Byte(v));out.push_back(Byte(v>>8));}
        for (int i=0;i<3;++i) out.push_back(Byte(size>>8*i));
    }
    if (!parts.empty()) out.push_back(Byte(parts.size()));
    out[0]=Byte((remember?Remember:0)|(s->done.whole?Whole:0)|(s->done.exact?Exact:0)|(parts.empty()?0:Shared)|(finer?Finer:0)|(s->canvas.quick?Quick:0));
    out[1]=Byte(keep);out[2]=Byte(count);out[3]=Byte(count>>8);
    return out;
}
void HostScreen::tidy() {s->tidy();}
struct ViewerScreen::State {
    State(int w,int h) : canvas(w,h) {}
    Canvas canvas;
    bool first=true;
};
ViewerScreen::ViewerScreen(int width,int height) : s(new State(width,height)) {}
ViewerScreen::~ViewerScreen()=default;
Progress ViewerScreen::decode(std::span<const Byte> bytes,void *context,Sink sink) {
    auto &m=s->canvas.memory;
    const auto require=[](bool ok){if (!ok) throw std::runtime_error("Invalid Weave update.");};
    require(bytes.size()>=head && bytes[0]<=63 && bytes[1]<=Memory::deepest);
    // The first packet says which way pictures come.
    if (s->first) s->canvas.finer=bytes[0]&Finer;
    require(s->canvas.finer==bool(bytes[0]&Finer) && (bytes[0]&Finer || !(bytes[0]&Quick)));
    s->canvas.quick=bytes[0]&Quick;
    const auto number=[](const Byte *p){return p[0]|p[1]<<8;};
    const int count=number(bytes.data()+2);
    auto body=bytes.subspan(head);
    struct Part {int from,until;std::span<const Byte> bytes;std::vector<Move> moves;};
    std::vector<Part> parts;
    int tiles=count;
    if (bytes[0]&Shared) {
        require(!body.empty());
        const std::size_t pens=body.back(),table=pens*entry+1;
        require(pens && pens<=Canvas::most && body.size()>=table);
        const Byte *p=body.data()+body.size()-table;
        body=body.first(body.size()-table);
        std::size_t total=0;
        for (std::size_t i=0;i<pens;++i,p+=entry) {
            const int from=number(p),drawn=number(p+2);
            const std::size_t size=std::size_t(number(p+4))|std::size_t(p[6])<<16;
            require((i?from>parts.back().from:!from) && from<m.count && drawn<=m.count);
            if (i) parts.back().until=from;
            parts.push_back({from,m.count,{body.data(),size},std::vector<Move>(std::size_t(drawn))});
            total+=size;tiles+=drawn;
        }
        require(total<=body.size());
        auto at=body.size()-total;
        for (auto &part:parts) {part.bytes=body.subspan(at,part.bytes.size());at+=part.bytes.size();}
        body=body.first(body.size()-total);
    }
    require(tiles<=m.count);
    if (bytes[0]&Remember) s->canvas.remember();
    s->canvas.start(bytes[1]);
    Progress done;
    done.whole=bytes[0]&Whole;done.exact=bytes[0]&Exact;
    const auto finish=[&](const Move &move){
        const Box b=m.box(move.id);
        if (!s->first) sink(context,b,m.at(b.x,b.y),m.stride);
        ++(move.kind<=Move::Cut?done.copied:move.kind==Move::Text?done.text:done.photo);
    };
    const auto every=[&](RangeReader &c,Pen &pen,std::vector<Move> &moves,int from,int until){
        for (std::size_t i=0;i<moves.size();) {
            const int most=int(std::min<std::size_t>(moves.size()-i,Letters::longest));
            i+=std::size_t(s->canvas.draw(c,pen,&moves[i],most,nullptr,0,from,until));
            if (!c.ok()) throw std::runtime_error("Incomplete Weave update.");
        }
    };
    RangeReader c(body);
    auto &pen=s->canvas.pen(0);
    pen.last=-1;
    std::vector<Move> moves(static_cast<std::size_t>(count));
    every(c,pen,moves,0,m.count);
    s->canvas.flush();
    if (!parts.empty()) s->canvas.crew->run(int(parts.size()),[&](int k){
        auto &part=parts[std::size_t(k)];
        auto &own=s->canvas.pen(k);
        own.last=part.from-1;
        RangeReader reader(part.bytes);
        every(reader,own,part.moves,part.from,part.until);
    });
    s->canvas.finish();
    for (const auto &move:moves) finish(move);
    for (const auto &part:parts) for (const auto &move:part.moves) finish(move);
    // Both sides begin with a black screen, so places that really are black
    // never travel. Hand over all of it once.
    if (s->first) for (int id=0;id<m.count;++id) {
        const Box b=m.box(id);
        sink(context,b,m.at(b.x,b.y),m.stride);
    }
    s->first=false;
    return done;
}
}
