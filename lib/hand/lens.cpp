#include "lens.h"
#include <algorithm>
#include <cmath>

namespace hand {
namespace {
// All found by trying them on night pictures of many hands, see README.md.
constexpr float someNoise=.015f,muchNoise=.03f,mostNoise=.045f; // One, two and three times a small blur.
constexpr float still=.3f;       // How much the newest picture counts where nothing moved.
constexpr float moved=2.25f;     // Differences this many times the noise are movement.
constexpr double whitest=.85,middle=.42; // Where the brightest parts and most of the hand belong.
constexpr double mostGain=14,leastPower=.5;
// The mean of `n` by `n` values for each pixel of a row.
template<int fixed> void meanRow(const std::uint8_t *p,int stride,int step,int n,int count,float *out) {
    if constexpr (fixed>0) n=fixed;
    const float k=1.f/float(n*n);
    for (int i=0;i<count;++i) {
        int sum=0;
        for (int y=0;y<n;++y) {
            const auto *q=p+std::ptrdiff_t(y)*stride+std::ptrdiff_t(i)*n*step;
            for (int x=0;x<n;++x) sum+=q[x*step];
        }
        out[i]=float(sum)*k;
    }
}
void means(const std::uint8_t *p,int stride,int step,int n,int count,float *out) {
    switch (n) {
    case 1: return meanRow<1>(p,stride,step,n,count,out);
    case 2: return meanRow<2>(p,stride,step,n,count,out);
    case 3: return meanRow<3>(p,stride,step,n,count,out);
    case 4: return meanRow<4>(p,stride,step,n,count,out);
    default: return meanRow<0>(p,stride,step,n,count,out);
    }
}
float limit(float v) {return v<0?0:v>1?1:v;}
}
double Point::length() const {return std::hypot(x,y);}
void Lens::aim(const Picture &picture,const Box &where,int size,Point aim,double around) {
    box=where;side=size;
    take(picture,std::max(1,int(box.side/side+.4)));
    if (part.width<2 || part.height<2) return forget();
    plain.resize(part.light.size());
    for (size_t i=0;i<plain.size();++i) plain[i]=value(part,i);
    look(aim,around);
    if (grain>someNoise*.7f) remember();
    survey();
}
void Lens::show(float *out) {
    if (part.light.empty()) {std::fill_n(out,size_t(side)*side*3,0.f);return;}
    std::swap(cells,fields);
    color();
    soften();
    turn(out);
}
void Lens::survey() {
    fields.left=part.left;fields.top=part.top;fields.shrink=part.shrink;fields.width=part.width/field;
    const int wide=fields.width,high=part.height/field;
    fields.light.assign(size_t(wide)*high,0);
    for (int y=0;y<high*field;++y) {
        auto *to=fields.light.data()+size_t(y/field)*wide;
        for (const auto *in:{part.light.data(),part.blue.data(),part.red.data()}) {
            // Colors other than of Rgb say less about a movement and more about noise.
            if (!rgb && in!=part.light.data()) break;
            const auto *row=in+size_t(y)*part.width;
            for (int x=0;x<wide;++x) {float sum=0;for (int i=0;i<field;++i) sum+=row[x*field+i];to[x]+=sum;}
        }
    }
    for (auto &v:fields.light) v*=range*lift/float(field*field*(rgb?3:1));
}
bool Lens::changed() const {
    if (cells.light.size()!=fields.light.size() || cells.light.empty() || cells.left!=fields.left || cells.top!=fields.top ||
        cells.shrink!=fields.shrink || cells.width!=fields.width) return true;
    const float limit=2.f/255+grain*.6f;
    for (size_t i=0;i<fields.light.size();++i) if (std::abs(fields.light[i]-cells.light[i])>limit) return true;
    return false;
}
void Lens::take(const Picture &p,int n) {
    std::swap(part,before);std::swap(plain,plainBefore);
    // What the turned square covers. From an even pixel, where colors start.
    const double reach=box.side/2*(std::abs(std::cos(box.turn))+std::abs(std::sin(box.turn)))+2*n;
    const auto from=[&](double at,int size){return std::clamp(int(std::floor((at-reach)/(2*n)))*2,0,size/n);};
    const auto to=[&](double at,int size){return std::clamp(int(std::ceil((at+reach)/n)),0,size/n);};
    const int left=from(box.center.x,p.width),top=from(box.center.y,p.height);
    const int width=to(box.center.x,p.width)-left,height=to(box.center.y,p.height)-top;
    part.width=width;part.height=height;part.shrink=n;part.left=left;part.top=top;
    if (width<2 || height<2) return;
    const size_t count=size_t(width)*height;
    for (auto *v:{&part.light,&part.blue,&part.red}) v->resize(count);
    const bool packed=p.layout==Picture::Layout::Packed,two=p.layout==Picture::Layout::TwoPlanes;
    rgb=p.layout==Picture::Layout::Rgb;
    black=rgb || p.wholeRange?0.f:16.f;range=rgb || p.wholeRange?1/255.f:1/219.f;tint=p.wholeRange?1/255.f:1/224.f;
    for (int y=0;y<height;++y) {
        float *line[]{part.light.data()+size_t(y)*width,part.blue.data()+size_t(y)*width,part.red.data()+size_t(y)*width};
        const std::ptrdiff_t row=std::ptrdiff_t(top+y)*n,column=std::ptrdiff_t(left)*n;
        if (rgb) {
            for (int i=0;i<3;++i) means(p.plane[0]+row*p.stride[0]+column*p.step+p.place[i],p.stride[0],p.step,n,width,line[i]);
            continue;
        }
        const int step=packed?2:1;
        means(p.plane[0]+row*p.stride[0]+column*step+(packed?p.place[0]:0),p.stride[0],step,n,width,line[0]);
        // Colors have half as many pixels in a row, and mostly half as many rows.
        const int fewer=std::max(1,n/2),last=(p.width+1)/2-fewer;
        for (int i=1;i<3;++i) {
            const int plane=packed?0:two?1:i,apart=packed?4:two?2:1;
            const auto *colors=p.plane[plane]+row/(packed?1:2)*p.stride[plane]+(packed || two?p.place[i]:0);
            for (int x=0;x<width;++x) {
                const auto *q=colors+std::ptrdiff_t(std::min((left+x)*n/2,last))*apart;
                int sum=0;
                for (int j=0;j<fewer;++j) sum+=q[j*apart];
                line[i][x]=float(sum)/float(fewer)-128;
            }
        }
    }
}
float Lens::bright(size_t i) const {
    return rgb?(.299f*part.light[i]+.587f*part.blue[i]+.114f*part.red[i])*range:(part.light[i]-black)*range;
}
// The noise of the camera, from how much pixels differ from the two beside
// them. Edges are too few to matter for the median.
template<class F> float Lens::rough(F &&value) const {
    constexpr int fine=2048;
    std::array<int,512> steps{};
    const size_t count=size_t(part.width)*part.height,every=(count/4000)|1;
    int tried=0;
    for (size_t i=1;i+1<count;i+=every,++tried) ++steps[std::min(511,int(std::abs(2*value(i)-value(i-1)-value(i+1))*fine))];
    int half=tried/2,i=0;
    while (i<511 && (half-=steps[i])>=0) ++i;
    return i?(float(i)+.5f)/fine/1.652f:0;
}
// How bright it is where it matters, and what would make it bright enough.
void Lens::look(Point aim,double around) {
    const double n=part.shrink,x=aim.x/n-part.left,y=aim.y/n-part.top,r=around/n;
    const int x0=std::max(0,int(x-r)),x1=std::min(part.width,int(x+r)+1),y0=std::max(0,int(y-r)),y1=std::min(part.height,int(y+r)+1);
    const int step=std::max(1,int(std::sqrt(double(std::max(0,x1-x0))*std::max(0,y1-y0)/1500)));
    std::array<int,256> levels{};
    int seen=0;
    for (int j=y0;j<y1;j+=step) for (int i=x0;i<x1;i+=step,++seen) ++levels[std::clamp(int(bright(size_t(j)*part.width+i)*255),0,255)];
    floor=0;gain=power=lift=1;
    if (seen) {
        const auto level=[&](double share){int rest=int(seen*share),i=0;while (i<255 && (rest-=levels[i])>=0) ++i;return (i+.5)/255;};
        const double low=level(.02),half=level(.5),high=level(.97);
        // Black that is gray belongs to the dark. By day nothing changes.
        floor=float(low*.6*std::clamp((.45-half)/.3,0.,1.));
        gain=float(std::clamp(whitest/std::max(high-floor,.01),1.,mostGain));
        const double now=std::max((half-floor)*gain,.01);
        if (now<middle) power=float(std::clamp(std::log(middle)/std::log(now),leastPower,1.));
        lift=float(gain*power*std::pow(std::max(now,.05),power-1));
    }
    grain=rough([&](size_t i){return bright(i);})*lift;
}
// Lets the pictures before count, except where something moved.
void Lens::remember() {
    if (before.light.empty() || before.shrink!=part.shrink) return;
    const int x0=std::max(part.left,before.left),x1=std::min(part.left+part.width,before.left+before.width);
    const int y0=std::max(part.top,before.top),y1=std::min(part.top+part.height,before.top+before.height);
    const int across=x1-x0;
    if (across<5 || y1-y0<5) return;
    const auto place=[&](const Part &p,int y){return size_t(y-p.top)*p.width+(x0-p.left);};
    // As noisy as one pixel is, a mean of nine is a third of that.
    const float noise=rough([&](size_t i){return value(part,i)/256;})*256;
    const float sharp=1/(moved*noise+1e-3f);
    // Three rows of differences, each a sum of three neighbors.
    change.resize(size_t(across)*4);
    float *rows[3]{change.data(),change.data()+across,change.data()+2*size_t(across)},*raw=change.data()+3*size_t(across);
    const auto load=[&](int y,float *to) {
        const size_t a=place(part,y),b=place(before,y);
        for (int x=0;x<across;++x) raw[x]=value(part,a+x)-value(before,b+x);
        to[0]=raw[0]*2+raw[1];to[across-1]=raw[across-1]*2+raw[across-2];
        for (int x=1;x+1<across;++x) to[x]=raw[x-1]+raw[x]+raw[x+1];
    };
    load(y0,rows[1]);std::copy_n(rows[1],across,rows[0]);
    for (int y=y0;y<y1;++y) {
        if (y+1<y1) load(y+1,rows[2]);else std::copy_n(rows[1],across,rows[2]);
        const size_t a=place(part,y),b=place(before,y);
        float *now[]{part.light.data()+a,part.blue.data()+a,part.red.data()+a};
        const float *old[]{before.light.data()+b,before.blue.data()+b,before.red.data()+b};
        for (int x=0;x<across;++x) {
            const float by=std::abs(rows[0][x]+rows[1][x]+rows[2][x])*(sharp/9);
            const float fresh=by<still?still:by>1?1:by;
            for (int i=0;i<3;++i) now[i][x]=old[i][x]+(now[i][x]-old[i][x])*fresh;
        }
        std::swap(rows[0],rows[1]);std::swap(rows[1],rows[2]);
    }
}
// Looks for the way that makes both pictures agree best, step by step from the
// guess on (Lucas and Kanade). What is beside the finger moves otherwise and
// counts less the less it agrees.
std::optional<Shift> Lens::shift(std::span<const Point> line,double wide,Point guess) const {
    if (plainBefore.empty() || plain.empty() || before.shrink!=part.shrink || line.size()<2) return std::nullopt;
    const double n=part.shrink,reach=wide/n;
    Point low{1e9,1e9},high{-1e9,-1e9};
    std::array<Point,8> way;
    const size_t bends=std::min(line.size(),way.size());
    for (size_t i=0;i<bends;++i) {
        way[i]={line[i].x/n-before.left-.5,line[i].y/n-before.top-.5};
        low={std::min(low.x,way[i].x),std::min(low.y,way[i].y)};high={std::max(high.x,way[i].x),std::max(high.y,way[i].y)};
    }
    const int x0=std::max(2,int(low.x-reach)),x1=std::min(before.width-2,int(high.x+reach)+2),y0=std::max(2,int(low.y-reach)),y1=std::min(before.height-2,int(high.y+reach)+2);
    if (x1-x0<4 || y1-y0<4) return std::nullopt;
    // A mean of nine pixels is calmer than one, and its slope reaches further.
    const auto calm=[&](int x,int y) {
        float sum=0;
        for (int j=-1;j<2;++j) for (int i=-1;i<2;++i) sum+=plainBefore[size_t(y+j)*before.width+x+i];
        return sum/9;
    };
    struct Spot {float x,y,light,across,down;};
    std::vector<Spot> spots;
    const int step=std::max(1,int(std::sqrt((x1-x0)*double(y1-y0)/700)));
    for (int y=y0;y<y1;y+=step) for (int x=x0;x<x1;x+=step) {
        double least=1e9;
        for (size_t i=0;i+1<bends;++i) {
            const auto a=way[i],b=way[i+1]-a,p=Point{double(x),double(y)}-a;
            const double t=std::clamp((p.x*b.x+p.y*b.y)/std::max(b.x*b.x+b.y*b.y,1e-9),0.,1.);
            least=std::min(least,(p-b*t).length());
        }
        if (least>reach) continue;
        spots.push_back({float(x),float(y),calm(x,y),(calm(x+1,y)-calm(x-1,y))/2,(calm(x,y+1)-calm(x,y-1))/2});
    }
    if (spots.size()<24) return std::nullopt;
    const double offX=before.left-part.left,offY=before.top-part.top;
    Point by=guess*(1/n);
    double rough=8,xx=0,xy=0,yy=0,mean=0,varied=0;
    {double a=0,b=0;for (const auto &s:spots) {a+=s.light;b+=double(s.light)*s.light;}varied=b/spots.size()-a/spots.size()*a/spots.size();}
    for (int round=0;round<12;++round) {
        double w=0,gx=0,gy=0,r=0,gxx=0,gxy=0,gyy=0,gxr=0,gyr=0,rr=0;
        for (const auto &s:spots) {
            const double x=s.x+by.x+offX,y=s.y+by.y+offY;
            const int ix=int(x),iy=int(y);
            if (x<1 || y<1 || ix+2>=part.width || iy+2>=part.height) continue;
            // Four times the same nine pixels are sixteen with other weights.
            const float tx=float(x-ix),ty=float(y-iy);
            const float kx[]{1-tx,1,1,tx},ky[]{1-ty,1,1,ty};
            float sum=0;
            for (int j=0;j<4;++j) {
                const size_t row=size_t(iy-1+j)*part.width+ix-1;
                float all=0;
                for (int i=0;i<4;++i) all+=kx[i]*plain[row+i];
                sum+=ky[j]*all;
            }
            const double off=sum/9-s.light,k=1/(1+(off-mean)*(off-mean)/(rough*rough));
            w+=k;gx+=k*s.across;gy+=k*s.down;r+=k*off;gxx+=k*s.across*s.across;gxy+=k*s.across*s.down;gyy+=k*s.down*s.down;gxr+=k*s.across*off;gyr+=k*s.down*off;rr+=k*off*off;
        }
        if (w<spots.size()*.4) return std::nullopt;
        // The light may have changed a little everywhere.
        xx=gxx-gx*gx/w;xy=gxy-gx*gy/w;yy=gyy-gy*gy/w;mean=r/w;
        const double x=gxr-gx*r/w,y=gyr-gy*r/w,all=xx*yy-xy*xy+1e-6*(xx+yy)*(xx+yy)+1e-9;
        const Point more{(yy*x-xy*y)/all,(xx*y-xy*x)/all};
        by=by-more*std::min(1.,1.5/std::max(more.length(),1e-9));
        rough=std::clamp(1.5*std::sqrt(std::max(rr/w-mean*mean,0.)),1.5,12.);
        if (more.length()>.01) continue;
        // What is left between them, against how much there is to see.
        const double left=std::max(rr/w-mean*mean,.05);
        if (left>.3*std::max(varied,1.)) return std::nullopt;
        // Neighbors know the same, so they count for less than they are.
        const double k=left*4*n*n/all;
        return Shift{by*n,yy*k,-xy*k,xx*k};
    }
    return std::nullopt;
}
void Lens::color() {
    const size_t count=size_t(part.width)*part.height;
    pixels.resize(count*4);
    std::array<float,1026> curve;
    const bool same=gain<=1 && power>=1 && floor<=0;
    for (int i=0;i<1026;++i) {
        const float v=std::max(0.f,float(i)/1024-floor)*gain;
        curve[i]=std::min(1.f,power<1?std::pow(v,power):v);
    }
    const auto toned=[&](float v) {
        if (same) return limit(v);
        const float a=limit(v)*1024;
        const int i=int(a);
        return curve[i]+(curve[i+1]-curve[i])*(a-float(i));
    };
    for (size_t i=0;i<count;++i) {
        auto *q=pixels.data()+i*4;
        const float l=bright(i),t=toned(l);
        if (rgb) {
            const float k=(l>.001f?t/l:gain)*range;
            q[0]=limit(part.light[i]*k);q[1]=limit(part.blue[i]*k);q[2]=limit(part.red[i]*k);
        } else {
            // Colors grow with the brightness, but not as far as the noise in them would show.
            const float k=(l>.004f?std::min(t/l,3.f):1)*tint,u=part.blue[i]*k,v=part.red[i]*k;
            q[0]=limit(t+1.402f*v);q[1]=limit(t-.344136f*u-.714136f*v);q[2]=limit(t+1.772f*u);
        }
        q[3]=0;
    }
}
void Lens::soften() {
    const auto left=rough([&](size_t i){const auto *q=pixels.data()+i*4;return .299f*q[0]+.587f*q[1]+.114f*q[2];});
    const int times=left>mostNoise?3:left>muchNoise?2:left>someNoise?1:0;
    if (!times) return;
    const int w=part.width,h=part.height;
    blurred.resize(pixels.size());
    // Along the rows, then along the columns. An edge counts itself again.
    const auto mix=[](const float *a,const float *b,const float *c,float *to){for (int i=0;i<4;++i) to[i]=.25f*(a[i]+c[i])+.5f*b[i];};
    for (int n=0;n<times;++n) {
        for (int y=0;y<h;++y) {
            const auto *in=pixels.data()+size_t(y)*w*4;
            auto *to=blurred.data()+size_t(y)*w*4;
            mix(in,in,in+4,to);
            for (int x=1;x+1<w;++x) mix(in+x*4-4,in+x*4,in+x*4+4,to+x*4);
            mix(in+(w-2)*4,in+(w-1)*4,in+(w-1)*4,to+(w-1)*4);
        }
        for (int y=0;y<h;++y) {
            const auto *in=blurred.data()+size_t(y)*w*4;
            const auto *up=y?in-w*4:in,*down=y+1<h?in+w*4:in;
            auto *to=pixels.data()+size_t(y)*w*4;
            for (int x=0;x<w*4;++x) to[x]=.25f*(up[x]+down[x])+.5f*in[x];
        }
    }
}
// The turned square, from between the pixels.
void Lens::turn(float *out) const {
    const int width=part.width,height=part.height;
    const double k=box.side/side/part.shrink,c=std::cos(box.turn)*k,s=std::sin(box.turn)*k,half=side/2.-.5;
    const double x=box.center.x/part.shrink-part.left-.5,y=box.center.y/part.shrink-part.top-.5;
    const auto at=[&](int column,int row){return pixels.data()+(size_t(row)*width+column)*4;};
    for (int j=0;j<side;++j) {
        const float startX=float(x-half*c-(j-half)*s),startY=float(y-half*s+(j-half)*c);
        for (int i=0;i<side;++i,out+=3) {
            const float fx=startX+float(c)*float(i),fy=startY+float(s)*float(i);
            // Half a pixel beyond the edge still shows a part of the last one.
            if (!(fx>-1 && fy>-1 && fx<float(width) && fy<float(height))) {out[0]=out[1]=out[2]=0;continue;}
            const int ix=int(fx+1)-1,iy=int(fy+1)-1;
            const float tx=fx-float(ix),ty=fy-float(iy);
            const int x0=std::max(ix,0),x1=std::min(ix+1,width-1),y0=std::max(iy,0),y1=std::min(iy+1,height-1);
            const auto *a=at(x0,y0),*b=at(x1,y0),*d=at(x0,y1),*e=at(x1,y1);
            const float in=(ix<0?tx:ix+1>=width?1-tx:1)*(iy<0?ty:iy+1>=height?1-ty:1);
            for (int n=0;n<3;++n) {
                const float top=a[n]+(b[n]-a[n])*tx,low=d[n]+(e[n]-d[n])*tx;
                out[n]=(top+(low-top)*ty)*in;
            }
        }
    }
}
}
