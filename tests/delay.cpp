#include "delay.h"
#include "filewindow.h"
#include <deque>
#include <iostream>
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
bool fileWindow() {
    FileWindow window;
    constexpr int size=FileWindow::chunk;
    for (int i=1;i<=15;++i) {
        window.sent(i*size,i*20000);
        window.acknowledged(i*size,i*size,i*20000+10000);
    }
    if (window.bytes()!=size*FileWindow::maximum) return false;
    window.sent(16*size,320000);
    window.acknowledged(16*size,16*size,410000);
    if (window.bytes()>=size*FileWindow::maximum) return false;
    window.sent(17*size,420000);
    window.acknowledged(17*size,17*size,2420000);
    if (window.bytes()!=2*size) return false;
    window.sent(18*size,2430000);
    window.acknowledged(18*size,18*size,2440000);
    return window.bytes()>2*size;
}
int main() {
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
    return narrow?0:10;
}
