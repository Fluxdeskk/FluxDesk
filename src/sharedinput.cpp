#include "sharedinput.h"
#include "language.h"

namespace flux {
namespace {
// Keys that change what a click or another key does, on the keypad too.
bool modifier(int code) {
    code&=~keypadFlag;
    return code==Qt::Key_Shift || code==Qt::Key_Control || code==Qt::Key_Meta || code==Qt::Key_Alt || code==Qt::Key_AltGr;
}
// A pen that touches or presses its button acts. One that only hovers does not.
constexpr quint8 pressing=PenState::Touching|PenState::Barrel;
}
Link::InputSink SharedInput::participant(QString name,std::function<QString(const Display &)> *others) {
    std::lock_guard lock(mutex);
    const auto peer=++serial;
    names.insert(peer,name);
    if (others) *others=[group=weak_from_this(),peer](const Display &screen){
        const auto shared=group.lock();
        return shared ? shared->usedBy(peer,screen) : QString();
    };
    return [group=shared_from_this(),peer](const Display &screen,Input event){
        group->receive(peer,screen,event);
    };
}
QString SharedInput::usedBy(quint64 peer,const Display &screen) const {
    std::lock_guard lock(mutex);
    const auto user=users.value(screen.id);
    if (!user || user==peer) return {};
    const auto name=names.value(user);
    return name.isEmpty() ? tr("Another viewer") : name;
}
void SharedInput::pause(bool stop,Pause reason) {
    std::lock_guard lock(mutex);
    if (stop) pauses.insert(reason);
    else pauses.remove(reason);
    // Whoever lets go of a modifier meanwhile is not heard.
    if (stop) mappers.clear();
    if (stop && (!held.isEmpty() || penOwner)) {
        held.clear();penOwner=0;penFlags=0;
        output(pointerDisplay,{Action::Release});
    }
}
quint64 SharedInput::user(const QString &display) const {
    std::lock_guard lock(mutex);
    return users.value(display);
}
// A button, or a key that would change what someone else presses.
bool SharedInput::holding(quint64 peer) const {
    if (penOwner==peer && (penFlags&pressing)) return true;
    for (auto it=held.cbegin();it!=held.cend();++it)
        if (it->owners.contains(peer) && (it.key()<0 || modifier(it->code))) return true;
    return false;
}
void SharedInput::letGo(quint64 peer) {
    if (penOwner==peer) {penOwner=0;penFlags=0;output(pointerDisplay,{Action::Pen,x,y});}
    for (auto it=held.begin();it!=held.end();) {
        if (!it->owners.remove(peer) || !it->owners.isEmpty()) {++it;continue;}
        output(pointerDisplay,{it.key()<0?Action::Up:Action::KeyUp,x,y,it->code,free});
        it=held.erase(it);
    }
}
// Whoever acts on a display uses it from then on, and what the one before
// them held there is let go. Releases always pass, so nothing stays pressed,
// and a pen that leaves is one.
bool SharedInput::admit(quint64 peer,const Display &screen,const Input &event) {
    const auto action=event.action;
    if (action==Action::KeyUp || action==Action::Up || (action==Action::Pen && !(event.pen.flags&PenState::Near))) return true;
    // Keys go to the window with the focus, on the display of the last click.
    // Someone else's window there keeps it until you click your own display.
    const bool typing=action==Action::KeyDown || action==Action::Text || action==Action::WindowsSecurity;
    const QString place=typing && !focus.isEmpty() ? focus : screen.id;
    const quint64 before=users.value(place);
    if (typing && place!=screen.id && ((before && before!=peer) || (focusOwner && focusOwner!=peer))) return false;
    // Someone else's drag or shortcut on another display finishes first.
    QSet<quint64> others;
    if (penOwner && penOwner!=peer) others.insert(penOwner);
    for (const auto &h:std::as_const(held)) for (auto other:h.owners) if (other!=peer) others.insert(other);
    for (auto other:std::as_const(others)) if (other!=before && holding(other)) return false;
    if (before && before!=peer) letGo(before);
    users.insert(place,peer);
    // A click or a pen's touch moves the focus there. Without one yet, the
    // first one to type decides where it is.
    const bool click=action==Action::Down || (action==Action::Pen && (event.pen.flags&PenState::Touching));
    if (click || (typing && focus.isEmpty())) {focus=screen.id;focusOwner=peer;}
    return true;
}
void SharedInput::receive(quint64 peer,const Display &screen,Input event) {
    std::lock_guard lock(mutex);
    if (!pauses.isEmpty()) return;
    auto mapper=mappers.find(peer);
    if (mapper==mappers.end()) mapper=mappers.insert(peer,KeyMapper(&around));
    const auto events=mapper->translate(event,[&](int modifier){
        const auto it=held.constFind(nativeKey(modifier));
        return it!=held.cend() && it->owners.contains(peer);
    });
    for (const auto &e:events) act(peer,screen,e);
}
void SharedInput::act(quint64 peer,const Display &screen,Input event) {
    const auto action=event.action;
    if (action==Action::Release) {
        // They left, or their window lost the keyboard. Nobody waits for them.
        letGo(peer);
        for (auto it=users.begin();it!=users.end();) it=it.value()==peer ? users.erase(it) : std::next(it);
        return;
    }
    // What the host cannot press takes nothing over.
    const bool key=action==Action::KeyDown || action==Action::KeyUp;
    const bool button=action==Action::Down || action==Action::Up;
    if (button && (event.code<1 || event.code>mouseButtons)) return;
    if (action==Action::Text && !textScalar(event.code)) return;
    if (action==Action::Locks) {
        // It takes nothing over, and waits while someone else holds a key or draws.
        const bool busy=(penOwner && penOwner!=peer) || std::any_of(held.cbegin(),held.cend(),[&](const Held &h){return !h.owners.contains(peer);});
        if (!busy) output(screen,event);
        return;
    }
    int id=key?nativeKey(event.code):-event.code;
    // The layout may have changed since the key went down.
    if (action==Action::KeyUp && !held.contains(id))
        for (auto it=held.cbegin();it!=held.cend();++it) if (it.key()>=0 && it->code==event.code && it->owners.contains(peer)) {id=it.key();break;}
    if (key && id<0) return;
    if ((action==Action::KeyDown || action==Action::Down) && !held.contains(id) && held.size()>=256) return;
    // Only the one who has the pen can take it away.
    if (action==Action::Pen && !(event.pen.flags&PenState::Near) && penOwner!=peer) return;
    if (!admit(peer,screen,event)) return;
    if (action==Action::WindowsSecurity) {
        if (held.isEmpty()) output(screen,event);
        return;
    }
    if (action==Action::Text) {output(screen,event);return;}
    if (action==Action::Pen) {
        // There is one pen. Whoever brought it near keeps it until it leaves.
        if (penOwner && penOwner!=peer) return;
        penOwner=event.pen.flags&PenState::Near ? peer : 0;
        penFlags=penOwner ? event.pen.flags : 0;
        pointerDisplay=screen;x=event.x;y=event.y;free=false;
        output(screen,event);
        return;
    }
    if (key || button) {
        auto it=held.find(id);
        if (action==Action::KeyDown || action==Action::Down) {
            if (it==held.end()) {
                held.insert(id,Held{event.code,{peer}});
            } else if (!it->owners.contains(peer)) {
                it->owners.insert(peer);return;
            } else if (!key) return;
        } else {
            if (it==held.end() || !it->owners.remove(peer) || !it->owners.isEmpty()) return;
            held.erase(it);
        }
    }
    if (!key) {
        pointerDisplay=screen;free=event.free;
        if (!free) {x=event.x;y=event.y;}
    }
    output(screen,event);
}
}
