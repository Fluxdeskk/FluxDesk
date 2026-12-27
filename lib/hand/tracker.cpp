#include "tracker.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

namespace hand {
namespace {
constexpr double pi=std::numbers::pi;
// What the models were made for. See the graphs of MediaPipe's hand landmarker.
constexpr double samePalm=.3,palmGrow=2.6,palmShift=-.5,handGrow=2,handShift=-.1;
// The second model knows hands far better than the first one knows palms, most
// of all in the dark. So it may look at a doubtful palm, and decides.
constexpr double maybePalm=.15,surePalm=.5;
constexpr double sureHand=.5,doubtfulHand=.6,sameHand=.35; // At a sure palm, at a doubtful one, and where the hand just was.
double wrapped(double angle) {return angle-2*pi*std::floor((angle+pi)/(2*pi));}
Point turned(Point p,double angle) {
    const double c=std::cos(angle),s=std::sin(angle);
    return {c*p.x-s*p.y,s*p.x+c*p.y};
}
// The turn after which the way from a to b points up.
double upright(Point a,Point b) {return wrapped(pi/2-std::atan2(a.y-b.y,b.x-a.x));}
Model part(std::span<const std::uint8_t> models,size_t i) {return Model::read(Model::parts(models).at(i));}
// A picture must not take longer than five milliseconds. More threads help
// where one is too slow, and rest where it is not.
constexpr double slow=4.2,quick=1.4; // Milliseconds for a model. The rest is for the picture.
// Too little between them to be worth another look.
bool close(const Box &a,const Box &b) {
    return (a.center-b.center).length()<.03*a.side && std::abs(a.side-b.side)<.05*a.side && std::abs(wrapped(a.turn-b.turn))<.05;
}
}
Tracker::Tracker(std::span<const std::uint8_t> models) : finder(part(models,0)),reader(part(models,1)) {
    finding.threads=std::min(2,helpers.size()); // It is the longer one, and rarely runs.
}
std::vector<Tracker::Palm> Tracker::palms(const Picture &picture) {
    const Point middle{picture.width/2.,picture.height/2.};
    const double whole=std::max(picture.width,picture.height);
    overview.aim(picture,{middle,whole,0},finder.side(),middle,whole/2);
    return seek(picture);
}
// In the whole picture, as the lens sees it.
std::vector<Tracker::Palm> Tracker::seek(const Picture &picture) {
    const int side=finder.side();
    const Box whole{{picture.width/2.,picture.height/2.},double(std::max(picture.width,picture.height)),0};
    overview.show(finder.input());
    run(finder,finding);
    // Two grids of places to look at, a finer one with two guesses for each
    // place and a coarser one with six. A guess is a box and seven points.
    struct Guess {double sure;std::array<Point,9> at;}; // Middle, size, then the points.
    std::vector<Guess> guesses;
    std::array<std::span<const float>,2> scores,boxes;
    for (int i=0,s=0,b=0;i<finder.outputs();++i) {
        const auto o=finder.output(i);
        if (o.size()<4000) scores.at(s++)=o;else boxes.at(b++)=o;
    }
    int cells=side/8,each=2;
    for (int grid=0;grid<2;++grid,cells/=2,each=6) {
        const double limit=std::log(maybePalm/(1-maybePalm));
        for (int i=0;i<cells*cells*each;++i) {
            const double raw=scores[grid][i];
            if (raw<limit) continue;
            const Point cell{(i/each%cells+.5)/cells,(i/each/cells+.5)/cells};
            Guess g{1/(1+std::exp(-raw)),{}};
            for (int n=0;n<9;++n) {
                const auto *v=boxes[grid].data()+size_t(i)*18+n*2;
                g.at[n]=Point{v[0]/double(side),v[1]/double(side)}+(n==1?Point{}:cell);
            }
            guesses.push_back(g);
        }
    }
    std::sort(guesses.begin(),guesses.end(),[](const Guess &a,const Guess &b){return a.sure>b.sure;});
    const auto overlap=[](const Guess &a,const Guess &b) {
        const auto shared=[](double m,double s,double n,double t){return std::max(0.,std::min(m+s/2,n+t/2)-std::max(m-s/2,n-t/2));};
        const double both=shared(a.at[0].x,a.at[1].x,b.at[0].x,b.at[1].x)*shared(a.at[0].y,a.at[1].y,b.at[0].y,b.at[1].y);
        return both/(a.at[1].x*a.at[1].y+b.at[1].x*b.at[1].y-both);
    };
    std::vector<Palm> found;
    while (!guesses.empty()) {
        // Everything that means the same palm counts, by how sure it is.
        const auto best=guesses.front();
        Guess mean{0,{}};
        std::erase_if(guesses,[&](const Guess &g) {
            if (overlap(best,g)<=samePalm) return false;
            mean.sure+=g.sure;
            for (int n=0;n<9;++n) mean.at[n]=mean.at[n]+g.at[n]*g.sure;
            return true;
        });
        if (mean.sure<=0) {guesses.erase(guesses.begin());continue;}
        for (auto &p:mean.at) p=p*(1/mean.sure);
        const auto pixels=[&](Point p){return Point{whole.center.x+(p.x-.5)*whole.side,whole.center.y+(p.y-.5)*whole.side};};
        const double turn=upright(pixels(mean.at[2]),pixels(mean.at[4])),high=mean.at[1].y*whole.side;
        found.push_back({best.sure,{pixels(mean.at[0])+turned({0,palmShift*high},turn),std::max(mean.at[1].x*whole.side,high)*palmGrow,turn}});
    }
    return found;
}
void Tracker::run(Net &net,Pace &pace) {
    const auto begun=std::chrono::steady_clock::now();
    helpers.use(pace.threads);
    net.run(&helpers);
    if (fixed) return;
    const double took=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begun).count();
    // One slow picture says little, since the system may have been busy.
    pace.took=pace.took>0?pace.took+(std::min(took,2*pace.took+1)-pace.took)*.1:std::min(took,slow);
    if (pace.rest>0) --pace.rest;
    if (pace.trial>0 && !--pace.trial && pace.took>.85*pace.alone) {
        // Another thread did not help, so something else keeps the computer
        // busy. It costs less without, and there is time to try again later.
        --pace.threads;pace.rest=900;
    } else if (!pace.trial && !pace.rest && pace.took>slow && pace.threads<helpers.size()) {
        pace.alone=pace.took;++pace.threads;pace.trial=30;
    } else if (!pace.trial && pace.took<quick && pace.threads>1) {--pace.threads;pace.rest=300;}
}
Hand Tracker::read(const Picture &picture,const Box &where) {
    detail.forget();
    detail.aim(picture,where,reader.side(),where.center,where.side*.22);
    box=where;
    const auto hand=points();
    box.reset();
    return hand;
}
// Of the hand in the box, as the lens sees it.
Hand Tracker::points() {
    const int side=reader.side();
    const Box where=*box;
    detail.show(reader.input());
    run(reader,reading);
    const auto flat=reader.output(0),sure=reader.output(1),right=reader.output(2),shape=reader.output(3);
    Hand h;
    h.sure=sure[0];h.right=right[0];
    Point middle,center;
    double spread=0,size=0;
    for (int i=0;i<Marks;++i) {
        h.at[i]=where.center+turned({(flat[i*3]/side-.5)*where.side,(flat[i*3+1]/side-.5)*where.side},where.turn);
        const auto p=turned({shape[i*3],shape[i*3+1]},where.turn);
        h.shape[i]={p.x,p.y,shape[i*3+2]};
        middle=middle+h.at[i]*(1./Marks);center=center+p*(1./Marks);
    }
    for (int i=0;i<Marks;++i) {
        const auto a=h.at[i]-middle,b=Point{h.shape[i].x,h.shape[i].y}-center;
        spread+=a.x*a.x+a.y*a.y;size+=b.x*b.x+b.y*b.y;
    }
    h.scale=size>0?std::sqrt(spread/size):0;
    return h;
}
Box Tracker::around(const Hand &hand) {
    // The wrist and the lower parts of the fingers. Tips move too much.
    constexpr int steady[]{0,1,2,3,5,6,9,10,13,14,17,18};
    const auto &p=hand.at;
    const double turn=upright(p[Wrist],(p[Index]+p[Ring])*.25+p[Middle]*.5);
    Point low{1e9,1e9},high{-1e9,-1e9};
    for (const int i:steady) {
        const auto q=turned(p[i],-turn);
        low={std::min(low.x,q.x),std::min(low.y,q.y)};high={std::max(high.x,q.x),std::max(high.y,q.y)};
    }
    const auto size=high-low;
    return {turned((low+high)*.5+Point{0,handShift*size.y},turn),std::max(size.x,size.y)*handGrow,turn};
}
// Whether this can be the hand of the picture before. A second hand that comes
// near must not take over.
bool Tracker::fits(const Hand &hand) const {
    if (!last) return true;
    const double palm=std::max(1.,(last->at[Middle]-last->at[Wrist]).length());
    const double ratio=hand.scale/std::max(1e-6,last->scale);
    return (hand.at[Middle]-last->at[Middle]-drift).length()<2.2*palm && ratio>.6 && ratio<1.7;
}
void Tracker::follow(const Hand &hand,Point moved) {
    drift=moved;last=hand;
    // It will have moved on when the next picture comes. While it rests, the
    // same part of the picture gives the steadiest points.
    auto next=around(hand);
    next.center=next.center+drift*.7;
    if (!box || !close(*box,next)) box=next;
}
std::optional<Hand> Tracker::look(const Picture &picture,bool search) {
    if (box) {
        detail.aim(picture,*box,reader.side(),box->center,box->side*.22);
        // Now and then it looks again anyway.
        if (!detail.changed() && ++same<8) return last;
        same=0;
        const auto hand=points();
        if (hand.sure>=sameHand && hand.scale>0 && fits(hand)) {
            missed=0;
            follow(hand,(hand.at[Middle]-last->at[Middle])*.5+drift*.5);
            return hand;
        }
        // One blurred picture is no reason to search everywhere. A somewhat
        // larger part of the next one mostly has it again.
        if (++missed>2) {forget();eager=30;return std::nullopt;}
        box->side*=1.1;
        return std::nullopt;
    }
    if (palmsLeft.empty()) {
        if (!search) return std::nullopt;
        const double whole=std::max(picture.width,picture.height);
        const Point middle{picture.width/2.,picture.height/2.};
        overview.aim(picture,{middle,whole,0},finder.side(),middle,whole/2);
        // Nobody moved, so nobody came. In the dark a movement is harder to
        // see, and a hand that was just here may still be there.
        if (eager>0) --eager;
        else if (!overview.changed() && ++quiet<(overview.noise()>.012?3:12)) return std::nullopt;
        quiet=0;
        auto found=seek(picture);
        // One doubtful place is enough for a picture, and three in all.
        while (found.size()>3 || (found.size()>1 && found.back().sure<surePalm)) found.pop_back();
        // The nearest hand is the largest one.
        std::sort(found.begin(),found.end(),[](const Palm &a,const Palm &b){return a.box.side*a.sure<b.box.side*b.sure;});
        palmsLeft=std::move(found);
        return std::nullopt;
    }
    const auto palm=palmsLeft.back();
    palmsLeft.pop_back();
    const auto hand=read(picture,palm.box);
    if (hand.sure<(palm.sure<surePalm?doubtfulHand:sureHand) || hand.scale<=0) return std::nullopt;
    if ((wanted==Side::Right && hand.right<.5) || (wanted==Side::Left && hand.right>.5)) return std::nullopt;
    palmsLeft.clear();same=missed=0;
    follow(hand,{});
    return hand;
}
}
