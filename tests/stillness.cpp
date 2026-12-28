#include "stillness.h"
#include <cstdio>

// A quiet display is asked for a picture now and then and never captured
// again. A capture that is dead starts again soon.
using namespace flux;
namespace {
int failed=0;
void check(bool ok,const char *why) {if (!ok) {std::fprintf(stderr,"%s\n",why);failed=1;}}
constexpr qint64 second=1000000,tick=45000;
struct Course {int looks=0,restarts=0;qint64 firstRestart=0;};
// A display on which nothing moves. Each look wakes it for four seconds, if the capture lives.
Course quiet(qint64 length,bool alive) {
    Stillness still;
    Course c;
    const qint64 start=100*second;
    qint64 heard=start,awake=start+4*second;
    for (qint64 now=start;now<start+length;now+=tick) {
        if (alive && now<awake) heard=now;
        switch (still.next(now,heard)) {
        case Stillness::Step::Look:++c.looks;if (alive) awake=now+4*second;break;
        case Stillness::Step::Restart:
            ++c.restarts;
            if (!c.firstRestart) c.firstRestart=now-start;
            heard=now; // As a new capture says something at once.
            still.picture(now);
            break;
        default:break;
        }
    }
    return c;
}
}
int main() {
    const auto hours=quiet(8*3600*second,true);
    check(!hours.restarts,"a quiet display was captured again");
    check(hours.looks>100 && hours.looks<8*3600/15,"a quiet display is asked too often or not at all");
    const auto dead=quiet(60*second,false);
    check(dead.restarts>=2 && dead.firstRestart<7*second,"a dead capture did not start again soon");
    // One that stays dead is not started again all the time.
    check(quiet(3600*second,false).restarts<80,"a capture that stays dead starts again too often");

    // Work, then a pause, then work again: the next dead capture counts at once.
    Stillness still;
    qint64 now=second;
    for (int round=0;round<5;++round) {
        for (int i=0;i<200;++i,now+=tick) {still.picture(now);check(still.next(now,now)==Stillness::Step::Nothing,"asked although it moves");}
        const auto last=now-tick;
        int looks=0,restarts=0;
        for (;now<last+7*second;now+=tick) {
            const auto step=still.next(now,last);
            looks+=step==Stillness::Step::Look;restarts+=step==Stillness::Step::Restart;
        }
        check(looks==1 && restarts==1,"silence after work was not noticed in time");
        now+=11*second;
    }
    return failed;
}
