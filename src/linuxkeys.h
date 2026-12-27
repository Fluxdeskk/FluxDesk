#pragma once
// Keyboards as Linux counts them: which key of the kernel, KEY_A and so on,
// makes which character in a layout. Portals take the same numbers. Only rules
// here, for the service before sign-in and for a desktop with Wayland.
#include <QHash>
#include <QList>
#include <QString>
#include <array>
#include <optional>

namespace flux::Keyboard {
// In the words of XKB. Empty for the layout of the system.
struct Layout {
    QString layout,variant;
    bool operator==(const Layout &) const=default;
};
// One key, and what is held with it.
struct Stroke {int key=0;bool shift=false,third=false;};
// Which character each key makes: alone, with Shift, with AltGr and with both.
struct Keys {
    QHash<int,std::array<char32_t,4>> makes;
    QHash<char32_t,Stroke> letters,accents; // An accent waits for its letter.
    void put(int key,int level,char32_t letter,bool accent=false);
};
int special(int key); // Keys by what they do, which are at the same place in every layout. 0 for the others.
// The key for one of Qt's key codes. Where another script is in use, a
// shortcut still means the key at the place of that letter. 0 for none.
int place(const Keys &keys,int code);
const Keys &american();
Layout systemLayout(); // What the system uses before anyone signs in.
// These ask libxkbcommon, which every desktop has.
std::optional<Keys> compile(const Layout &layout);
QList<Keys> read(const QByteArray &keymap); // Every layout of a keymap, as Wayland hands it to programs.
// How to type a letter with these keys, with an accent on its own key first if need be.
QList<Stroke> strokes(const Keys &keys,char32_t letter);
// The mark of a dead key by its keysym, and the other way around. 0 for others.
char32_t markOf(quint32 keysym);
quint32 deadKey(char32_t mark);
}
