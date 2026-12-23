#include "keymapper.h"
#include <algorithm>
#include <array>

namespace flux {
#if defined(__linux__) && !defined(__ANDROID__)
bool textSupported();
#endif
namespace {
// By what they do in a shortcut: Control is Command on a Mac, and Meta is the
// Windows key and Control there.
constexpr int Main=Qt::Key_Control,Side=Qt::Key_Meta,Alt=Qt::Key_Alt,Shift=Qt::Key_Shift,Third=Qt::Key_AltGr;
constexpr std::array<int,5> all{Main,Side,Alt,Third,Shift};
bool modifier(int code) {return std::find(all.begin(),all.end(),code)!=all.end();}
bool letterKey(int k) {return k>=Qt::Key_A && k<=Qt::Key_Z;}
// Control with these makes a control character in a terminal.
bool controls(int k) {return letterKey(k) || k=='[' || k==']' || k=='\\' || k=='/' || k=='_' || k=='@' || k=='^';}
bool arrow(int k) {return k==Qt::Key_Left || k==Qt::Key_Right || k==Qt::Key_Up || k==Qt::Key_Down;}
}
KeyMapper::Surroundings KeyMapper::Surroundings::here() {
    Surroundings result;
#if defined(__APPLE__)
    result.host=Host::Apple;
#elif defined(_WIN32)
    result.host=Host::Windows;
#elif !defined(__ANDROID__)
    result.text=textSupported();
#endif
    result.terminal=terminalInFront;result.selection=textSelected;
    result.editing=editingText;result.makes=keyMakes;
    return result;
}
bool KeyMapper::only(int which) const {
    return modifiers.contains(which) && std::all_of(modifiers.begin(),modifiers.end(),[&](int m){return m==which || m==Shift;});
}
QList<int> KeyMapper::plain() const {return modifiers;}
KeyMapper::Press KeyMapper::rule(int key,bool shift,KeyboardKind kind) const {
    // The same key, with this in place of the modifier it came with.
    auto with=[&](int code,QList<int> wanted,bool keepShift=true){
        if (shift && keepShift) wanted.append(Shift);
        return Press{code,wanted};
    };
    const Press same{key,modifiers};
    const auto host=around->host;
    const auto terminal=[&]{return around->terminal && around->terminal();};
    const auto editing=[&]{return around->editing && around->editing().value_or(false);};
    const bool bare=std::all_of(modifiers.begin(),modifiers.end(),[](int m){return m==Shift;});
    const bool home=key==Qt::Key_Home,end=key==Qt::Key_End;
    if (kind==KeyboardKind::PC && host==Host::Apple) {
        if (only(Main)) {
            // By words and paragraphs.
            if (arrow(key) || key==Qt::Key_Backspace || key==Qt::Key_Delete) return with(key,{Alt});
            // The start and the end of everything. In a list, Command+Up leaves the folder.
            if (home || end) return editing()?with(home?Qt::Key_Up:Qt::Key_Down,{Main}):with(key,{});
            if (key==Qt::Key_Tab || key==Qt::Key_Backtab || key==Qt::Key_PageUp || key==Qt::Key_PageDown || key==Qt::Key_Space)
                return with(key,{Side});
            if (key==Qt::Key_Insert && !shift) return with(Qt::Key_C,{Main});
            if (controls(key) && terminal()) {
                // Ctrl+Shift is what terminals elsewhere use for their own shortcuts.
                if (shift) return with(key,{Main},!QList<int>{Qt::Key_C,Qt::Key_V,Qt::Key_T,Qt::Key_N,Qt::Key_W,Qt::Key_F}.contains(key));
                if (key==Qt::Key_V) return same;
                // Copies what is selected, and otherwise stops the program.
                if (key==Qt::Key_C && (!around->selection || around->selection().value_or(true))) return same;
                return with(key,{Side});
            }
            if (key==Qt::Key_Y && !shift) return {Qt::Key_Z,{Main,Shift}};
        }
        if (bare && (home || end) && !terminal() && editing()) return with(home?Qt::Key_Left:Qt::Key_Right,{Main});
        if (bare && shift && key==Qt::Key_Insert) return with(Qt::Key_V,{Main},false);
        if (only(Alt)) {
            if (key==Qt::Key_Tab || key==Qt::Key_Backtab) return with(key,{Main});
            // One window or tab, never the whole app with all its windows.
            if (key==Qt::Key_F4) return with(Qt::Key_W,{Main});
        }
    }
    if (kind==KeyboardKind::Apple && host!=Host::Apple) {
        const bool windows=host==Host::Windows;
        if (only(Main)) {
            if (key==Qt::Key_Left || key==Qt::Key_Right) return with(key==Qt::Key_Left?Qt::Key_Home:Qt::Key_End,{});
            if (key==Qt::Key_Up || key==Qt::Key_Down) return with(key==Qt::Key_Up?Qt::Key_Home:Qt::Key_End,{Main});
            if (key==Qt::Key_Tab || key==Qt::Key_Backtab) return with(key,{Alt});
            if (key==Qt::Key_Q && !shift) return with(Qt::Key_F4,{Alt});
            if (windows && key==Qt::Key_Space) return with(Qt::Key_S,{Side});
            if (windows && shift && key==Qt::Key_Z) return with(Qt::Key_Y,{Main},false);
            // A picture of part of the screen.
            if (windows && shift && key>=Qt::Key_3 && key<=Qt::Key_5) return with(Qt::Key_S,{Side});
            if ((key==Qt::Key_C || key==Qt::Key_V) && !shift && terminal())
                return windows?with(key==Qt::Key_C?int(Qt::Key_Insert):key,{Main}):Press{key,{Main,Shift}};
        }
        if (only(Side)) {
            if (controls(key) || key==Qt::Key_Tab || key==Qt::Key_Backtab || key==Qt::Key_Space) return with(key,{Main});
            if (key==Qt::Key_Left || key==Qt::Key_Right) return with(key,{Side,Main});
            if (windows && key==Qt::Key_Up) return with(Qt::Key_Tab,{Side});
        }
        if (only(Alt) && (arrow(key) || key==Qt::Key_Backspace || key==Qt::Key_Delete)) return with(key,{Main});
    }
    return same;
}
void KeyMapper::hold(QList<Input> &out,const QList<int> &wanted,const std::function<bool(int)> &holds) {
    for (int m:all) if (!wanted.contains(m) && holds(m)) out.append({Action::KeyUp,0,0,m});
    for (int m:all) if (wanted.contains(m) && !holds(m)) out.append({Action::KeyDown,0,0,m});
}
QList<Input> KeyMapper::translate(const Input &event,const std::function<bool(int)> &holds) {
    const auto action=event.action;
    if (action==Action::Release) {modifiers.clear();pressed.clear();added.clear();waiting=0;return {event};}
    QList<Input> out;
    if (action!=Action::KeyDown && action!=Action::KeyUp) {
        // A click or a turn of the wheel goes with the modifiers as they are.
        if (keyboard!=KeyboardKind::Exact && !modifiers.isEmpty() && (action==Action::Down || action==Action::Scroll || action==Action::Pan)) {
            waiting=0;hold(out,plain(),holds);
        }
        out.append(event);
        return out;
    }
    const int key=event.code;
    if (action==Action::KeyUp) {
        if (modifiers.removeAll(key)) {
            const bool tap=waiting==key;
            if (waiting==key) waiting=0;
            if (tap) return {{Action::KeyDown,0,0,key},{Action::KeyUp,0,0,key}};
            // What stood in for it goes too. Shift alone changes nothing else,
            // so that Alt+Shift+Tab can turn around with Alt still down.
            for (int m:all) if ((key==Shift ? m==Shift : !modifiers.contains(m)) && holds(m)) out.append({Action::KeyUp,0,0,m});
            return out;
        }
        if (!pressed.contains(key)) return {event};
        const int code=pressed.take(key);
        if (code) out.append({Action::KeyUp,0,0,code});
        if (added.take(key)) hold(out,plain(),holds);
        return out;
    }
    const auto kind=event.kind();
    if (kind==KeyboardKind::Exact) return {event};
    keyboard=kind;
    if (modifier(key)) {
        if (modifiers.contains(key)) return {}; // Repeats of a held modifier say nothing new.
        modifiers.append(key);
        // Alone, Alt opens a menu and the Windows key the Start menu. Another
        // key may still turn it into something else, so wait for that.
        const bool taps=around->host!=KeyMapper::Host::Apple && kind==KeyboardKind::Apple && (key==Alt || key==Side);
        if (taps && only(key)) {waiting=key;return {};}
        if (waiting && key!=Shift) {out.append({Action::KeyDown,0,0,waiting});waiting=0;}
        if (!holds(key)) out.append({Action::KeyDown,0,0,key});
        return out;
    }
    waiting=0;
    // Held down. The modifiers have not changed since.
    const auto letter=event.letter();
    if (const auto it=pressed.constFind(key);it!=pressed.cend()) {
        // Closing a window once must not close the next one too.
        if (it.value()!=key && (it.value()==Qt::Key_F4 || it.value()==Qt::Key_W)) return {};
        return {it.value()?Input{Action::KeyDown,0,0,it.value()}:Input{Action::Text,0,0,qint32(letter)}};
    }
    const bool shift=modifiers.contains(Shift),keypad=key&keypadFlag;
    const bool shortcut=modifiers.contains(Main) || modifiers.contains(Side) || modifiers.contains(Alt);
    // The third character of a key: AltGr, which Windows reports as Ctrl+Alt,
    // or Option. On an Apple keyboard Option also stands for Alt, so there only
    // the signs count that some layouts have nowhere else.
    const bool sign=letter && ((letter<128 && !((letter|32)>='a' && (letter|32)<='z') && !(letter>='0' && letter<='9') && letter!=' ') || letter==0x20ac);
    const bool third=letter && (modifiers.contains(Third) || (kind==KeyboardKind::PC && modifiers.contains(Main) && modifiers.contains(Alt) && !modifiers.contains(Side)) ||
                                (kind==KeyboardKind::Apple && around->host!=KeyMapper::Host::Apple && only(Alt) && sign));
    if (letter && !keypad && (!shortcut || third)) {
        const QList<int> wanted=shift?QList<int>{Shift}:QList<int>{};
        const auto makes=around->makes?around->makes(key,shift):std::nullopt;
        const bool known=nativeKey(key)>=0;
        if (around->text && textScalar(qint32(letter)) && (makes?*makes!=letter:(!known || third))) {
            hold(out,wanted,holds);
            pressed.insert(key,0);
            out.append({Action::Text,0,0,qint32(letter)});
            return out;
        }
        if (makes && *makes==letter) {
            hold(out,wanted,holds);
            pressed.insert(key,key);
            out.append({Action::KeyDown,0,0,key});
            return out;
        }
    }
    const auto press=rule(key,shift,kind);
    hold(out,press.with,holds);
    pressed.insert(key,press.code);
    // Home on its own becomes Command+Left, and Command leaves with it.
    if (std::any_of(press.with.begin(),press.with.end(),[&](int m){return m!=Shift && modifiers.isEmpty();}) ||
        (modifiers==QList<int>{Shift} && press.with!=modifiers) || (press.with.contains(Shift) && !shift)) added.insert(key,true);
    out.append({Action::KeyDown,0,0,press.code});
    return out;
}
}
