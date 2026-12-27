#include "linuxkeys.h"
#include "model.h"
#include <QFile>
#include <dlfcn.h>
#include <linux/input-event-codes.h>
#include <algorithm>
#include <utility>

namespace flux::Keyboard {
namespace {
Keys made() {
    Keys keys;
    static const std::pair<int,std::pair<const char *,const char *>> rows[]{
        {KEY_1,{"1234567890-=","!@#$%^&*()_+"}},{KEY_Q,{"qwertyuiop[]","QWERTYUIOP{}"}},
        {KEY_A,{"asdfghjkl;'`","ASDFGHJKL:\"~"}},{KEY_BACKSLASH,{"\\zxcvbnm,./","|ZXCVBNM<>?"}}};
    for (const auto &[first,row]:rows) for (int i=0;row.first[i];++i) {
        keys.put(first+i,0,char32_t(row.first[i]));keys.put(first+i,1,char32_t(row.second[i]));
    }
    keys.put(KEY_SPACE,0,U' ');keys.put(KEY_SPACE,1,U' ');
    return keys;
}
QString setting(const QString &path,const QByteArray &name) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    for (auto line:file.read(65536).split('\n')) {
        line=line.trimmed();
        if (!line.startsWith(name+"=")) continue;
        line=line.mid(name.size()+1).trimmed();
        if (line.size()>1 && (line[0]=='"' || line[0]=='\'') && line.endsWith(line[0])) line=line.mid(1,line.size()-2);
        return QString::fromUtf8(line);
    }
    return {};
}
// Dead keys, by the mark that they put on the next letter.
constexpr std::pair<quint32,char32_t> dead[]{{0xfe50,0x300},{0xfe51,0x301},{0xfe52,0x302},{0xfe53,0x303},{0xfe54,0x304},{0xfe55,0x306},
    {0xfe56,0x307},{0xfe57,0x308},{0xfe58,0x30a},{0xfe59,0x30b},{0xfe5a,0x30c},{0xfe5b,0x327},{0xfe5c,0x328}};
// libxkbcommon, without its headers.
struct Xkb {
    struct Names {const char *rules,*model,*layout,*variant,*options;};
    using Handle=void *;
    Handle (*context)(int)=nullptr;
    void (*drop)(Handle)=nullptr;
    Handle (*named)(Handle,const Names *,int)=nullptr;
    Handle (*parsed)(Handle,const char *,int,int)=nullptr;
    void (*unmap)(Handle)=nullptr;
    quint32 (*layouts)(Handle)=nullptr;
    quint32 (*levels)(Handle,quint32,quint32)=nullptr;
    int (*syms)(Handle,quint32,quint32,quint32,const quint32 **)=nullptr;
    quint32 (*letter)(quint32)=nullptr;
    bool ready=false;
    Xkb() {
        auto *library=dlopen("libxkbcommon.so.0",RTLD_NOW|RTLD_LOCAL);
        if (!library) return;
        const auto find=[library](const char *name,auto &to){to=reinterpret_cast<std::remove_reference_t<decltype(to)>>(dlsym(library,name));return to!=nullptr;};
        ready=find("xkb_context_new",context) && find("xkb_context_unref",drop) && find("xkb_keymap_new_from_names",named) &&
              find("xkb_keymap_new_from_string",parsed) && find("xkb_keymap_unref",unmap) && find("xkb_keymap_num_layouts",layouts) &&
              find("xkb_keymap_num_levels_for_key",levels) && find("xkb_keymap_key_get_syms_by_level",syms) && find("xkb_keysym_to_utf32",letter);
    }
    Keys keys(Handle map,quint32 layout) const {
        Keys result;
        for (int key=KEY_1;key<=KEY_RO;++key) {
            if (key>=KEY_F1 && key<=KEY_KPDOT) continue; // Not for writing.
            const auto count=std::min<quint32>(4,levels(map,quint32(key+8),layout));
            for (quint32 level=0;level<count;++level) {
                const quint32 *list=nullptr;
                if (syms(map,quint32(key+8),layout,level,&list)!=1) continue;
                if (const auto mark=markOf(list[0])) result.put(key,int(level),mark,true);
                else if (const auto c=letter(list[0]);c>=0x20 && c!=0x7f) result.put(key,int(level),char32_t(c));
            }
        }
        return result;
    }
};
const Xkb &xkb() {static const Xkb one;return one;}
}
void Keys::put(int key,int level,char32_t letter,bool accent) {
    if (!letter || level>3) return;
    auto &to=accent?accents:letters;
    const Stroke stroke{key,bool(level&1),bool(level&2)};
    // The simplest way to type it, and the main row before the numeric keypad.
    const auto cost=[](const Stroke &s){return int(s.shift)+2*int(s.third);};
    if (const auto old=to.constFind(letter);old==to.constEnd() || cost(stroke)<cost(*old)) to.insert(letter,stroke);
    if (!accent) makes[key][size_t(level)]=letter;
}
int special(int key) {
    if (key&keypadFlag) {
        key&=~keypadFlag;
        static constexpr int digits[]{KEY_KP0,KEY_KP1,KEY_KP2,KEY_KP3,KEY_KP4,KEY_KP5,KEY_KP6,KEY_KP7,KEY_KP8,KEY_KP9};
        if (key>=Qt::Key_0 && key<=Qt::Key_9) return digits[key-Qt::Key_0];
        switch (key) {
        case '+':return KEY_KPPLUS;case '-':return KEY_KPMINUS;case '*':return KEY_KPASTERISK;case '/':return KEY_KPSLASH;
        case '.':case ',':return KEY_KPDOT;case '=':return KEY_KPEQUAL;
        case Qt::Key_Return:case Qt::Key_Enter:return KEY_KPENTER;
        }
    }
    if (key>=Qt::Key_F1 && key<=Qt::Key_F10) return KEY_F1+key-Qt::Key_F1;
    if (key==Qt::Key_F11 || key==Qt::Key_F12) return KEY_F11+key-Qt::Key_F11;
    if (key>=Qt::Key_F13 && key<=Qt::Key_F24) return KEY_F13+key-Qt::Key_F13;
    switch (key) {
    case Qt::Key_Control:return KEY_LEFTCTRL;case Qt::Key_Meta:return KEY_LEFTMETA;case Qt::Key_Alt:return KEY_LEFTALT;
    case Qt::Key_Shift:return KEY_LEFTSHIFT;case Qt::Key_AltGr:return KEY_RIGHTALT;
    case Qt::Key_Return:return KEY_ENTER;case Qt::Key_Enter:return KEY_KPENTER;case Qt::Key_Insert:return KEY_INSERT;
    case Qt::Key_NumLock:return KEY_NUMLOCK;case Qt::Key_ScrollLock:return KEY_SCROLLLOCK;case Qt::Key_CapsLock:return KEY_CAPSLOCK;
    case Qt::Key_Print:return KEY_SYSRQ;case Qt::Key_Pause:return KEY_PAUSE;case Qt::Key_Menu:return KEY_COMPOSE;
    case Qt::Key_Escape:return KEY_ESC;case Qt::Key_Delete:return KEY_DELETE;case Qt::Key_Backspace:return KEY_BACKSPACE;
    case Qt::Key_Tab:case Qt::Key_Backtab:return KEY_TAB;case Qt::Key_Home:return KEY_HOME;case Qt::Key_End:return KEY_END;
    case Qt::Key_PageUp:return KEY_PAGEUP;case Qt::Key_PageDown:return KEY_PAGEDOWN;
    case Qt::Key_Left:return KEY_LEFT;case Qt::Key_Right:return KEY_RIGHT;case Qt::Key_Up:return KEY_UP;case Qt::Key_Down:return KEY_DOWN;
    case Qt::Key_Space:return KEY_SPACE;
    default:return 0;
    }
}
const Keys &american() {static const auto keys=made();return keys;}
int place(const Keys &keys,int code) {
    if (const int key=special(code)) return key;
    if (code<=32 || code>126) return 0;
    const auto letter=char32_t(code>='A' && code<='Z'?code+32:code);
    for (const auto *from:{&keys,&american()}) if (const auto s=from->letters.constFind(letter);s!=from->letters.constEnd()) return s->key;
    return 0;
}
// Debian's file, that of the console, or that of localectl.
Layout systemLayout() {
    for (const char *path:{"/etc/default/keyboard","/etc/vconsole.conf"})
        if (const auto layout=setting(path,"XKBLAYOUT");!layout.isEmpty()) return {layout,setting(path,"XKBVARIANT")};
    QFile file("/etc/X11/xorg.conf.d/00-keyboard.conf");
    Layout found;
    if (file.open(QIODevice::ReadOnly)) for (const auto &line:QString::fromUtf8(file.read(65536)).split('\n')) {
        const auto value=line.section('"',3,3);
        if (line.contains("\"XkbLayout\"")) found.layout=value;
        if (line.contains("\"XkbVariant\"")) found.variant=value;
    }
    return found;
}
std::optional<Keys> compile(const Layout &layout) {
    const auto &x=xkb();
    auto *context=x.ready?x.context(0):nullptr;
    if (!context) return {};
    // The first layout is the one that a sign-in screen starts with.
    const auto name=layout.layout.section(',',0,0).toUtf8(),variant=layout.variant.section(',',0,0).toUtf8();
    const Xkb::Names names{nullptr,nullptr,name.constData(),variant.constData(),nullptr};
    std::optional<Keys> result;
    if (auto *map=x.named(context,&names,0)) {result=x.keys(map,0);x.unmap(map);}
    x.drop(context);
    if (result && result->letters.isEmpty()) return {};
    return result;
}
QList<Keys> read(const QByteArray &keymap) {
    const auto &x=xkb();
    auto *context=x.ready && !keymap.isEmpty()?x.context(0):nullptr;
    if (!context) return {};
    QList<Keys> result;
    if (auto *map=x.parsed(context,keymap.constData(),1,0)) {
        for (quint32 i=0;i<x.layouts(map) && i<4;++i) result.append(x.keys(map,i));
        x.unmap(map);
    }
    x.drop(context);
    return result;
}
QList<Stroke> strokes(const Keys &keys,char32_t letter) {
    if (letter=='\n' || letter=='\r') return {{KEY_ENTER}};
    if (letter=='\t') return {{KEY_TAB}};
    if (const auto s=keys.letters.constFind(letter);s!=keys.letters.constEnd()) return {*s};
    // An accent on its own key first, and then the letter.
    const auto parts=QString::fromUcs4(&letter,1).normalized(QString::NormalizationForm_D).toUcs4();
    if (parts.size()==2) {
        const auto mark=keys.accents.constFind(char32_t(parts[1])),base=keys.letters.constFind(char32_t(parts[0]));
        if (mark!=keys.accents.constEnd() && base!=keys.letters.constEnd()) return {*mark,*base};
    }
    return {};
}
char32_t markOf(quint32 keysym) {
    for (const auto &[sym,mark]:dead) if (sym==keysym) return mark;
    return 0;
}
quint32 deadKey(char32_t mark) {
    for (const auto &[sym,made]:dead) if (made==mark) return sym;
    return 0;
}
}
