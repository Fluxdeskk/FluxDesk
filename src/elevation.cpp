#include "elevation.h"
#include <map>
#include <mutex>

namespace flux {
namespace {
struct Bars {
    std::mutex mutex;
    int held=0;
    quint64 next=0;
    std::map<quint64,std::function<void()>> watches;
};
// Never destroyed, as a bar may still end while this process ends.
Bars &bars() {static auto *one=new Bars;return *one;}
}
ElevationBar::ElevationBar() {
    auto &b=bars();
    std::lock_guard lock(b.mutex);
    ++b.held;
    for (const auto &[id,end]:b.watches) end();
}
ElevationBar::~ElevationBar() {auto &b=bars();std::lock_guard lock(b.mutex);--b.held;}
bool ElevationBar::held() {auto &b=bars();std::lock_guard lock(b.mutex);return b.held>0;}
std::shared_ptr<void> ElevationBar::watch(std::function<void()> end) {
    auto &b=bars();
    std::lock_guard lock(b.mutex);
    const auto id=++b.next;
    b.watches.emplace(id,std::move(end));
    return std::shared_ptr<void>(nullptr,[id](void *){auto &b=bars();std::lock_guard lock(b.mutex);b.watches.erase(id);});
}
}

namespace flux::ElevationWire {
QByteArray ask() {return mark.toByteArray()+char(Ask);}
QByteArray end() {return mark.toByteArray()+char(End);}
QByteArray state(Answer answer) {return mark.toByteArray()+char(State)+char(answer);}
std::optional<Message> read(const QByteArray &b) {
    if (b.size()<5 || !b.startsWith(mark)) return {};
    const auto op=quint8(b[4]);
    if ((op==Ask || op==End) && b.size()==5) return Message{Op(op)};
    if (op==State && b.size()==6 && quint8(b[5])<=Lost) return Message{State,Answer(quint8(b[5]))};
    return {};
}
QString viewerText(Answer answer) {
    switch (answer) {
    case Asking: return "Waiting for the person there to allow administrator access…";
    case Starting: return "Waiting for the Windows prompt there. Someone there has to approve it as an administrator.";
    case On: return "Administrator access is on. Your keyboard and mouse also reach programs that run as administrator there. "
                    "Windows prompts there stay out of reach.";
    case Declined: return "The host did not allow administrator access.";
    case Busy: return "The host is answering another request. Try again in a moment.";
    case Unavailable: return "Administrator access is not available there now.";
    case Cancelled: return "The Windows prompt there was cancelled. Administrator access is off.";
    case Failed: return "Administrator access could not start there.";
    case Ended: return "The host ended administrator access.";
    case Released: return "Administrator access has ended.";
    case Lost: return "Administrator access ended there.";
    case Off: break;
    }
    return {};
}
}
