#include "delay.h"
#include "filewindow.h"
#include "lagwatch.h"
#include "playout.h"
#include "rhythm.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>
using namespace flux;
using us=std::int64_t;
struct Pending { Delivery frame; us ack; };
struct Summary {int p95;int rate;int delivered;};

// Deterministic FIFO bottleneck. The model uses the production sender budget
// and an ideal rate-responsive encoder. No real network traffic is generated.
Summary simulate(bool adaptive,int propagation,int capacity) {
    constexpr int fps=120;
    constexpr us period=1000000/fps;
    constexpr us encode=1000,viewer=1000;
    DelayBudget controller(fps,80);
    controller.path(propagation,true);
    std::deque<Pending> queue;
    std::vector<int> delays;
    us next=0,free=0,inflight=0;
    auto receive=[&]{
        auto [frame,t]=queue.front();queue.pop_front();
        inflight-=frame.bytes;
        if(adaptive) controller.delivered(frame,t,viewer);
        delays.push_back(int(t-frame.acquired));
    };
    while(next<8000000) {
        while (!queue.empty() && queue.front().ack<=next) receive();
        if (queue.size()>=size_t(controller.window()) || inflight>=controller.byteLimit()) {
            next=queue.front().ack;continue;
        }
        const us bytes=us(controller.kbps())*1000/(fps*8);
        const us sent=next+encode;
        free=std::max(sent,free)+(8*bytes+capacity-1)/capacity;
        queue.push_back({{next,sent,bytes},free+propagation+viewer});
        inflight+=bytes;
        next+=std::max(period,controller.spacing(bytes));
    }
    while (!queue.empty()) receive();
    std::sort(delays.begin(),delays.end());
    auto value=delays[(delays.size()*95+99)/100-1];
    std::cout<<(adaptive?"adaptive":"fixed")<<" path RTT "<<propagation<<" us, uplink "<<capacity
             <<" Mbps: "<<value<<" us p95, final "<<controller.mbps()<<" Mbps, "
             <<delays.size()/8.0<<" fps\n";
    return {value,controller.mbps(),int(delays.size())};
}
// Fixed-size changes, representative of lossless screen updates. Drop the
// uplink to 512 kbps, interrupt delivery, then restore the faster path.
bool narrowLink() {
    constexpr int rtt=85000;
    constexpr us block=2048;
    DelayBudget budget(120,80);
    budget.path(rtt,true);
    std::deque<Pending> queue;
    us next=0,free=0,bytes=0;
    int low=0,worst=0,frames=0;
    while (next<20000000) {
        while (!queue.empty() && queue.front().ack<=next) {
            auto [frame,t]=queue.front();queue.pop_front();
            bytes-=frame.bytes;
            budget.delivered(frame,t,1000);
            if (t>7500000 && t<11000000) {
                low=budget.kbps();worst=std::max(worst,int(t-frame.acquired));++frames;
            }
        }
        if (queue.size()>=size_t(budget.window()) || bytes>=budget.byteLimit()) {
            next=queue.front().ack;continue;
        }
        const int capacity=next<1500000 || next>=11000000?24000:512;
        free=std::max(free,next+1000);
        if (free>=4000000 && free<6000000) free=6000000;
        free+=(block*8000+capacity-1)/capacity;
        queue.push_back({{next,next+1000,block},free+rtt+1000});bytes+=block;
        next+=std::max<us>(1000000/120,budget.spacing(block));
    }
    std::cout<<"512 kbps after outage: target "<<low<<" kbps, "<<frames
             <<" frames in 3.5 s, worst "<<worst<<" us, recovered "<<budget.kbps()<<" kbps\n";
    return low>=256 && low<=600 && worst<200000 && frames>=25 && budget.kbps()>3000;
}
// Files on a connection where keys and pictures wait behind them. The other side
// confirms every fourth block, or what it has after 8 ms. The line stays in use,
// and what is typed meanwhile does not wait for long.
bool fileWindow() {
    struct Line {const char *name;double rate,trip,jitter,used,late;}; // Bytes and milliseconds. `late` is the most that 95 of 100 keys may wait.
    constexpr Line lines[]{{"1 Mbit/s",125,30,0,.8,600},{"5 Mbit/s",625,30,0,.9,140},{"5 Mbit/s, long",625,120,0,.9,180},{"5 Mbit/s, unsteady",625,30,10,.85,180},
        {"20 Mbit/s",2500,30,0,.95,80},{"50 Mbit/s, unsteady",6250,15,8,.9,110},{"100 Mbit/s",12500,2,0,.95,60},{"1 Gbit/s",117000,2,0,.95,8}};
    constexpr int size=FileWindow::chunk;
    for (const auto &line:lines) {
        FileWindow window;
        std::mt19937 dice(7);
        std::exponential_distribution<double> wild(1);
        const auto extra=[&]{return line.jitter?std::min(4*line.jitter,line.jitter*wild(dice)):0.;};
        std::deque<std::pair<double,std::int64_t>> way,back;
        std::vector<double> waits;
        double now=0,busy=0,next=0,lastIn=0,lastBack=0,due=INFINITY;
        std::int64_t sent=0,got=0,acked=0,told=0;
        const auto tell=[&]{lastBack=std::max(lastBack,now+line.trip/2+extra());back.push_back({lastBack,told=got});due=INFINITY;};
        while (now<30000) {
            while (sent-acked<window.bytes()) {
                sent+=size;window.sent(sent,std::int64_t(now*1000)+1);
                busy=std::max(busy,now)+size/line.rate;
                lastIn=std::max(lastIn,busy+line.trip/2+extra());way.push_back({lastIn,sent});
            }
            if (now>=next) {if (now>3000) waits.push_back(std::max(0.,busy-now));next=now+5;}
            double then=std::min(next,due);
            if (!way.empty()) then=std::min(then,way.front().first);
            if (!back.empty()) then=std::min(then,back.front().first);
            now=std::max(now,then);
            while (!way.empty() && way.front().first<=now) {
                got=way.front().second;way.pop_front();
                if (got-told>=4*size) tell();
                else if (due==INFINITY) due=now+8;
            }
            if (due<=now) {if (got>told) tell();due=INFINITY;}
            while (!back.empty() && back.front().first<=now) {
                acked=back.front().second;back.pop_front();
                window.acknowledged(acked,sent,std::int64_t(now*1000)+1);
                if (window.bytes()<size || window.bytes()>size*FileWindow::maximum) return false;
            }
        }
        std::sort(waits.begin(),waits.end());
        const double used=double(acked)/(line.rate*(now-line.trip)),late=waits[waits.size()*95/100];
        std::cout<<"file blocks, "<<line.name<<": "<<int(used*100+.5)<<" % used, a key waits "<<waits[waits.size()/2]<<" ms, at most "<<late<<" ms in 95 of 100\n";
        if (used<line.used || late>line.late) return false;
        window.restart();
        if (window.bytes()<size) return false;
    }
    // Many small files one after another, so that nothing fills the window: it stays usable.
    FileWindow small;
    if (small.bytes()!=4*size) return false;
    std::int64_t now=1;
    for (int i=0;i<2000;++i) {small.sent(size,now);small.acknowledged(size,size,now+3000);small.restart();now+=5000;}
    return small.bytes()>=2*size;
}
// A display draws `source` pictures a second, and at most `limit` are wanted.
// Every wait ends late by a part of its length, and now and then something
// holds everyone up for 5 ms. How old is a picture when it is taken, on
// average and for the worst twentieth, and how many are taken each second?
struct Looks {double age=0,worst=0,rate=0;};
Looks looks(double source,double limit,double late,bool plain) {
    using namespace std::chrono;
    const double each=1000/source,step=1000/limit; // In milliseconds.
    const auto at=[](double ms){return Rhythm::Clock::time_point(duration_cast<nanoseconds>(duration<double,std::milli>(ms)));};
    const auto ms=[](Rhythm::Clock::time_point t){return duration<double,std::milli>(t.time_since_epoch()).count();};
    Rhythm rhythm;rhythm.due=at(1000);
    std::vector<double> ages;
    double now=1000;
    long last=-1;
    for (int i=0;now<21000;++i) {
        const double due=ms(rhythm.due);
        if (due>now) now=due+(due-now)*late+.02;
        const double asked=now;
        long picture=long(now/each);
        if (picture<=last) {picture=last+1;now=picture*each+.03;}
        ages.push_back(now-picture*each);last=picture;
        if (plain) rhythm.due=at(now+step);
        else rhythm.took(at(asked),at(now),duration_cast<nanoseconds>(duration<double,std::milli>(step)));
        now+=i%100==99?6:1; // Encoding it.
    }
    Looks l;l.rate=double(ages.size())/20;
    for (const double a:ages) l.age+=a/double(ages.size());
    std::sort(ages.begin(),ages.end());l.worst=ages[ages.size()*95/100];
    return l;
}
bool rhythms() {
    bool good=true;
    for (const auto &[source,limit]:std::vector<std::pair<double,double>>{{120,120},{60,60},{59.94,60},{60,120},{120,60},{144,120},{75,60},{240,120}}) {
        const auto before=looks(source,limit,.125,true),now=looks(source,limit,.01,false);
        std::cout<<source<<" Hz at limit "<<limit<<": age "<<before.age<<" -> "<<now.age<<" ms, 95% "<<before.worst<<" -> "<<now.worst
                 <<" ms, pictures "<<before.rate<<" -> "<<now.rate<<" a second\n";
        // Never many more than were asked for, nor fewer than there are.
        // A display that is faster than the limit cannot be met each time.
        good=good && now.rate<=limit*1.08 && now.rate>=std::min(source,limit)*.98 && now.age<=before.age+.3;
        // A display that is no faster than the limit is always seen fresh.
        if (source<=limit) good=good && now.age<.4 && now.rate>source*.98;
    }
    return good;
}
// Ten milliseconds of a tone at a time over a connection whose delay wavers,
// played five at a time. After a break all of it arrives at once. How much
// waits before and after that, and does it still sound like the tone?
bool playout(int channels,int rest) {
    Playout sound(channels);
    std::vector<int16_t> packet(size_t(480*channels)),out(size_t(240*channels));
    double phase=0,steepest=0,before=0,after=0;
    int silent=0,late=0,count=0,previous=0;
    std::deque<int> arrivals; // In steps of 5 ms.
    const auto send=[&]{
        for (int i=0;i<480;++i,phase+=2*3.14159265358979*440/48000) for (int c=0;c<channels;++c) packet[size_t(i*channels+c)]=int16_t(12000*std::sin(phase));
        sound.add(reinterpret_cast<const char *>(packet.data()),packet.size()*2);
    };
    for (int t=0;t<40*200;++t) {
        const bool broken=t>=1000 && t<1000+rest;
        if (t%2==0) arrivals.push_back(t+(t/2)%3/2); // Now and then 5 ms later.
        while (!broken && !arrivals.empty() && arrivals.front()<=t) {send();arrivals.pop_front();}
        sound.take(reinterpret_cast<char *>(out.data()),240);
        const double level=sound.waiting()/48.0;
        if (t>=600 && t<1000) before=std::max(before,level);
        if (t>=6800) {after=std::max(after,level);}
        if (t<20 || (t>=1000 && t<1000+rest+4)) {previous=out[size_t(239*channels)];continue;}
        for (int i=0;i<240;++i) {
            const int v=out[size_t(i*channels)];
            // 440 Hz at this volume never moves more than 692 from one sample to the next.
            if (std::abs(v-previous)>760) ++late;
            steepest=std::max(steepest,double(std::abs(v-previous)));previous=v;
            for (int c=1;c<channels;++c) if (out[size_t(i*channels+c)]!=v) ++silent;
            ++count;
        }
    }
    std::cout<<"sound, "<<channels<<" channel(s), a break of "<<rest*5<<" ms: "<<before<<" ms waited before, "<<after<<" ms half a minute later, "
             <<late<<" of "<<count<<" steps too steep, "<<silent<<" samples differ between channels\n";
    // Five milliseconds stay as a reserve.
    return after<=before+6 && after<=16 && late<=4 && !silent;
}
// Packets of ten milliseconds that are late by chance, each by `usual` on
// average, and one in three seconds by `spike`. How often is there nothing to play?
int gaps(double usual,double spike) {
    Playout sound(1);
    const std::vector<int16_t> packet(480,1000);
    std::vector<int16_t> out(240);
    std::vector<double> arrivals;
    unsigned random=7;
    double last=0;
    for (int i=0;i<12000;++i) {
        random=random*1664525u+1013904223u;
        const double chance=(double(random>>8)+1)/double(1<<24);
        last=std::max(last,i*10-usual*std::log(chance)+(i%300==299?spike:0)); // They stay in order.
        arrivals.push_back(last);
    }
    size_t next=0;int count=0;bool dry=false;
    for (int t=0;t<24000;++t) {
        while (next<arrivals.size() && arrivals[next]<=t*5) {sound.add(reinterpret_cast<const char *>(packet.data()),packet.size()*2);++next;}
        sound.take(reinterpret_cast<char *>(out.data()),240);
        const bool empty=out.back()==0;
        if (t>400 && empty && !dry) ++count;
        dry=empty;
    }
    std::cout<<"sound that comes "<<usual<<" ms late on average, and "<<spike<<" ms now and then: "<<count/2.0<<" gaps a minute\n";
    return count;
}
// The way of the packets gets longer during a session, for example because a
// provider sends them around another city. Nobody says so, and the pictures
// have to become good again all the same. Returns the rate a minute later.
int afterDetour(int before,int after) {
    constexpr int fps=60;
    constexpr us period=1000000/fps,encode=1000,viewer=1000;
    DelayBudget controller(fps,80);
    controller.path(before,true);
    us now=1000000,told=0;
    for (const int way:{before,after}) for (int i=0;i<60*fps;++i) {
        now+=period;
        // The transport reports the round trip twice a second.
        if (now-told>=500000) {told=now;controller.path(way+300,false);}
        const us bytes=us(controller.kbps())*1000/(fps*8);
        controller.delivered({now-way-encode-viewer,now-way-viewer,bytes},now,viewer);
    }
    return controller.kbps();
}
int main() {
    if (!rhythms()) return 11;
    if (!playout(2,6) || !playout(1,9) || !playout(2,40)) return 12;
    if (gaps(3,0)>6 || gaps(.5,20)>6) return 13;
    if (!fileWindow()) return 9;
    const bool narrow=narrowLink();
    auto base=simulate(false,10000,18);
    auto controlled=simulate(true,10000,18);
    auto fast=simulate(true,4000,100);
    auto far=simulate(true,50000,100);
    if (controlled.p95>=DelayBudget::goal || controlled.p95>=base.p95 || controlled.rate>=base.rate ||
        controlled.delivered<8*90 || fast.p95>=DelayBudget::goal || far.p95<=50000) return 1;
    DelayBudget b(120,80);
    b.path(130000,true);
    if (b.window()!=2) return 8;
    for (int i=0;i<65;++i) b.delivered({0,400,200},132000,700);
    if (b.report().p95!=132000 || b.mbps()!=24 || b.window()!=10) return 2;
    b.path(4000,true);
    if (b.report().count || b.window()!=2) return 3;
    b.delivered({0,400,200},5400,700);
    if (b.report().p95!=5400) return 4;
    for (int rtt:{5000,50000}) {
        DelayBudget recovery(120,80);
        recovery.path(rtt,true);
        us now=1000000;
        for (int i=0;i<150;++i) {
            now+=10000;
            recovery.delivered({now-rtt-30000,now-rtt-29000,25000},now,1000);
        }
        if (recovery.kbps()>3000) return 5;
        for (int i=0;i<400;++i) {
            now+=10000;
            recovery.delivered({now-rtt-3000,now-rtt-2000,recovery.mbps()*1000000/960},now,1000);
        }
        if (recovery.mbps()<=3 || recovery.report().p95!=rtt+3000) return 6;
        recovery.path(0,true);
        if (recovery.window()!=2 || recovery.report().count) return 7;
    }
    {
        // Hours without trouble, a single slow second, and then a real lag.
        LagWatch watch;
        int regular=0;
        for (int i=1;i<=7200;++i) {
            const auto news=watch.look(i==900?900000:i%3?60000:0);
            if (news==LagWatch::News::Regular) ++regular;
            else if (news!=LagWatch::News::None) return 14;
        }
        if (regular!=12) return 14;
        int slow=0,quick=0;
        for (int i=0;i<200;++i) {
            const auto news=watch.look(i<100?500000:60000);
            slow+=news==LagWatch::News::Slow;quick+=news==LagWatch::News::Quick;
        }
        if (slow!=1 || quick!=1 || watch.lasted()<100) return 14;
    }
    for (const auto [before,after]:{std::pair{8000,30000},{30000,50000},{30000,150000},{150000,30000}}) {
        const int rate=afterDetour(before,after);
        if (rate<20000) {std::cerr<<"after a detour from "<<before<<" to "<<after<<" us: "<<rate<<" kbit/s\n";return 11;}
    }
    return narrow?0:10;
}
