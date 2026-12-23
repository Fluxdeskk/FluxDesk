#pragma once
#include <Carbon/Carbon.h>
#include <QByteArray>
#include <QHash>
#include <memory>

namespace flux {
// One keyboard layout of a Mac: what a key makes, and which key makes it.
struct MacLayout {
    QByteArray data;
    UInt32 keyboard=0;
    QHash<char32_t,int> plain,shifted;
    static std::shared_ptr<const MacLayout> read(TISInputSourceRef source);
    char32_t makes(int key,bool shift,bool caps) const; // 0 for nothing, or an accent that waits.
    int key(int code) const;                            // For a character as Qt names it, or -1.
};
}
