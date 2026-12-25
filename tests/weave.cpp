// The screen engine on its own: random desktops, tight budgets, moved and
// remembered content, photographs, and packets that were tampered with.
#include "screen.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
using namespace weave;
namespace {
void verify(bool ok,const std::string &message) {if (!ok) throw std::runtime_error(message);}
int shared=0;       // Packets that several processors worked on.
bool finer=false;   // Send pictures in the newer way.
std::uint64_t checksum=0xcbf29ce484222325ull;
void tally(const Bytes &packet) {
    shared+=packet[0]>>3&1;
    for (auto b:packet) checksum=(checksum^b)*0x100000001b3ull;
}
struct Picture {
    int w,h;
    std::vector<Pixel> px;
    Picture(int w,int h,Pixel fill=0xff000000u) : w(w),h(h),px(std::size_t(w)*h,fill) {}
    Pixel &at(int x,int y) {return px[std::size_t(y)*w+x];}
    View view() const {return {reinterpret_cast<const Byte *>(px.data()),w,h,w*4};}
    static void draw(void *to,Box b,const Pixel *from,int stride) {
        auto &p=*static_cast<Picture *>(to);
        verify(b.x>=0 && b.y>=0 && b.x+b.width<=p.w && b.y+b.height<=p.h,"Tile outside the display");
        for (int y=0;y<b.height;++y) std::memcpy(&p.at(b.x,b.y+y),from+std::ptrdiff_t(y)*stride,std::size_t(b.width)*4);
    }
};
double quality(const Picture &a,const Picture &b) {
    double error=0;
    for (std::size_t i=0;i<a.px.size();++i) for (int s:{0,8,16}) {
        const int d=int(a.px[i]>>s&255)-int(b.px[i]>>s&255);
        error+=d*d;
    }
    return error?10*std::log10(65025.0*3*a.px.size()/error):99;
}
// Change the picture the way desktops do. Returns the affected area.
Box disturb(Picture &p,std::mt19937 &rng,bool everywhere=false) {
    auto pick=[&](int n){return int(rng()%unsigned(std::max(1,n)));};
    Box r{pick(p.w),pick(p.h),0,0};
    r.width=1+pick(std::min(p.w-r.x,rng()%4?90:p.w));r.height=1+pick(std::min(p.h-r.y,rng()%4?60:p.h));
    if (everywhere) r={0,0,p.w,p.h};
    switch (rng()%6) {
    case 0: {
        const Pixel color=0xff000000u|(rng()&0xffffffu);
        for (int y=0;y<r.height;++y) for (int x=0;x<r.width;++x) p.at(r.x+x,r.y+y)=color;
        break;
    }
    case 1: case 2: {
        // Words: a few repeated shapes in one color.
        const Pixel ink=0xff000000u|(rng()&0x7f7f7fu),paper=0xfff8f8f8u;
        std::uint32_t shape=0;
        for (int x=0;x<r.width;++x) {
            if (x%7==0) shape=0x9e3779b1u*(1+rng()%26);
            for (int y=0;y<r.height;++y) p.at(r.x+x,r.y+y)=x%7<5 && y%13<9 && (shape>>((x%7+5*(y%13))%31)&1)?ink:paper;
        }
        break;
    }
    case 3: {
        // Move what is there, over any distance.
        const Picture old=p;
        const int dx=pick(p.w)-p.w/2,dy=pick(p.h)-p.h/2;
        for (int y=r.y;y<r.y+r.height;++y) for (int x=r.x;x<r.x+r.width;++x)
            if (x+dx>=0 && y+dy>=0 && x+dx<p.w && y+dy<p.h) p.at(x,y)=const_cast<Picture &>(old).at(x+dx,y+dy);
        break;
    }
    case 4:
        for (int y=r.y;y<r.y+r.height;++y) for (int x=r.x;x<r.x+r.width;++x) p.at(x,y)=0xff000000u|(rng()&0xffffffu);
        break;
    default:
        for (int y=r.y;y<r.y+r.height;++y) for (int x=r.x;x<r.x+r.width;++x) {
            const int v=int(128+60*std::sin(x*0.07)+50*std::cos(y*0.05+x*0.01))+int(rng()%5);
            p.at(x,y)=0xff000000u|Pixel(v)<<16|Pixel(v*3/4)<<8|Pixel(255-v);
        }
    }
    return r;
}
// Both computers must agree after every packet, whatever the budget, and the
// viewer must end up with the display exactly.
void agreement(int w,int h,unsigned seed,int rounds) {
    std::mt19937 rng(seed);
    HostScreen host(w,h,finer);
    ViewerScreen viewer(w,h);
    Picture desk(w,h),seen(w,h,0xff123456u);
    std::vector<Picture> earlier;
    std::int64_t now=1;
    auto settle=[&](int most,Allowance allowance){
        for (int i=0;i<most;++i) {
            const auto packet=host.next(allowance,now);
            if (packet.empty()) return true;
            tally(packet);
            const auto sent=host.progress();
            const auto got=viewer.decode(packet,&seen,Picture::draw);
            verify(sent.whole==got.whole && sent.exact==got.exact,"Progress differs between host and viewer");
            if (got.exact) verify(seen.px==desk.px,"An exact packet left a wrong pixel");
            if (rng()%2) host.tidy();
        }
        return false;
    };
    for (int i=0;i<rounds;++i) {
        std::vector<Box> damage;
        if (rng()%9==0 && !earlier.empty()) {desk=earlier[rng()%earlier.size()];damage.clear();}
        else if (w>1000 && rng()%2) damage.push_back(disturb(desk,rng,true));
        else for (int n=1+int(rng()%3);n--;) damage.push_back(disturb(desk,rng));
        if (rng()%5==0) {earlier.push_back(desk);if (earlier.size()>6) earlier.erase(earlier.begin());}
        now+=rng()%3?16667:700000;
        if (damage.empty() || rng()%4==0) host.update(desk.view(),{},false,now);
        else {
            // A real capture leaves pixels outside its damage undefined.
            Picture poisoned(w,h,0x00ff00ffu);
            for (auto r:damage) for (int y=r.y;y<r.y+r.height;++y) for (int x=r.x;x<r.x+r.width;++x)
                poisoned.at(x,y)=desk.at(x,y)&0xffffffu;
            host.update(poisoned.view(),damage,true,now);
        }
        if (rng()%3==0) host.focus(int(rng()%unsigned(w)),int(rng()%unsigned(h)));
        Allowance tight;
        tight.room=40+rng()%(rng()%3?3000:90000);tight.soon=200+rng()%20000;tight.polish=rng()%2;
        tight.pens=1+int(rng()%8);tight.text=1+int(rng()%60000);tight.tiles=1+int(rng()%400);
        tight.brisk=rng()%2;
        settle(int(rng()%6),tight);
        if (rng()%7==0) {
            now+=200000;
            Allowance any;
            any.pens=1+int(rng()%8);any.brisk=rng()%2;
            verify(settle(40000,any),"The picture never settled");
            verify(host.matches() && !host.behind() && seen.px==desk.px,"The viewer's picture is not exact at rest");
        }
    }
    now+=1000000;
    verify(settle(40000,{600,600,true}),"The picture never settled on a narrow link");
    verify(seen.px==desk.px && host.matches(),"Wrong final picture");
}
void remembered() {
    std::mt19937 rng(5);
    HostScreen host(1280,720,finer);
    ViewerScreen viewer(1280,720);
    Picture seen(1280,720);
    std::vector<Picture> windows;
    for (int i=0;i<4;++i) {windows.emplace_back(1280,720,0xffffffffu);for (int k=0;k<60;++k) disturb(windows.back(),rng);}
    std::int64_t now=1;
    std::size_t first=0,again=0;
    for (int i=0;i<12;++i) {
        auto &window=windows[std::size_t(i%4)];
        now+=2000000;host.update(window.view(),{},false,now);
        std::size_t bytes=0;
        for (;;) {
            const auto packet=host.next({},now);
            if (packet.empty()) break;
            bytes+=packet.size();viewer.decode(packet,&seen,Picture::draw);host.tidy();
        }
        verify(seen.px==window.px,"A window came back wrong");
        (i<4?first:again)+=bytes;
    }
    printf("Four windows: %zu bytes when new, %zu bytes for showing all of them twice more\n",first,again);
    verify(again<600 && first>50000,"Remembered windows were sent again");
    // Scroll away and back.
    Picture page(1280,6000,0xffffffffu),view(1280,720);
    for (int k=0;k<500;++k) disturb(page,rng);
    auto show=[&](int top){
        std::memcpy(view.px.data(),&page.at(0,top),view.px.size()*4);
        now+=33000;host.update(view.view(),{},false,now);
        std::size_t bytes=0;
        for (;;) {
            const auto packet=host.next({},now);
            if (packet.empty()) break;
            bytes+=packet.size();viewer.decode(packet,&seen,Picture::draw);host.tidy();
        }
        verify(seen.px==view.px,"A scrolled page is wrong");
        return bytes;
    };
    std::size_t down=0,up=0;
    show(0);
    for (int top=37;top<1900;top+=37) down+=show(top);
    for (int top=1850;top>=0;top-=37) up+=show(top);
    printf("Scrolling down: %zu bytes. Back up over the same page: %zu bytes\n",down,up);
    verify(up*25<down,"Scrolled content was not remembered");
}
// Windows full of text come to the front again and again with their title bars
// recolored, on a fast link with several processors. Screens leave memory while
// tiles planned with a guide from them still wait to be drawn.
void switching() {
    constexpr int w=960,h=544,wide=w*3/4,high=h*3/4;
    std::mt19937 rng(1);
    const auto words=[&](Picture &p,Box r){
        const Pixel ink=0xff000000u|(rng()&0x3f3f3fu);
        std::uint32_t shape=0;
        for (int x=0;x<r.width;++x) {
            if (x%7==0) shape=0x9e3779b1u*(1+rng()%26);
            for (int y=0;y<r.height;++y)
                p.at(r.x+x,r.y+y)=x%7<5 && y%13<9 && (shape>>((x%7+5*(y%13))%31)&1)?ink:0xffffffffu;
        }
    };
    HostScreen host(w,h,finer);
    ViewerScreen viewer(w,h);
    Picture desk(w,h,0xff204060u),seen(w,h);
    std::vector<Picture> windows;
    for (int i=0;i<10;++i) {windows.emplace_back(wide,high);words(windows.back(),{0,0,wide,high});}
    std::int64_t now=1;
    const auto send=[&](const Allowance &allowance){
        const auto packet=host.next(allowance,now);
        if (packet.empty()) return false;
        tally(packet);viewer.decode(packet,&seen,Picture::draw);
        return true;
    };
    const auto settle=[&]{
        now+=1000000;
        Allowance any;
        for (int i=0;i<100000;++i) {
            any.pens=1+int(rng()%6);any.brisk=rng()%2;
            if (!send(any)) break;
            host.tidy();
        }
        verify(host.matches() && seen.px==desk.px,"Switched windows are not exact at rest");
    };
    for (int step=0;step<400;++step) {
        auto &front=windows[rng()%windows.size()];
        const int left=int(rng()%unsigned(w/4)),top=int(rng()%unsigned(h/4));
        if (rng()%3==0) for (int k=0;k<3;++k) {
            auto &other=windows[rng()%windows.size()];
            const int x=int(rng()%unsigned(wide-200)),y=int(rng()%unsigned(high-100));
            words(other,{x,y,200,100});
        }
        const Pixel bar=rng()%2?0xffe0e0e0u:0xffc8d0ffu;
        for (int y=0;y<high;++y) for (int x=0;x<wide;++x) desk.at(left+x,top+y)=y<24?bar:front.at(x,y);
        now+=rng()%2?250000:700000;
        host.update(desk.view(),{},false,now);
        Allowance fast;
        fast.pens=4;fast.text=fast.pens*25000;fast.tiles=fast.pens*96;
        const auto room=rng();
        fast.room=2000+room%(rng()%2?20000:400000);fast.soon=fast.room*8;
        if (step%37==36) settle();
        for (int packets=int(rng()%4);packets-- && send(fast);now+=3000) if (rng()%2) host.tidy();
    }
    settle();
    printf("Windows switched 400 times on a fast link with several processors\n");
}
void narrow() {
    // A photograph arrives within the stated budget, then sharpens to exact.
    Picture photo(960,540),seen(960,540);
    std::mt19937 rng(8);
    for (int y=0;y<540;++y) for (int x=0;x<960;++x) {
        const double v=120+50*std::sin(x*0.011+std::sin(y*0.02))+40*std::sin(y*0.017+x*0.004)+12*std::sin(x*0.3)*std::sin(y*0.23)+int(rng()%7);
        photo.at(x,y)=0xff000000u|Pixel(std::clamp(int(v),0,255))<<16|Pixel(std::clamp(int(v*0.8+20),0,255))<<8|Pixel(std::clamp(int(230-v),0,255));
    }
    HostScreen host(960,540,finer);
    ViewerScreen viewer(960,540);
    std::int64_t now=1;
    host.update(photo.view(),{},false,now);
    Allowance link{1200,12500,true};       // One megabit per second.
    std::size_t bytes=0,first=0;
    double early=0;
    int packets=0;
    for (;;) {
        auto packet=host.next(link,now);
        if (packet.empty()) {
            if (!host.behind()) break;
            now+=20000;continue;
        }
        verify(packet.size()<link.room+4096,"A packet ignored its budget");
        bytes+=packet.size();++packets;
        const auto p=viewer.decode(packet,&seen,Picture::draw);
        if (p.whole && !first) {first=bytes;early=quality(photo,seen);}
    }
    printf("Photograph at 1 Mbps: in view after %zu bytes at %.1f dB, exact after %zu bytes in %d packets\n",first,early,bytes,packets);
    verify(first && first<40000 && early>27 && seen.px==photo.px,"Progressive photograph");
}
// Letters smoothed in hundreds of shades, at fractions of a pixel, in gray or
// with a shift between the colors. They are text all the same: exact at once, and
// far smaller than a picture of them would be. Soft light is the opposite.
void smoothed(bool colored) {
    constexpr int w=960,h=544;
    std::mt19937 rng(5);
    double lines[26][3][4];
    for (auto &letter:lines) for (auto &line:letter) for (int i=0;i<4;++i) line[i]=1+int(rng()%(i%2?12:7));
    const auto ink=[&](const double (&letter)[3][4],double x,double y){
        double nearest=9;
        for (const auto &l:letter) {
            const double dx=l[2]-l[0],dy=l[3]-l[1],long2=dx*dx+dy*dy+1e-9;
            const double at=std::clamp(((x-l[0])*dx+(y-l[1])*dy)/long2,0.,1.);
            nearest=std::min(nearest,std::hypot(x-l[0]-at*dx,y-l[1]-at*dy));
        }
        return std::clamp(1.3-nearest,0.,1.);
    };
    Picture page(w,h,0xfffafafau),seen(w,h);
    for (int row=0;row*19+16<h;++row) for (double at=6;at+12<w;at+=9.27) {
        if (rng()%6==0) continue;
        const auto &letter=lines[rng()%26];
        for (int y=0;y<15;++y) for (int x=0;x<11;++x) {
            const int px=int(at)+x;
            const double from=px-at;
            Pixel color=0xff000000u;
            for (int c=0;c<3;++c) color|=Pixel(250-int(220*ink(letter,from+(colored?(c-1)/3.:0),y)))<<(16-8*c);
            if (color!=0xfffafafau) page.at(px,row*19+y)=color;
        }
    }
    HostScreen host(w,h,finer);
    ViewerScreen viewer(w,h);
    host.update(page.view(),{},false,1);
    std::size_t bytes=0;
    int pictures=0;
    for (int k=0;k<4000;++k) {
        const auto packet=host.next({1200,12500,true},1);
        if (packet.empty()) break;
        bytes+=packet.size();pictures+=host.progress().photo;
        tally(packet);viewer.decode(packet,&seen,Picture::draw);
    }
    printf("A page of letters smoothed in %s: %zu bytes, %d tiles taken for pictures\n",colored?"color":"gray",bytes,pictures);
    verify(seen.px==page.px && pictures==0,"Letters were sent as a picture");
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
        const double v=90+60*std::sin(x*0.004+y*0.002)+50*std::cos(y*0.006);
        page.at(x,y)=0xff000000u|Pixel(int(v))<<16|Pixel(int(v*0.7+40))<<8|Pixel(int(220-v*0.6));
    }
    host.update(page.view(),{},false,2000000);
    bytes=0;
    for (bool whole=false;!whole;) {
        const auto packet=host.next({1200,12500,true},2000000);
        if (packet.empty()) break;
        bytes+=packet.size();
        tally(packet);whole=viewer.decode(packet,&seen,Picture::draw).whole;
    }
    printf("Soft light over the whole page: %.1f dB after %zu bytes\n",quality(page,seen),bytes);
    verify(quality(page,seen)>40 && bytes<14000,"Soft light took too long to appear");
}
// A photograph that glides past, not by whole pixels, inside a page at rest.
// Every packet must leave host and viewer with the same picture, and a film
// must stay recognizable at a megabit per second.
void film(int pens,bool brisk=false,bool grain=false) {
    constexpr int w=700,h=430;
    Picture desk(w,h,0xfff0f0f0u),seen(w,h);
    HostScreen host(w,h,finer);
    ViewerScreen viewer(w,h);
    const auto color=[](double x,double y){
        const double v=120+50*std::sin(x*0.031+std::sin(y*0.02))+40*std::sin(y*0.047+x*0.014)+20*std::sin(x*0.21)*std::sin(y*0.17);
        return 0xff000000u|Pixel(std::clamp(int(v),0,255))<<16|Pixel(std::clamp(int(v*0.8+20),0,255))<<8|Pixel(std::clamp(int(230-v),0,255));
    };
    std::mt19937 rng(9);
    std::int64_t now=1;
    double total=0;
    std::size_t bytes=0;
    int frames=0;
    for (int n=0;n<60;++n) {
        for (int y=50;y<350;++y) for (int x=40;x<600;++x) desk.at(x,y)=color(x+n*2.3,y-n*0.7);
        // Grain makes the edges expensive, which are sent exactly with the rest.
        if (grain) for (int y=50;y<350;++y) for (int x=40;x<600;++x) desk.at(x,y)^=rng()&0x030303u;
        now+=33333;
        const Box area{40,50,560,300};
        host.update(desk.view(),n?std::span<const Box>(&area,1):std::span<const Box>{},n>0,now);
        Allowance link;
        link.room=grain?40000:5000;link.soon=grain?200000:20000;link.pens=pens;link.brisk=brisk;
        for (int k=0;k<4;++k) {
            const auto packet=host.next(link,now);
            if (packet.empty()) break;
            tally(packet);bytes+=packet.size();
            viewer.decode(packet,&seen,Picture::draw);
            host.tidy();
        }
        if (n>=10) {total+=quality(desk,seen);++frames;}
    }
    // At rest the last picture becomes exact, which only works if the host
    // knew what the viewer was looking at all along.
    now+=1000000;
    for (int k=0;k<4000;++k,now+=20000) {
        const auto packet=host.next({},now);
        if (packet.empty()) {if (!host.behind()) break;continue;}
        tally(packet);viewer.decode(packet,&seen,Picture::draw);
    }
    verify(host.matches() && seen.px==desk.px,"A film did not come to rest exactly");
    printf("Film%s%s%s: %.1f dB on average, %.1f kB for each picture\n",grain?" with grain":"",pens>1?" from several processors":"",brisk?" in a hurry":"",total/frames,double(bytes)/60000);
    verify(total/frames>(finer?33:20),"A film was not recognizable");
}
// A film that a slow host shows only three times a second is still a film. It
// would otherwise be sent exactly, which takes such a host far longer.
void slowFilm() {
    constexpr int w=700,h=430;
    std::mt19937 rng(5);
    Picture desk(w,h,0xfff0f0f0u),seen(w,h);
    HostScreen host(w,h,finer);
    ViewerScreen viewer(w,h);
    std::int64_t now=1;
    std::size_t bytes=0;
    int sharpened=0;
    for (int n=0;n<24;++n) {
        for (int y=50;y<350;++y) for (int x=40;x<600;++x) {
            const int v=128+int(60*std::sin((x+n*9)*.02)+50*std::cos((y-n*7)*.017)+rng()%5);
            desk.at(x,y)=0xff000000u|Pixel(v)<<16|Pixel(v*7/8)<<8|Pixel(255-v);
        }
        now+=n<8?33333:330000;
        host.pace(n<8?0:330000);
        const Box area{40,50,560,300};
        host.update(desk.view(),n?std::span<const Box>(&area,1):std::span<const Box>{},n>0,now);
        Allowance link;
        link.room=60000;link.soon=300000;link.brisk=true;link.finest=16;
        for (int k=0;k<12;++k) {
            const auto packet=host.next(link,now+k*20000);
            if (packet.empty()) continue;
            tally(packet);
            const auto done=viewer.decode(packet,&seen,Picture::draw);
            if (n>=9) {bytes+=packet.size();sharpened+=done.polished+host.progress().polished;}
            host.tidy();
        }
    }
    printf("Film three times a second: %.1f kB for each picture\n",double(bytes)/15000);
    verify(!finer || (!sharpened && bytes/15<16000),"A slow film was sent as something else");
}
// A film whose last lines reach into tiles full of letters. Those are sent
// exactly, in the same packet as the film, and must not be shared out as well.
void strips(int pens) {
    constexpr int w=1984,h=800;
    std::mt19937 rng(21);
    Picture desk(w,h),seen(w,h);
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) desk.at(x,y)=(x*7+y*13+(x>>3)*(y>>4)*5)%11<4?0xff202020u:0xfffafafau;
    HostScreen host(w,h,finer);
    ViewerScreen viewer(w,h);
    std::int64_t now=1;
    int together=0;
    const Box area{32,90,1920,587};   // Whole tiles, and a few lines above and below.
    for (int n=0;n<40;++n) {
        for (int y=area.y;y<area.y+area.height;++y) for (int x=area.x;x<area.x+area.width;++x) {
            const int v=128+int(60*std::sin((x+n*3)*.02)+50*std::cos((y-n*2)*.017)+rng()%5);
            desk.at(x,y)=0xff000000u|Pixel(v)<<16|Pixel(v*7/8)<<8|Pixel(255-v);
        }
        now+=33333;
        host.update(desk.view(),n?std::span<const Box>(&area,1):std::span<const Box>{},n>0,now);
        Allowance link;
        link.room=60000;link.soon=300000;link.pens=pens;link.brisk=n%2;
        for (int k=0;k<6;++k) {
            const auto packet=host.next(link,now);
            if (packet.empty()) break;
            tally(packet);
            const auto done=viewer.decode(packet,&seen,Picture::draw);
            together+=done.text && done.photo;
            host.tidy();
        }
    }
    now+=1000000;
    for (int k=0;k<4000;++k,now+=20000) {
        const auto packet=host.next({},now);
        if (packet.empty()) {if (!host.behind()) break;continue;}
        tally(packet);viewer.decode(packet,&seen,Picture::draw);
    }
    verify(host.matches() && seen.px==desk.px,"A film over letters did not come to rest exactly");
    printf("Film over letters with %d at work: %d packets carried both\n",pens,together);
    verify(!finer || together>10,"The edges of a film did not travel with it");
}
// Damage packets from several sessions and make sure that nothing worse than
// an error comes of it. With `pens` most of them have more than one part.
void tampering(int pens) {
    std::mt19937 rng(77);
    std::vector<Bytes> good;
    {
        HostScreen host(320,200,finer);
        Picture desk(320,200);
        std::int64_t now=1;
        for (int i=0;i<40;++i) {
            disturb(desk,rng);
            if (pens>1 && i%3==0) for (int y=0;y<200;++y) for (int x=0;x<320;++x)
                desk.at(x,y)=0xff000000u|Pixel(120+int(90*std::sin(x*0.05+i))+int(rng()%9))<<(i%2*8)|Pixel(y+int(rng()%9));
            now+=400000;host.update(desk.view(),{},false,now);
            Allowance link{900,4000,true};
            if (pens>1) {link.room=6000;link.pens=pens;}
            link.brisk=i%2;
            for (;;) {
                now+=120000;
                auto p=host.next(link,now);
                if (p.empty()) break;
                tally(p);good.push_back(p);host.tidy();
            }
        }
    }
    int refused=0,accepted=0;
    for (int trial=0;trial<3000;++trial) {
        ViewerScreen viewer(320,200);
        Picture seen(320,200);
        const std::size_t stop=rng()%std::min<std::size_t>(good.size(),20);
        try {
            for (std::size_t i=0;i<stop;++i) viewer.decode(good[i],&seen,Picture::draw);
            Bytes bad=good[stop];
            switch (rng()%(pens>1?6:4)) {
            case 5: for (int n=1+int(rng()%3);n--;) bad[bad.size()-1-rng()%std::min<std::size_t>(bad.size(),7*std::size_t(pens)+1)]=Byte(rng());break;
            case 4: bad.back()=Byte(rng()%10);bad[0]|=8;break;
            case 0: bad.resize(rng()%(bad.size()+1));break;
            case 1: for (int n=1+int(rng()%8);n--;) bad[rng()%bad.size()]=Byte(rng());break;
            case 2: for (auto &b:bad) b=Byte(rng());break;
            default: bad[1]=Byte(rng()%64);bad[2]=Byte(rng());bad[3]=Byte(rng()%2);
            }
            for (int k=0;k<3;++k) viewer.decode(bad,&seen,Picture::draw);
            ++accepted;
        } catch (const std::runtime_error &) {++refused;}
    }
    printf("Tampered packets%s: %d refused, %d decoded to something harmless\n",pens>1?" in parts":"",refused,accepted);
    verify(refused>1000,"Damaged packets were not detected");
}
}
int main(int argc,char **argv) {
    int scale=1;
    for (int i=1;i<argc;++i) {
        if (!std::strcmp(argv[i],"finer")) finer=true;
        else scale=std::max(1,std::atoi(argv[i]));
    }
    try {
        for (unsigned seed=1;seed<=unsigned(12*scale);++seed) {
            agreement(64,64,seed,120);
            agreement(333,217,seed,90);
            agreement(641,479,seed,50);
            if (seed%3==0) agreement(1301,899,seed,60);
        }
        printf("Random desktops: host and viewer agreed after every packet, %d of them shared between processors\n",shared);
        verify(shared>100,"Large updates were not shared");
        remembered();switching();narrow();smoothed(false);smoothed(true);film(1);film(4);film(1,true);film(4,true);film(4,false,true);film(4,true,true);slowFilm();strips(1);strips(4);strips(6);tampering(1);
        shared=0;tampering(4);
        verify(shared>20,"No damaged packet had several parts");
        // Build with WEAVE_PORTABLE as well. Both must print the same number.
        printf("Every packet together: %016llx\n",static_cast<unsigned long long>(checksum));
    } catch (const std::exception &e) {fprintf(stderr,"%s\n",e.what());return 1;}
    return 0;
}
