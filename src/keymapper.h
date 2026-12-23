#pragma once
#include "model.h"
#include <QHash>
#include <QList>
#include <functional>
#include <optional>

// Which key a person means. A viewer tells what kind of keyboard a key comes
// from and which character it makes there. The host presses the key that does
// the same here: Ctrl+Left on a PC keyboard is Option+Left on a Mac, and a
// character that no key here makes is typed as text. Keys without a kind, from
// earlier versions and from AI agents, stay exactly as they are.
namespace flux {
class KeyMapper {
public:
    enum class Host { Apple, Windows, X11 };
    // This computer, asked only when a rule needs to know.
    struct Surroundings {
        Host host=Host::X11;
        bool text=true;                                   // Characters without a key can be typed.
        std::function<bool()> terminal;                   // A terminal is in front.
        std::function<std::optional<bool>()> selection;   // Text is selected there, if it says so.
        std::function<std::optional<bool>()> editing;     // The focus is in text that can be edited.
        // The character this key makes now, 0 for none or an accent that
        // waits for a letter. Nothing if the layout is not known.
        std::function<std::optional<char32_t>(int code,bool shift)> makes;
        static Surroundings here();                       // keyfocus.cpp and the platform files.
    };
    explicit KeyMapper(const Surroundings *around):around(around) {}
    // What to press for one event of this person. `holds` tells which
    // modifiers this person holds here now.
    QList<Input> translate(const Input &event,const std::function<bool(int)> &holds);
private:
    struct Press {int code=0;QList<int> with;};   // The key, and all modifiers it goes with.
    Press rule(int key,bool shift,KeyboardKind kind) const;
    bool only(int modifier) const;                // Apart from Shift.
    void hold(QList<Input> &out,const QList<int> &wanted,const std::function<bool(int)> &holds);
    QList<int> plain() const;                     // The modifiers as they are.
    const Surroundings *around;
    QList<int> modifiers;                         // Held on the person's keyboard.
    QHash<int,int> pressed;                       // Their key, and the one pressed here. 0 was typed.
    QHash<int,bool> added;                        // Modifiers for that key alone leave with it.
    int waiting=0;                                // A modifier that does something when tapped alone.
    KeyboardKind keyboard=KeyboardKind::Exact;
};
// This computer's own answers. The platform files have them.
std::optional<char32_t> keyMakes(int code,bool shift);
bool terminalInFront();
std::optional<bool> textSelected();
std::optional<bool> editingText();
}
