#pragma once
#include "crew.h"
#include <QtGlobal>
#include <algorithm>
#include <mutex>
#include <vector>

// Several displays, and several viewers of each, are encoded side by side. On a
// computer with few or slow processors that can take all there is, and then even
// typing waits. So every display says what a picture costs it, and hears how
// long to wait before the next one. Displays that someone works on go first.
namespace flux {
class Workload {
public:
    struct Turn {
        double cost=0;      // Processor time for one picture, in microseconds.
        double wanted=0;    // Pictures each second that it would like to send.
        bool first=false;   // Someone works there.
        double given=0;     // Pictures each second that it may send.
        qint64 at=0;        // When it last did.
    };
    // Half of the processors, in microseconds each second. The other half is for
    // whatever the pictures show, and for everything else.
    static double usual() {return weave::Crew::processors()*500000.0;}
    explicit Workload(double capacity=usual()) : capacity(capacity) {}
    static Workload &shared() {static Workload one;return one;}
    void join(Turn *turn) {std::lock_guard lock(mutex);turns.push_back(turn);}
    void leave(Turn *turn) {std::lock_guard lock(mutex);std::erase(turns,turn);}
    // A picture of this display took `cost`. Returns the least time between two
    // of them, in microseconds, or zero if there is enough for everyone.
    qint64 done(Turn *turn,double cost,double wanted,bool first,qint64 now) {
        std::lock_guard lock(mutex);
        turn->cost=!turn->cost || now-turn->at>2000000?cost:turn->cost+(cost-turn->cost)*.25;
        turn->wanted=wanted;turn->first=first;turn->at=now;
        std::vector<Turn *> busy;
        for (auto *t:turns) if (now-t->at<500000) busy.push_back(t);
        share(busy,capacity);
        // Dividing and multiplying again may lose the last digit.
        return turn->given<wanted*.999?qint64(1000000/turn->given):0;
    }
    // Those that need little get all of it. The rest is divided evenly.
    static void share(const std::vector<Turn *> &all,double capacity) {
        double left=capacity;
        for (const bool first:{true,false}) {
            std::vector<Turn *> group;
            for (auto *t:all) if (t->first==first) group.push_back(t);
            std::sort(group.begin(),group.end(),[](auto *a,auto *b){return a->cost*a->wanted<b->cost*b->wanted;});
            // Those beside someone's work never stand still because of it.
            double open=first?left*.8:std::max(left,capacity*.2);
            for (std::size_t i=0;i<group.size();++i) {
                auto &t=*group[i];
                const double part=std::min(open/double(group.size()-i),t.cost*t.wanted);
                t.given=t.cost>0?std::max(part/t.cost,1.0):t.wanted;
                open-=part;left-=part;
            }
        }
    }
private:
    const double capacity;
    std::mutex mutex;
    std::vector<Turn *> turns;
};
}
