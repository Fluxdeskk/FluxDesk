#include "anchors.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace flux {
namespace {
using State=AnchorTracker::State;
constexpr int levels=4;             // 480 × 270 down to 60 × 34
constexpr int half=6,side=2*half+1; // the window that optical flow compares
constexpr int margin=half+3;        // corners keep their window inside the frame
constexpr int wanted=20,most=24,fewest=6;
constexpr float spacing=5;          // pixels between corners
constexpr float agreeing=2.5f;      // pixels from the fit that still count as agreeing
constexpr float roundTrip=1;        // pixels a corner may miss its start when followed back
constexpr float unlike=24;          // average brightness difference of a corner that changed
constexpr float plain=1;            // weakest gradient structure flow can still use
constexpr float faint=20,quality=.03f; // weakest corner, absolute and compared with the best
constexpr float alike=.3f;          // likeness below which the fit followed something else
constexpr int patience=3;           // frames without a fit before a mark is lost
constexpr int searching=80;         // frames to look for a lost mark, 10 s at 8 fps
constexpr int reach=16;             // search radius for a lost mark, in pixels of level 2

struct Vec {float x=0,y=0;};
Vec operator+(Vec a,Vec b) {return {a.x+b.x,a.y+b.y};}
Vec operator-(Vec a,Vec b) {return {a.x-b.x,a.y-b.y};}
Vec operator*(float s,Vec a) {return {s*a.x,s*a.y};}
float length(Vec a) {return std::sqrt(a.x*a.x+a.y*a.y);}
bool finite(Vec a) {return std::isfinite(a.x) && std::isfinite(a.y);}
// x' = a·x − b·y + tx and y' = b·x + a·y + ty: a move, a turn and a size change.
struct Sim {
    float a=1,b=0,tx=0,ty=0;
    Vec operator()(Vec p) const {return {a*p.x-b*p.y+tx,b*p.x+a*p.y+ty};}
    float scale() const {return std::hypot(a,b);}
    float angle() const {return std::atan2(b,a);}
    Sim inverse() const {
        const float n=a*a+b*b;
        Sim r{a/n,-b/n};
        const auto t=r(Vec{tx,ty});
        r.tx=-t.x;r.ty=-t.y;
        return r;
    }
};
// The similarity with this size and turn that moves `from` to `to`.
Sim placed(Vec from,Vec to,float scale,float angle) {
    Sim s{scale*std::cos(angle),scale*std::sin(angle)};
    const auto at=s(from);
    s.tx=to.x-at.x;s.ty=to.y-at.y;
    return s;
}

struct Plane {
    int w=0,h=0;
    std::vector<std::uint8_t> px;
    const std::uint8_t *row(int y) const {return px.data()+std::size_t(y)*std::size_t(w);}
};
using Pyramid=std::array<Plane,levels>;
struct Frame {std::uint16_t number=0;Pyramid level;};

// Blur with 1 4 6 4 1 in both directions and keep every other pixel, so that
// pixel x here lies over pixel 2x of the larger plane.
void halve(const Plane &in,Plane &out,std::vector<int> &scratch) {
    out.w=(in.w+1)/2;out.h=(in.h+1)/2;
    out.px.resize(std::size_t(out.w)*std::size_t(out.h));
    scratch.resize(std::size_t(out.w)*std::size_t(in.h));
    for (int y=0;y<in.h;++y) {
        const auto *r=in.row(y);
        auto at=[&](int x){return int(r[std::clamp(x,0,in.w-1)]);};
        for (int x=0;x<out.w;++x)
            scratch[std::size_t(y)*out.w+x]=at(2*x-2)+4*at(2*x-1)+6*at(2*x)+4*at(2*x+1)+at(2*x+2);
    }
    for (int y=0;y<out.h;++y) {
        const int *r[5];
        for (int k=0;k<5;++k) r[k]=scratch.data()+std::size_t(std::clamp(2*y-2+k,0,in.h-1))*out.w;
        auto *o=out.px.data()+std::size_t(y)*out.w;
        for (int x=0;x<out.w;++x) o[x]=std::uint8_t((r[0][x]+4*r[1][x]+6*r[2][x]+4*r[3][x]+r[4][x]+128)>>8);
    }
}
// Between pixels. The caller keeps 0 ≤ x < w−1 and 0 ≤ y < h−1.
float sample(const Plane &p,Vec at) {
    const int ix=int(at.x),iy=int(at.y);
    const float fx=at.x-float(ix),fy=at.y-float(iy);
    const auto *r=p.row(iy)+ix;
    const float top=r[0]+fx*(r[1]-r[0]),bottom=r[p.w]+fx*(r[p.w+1]-r[p.w]);
    return top+fy*(bottom-top);
}
// The (2r+1)² pixels around `at`, which all share its position between
// pixels. Edges repeat. The caller keeps `at` within a window of the plane.
void window(const Plane &p,Vec at,int r,float *out) {
    const float fx0=std::floor(at.x),fy0=std::floor(at.y);
    const int ix=int(fx0)-r,iy=int(fy0)-r,n=2*r+1;
    const float fx=at.x-fx0,fy=at.y-fy0;
    const float w00=(1-fx)*(1-fy),w01=fx*(1-fy),w10=(1-fx)*fy,w11=fx*fy;
    if (ix>=0 && iy>=0 && ix+n<p.w && iy+n<p.h) {
        for (int j=0;j<n;++j) {
            const auto *a=p.row(iy+j)+ix,*b=a+p.w;
            for (int i=0;i<n;++i) out[j*n+i]=w00*a[i]+w01*a[i+1]+w10*b[i]+w11*b[i+1];
        }
        return;
    }
    for (int j=0;j<n;++j) {
        const auto *a=p.row(std::clamp(iy+j,0,p.h-1)),*b=p.row(std::clamp(iy+j+1,0,p.h-1));
        for (int i=0;i<n;++i) {
            const int x0=std::clamp(ix+i,0,p.w-1),x1=std::clamp(ix+i+1,0,p.w-1);
            out[j*n+i]=w00*a[x0]+w01*a[x1]+w10*b[x0]+w11*b[x1];
        }
    }
}
bool near(const Plane &p,Vec at) {
    return at.x>-side && at.y>-side && at.x<float(p.w+side) && at.y<float(p.h+side);
}
// Lucas-Kanade on one level: changes `shift` until the window around
// from+shift in b looks like the one around `from` in a, apart from overall
// brightness, which cameras keep adjusting. Blurred coarse levels may lack
// detail. Then the finer ones decide.
bool refine(const Plane &a,const Plane &b,Vec from,Vec &shift,bool finest,float *difference) {
    constexpr int n=side+2,count=side*side;
    std::array<float,n*n> t;
    std::array<float,count> gx,gy,tv,j;
    if (!near(a,from)) return false;
    window(a,from,half+1,t.data());
    double xx=0,xy=0,yy=0,mean=0;
    for (int y=0;y<side;++y) for (int x=0;x<side;++x) {
        const float *c=t.data()+(y+1)*n+x+1;
        const float dx=(3*(c[1-n]-c[-1-n]+c[1+n]-c[n-1])+10*(c[1]-c[-1]))/32;
        const float dy=(3*(c[n-1]-c[-n-1]+c[n+1]-c[1-n])+10*(c[n]-c[-n]))/32;
        const int k=y*side+x;
        gx[k]=dx;gy[k]=dy;tv[k]=c[0];
        xx+=dx*dx;xy+=dx*dy;yy+=dy*dy;mean+=c[0];
    }
    mean/=count;
    const double det=xx*yy-xy*xy,least=(xx+yy-std::sqrt((xx-yy)*(xx-yy)+4*xy*xy))/(2.*count);
    if (least<plain || det<=1e-6) return !finest;
    auto look=[&](Vec at,double &offset){
        if (!finite(at) || !near(b,at)) return false;
        window(b,at,half,j.data());
        double m=0;
        for (float v:j) m+=v;
        offset=m/count-mean;
        return true;
    };
    double offset=0;
    for (int i=0;i<(finest?20:10);++i) {
        if (!look(from+shift,offset)) return false;
        double ex=0,ey=0;
        for (int k=0;k<count;++k) {
            const float r=j[k]-tv[k]-float(offset);
            ex+=r*gx[k];ey+=r*gy[k];
        }
        const Vec step{float((xy*ey-yy*ex)/det),float((xy*ex-xx*ey)/det)};
        shift=shift+step;
        if (step.x*step.x+step.y*step.y<1e-4f) break;
    }
    if (!difference) return finite(shift);
    if (!look(from+shift,offset)) return false;
    double sum=0;
    for (int k=0;k<count;++k) sum+=std::abs(j[k]-tv[k]-float(offset));
    *difference=float(sum/count);
    return true;
}
// Where the window around `from` in a went in b. `to` holds a guess.
bool follow(const Pyramid &a,const Pyramid &b,Vec from,Vec &to,float *difference) {
    Vec shift=(1.f/float(1<<(levels-1)))*(to-from);
    for (int l=levels-1;l>=0;--l) {
        if (!refine(a[l],b[l],(1.f/float(1<<l))*from,shift,l==0,l?nullptr:difference)) return false;
        if (l) shift=2.f*shift;
    }
    to=from+shift;
    return finite(to);
}
// Shi and Tomasi: where gradients point in more than one direction. The
// strongest come first, at least `spacing` apart, also from `taken`.
std::vector<Vec> corners(const Plane &p,float left,float top,float right,float bottom,int count,const std::vector<Vec> &taken) {
    if (!(left<=right && top<=bottom) || count<1) return {};
    const int x0=std::max(margin,int(std::ceil(std::max(left,-1.f)))),y0=std::max(margin,int(std::ceil(std::max(top,-1.f))));
    const int x1=std::min(p.w-1-margin,int(std::min(right,float(p.w)))),y1=std::min(p.h-1-margin,int(std::min(bottom,float(p.h))));
    if (x1-x0<2 || y1-y0<2) return {};
    // Gradient products in the region and two pixels around it for 5 × 5 sums.
    const int w=x1-x0+5,h=y1-y0+5,rw=x1-x0+1,rh=y1-y0+1;
    std::vector<float> xx(std::size_t(w)*h),xy(xx.size()),yy(xx.size());
    for (int y=0;y<h;++y) {
        const auto *u=p.row(y0-3+y),*c=p.row(y0-2+y),*d=p.row(y0-1+y);
        for (int x=0;x<w;++x) {
            const int X=x0-2+x;
            const float gx=float(u[X+1]+2*c[X+1]+d[X+1]-u[X-1]-2*c[X-1]-d[X-1])/8;
            const float gy=float(d[X-1]+2*d[X]+d[X+1]-u[X-1]-2*u[X]-u[X+1])/8;
            const auto k=std::size_t(y)*w+x;
            xx[k]=gx*gx;xy[k]=gx*gy;yy[k]=gy*gy;
        }
    }
    auto box=[&](std::vector<float> &v){
        std::vector<float> across(std::size_t(rw)*h);
        for (int y=0;y<h;++y) for (int x=0;x<rw;++x) {
            const float *r=v.data()+std::size_t(y)*w+x;
            across[std::size_t(y)*rw+x]=r[0]+r[1]+r[2]+r[3]+r[4];
        }
        v.assign(std::size_t(rw)*rh,0);
        for (int y=0;y<rh;++y) for (int x=0;x<rw;++x) {
            float sum=0;
            for (int k=0;k<5;++k) sum+=across[std::size_t(y+k)*rw+x];
            v[std::size_t(y)*rw+x]=sum/25;
        }
    };
    box(xx);box(xy);box(yy);
    std::vector<float> score(std::size_t(rw)*rh);
    float best=0;
    for (std::size_t k=0;k<score.size();++k) {
        const float a=xx[k],b=xy[k],c=yy[k];
        score[k]=(a+c)/2-std::sqrt((a-c)*(a-c)/4+b*b);
        best=std::max(best,score[k]);
    }
    const float floor=std::max(faint,quality*best);
    struct Corner {float score;int x,y;};
    std::vector<Corner> found;
    for (int y=1;y<rh-1;++y) for (int x=1;x<rw-1;++x) {
        const float s=score[std::size_t(y)*rw+x];
        if (s<floor) continue;
        bool peak=true;
        for (int j=-1;j<=1 && peak;++j) for (int i=-1;i<=1;++i)
            if ((i || j) && score[std::size_t(y+j)*rw+x+i]>s) {peak=false;break;}
        if (peak) found.push_back({s,x0+x,y0+y});
    }
    std::sort(found.begin(),found.end(),[](const Corner &a,const Corner &b){return a.score>b.score;});
    std::vector<Vec> chosen;
    auto apart=[&](Vec v,const std::vector<Vec> &others){
        return std::all_of(others.begin(),others.end(),[&](Vec o){return length(o-v)>=spacing;});
    };
    for (const auto &c:found) {
        const Vec v{float(c.x),float(c.y)};
        if (apart(v,taken) && apart(v,chosen)) chosen.push_back(v);
        if (int(chosen.size())>=count) break;
    }
    return chosen;
}
bool exact(Vec p1,Vec p2,Vec q1,Vec q2,Sim &s) {
    const Vec dp=p2-p1,dq=q2-q1;
    const float n=dp.x*dp.x+dp.y*dp.y;
    if (n<16) return false;
    s.a=(dq.x*dp.x+dq.y*dp.y)/n;s.b=(dq.y*dp.x-dq.x*dp.y)/n;
    s.tx=q1.x-(s.a*p1.x-s.b*p1.y);s.ty=q1.y-(s.b*p1.x+s.a*p1.y);
    return true;
}
// Least squares over the chosen pairs.
bool fit(const std::vector<Vec> &p,const std::vector<Vec> &q,const std::vector<int> &use,Sim &s) {
    if (use.size()<2) return false;
    double px=0,py=0,qx=0,qy=0;
    for (int i:use) {px+=p[i].x;py+=p[i].y;qx+=q[i].x;qy+=q[i].y;}
    const double n=double(use.size());
    px/=n;py/=n;qx/=n;qy/=n;
    double spread=0,dot=0,cross=0;
    for (int i:use) {
        const double ax=p[i].x-px,ay=p[i].y-py,bx=q[i].x-qx,by=q[i].y-qy;
        spread+=ax*ax+ay*ay;dot+=ax*bx+ay*by;cross+=ax*by-ay*bx;
    }
    if (spread<1e-3) return false;
    s.a=float(dot/spread);s.b=float(cross/spread);
    s.tx=float(qx-(s.a*px-s.b*py));s.ty=float(qy-(s.b*px+s.a*py));
    return true;
}
// RANSAC with a similarity. A mark has few corners, so every pair is a
// candidate: exhaustive and repeatable. The winner is refined on its inliers.
int consensus(const std::vector<Vec> &p,const std::vector<Vec> &q,Sim &best,std::vector<int> &in) {
    const int n=int(p.size());
    constexpr float limit=agreeing*agreeing;
    auto agree=[&](const Sim &s,float *cost){
        int count=0;float sum=0;
        for (int i=0;i<n;++i) {
            const auto d=s(p[i])-q[i];
            const float e=d.x*d.x+d.y*d.y;
            if (e<limit) {++count;sum+=e;}
            else sum+=limit;
        }
        if (cost) *cost=sum;
        return count;
    };
    int top=0;float lowest=0;
    for (int i=0;i<n;++i) for (int j=i+1;j<n;++j) {
        Sim s;float cost=0;
        if (!exact(p[i],p[j],q[i],q[j],s)) continue;
        const int c=agree(s,&cost);
        if (c>top || (c==top && cost<lowest)) {top=c;lowest=cost;best=s;}
    }
    in.clear();
    if (top<2) return 0;
    for (int round=0;round<3;++round) {
        in.clear();
        for (int i=0;i<n;++i) {
            const auto d=best(p[i])-q[i];
            if (d.x*d.x+d.y*d.y<limit) in.push_back(i);
        }
        Sim better;
        if (round==2 || !fit(p,q,in,better)) break;
        best=better;
    }
    return int(in.size());
}
struct Mark {
    int id=0;
    State state=State::Following;
    Vec anchor;                // where it was placed
    float box[4]{};            // the region it follows, where it was placed
    std::vector<Vec> ref,now;  // its corners where it was placed and in frame `seen`
    std::vector<Vec> first;    // the corners it started with, to recognize it once lost
    Sim pose;                  // from where it was placed to frame `seen`
    Vec motion;                // of the anchor during the last frame
    float confidence=1;
    std::uint16_t seen=0;
    int misses=0,trial=0,lostFor=0;
    // Whether nothing nearby looked like it when placed. Marks on repeated
    // patterns, such as keys, cannot be told apart once lost.
    bool distinct=false;
    // The region as placed, to confirm fits and to look for the mark once lost.
    Plane look,small;
    Vec corner;                // where look starts, where it was placed
};
// Every other pixel of the mark as placed within 7 pixels of the given
// corners, where they were placed. Corners on the object keep the background
// out of comparisons.
struct Samples {std::vector<Vec> at;std::vector<float> value;};
void gather(const Mark &m,const std::vector<Vec> &focus,Samples &out) {
    constexpr int reachOf=7,most=64;
    out.at.clear();out.value.clear();
    const int cells=(m.look.w+1)/2;
    if (cells>most) return;
    std::array<char,most*most> use{};
    for (auto f:focus) {
        const Vec t=f-m.corner;
        if (!finite(t)) continue;
        const int cx0=std::max(0,int(std::floor((t.x-reachOf)/2))),cx1=std::min(cells-1,int(std::ceil((t.x+reachOf)/2)));
        const int cy0=std::max(0,int(std::floor((t.y-reachOf)/2))),cy1=std::min(cells-1,int(std::ceil((t.y+reachOf)/2)));
        for (int y=cy0;y<=cy1;++y) for (int x=cx0;x<=cx1;++x)
            if (length(Vec{float(2*x),float(2*y)}-t)<=reachOf) use[std::size_t(y)*most+x]=1;
    }
    for (int y=0;y<cells;++y) for (int x=0;x<cells;++x) if (use[std::size_t(y)*most+x]) {
        out.at.push_back(m.corner+Vec{float(2*x),float(2*y)});
        out.value.push_back(m.look.row(2*y)[2*x]);
    }
}
// Normalized cross-correlation of the samples with frame p where s puts them,
// -1 to 1, or −2 when less than `share` of them are in view or they have no
// detail to compare.
float likeness(const Samples &k,const Plane &p,const Sim &s,float share=.4f) {
    double st=0,sv=0,tt=0,vv=0,tv=0;
    int n=0;
    for (std::size_t i=0;i<k.at.size();++i) {
        const Vec q=s(k.at[i]);
        if (!(q.x>=0 && q.y>=0 && q.x<float(p.w-1) && q.y<float(p.h-1))) continue;
        const double a=k.value[i],b=sample(p,q);
        st+=a;sv+=b;tt+=a*a;vv+=b*b;tv+=a*b;++n;
    }
    if (n<16 || float(n)<share*float(k.at.size())) return -2;
    const double va=tt-st*st/n,vb=vv-sv*sv/n;
    if (va<4.*n) return -2;
    if (vb<1.*n) return 0;
    return float((tv-st*sv/n)/std::sqrt(va*vb));
}
// Solves the 6 × 6 system a·x = b in place. False when it is singular.
bool solve(std::array<std::array<double,7>,6> &a,std::array<double,6> &x) {
    for (int c=0;c<6;++c) {
        int pivot=c;
        for (int r=c+1;r<6;++r) if (std::abs(a[r][c])>std::abs(a[pivot][c])) pivot=r;
        if (std::abs(a[pivot][c])<1e-9) return false;
        std::swap(a[c],a[pivot]);
        for (int r=c+1;r<6;++r) {
            const double f=a[r][c]/a[c][c];
            for (int k=c;k<7;++k) a[r][k]-=f*a[c][k];
        }
    }
    for (int r=5;r>=0;--r) {
        double v=a[r][6];
        for (int k=r+1;k<6;++k) v-=a[r][k]*x[k];
        x[r]=v/a[r][r];
    }
    return true;
}
// Gauss-Newton alignment of the mark as placed with frame p, starting at s:
// a similarity with brightness gain and offset. Following corners from frame
// to frame drifts slowly. This holds the mark to how it looked when placed.
bool settle(const Samples &k,Vec anchor,const Plane &p,Sim &s) {
    const std::size_t n=k.at.size();
    if (n<16) return false;
    Vec c=s(anchor);
    float a=s.a,b=s.b;
    double gain=1,offset=0;
    for (int round=0;round<6;++round) {
        std::array<std::array<double,7>,6> h{};
        double si=0,st=0,sti=0,stt=0;
        int used=0;
        for (std::size_t i=0;i<n;++i) {
            const Vec d=k.at[i]-anchor,q{c.x+a*d.x-b*d.y,c.y+b*d.x+a*d.y};
            if (!(q.x>=1 && q.y>=1 && q.x<float(p.w-2) && q.y<float(p.h-2))) continue;
            const double v=sample(p,q),t=k.value[i];
            const double gx=(sample(p,{q.x+1,q.y})-sample(p,{q.x-1,q.y}))/2,gy=(sample(p,{q.x,q.y+1})-sample(p,{q.x,q.y-1}))/2;
            if (!round) {si+=v;st+=t;sti+=t*v;stt+=t*t;++used;continue;}
            const double j[6]={gx*d.x+gy*d.y,gy*d.x-gx*d.y,gx,gy,-t,-1},e=v-gain*t-offset;
            for (int r=0;r<6;++r) {
                for (int col=0;col<6;++col) h[r][col]+=j[r]*j[col];
                h[r][6]-=j[r]*e;
            }
            ++used;
        }
        if (used*5<int(n)*2 || used<16) return false;
        if (!round) {
            const double vt=stt-st*st/used;
            if (vt<4.*used) return false;
            gain=(sti-st*si/used)/vt;offset=(si-gain*st)/used;
            if (!(gain>.2 && gain<5)) return false;
            continue;
        }
        std::array<double,6> x{};
        if (!solve(h,x)) return false;
        a+=float(x[0]);b+=float(x[1]);c.x+=float(x[2]);c.y+=float(x[3]);gain+=x[4];offset+=x[5];
        if (!std::isfinite(a) || !std::isfinite(b) || !finite(c) || !(gain>.2 && gain<5)) return false;
        if (x[2]*x[2]+x[3]*x[3]<1e-4 && std::abs(x[0])+std::abs(x[1])<1e-5) break;
    }
    s=placed(anchor,c,std::hypot(a,b),std::atan2(b,a));
    return true;
}
}

struct AnchorTracker::Impl {
    std::array<Frame,history> frames;
    int count=0,newest=-1,turn=0;
    std::vector<Mark> marks;
    std::vector<int> scratch;
    std::vector<Vec> p,q;
    std::vector<int> in;
    Samples samples;
    const Frame *find(std::uint16_t number,int *age=nullptr) const {
        for (int k=0;k<count;++k) {
            const auto &f=frames[std::size_t((newest-k+history)%history)];
            if (f.number==number) {
                if (age) *age=k;
                return &f;
            }
        }
        return nullptr;
    }
    void lose(Mark &m) {m.state=State::Lost;m.lostFor=0;m.motion={};m.now.clear();m.confidence=0;}
    std::vector<Vec> region(const Mark &m,const Sim &s,const Plane &p,float grow=1) const {
        const Vec c{(m.box[0]+m.box[2])/2,(m.box[1]+m.box[3])/2};
        float left=1e9f,top=1e9f,right=-1e9f,bottom=-1e9f;
        for (auto corner:{Vec{m.box[0],m.box[1]},Vec{m.box[2],m.box[1]},Vec{m.box[0],m.box[3]},Vec{m.box[2],m.box[3]}}) {
            const auto v=s(c+grow*(corner-c));
            left=std::min(left,v.x);top=std::min(top,v.y);right=std::max(right,v.x);bottom=std::max(bottom,v.y);
        }
        return {Vec{std::max(left,0.f),std::max(top,0.f)},Vec{std::min(right,float(p.w)),std::min(bottom,float(p.h))}};
    }
    // Follows one mark from the frame it was last seen on to frame b.
    void step(Mark &m,const Frame &b) {
        const Frame *a=find(m.seen);
        if (!a) return lose(m);
        const auto &top=b.level[0];
        const int tracked=int(m.now.size());
        Vec guess=m.motion;
        if (length(guess)>48) guess=(48/length(guess))*guess;
        p.clear();q.clear();
        for (int i=0;i<tracked;++i) {
            const Vec from=m.now[std::size_t(i)];
            Vec to=from+guess,back=from;
            float difference=0;
            if (!follow(a->level,b.level,from,to,&difference) || difference>unlike) continue;
            if (!(to.x>=margin && to.y>=margin && to.x<float(top.w-1-margin) && to.y<float(top.h-1-margin))) continue;
            if (!follow(b.level,a->level,to,back,nullptr) || length(back-from)>roundTrip) continue;
            p.push_back(m.ref[std::size_t(i)]);q.push_back(to);
        }
        Sim s;
        const int agree=consensus(p,q,s,in);
        bool ok=agree>=4,held=false;
        std::vector<Vec> agreed;
        for (int i:in) agreed.push_back(p[std::size_t(i)]);
        float like=-2;
        if (ok) {
            gather(m,agreed,samples);
            like=likeness(samples,top,s);
            // Hold the fit to the look of the mark when that agrees better.
            Sim aligned=s;
            if (settle(samples,m.anchor,top,aligned) && length(aligned(m.anchor)-s(m.anchor))<3 &&
                std::abs(aligned.scale()/s.scale()-1)<.05f && std::abs(std::remainder(aligned.angle()-s.angle(),6.2831853f))<.05f) {
                const float better=likeness(samples,top,aligned);
                if (better>=like-.01f) {s=aligned;like=better;held=true;}
            }
            const float scale=s.scale(),change=scale/m.pose.scale();
            ok=scale>.25f && scale<4 && change>.7f && change<1.43f && !(like>-2 && like<alike);
        }
        if (!ok) {
            m.confidence*=.6f;
            if (++m.misses>=patience || m.trial) lose(m);
            return;
        }
        const float geometric=std::min(1.f,float(agree)/10)*float(agree)/float(std::max(1,tracked));
        const float photometric=like>-2?std::clamp((like-alike)/.5f,0.f,1.f):1.f;
        m.confidence=std::clamp(.5f*m.confidence+.5f*geometric*photometric,0.f,1.f);
        m.motion=s(m.anchor)-m.pose(m.anchor);
        m.pose=s;m.seen=b.number;m.misses=0;
        if (m.trial) --m.trial;
        m.now.clear();
        for (int i:in) m.now.push_back(q[std::size_t(i)]);
        // The corners take their places in the aligned mark, so that the drift
        // that alignment removed does not come back with the next fit.
        const auto back=s.inverse();
        if (held) {m.ref.clear();for (auto v:m.now) m.ref.push_back(back(v));}
        else m.ref=std::move(agreed);
        // New corners where others were lost, while the fit is trustworthy.
        if (int(m.now.size())<wanted*7/10 && m.confidence>=.5f) {
            const auto r=region(m,s,top);
            const auto added=corners(top,r[0].x,r[0].y,r[1].x,r[1].y,most-int(m.now.size()),m.now);
            for (auto v:added) {m.now.push_back(v);m.ref.push_back(back(v));}
        }
    }
    // Places in frame f near `around` that look like mark m as placed, turned
    // and sized as given: peaks at a quarter of the size, then the best few
    // checked at full size against `samples`. Best first.
    struct Place {float score;Sim pose;};
    std::vector<Place> search(const Mark &m,const Frame &f,Vec around,float scale,float angle) {
        std::vector<Place> places;
        if (m.look.w<9 || m.small.w<3 || samples.at.size()<64) return places;
        const auto &coarse=f.level[2],&fine=f.level[0];
        const Vec center=m.anchor-m.corner;
        const int r=(m.look.w-1)/2;
        struct Hit {float score;int x,y,h;float scale;};
        std::vector<Hit> hits;
        std::vector<float> t,grid;
        for (float k:{.85f,1.f,1.18f}) {
            const float size=scale*k;
            if (size<.25f || size>4) continue;
            // Small enough that the turned template stays inside the region.
            const int h=std::min(8,int(float(r-2)*size/(4*1.415f)));
            if (h<2) continue;
            const int n=2*h+1;
            t.assign(std::size_t(n)*n,0);
            const Sim back=placed({0,0},{0,0},1/size,-angle);
            double st=0,tt=0;
            for (int y=0;y<n;++y) for (int x=0;x<n;++x) {
                const Vec at=.25f*(center+back(Vec{4.f*float(x-h),4.f*float(y-h)}));
                const Vec in{std::clamp(at.x,0.f,float(m.small.w)-1.001f),std::clamp(at.y,0.f,float(m.small.h)-1.001f)};
                const float v=sample(m.small,in);
                t[std::size_t(y)*n+x]=v;st+=v;tt+=double(v)*v;
            }
            const double count=double(n)*n,mt=st/count,vt=tt-st*st/count;
            if (vt<4*count) continue;
            const int cx=int(std::lround(around.x/4)),cy=int(std::lround(around.y/4));
            const int x0=std::max(h,cx-reach),x1=std::min(coarse.w-1-h,cx+reach),y0=std::max(h,cy-reach),y1=std::min(coarse.h-1-h,cy+reach);
            if (x1<x0 || y1<y0) continue;
            const int gw=x1-x0+1,gh=y1-y0+1;
            grid.assign(std::size_t(gw)*gh,-2);
            for (int y=y0;y<=y1;++y) for (int x=x0;x<=x1;++x) {
                double sv=0,vv=0,tv=0;
                for (int j=0;j<n;++j) {
                    const auto *row=coarse.row(y-h+j)+x-h;
                    const float *tr=t.data()+std::size_t(j)*n;
                    for (int i=0;i<n;++i) {const double v=row[i];sv+=v;vv+=v*v;tv+=v*tr[i];}
                }
                const double vb=vv-sv*sv/count;
                if (vb>=count) grid[std::size_t(y-y0)*gw+x-x0]=float((tv-mt*sv)/std::sqrt(vt*vb));
            }
            for (int y=0;y<gh;++y) for (int x=0;x<gw;++x) {
                const float v=grid[std::size_t(y)*gw+x];
                bool peak=v>=.5f;
                for (int j=-1;j<=1 && peak;++j) for (int i=-1;i<=1;++i)
                    if (y+j>=0 && y+j<gh && x+i>=0 && x+i<gw && grid[std::size_t(y+j)*gw+x+i]>v) {peak=false;break;}
                if (peak) hits.push_back({v,x0+x,y0+y,h,size});
            }
        }
        std::sort(hits.begin(),hits.end(),[](const Hit &a,const Hit &b){return a.score>b.score;});
        std::vector<Hit> tried;
        for (const auto &hit:hits) {
            if (tried.size()>=5) break;
            if (std::any_of(tried.begin(),tried.end(),[&](const Hit &o){return std::max(std::abs(o.x-hit.x),std::abs(o.y-hit.y))<=hit.h;})) continue;
            tried.push_back(hit);
            Place best{-2,{}};
            for (int dy=-3;dy<=3;++dy) for (int dx=-3;dx<=3;++dx) {
                const auto s=placed(m.anchor,{4.f*float(hit.x)+float(dx),4.f*float(hit.y)+float(dy)},hit.scale,angle);
                const float like=likeness(samples,fine,s,.6f);
                if (like>best.score) best={like,s};
            }
            places.push_back(best);
        }
        std::sort(places.begin(),places.end(),[](const Place &a,const Place &b){return a.score>b.score;});
        return places;
    }
    // Looks for a lost mark near where it was last seen. One strong match
    // starts it over with new corners.
    bool recover(Mark &m,const Frame &f) {
        if (!m.distinct) return false;
        gather(m,m.first,samples);
        const auto &fine=f.level[0];
        const auto places=search(m,f,m.pose(m.anchor),m.pose.scale(),m.pose.angle());
        if (places.empty() || places[0].score<.8f) return false;
        Sim found=places[0].pose;
        for (std::size_t i=1;i<places.size();++i)
            if (places[i].score>places[0].score-.1f && length(places[i].pose(m.anchor)-found(m.anchor))>4) return false;
        Sim aligned=found;
        if (settle(samples,m.anchor,fine,aligned) && length(aligned(m.anchor)-found(m.anchor))<3 &&
            likeness(samples,fine,aligned,.6f)>=places[0].score-.01f) found=aligned;
        const auto area=region(m,found,fine);
        auto fresh=corners(fine,area[0].x,area[0].y,area[1].x,area[1].y,wanted,{});
        if (int(fresh.size())<fewest) return false;
        const auto back=found.inverse();
        m.now=fresh;m.ref.clear();
        for (auto v:fresh) m.ref.push_back(back(v));
        m.pose=found;m.seen=f.number;m.state=State::Following;
        m.misses=0;m.trial=2;m.confidence=.5f;m.motion={};
        return true;
    }
};

AnchorTracker::AnchorTracker():d(std::make_unique<Impl>()) {}
AnchorTracker::~AnchorTracker()=default;
void AnchorTracker::push(const std::uint8_t *pixels,int width,int height,int stride,std::uint16_t number) {
    if (!pixels || width<16 || height<16 || width>largest || height>largest || stride<width) return;
    auto &s=*d;
    if (s.count) {
        const auto &last=s.frames[std::size_t(s.newest)].level[0];
        if (last.w!=width || last.h!=height) {
            // Another camera or size: positions no longer compare.
            for (auto &m:s.marks) if (m.state!=State::Bare) {s.lose(m);m.lostFor=searching;}
            s.count=0;
        }
    }
    s.newest=(s.newest+1)%history;
    auto &f=s.frames[std::size_t(s.newest)];
    f.number=number;
    auto &base=f.level[0];
    base.w=width;base.h=height;base.px.resize(std::size_t(width)*height);
    for (int y=0;y<height;++y) std::copy_n(pixels+std::size_t(y)*stride,width,base.px.data()+std::size_t(y)*width);
    for (int l=1;l<levels;++l) halve(f.level[l-1],f.level[l],s.scratch);
    // A frame number may come back after 65536 frames. Keep only the newest.
    int older=std::min(s.count,history-1);
    for (int k=1;k<=older;++k)
        if (s.frames[std::size_t((s.newest-k+history)%history)].number==number) {older=k-1;break;}
    s.count=older+1;
    for (auto &m:s.marks) if (m.state==State::Following) s.step(m,f);
    // One lost mark per frame keeps the cost low when several are lost.
    std::vector<Mark *> lost;
    for (auto &m:s.marks) if (m.state==State::Lost && m.lostFor<searching) {++m.lostFor;lost.push_back(&m);}
    if (!lost.empty()) s.recover(*lost[std::size_t(s.turn++%int(lost.size()))],f);
}
bool AnchorTracker::add(int id,std::uint16_t number,float x,float y,float left,float top,float right,float bottom) {
    auto &s=*d;
    if (!s.count || id<1) return false;
    int age=0;
    const Frame *f=s.find(number,&age);
    if (!f) {f=&s.frames[std::size_t(s.newest)];age=0;}
    const auto &p=f->level[0];
    const Vec at{x,y};
    if (!(x>=0 && y>=0 && x<=float(p.w-1) && y<=float(p.h-1))) return false;
    if (!(std::isfinite(left) && std::isfinite(top) && std::isfinite(right) && std::isfinite(bottom))) return false;
    remove(id);
    if (int(s.marks.size())>=maxAnchors) return false;
    // At least 24 and at most 240 pixels on a side, around the anchor.
    left=std::clamp(std::min(left,x-12),x-120,x);top=std::clamp(std::min(top,y-12),y-120,y);
    right=std::clamp(std::max(right,x+12),x,x+120);bottom=std::clamp(std::max(bottom,y+12),y,y+120);
    Mark m;
    m.id=id;m.anchor=at;m.seen=f->number;
    m.box[0]=left;m.box[1]=top;m.box[2]=right;m.box[3]=bottom;
    auto found=corners(p,left,top,right,bottom,wanted,{});
    if (int(found.size())<fewest) {
        const auto wider=s.region(m,{},p,1.5f);
        found=corners(p,wider[0].x,wider[0].y,wider[1].x,wider[1].y,wanted,{});
    }
    // The look of the region as placed, for confirming fits and for searching.
    const int r=std::clamp(int(std::max({x-left,right-x,y-top,bottom-y})),16,40);
    m.corner={std::round(x)-float(r),std::round(y)-float(r)};
    m.look.w=m.look.h=2*r+1;m.look.px.resize(std::size_t(m.look.w)*m.look.h);
    for (int j=0;j<m.look.h;++j) for (int i=0;i<m.look.w;++i)
        m.look.px[std::size_t(j)*m.look.w+i]=p.row(std::clamp(int(m.corner.y)+j,0,p.h-1))[std::clamp(int(m.corner.x)+i,0,p.w-1)];
    Plane mid;
    halve(m.look,mid,s.scratch);halve(mid,m.small,s.scratch);
    if (int(found.size())<fewest) m.state=State::Bare;
    else {
        m.ref=m.now=m.first=found;m.confidence=1;
        gather(m,m.first,s.samples);
        const auto alike=s.search(m,*f,m.anchor,1,0);
        m.distinct=s.samples.at.size()>=64 && std::none_of(alike.begin(),alike.end(),[&](const Impl::Place &k){
            return k.score>=.7f && length(k.pose(m.anchor)-m.anchor)>6;
        });
    }
    // Catch up with the frames that arrived since the one the mark refers to.
    for (int k=age-1;k>=0 && m.state==State::Following;--k)
        s.step(m,s.frames[std::size_t((s.newest-k+history)%history)]);
    s.marks.push_back(std::move(m));
    return true;
}
void AnchorTracker::remove(int id) {
    auto &m=d->marks;
    m.erase(std::remove_if(m.begin(),m.end(),[id](const Mark &k){return k.id==id;}),m.end());
}
void AnchorTracker::clear() {d->marks.clear();d->count=0;}
std::vector<AnchorTracker::Pose> AnchorTracker::poses() const {
    std::vector<Pose> all;
    for (const auto &m:d->marks) {
        const auto at=m.pose(m.anchor);
        // Only a fit on the newest frame counts. A stale place would be wrong.
        const bool sure=m.state==State::Following && !m.misses;
        all.push_back({m.id,m.state==State::Bare?State::Bare:sure?State::Following:State::Lost,
                       at.x,at.y,m.pose.scale(),m.pose.angle(),sure?m.confidence:0.f});
    }
    return all;
}
}
