#include "linuxcover.h"
#include "coverparts.h"
#include "log.h"
#include "model.h"
#include <QObject>
#include <QThreadPool>
#include <condition_variable>
#include <system_error>
#include <thread>

namespace flux {
namespace {
constexpr qint64 second=1000000;
constexpr qint64 toRead=2*second;       // How long people here see the notice again.
constexpr qint64 between=8*second;      // Not again so soon because of a key.
constexpr qint64 toLock=5*second;       // How long a desktop may take to lock this computer.
constexpr qint64 inLine=20*second;      // The one before may lock first. One that stays longer belongs to another visit.
}
LinuxCurtain::LinuxCurtain(CoverParts p,std::function<void(Cover::Event)> t,Cover::Style s):parts(std::move(p)),style(s),tell(std::move(t)) {}
LinuxCurtain::~LinuxCurtain() {down();}
void LinuxCurtain::lock() {locking=true;}
void LinuxCurtain::lift() {
    std::lock_guard one(telling);
    tell=nullptr;lifting=true;
}
void LinuxCurtain::say(Cover::Event event) {
    std::lock_guard one(telling);
    if (tell) tell(event);
}
bool LinuxCurtain::down() {
    // Light first, so that nobody types in the dark. Where that fails, the guard goes on trying.
    const bool light=!shade || shade->lift();
    if (!light) qCWarning(lcInput)<<"A display stayed dark after privacy mode. Another process tries again.";
    if (guard) guard->done=light;
    shade.reset();guard.reset();
    if (sign) sign->hide();
    sign.reset();hold.reset();
    stage=Gone;
    return false;
}
bool LinuxCurtain::end(Cover::Event event) {
    down();
    say(event);
    return false;
}
void LinuxCurtain::leave(qint64 now) {
    locking=true;
    stage=Ending;endBy=now+toLock;tried=0;
}
bool LinuxCurtain::step(qint64 now) {
    if (stage==Gone) return false;
    QString why;
    if (!begun) {
        // The devices and the color tables belong to the one before until it is
        // gone, which can take until this computer is locked.
        if (!asked) asked=now;
        if (lifting) return down();
        if (parts.turn && !parts.turn()) {
            if (now-asked<inLine) return true;
            qCWarning(lcInput)<<"Another visit covers the displays or blocks the keyboard and mouse already.";
            return end(Cover::Failed);
        }
        if (parts.prepare && !std::exchange(parts.prepare,{})(parts,&why)) {
            qCWarning(lcInput).noquote()<<(style==Cover::Dark?"Privacy mode is not possible here:":"The keyboard and mouse here cannot be blocked:")<<why;
            return end(Cover::Failed);
        }
        begun=now;
        hold=parts.hold?parts.hold():nullptr;
        sign=parts.sign?parts.sign():nullptr;
        if (!hold) return end(Cover::Failed);
    }
    if (lifting && stage!=Ending) {
        if (stage!=Up || style==Cover::Clear || !locking) return down();
        leave(now);
    }
    if (stage==Waiting) {
        // A key that is down now would stay down for the desktop, which never hears that it went up.
        if (hold->pressed() && now-begun<5*second/2) return true;
        if (!hold->begin(&why)) {
            qCWarning(lcInput).noquote()<<"Could not block the keyboard and mouse here:"<<why;
            return end(Cover::Failed);
        }
        if (style==Cover::Clear) {
            if (sign) sign->show(false,0);
            stage=Up;
            say(Cover::Up);
            return true;
        }
        if (sign) sign->show(true,0);
        until=now+(sign?sign->reading():0);
        stage=Reading;
        return true;
    }
    if (stage==Reading) {
        if (!hold->step()) return end(Cover::Failed);
        if (now<until) return true;
        shade=parts.shade?parts.shade():nullptr;
        // Whatever ends this program from here on, the light comes back.
        guard=shade && parts.guard?parts.guard(shade->before()):nullptr;
        if (!guard) {
            qCWarning(lcInput)<<"Could not darken the displays: nothing would bring the light back after a crash.";
            return end(Cover::Failed);
        }
        if (!shade->begin(&why)) {
            qCWarning(lcInput).noquote()<<"Could not darken the displays:"<<why;
            return end(Cover::Failed);
        }
        if (sign) sign->hide();
        shownAt=now;
        stage=Up;
        say(Cover::Up);
        return true;
    }
    if (stage==Up) {
        const bool holds=hold->step();
        const bool ended=hold->ended || (hold->escape && now-hold->escape>=holdToEnd);
        const char *lost=ended?nullptr:!holds?"A keyboard or mouse here is no longer blocked.":
                         shade && !seen && !shade->step()?"A display here does not stay dark.":nullptr;
        if (lost) {
            qCWarning(lcInput)<<lost;
            if (style==Cover::Clear) return end(Cover::Lost);
            // The viewer hears it at once. The people here get light and
            // keyboard back once the lock is there, not what the viewer left open.
            say(Cover::Lost);
            if (seen) {shade->peek(false);sign->hide();seen=false;}
            leave(now);
        } else if (!ended) {
            const int left=hold->escape && now-hold->escape>300000?int((holdToEnd-(now-hold->escape)+second-1)/second):0;
            if (style==Cover::Clear) {
                // Also every second, in case another window came to the front.
                if (sign && (left!=countdown || now-shownAt>=second)) {sign->show(false,left);shownAt=now;}
                countdown=left;
                return true;
            }
            // Who presses a key here in the dark sees why nothing happens, and how to end it.
            const bool asks=hold->touched>shownUntil && (!shownUntil || now-shownUntil>=between) && now-hold->touched<second;
            if (sign && (left || asks) && !seen && now>=again) {
                if (sign->show(true,left)) {seen=true;shade->peek(true);shownUntil=now+toRead;}
                else {sign->hide();again=now+10*second;} // Something would show beside it, so it stays dark.
            } else if (seen && left) {if (left!=countdown) sign->show(true,left);shownUntil=now+second/2;}
            else if (seen && now>=shownUntil) {shade->peek(false);sign->hide();seen=false;shownUntil=now;}
            countdown=left;
            return true;
        } else {
            if (style==Cover::Clear) return end(Cover::EndedHere); // Nothing was hidden, so nothing has to be locked.
            say(Cover::EndedHere);
            leave(now);
        }
    }
    // Nobody may see what the viewer left open, so it stays dark until this computer is locked.
    if (hold && !hold->ended) hold->step();
    if (shade && !seen) shade->step();
    if (parts.locked && parts.locked()) return down();
    if (now<endBy) {
        if (parts.lock && attempts<3 && (!tried || now-tried>=3*second/2)) {tried=now;++attempts;parts.lock();}
        return true;
    }
    qCWarning(lcInput)<<"The cover lifts, but this computer did not lock within 5 s. Does its desktop have a screen lock?";
    return down();
}
namespace {
// The covers of this program, one after the other. Its end waits for those that
// still have to lift.
struct Running {
    std::mutex mutex;
    std::condition_variable change;
    QList<quint64> all;
    quint64 last=0;
    quint64 enter() {
        std::lock_guard lock(mutex);
        all.append(++last);
        return last;
    }
    bool first(quint64 number) {
        std::lock_guard lock(mutex);
        return !all.isEmpty() && all.first()==number;
    }
    void leave(quint64 number) {
        std::lock_guard lock(mutex);
        all.removeOne(number);
        change.notify_all();
    }
    ~Running() {
        std::unique_lock lock(mutex);
        change.wait_for(lock,std::chrono::seconds(7),[&]{return all.isEmpty();});
    }
};
Running &running() {static Running one;return one;}
class LinuxCover final : public Cover {
public:
    explicit LinuxCover(std::shared_ptr<LinuxCurtain> c):curtain(std::move(c)) {}
    ~LinuxCover() override {curtain->lift();}
    void lock() override {curtain->lock();}
    void pen(bool) override {} // The viewer's pen is a device of our own, which is never held back.
private:
    std::shared_ptr<LinuxCurtain> curtain;
};
}
std::unique_ptr<Cover> coverDisplays(const QString &who,Cover::Style style,std::function<void(Cover::Event)> tell) {
    auto &all=running();
    const auto number=all.enter();
    CoverParts parts;
    parts.turn=[&all,number]{return all.first(number);};
    // Desktops can take a while to answer. Only the thread of the cover waits for that.
    parts.prepare=[who,style](CoverParts &to,QString *why){
        auto found=coverParts(who,style,why);
        if (found) to=std::move(*found);
        return found.has_value();
    };
    auto curtain=std::make_shared<LinuxCurtain>(std::move(parts),std::move(tell),style);
    try {std::thread([curtain,&all,number]() mutable {
        while (curtain->step(micros())) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        curtain.reset();
        all.leave(number);
    }).detach();}
    catch (const std::system_error &) { // The system has no more threads.
        all.leave(number);
        return {};
    }
    return std::make_unique<LinuxCover>(std::move(curtain));
}
bool coverSupported(Cover::Style style,QString *why) {return coverPossible(style,why);}
namespace {
// Windows ask what is possible whenever something changes in them. They get what
// was found last, and hear of it if that changes.
struct Means {
    std::mutex mutex;
    QObject *window=nullptr;
    std::function<void()> changed;
    struct One {bool can=false,setup=false,busy=false;qint64 asked=0;} kinds[2];
};
Means &means() {static auto &one=*new Means;return one;}
Means::One lately(Cover::Style style) {
    auto &all=means();
    std::lock_guard lock(all.mutex);
    auto &now=all.kinds[style==Cover::Dark];
    if (!now.busy && (!now.asked || micros()-now.asked>3000000)) {
        now.busy=true;
        QThreadPool::globalInstance()->start([style,&all,&now]{
            const bool can=coverPossible(style),setup=!can && coverNeedsSetup(style);
            std::lock_guard lock(all.mutex);
            const bool news=can!=now.can || setup!=now.setup;
            now={can,setup,false,micros()};
            if (news && all.window && all.changed) QMetaObject::invokeMethod(all.window,all.changed,Qt::QueuedConnection);
        });
    }
    return now;
}
}
void watchCover(QObject *window,std::function<void()> changed) {
    {
        std::lock_guard lock(means().mutex);
        means().window=window;means().changed=std::move(changed);
    }
    QObject::connect(window,&QObject::destroyed,window,[]{std::lock_guard lock(means().mutex);means().window=nullptr;},Qt::DirectConnection);
    lately(Cover::Clear);
}
bool coverSupported() {const auto now=lately(Cover::Clear);return now.can || now.setup;}
bool coverDarkens() {const auto now=lately(Cover::Dark);return now.can || now.setup;}
bool coverAwaitsSetup() {return lately(Cover::Clear).setup;}
}
