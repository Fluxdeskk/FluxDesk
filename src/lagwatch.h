#pragma once
#include <algorithm>

namespace flux {
// When a session starts to lag, for the log. People notice it hours into a
// session, and by the end of it nothing tells anymore when it began.
class LagWatch {
public:
    enum class News { None, Regular, Slow, Quick };
    // Once a second, with how long the slowest pictures took lately in
    // microseconds, or zero if there were none.
    News look(int slowest) {
        ++seconds;
        late=slowest>300000?std::min(late+1,20):std::max(late-1,0);
        if (!slow && late>=10) {slow=true;since=seconds;return News::Slow;}
        if (slow && !late) {slow=false;return News::Quick;}
        return seconds%600?News::None:News::Regular;
    }
    int lasted() const {return seconds-since;}
private:
    int seconds=0,late=0,since=0;
    bool slow=false;
};
}
