#pragma once
#include <QtGlobal>

// Drawing several displays at full speed can be too much for a slow computer,
// and then the one that someone works on suffers as well. So the others get
// fewer pictures for as long as that is the case. A plain rule, so that tests
// need no slow computer.
namespace flux {
class ViewLoad {
public:
    // Once a second: how much of all processors this app used, from 0 to 1, and
    // how many milliseconds the interface was late. True if the level changed.
    bool look(double used,double late) {
        const bool strained=used>.7 || late>70,calm=used<.4 && late<25;
        busy=strained?busy+1:0;
        rest=calm?rest+1:0;
        // Slower soon, faster only when it has been easy for a while. The time
        // to wait grows if that turns out to be too much again.
        if (busy>=2 && now<3) {++now;busy=0;if (eased) patience=qMin(patience*2,60);eased=false;return true;}
        if (rest>=patience && now>0) {--now;rest=0;eased=true;return true;}
        if (!now && rest>120) patience=5;
        return false;
    }
    int level() const {return now;}
    // The most pictures a second of a display, or zero without a limit.
    static int ceiling(int level,bool used) {
        constexpr int others[]{0,30,15,8},own[]{0,0,40,30};
        const int at=qBound(0,level,3); // Not inside (used?own:others)[…]: GCC 13 loses the numbers it is made of.
        return used?own[at]:others[at];
    }
private:
    int now=0,busy=0,rest=0,patience=5;
    bool eased=false;
};
// Seconds that the processors worked for this app so far.
double processorSeconds();
}
