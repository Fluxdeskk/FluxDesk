// What a key pressed at one computer does at another: shortcuts of PC and
// Apple keyboards, characters of other layouts, and the lock keys. The host's
// input is made up, so nothing is ever typed on this computer.
#include "keymapper.h"
#include "sharedinput.h"
#include "systemkeys.h"
#include "viewer.h"
#ifdef __APPLE__
#include "macfocus.h"
#endif
#include <QApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QWindow>
#include <QWheelEvent>
#include <random>
#include <stdexcept>
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include <QtGui/qguiapplication_platform.h>
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#undef KeyPress
#undef KeyRelease
#undef None
#endif

using namespace flux;
namespace {
void check(bool ok,const std::string &why) {if (!ok) throw std::runtime_error(why);}
constexpr int Ctrl=Qt::Key_Control,Meta=Qt::Key_Meta,Alt=Qt::Key_Alt,Shift=Qt::Key_Shift,AltGr=Qt::Key_AltGr;
using Host=KeyMapper::Host;
// A made-up host that writes down what its programs would see.
struct Computer {
    Host host;
    bool terminal=false;
    std::optional<bool> selection,editing;
    QHash<int,QString> layout;   // What a key makes, plain and with Shift. US without an entry.
    QStringList seen;
    QList<int> down,clicks;
    int locks=0;
    std::shared_ptr<SharedInput> input;
    Link::InputSink person;
    KeyboardKind kind;
    flux::Display screen{"one","One",{0,0,100,100},{100,100}};
    Computer(Host h,KeyboardKind k):host(h),kind(k) {
        KeyMapper::Surroundings around;
        around.host=h;
        around.terminal=[this]{return terminal;};around.selection=[this]{return selection;};around.editing=[this]{return editing;};
        around.makes=[this](int code,bool shift)->std::optional<char32_t>{
            if (const auto own=layout.value(code);!own.isEmpty()) return own[shift?1:0].unicode();
            if (code>=Qt::Key_A && code<=Qt::Key_Z) return char32_t(shift?code:code+32);
            static const QString plain="1234567890-=[]\\;',./` ",large="!@#$%^&*()_+{}|:\"<>?~ ";
            for (int i=0;i<plain.size();++i) if (plain[i].unicode()==code || large[i].unicode()==code) return (shift?large:plain)[i].unicode();
            return char32_t(0);
        };
        input=std::make_shared<SharedInput>([this](const flux::Display &,Input e){take(e);},around);
        person=input->participant();
    }
    QString name(int code) const {
        const bool mac=host==Host::Apple;
        switch (code) {
        case Ctrl:return mac?"Cmd":"Ctrl";case Meta:return mac?"Control":"Win";case Alt:return mac?"Option":"Alt";
        case Shift:return "Shift";case AltGr:return "AltGr";
        }
        return QKeySequence(code).toString(QKeySequence::PortableText);
    }
    void take(const Input &e) {
        if (e.action==Action::Text) {
            QStringList with;for (int m:{Ctrl,Meta,Alt,AltGr}) if (down.contains(m)) with+=name(m);
            const char32_t c=e.code;seen+=(with+QStringList{"'"+QString::fromUcs4(&c,1)+"'"}).join('+');
        } else if (e.action==Action::KeyDown) {
            check(e.letter()==0 && e.kind()==KeyboardKind::Exact,"the host got a letter with its key");
            const bool mod=QList<int>{Ctrl,Meta,Alt,Shift,AltGr}.contains(e.code);
            if (!down.contains(e.code)) down+=e.code;
            else if (mod) seen+="again "+name(e.code);
            if (!mod) {
                QStringList with;for (int m:{Ctrl,Meta,Alt,AltGr,Shift}) if (down.contains(m)) with+=name(m);
                seen+=(with+QStringList{name(e.code)}).join('+');
            }
        } else if (e.action==Action::KeyUp) {
            check(down.removeAll(e.code)==1,"a key went up that was not down");
            // Alone, these two open something on Windows.
            if ((e.code==Meta || e.code==Alt) && !seen.value(seen.size()-1).contains(name(e.code)) && host!=Host::Apple) seen+="tap "+name(e.code);
        } else if (e.action==Action::Locks) ++locks;
        else if (e.action==Action::Up) clicks+=-e.code;
        else if (e.action==Action::Down) {
            clicks+=e.code;
            QStringList with;for (int m:{Ctrl,Meta,Alt,AltGr,Shift}) if (down.contains(m)) with+=name(m);
            seen+=(with+QStringList{"click"}).join('+');
        }
    }
    void press(int key,char32_t letter=0) {person(screen,kind==KeyboardKind::Exact?Input{Action::KeyDown,0,0,key}:Input::key(Action::KeyDown,key,letter,kind));}
    void lift(int key) {person(screen,{Action::KeyUp,0,0,key});}
    // Presses all in order, lifts them in reverse, and tells what came of it.
    QString chord(QList<int> keys,char32_t letter=0) {
        seen.clear();
        for (int i=0;i<keys.size();++i) press(keys[i],i==keys.size()-1?letter:0);
        for (auto i=keys.size();i--;) lift(keys[i]);
        check(down.isEmpty(),"a key stayed down after "+seen.join(", ").toStdString());
        return seen.join(", ");
    }
};
void expect(Computer &c,QList<int> keys,const QString &want,char32_t letter=0) {
    const auto got=c.chord(keys,letter);
    check(got==want,QString("expected %1, got %2").arg(want,got).toStdString());
}
void pcToMac() {
    Computer mac(Host::Apple,KeyboardKind::PC);
    expect(mac,{Ctrl,Qt::Key_C},"Cmd+C");
    expect(mac,{Ctrl,Shift,Qt::Key_T},"Cmd+Shift+T");
    expect(mac,{Ctrl,Qt::Key_Left},"Option+Left");
    expect(mac,{Ctrl,Shift,Qt::Key_Right},"Option+Shift+Right");
    expect(mac,{Ctrl,Qt::Key_Backspace},"Option+Backspace");
    expect(mac,{Ctrl,Qt::Key_Tab},"Control+Tab");
    expect(mac,{Ctrl,Shift,Qt::Key_Tab},"Control+Shift+Tab");
    expect(mac,{Ctrl,Qt::Key_Y},"Cmd+Shift+Z");
    expect(mac,{Ctrl,Qt::Key_Insert},"Cmd+C");
    expect(mac,{Shift,Qt::Key_Insert},"Cmd+V");
    expect(mac,{Alt,Qt::Key_Tab},"Cmd+Tab");
    expect(mac,{Alt,Qt::Key_F4},"Cmd+W");
    expect(mac,{Meta,Qt::Key_C},"Control+C");
    expect(mac,{Alt,Qt::Key_Left},"Option+Left");
    // Home and End move in text. Elsewhere Command+Left goes back a page.
    expect(mac,{Qt::Key_Home},"Home");
    mac.editing=false;expect(mac,{Ctrl,Qt::Key_End},"End");
    mac.editing=true;
    expect(mac,{Qt::Key_Home},"Cmd+Left");
    expect(mac,{Shift,Qt::Key_End},"Cmd+Shift+Right");
    expect(mac,{Ctrl,Qt::Key_Home},"Cmd+Up");
    // A terminal. Ctrl+C copies what is selected and stops the program otherwise.
    mac.terminal=true;
    expect(mac,{Qt::Key_Home},"Home");
    expect(mac,{Ctrl,Qt::Key_C},"Cmd+C");
    mac.selection=true;expect(mac,{Ctrl,Qt::Key_C},"Cmd+C");
    mac.selection=false;expect(mac,{Ctrl,Qt::Key_C},"Control+C");
    expect(mac,{Ctrl,Qt::Key_R},"Control+R");
    expect(mac,{Ctrl,Qt::Key_V},"Cmd+V");
    expect(mac,{Ctrl,Shift,Qt::Key_C},"Cmd+C");
    expect(mac,{Ctrl,Shift,Qt::Key_V},"Cmd+V");
    expect(mac,{Ctrl,Qt::Key_Equal},"Cmd+=");
    mac.terminal=false;
    // Alt stays down while the switcher is open, forward and back.
    mac.seen.clear();
    mac.press(Alt);mac.press(Qt::Key_Tab);mac.lift(Qt::Key_Tab);mac.press(Qt::Key_Tab);mac.lift(Qt::Key_Tab);
    mac.press(Shift);mac.press(Qt::Key_Backtab);mac.lift(Qt::Key_Backtab);mac.lift(Shift);
    check(mac.down==QList<int>{Ctrl},"the switcher closed early");
    mac.press(Qt::Key_Tab);mac.lift(Qt::Key_Tab);mac.lift(Alt);
    check(mac.seen==QStringList{"Cmd+Tab","Cmd+Tab","Cmd+Shift+Backtab","Cmd+Tab"} && mac.down.isEmpty(),"Alt+Tab");
    // Ctrl held for one thing after another.
    mac.seen.clear();
    mac.press(Ctrl);mac.press(Ctrl);mac.press(Qt::Key_Left);mac.press(Qt::Key_Left);mac.lift(Qt::Key_Left);
    mac.press(Qt::Key_C,'c');mac.lift(Qt::Key_C);mac.press(Qt::Key_Right);mac.lift(Qt::Key_Right);
    mac.person(mac.screen,{Action::Down,1,1,1});mac.person(mac.screen,{Action::Up,1,1,1});mac.lift(Ctrl);
    check(mac.seen==QStringList{"Option+Left","Option+Left","Cmd+C","Option+Right","Cmd+click"} && mac.down.isEmpty(),"one modifier for several keys: "+mac.seen.join(", ").toStdString());
    // Ctrl goes up before the key and before Shift.
    mac.seen.clear();
    mac.press(Ctrl);mac.press(Shift);mac.press(Qt::Key_Left);mac.lift(Ctrl);
    check(!mac.down.contains(Alt),"Option stayed down");
    mac.lift(Shift);mac.lift(Qt::Key_Left);
    check(mac.down.isEmpty(),"keys stayed down");
}
void macToWindows() {
    Computer pc(Host::Windows,KeyboardKind::Apple);
    expect(pc,{Ctrl,Qt::Key_C},"Ctrl+C");
    expect(pc,{Ctrl,Qt::Key_Left},"Home");
    expect(pc,{Ctrl,Shift,Qt::Key_Right},"Shift+End");
    expect(pc,{Ctrl,Qt::Key_Up},"Ctrl+Home");
    expect(pc,{Alt,Qt::Key_Left},"Ctrl+Left");
    expect(pc,{Alt,Shift,Qt::Key_Left},"Ctrl+Shift+Left");
    expect(pc,{Shift,Alt,Qt::Key_Left},"Ctrl+Shift+Left");
    expect(pc,{Alt,Qt::Key_Backspace},"Ctrl+Backspace");
    expect(pc,{Ctrl,Qt::Key_Tab},"Alt+Tab");
    expect(pc,{Ctrl,Qt::Key_Q},"Alt+F4");
    expect(pc,{Ctrl,Shift,Qt::Key_Z},"Ctrl+Y");
    expect(pc,{Ctrl,Shift,Qt::Key_4},"Win+Shift+S");
    expect(pc,{Ctrl,Qt::Key_Space},"Win+S");
    expect(pc,{Meta,Qt::Key_C},"Ctrl+C");
    expect(pc,{Meta,Qt::Key_Left},"Ctrl+Win+Left");
    expect(pc,{Alt,Qt::Key_F},"Alt+F",0x192);  // ƒ on a US keyboard, where Alt+F opens a menu.
    expect(pc,{Alt},"tap Alt");
    expect(pc,{Meta},"tap Win");
    // These signs need Option on a German Mac.
    expect(pc,{Alt,Qt::Key_L},"'@'",'@');
    expect(pc,{Alt,Qt::Key_E},"'€'",0x20ac);
    pc.terminal=true;expect(pc,{Ctrl,Qt::Key_C},"Ctrl+Ins");expect(pc,{Ctrl,Qt::Key_V},"Ctrl+V");
    Computer desk(Host::X11,KeyboardKind::Apple);
    desk.terminal=true;
    expect(desk,{Ctrl,Qt::Key_C},"Ctrl+Shift+C");
    expect(desk,{Meta,Qt::Key_C},"Ctrl+C");
    expect(desk,{Ctrl,Shift,Qt::Key_Z},"Ctrl+Shift+Z");
}
// Others at the same computer, prompts there, and keys that are held long.
void together() {
    Computer mac(Host::Apple,KeyboardKind::PC);
    // A prompt opens while Ctrl is down, and Ctrl goes up before it closes.
    mac.press(Ctrl);mac.input->pause(true);mac.down.clear();mac.lift(Ctrl);mac.input->pause(false);
    expect(mac,{Qt::Key_W},"W",'w');
    // Someone who only looks in with other lock keys takes nothing over.
    auto other=mac.input->participant();
    mac.person(mac.screen,{Action::Down,10,10,1});mac.seen.clear();
    other(mac.screen,{Action::Locks,0,0,CapsLock<<8});
    mac.person(mac.screen,{Action::Up,20,20,1});
    check(mac.clicks==QList<int>{1,-1} && !mac.locks,"lock keys of another viewer ended a drag");
    other(mac.screen,{Action::Locks,0,0,CapsLock<<8});
    check(mac.locks==1,"lock keys were not matched");
    // One window, however long Command+Q or Alt+F4 is held.
    Computer pc(Host::Windows,KeyboardKind::Apple);
    pc.press(Ctrl);for (int i=0;i<5;++i) pc.press(Qt::Key_Q,'q');pc.lift(Qt::Key_Q);pc.lift(Ctrl);
    check(pc.seen==QStringList{"Alt+F4"} && pc.down.isEmpty(),"a held key closed several windows: "+pc.seen.join(", ").toStdString());
    mac.seen.clear();
    mac.press(Alt);for (int i=0;i<5;++i) mac.press(Qt::Key_F4);mac.lift(Qt::Key_F4);mac.lift(Alt);
    check(mac.seen==QStringList{"Cmd+W"},"a held Alt+F4: "+mac.seen.join(", ").toStdString());
}
void unchanged() {
    // The same kind of keyboard, an earlier version, or an AI agent that names the exact key.
    for (auto [host,kind]:{std::pair{Host::Apple,KeyboardKind::Apple},{Host::Windows,KeyboardKind::PC},{Host::X11,KeyboardKind::PC},{Host::Apple,KeyboardKind::Exact}}) {
        Computer c(host,kind);c.editing=true;c.terminal=true;
        for (int m:{Ctrl,Meta,Alt}) for (int k:{int(Qt::Key_Left),int(Qt::Key_Home),int(Qt::Key_C),int(Qt::Key_Tab),int(Qt::Key_Space),int(Qt::Key_Q)})
            expect(c,{m,k},c.name(m)+'+'+QKeySequence(k).toString(QKeySequence::PortableText));
        expect(c,{Qt::Key_Home},"Home");
    }
}
void letters() {
    Computer mac(Host::Apple,KeyboardKind::PC);
    // Equal characters use the key, which games and shortcuts there need.
    expect(mac,{Qt::Key_A},"A",'a');
    expect(mac,{Shift,Qt::Key_A},"Shift+A",'A');
    // Caps Lock here and not there, or a key that is elsewhere.
    expect(mac,{Qt::Key_A},"'A'",'A');
    expect(mac,{Shift,Qt::Key_Slash},"'/'",'/');           // Shift+7 on a German keyboard.
    expect(mac,{0xd6},"'ö'",0xf6);
    expect(mac,{Qt::Key_A},"'ф'",0x444);                   // Cyrillic, wherever Qt puts it.
    // AltGr is Ctrl+Alt on Windows and a key of its own on Linux.
    expect(mac,{Ctrl,Alt,Qt::Key_At},"'@'",'@');
    expect(mac,{AltGr,Qt::Key_BraceLeft},"'{'",'{');
    expect(mac,{Ctrl,Alt,Qt::Key_T},"Cmd+Option+T");
    // The host has a French layout: its A types q.
    mac.layout={{Qt::Key_A,"qQ"},{Qt::Key_1,"&1"}};
    expect(mac,{Qt::Key_A},"'a'",'a');
    expect(mac,{Qt::Key_1},"'1'",'1');
    // Held down, a character repeats too.
    mac.seen.clear();
    mac.press(0xe9,0xe9);mac.press(0xe9,0xe9);mac.lift(0xe9);
    check(mac.seen==QStringList{"'é'","'é'"},"a held character");
    // The numeric keypad always means itself.
    expect(mac,{Qt::Key_7|keypadFlag},"Num+7",'7');
}
// Whatever is pressed in whatever order, nothing stays down once all is let go.
void nothingSticks() {
    std::mt19937 random{20261222};
    const QList<int> some{Ctrl,Meta,Alt,Shift,AltGr,Qt::Key_Left,Qt::Key_Home,Qt::Key_Tab,Qt::Key_C,Qt::Key_Y,Qt::Key_Insert,Qt::Key_F4,Qt::Key_Q,Qt::Key_4,Qt::Key_Space,0xd6};
    for (auto host:{Host::Apple,Host::Windows,Host::X11}) for (auto kind:{KeyboardKind::PC,KeyboardKind::Apple}) {
        Computer c(host,kind);
        QList<int> held;
        for (int i=0;i<40000;++i) {
            if (i%97==0) {c.terminal=random()&1;c.editing=random()&1;c.selection=random()&1;}
            const int key=some[random()%some.size()];
            if (held.contains(key) && random()%3) {held.removeAll(key);c.lift(key);}
            else {if (!held.contains(key)) held+=key;c.press(key,random()%4?0:random()%2?U'x':U'@');}
            if (random()%50==0) c.person(c.screen,{Action::Down,5,5,1}),c.person(c.screen,{Action::Up,5,5,1});
            if (random()%400==0) {
                c.input->pause(true);c.down.clear();
                if (!held.isEmpty() && random()%2) c.lift(held.takeLast());
                c.input->pause(false);
            }
            if (held.size()>5 || random()%20==0) {
                while (!held.isEmpty()) c.lift(held.takeAt(random()%held.size()));
                check(c.down.isEmpty(),"a key stayed down on host "+std::to_string(int(host)));
            }
            c.seen.clear();
        }
    }
}
// What the viewer sends for a key.
void viewer() {
    Config cfg;cfg.control=cfg.unicodeInput=true;
    cfg.screens.append({"test","test",{},{800,600}});
    Viewer window(0,cfg);window.resize(800,600);window.show();
    QList<Input> sent;
    QObject::connect(&window,&Viewer::input,[&](Input e){if (e.action!=Action::Move) sent.append(e);});
    auto type=[&](int key,Qt::KeyboardModifiers mods,const QString &text){
        sent.clear();
        QKeyEvent down(QEvent::KeyPress,key,mods,text),up(QEvent::KeyRelease,key,Qt::NoModifier,text);
        QApplication::sendEvent(&window,&down);QApplication::sendEvent(&window,&up);
        return sent.value(0);
    };
    auto e=type(Qt::Key_A,Qt::NoModifier,"a");
    check(e.action==Action::KeyDown && !e.letter() && e.kind()==KeyboardKind::Exact,"an earlier version got more than a key");
    auto turn=[&](QPoint by,Qt::KeyboardModifiers mods={}){
        sent.clear();
        auto *canvas=window.childAt(400,300);
        QWheelEvent wheel({10,10},canvas->mapToGlobal(QPointF(10,10)),{},by,Qt::NoButton,mods,Qt::NoScrollPhase,false);
        QApplication::sendEvent(canvas,&wheel);
        return sent;
    };
    for (const auto &w:turn({120,0})) check(w.action!=Action::Pan,"an earlier version got a sideways turn");
    window.setAbilities(SmartKeys);
#ifdef Q_OS_MACOS
    const auto own=KeyboardKind::Apple;
#else
    const auto own=KeyboardKind::PC;
#endif
    e=type(Qt::Key_A,Qt::ShiftModifier,"A");
    check(e.action==Action::KeyDown && e.code==Qt::Key_A && e.letter()=='A' && e.kind()==own,"no letter with a key");
    check(sent.size()==2 && sent[1].action==Action::KeyUp && sent[1].code==Qt::Key_A,"the key did not go up");
    e=type(Qt::Key_unknown,Qt::NoModifier,QString::fromUtf8("🌍"));
    check(e.letter()==0x1f30d,"a character beyond the first plane");
    check(!type(Qt::Key_C,Qt::ControlModifier,"\x03").letter() && !type(Qt::Key_Up,Qt::NoModifier,QString(QChar(0xf700))).letter(),"a letter for a key that has none");
    window.setKeyboard(own==KeyboardKind::Apple?1:2);
    check(type(Qt::Key_A,Qt::NoModifier,"a").kind()==(own==KeyboardKind::Apple?KeyboardKind::PC:KeyboardKind::Apple),"the chosen keyboard");
    window.setKeyboard(0);
    const auto side=turn({-120,0});
    check(side.size()==1 && side[0].action==Action::Pan && side[0].code==-120,"a sideways turn was lost");
    // Alt turns the wheel sideways in Qt. The host gets what the hand did.
    const auto alt=turn({120,0},Qt::AltModifier);
    check(alt.size()==1 && alt[0].action==Action::Scroll && alt[0].code==120,"the wheel with Alt");
    QKeyEvent shortcut(QEvent::ShortcutOverride,Qt::Key_W,Qt::ControlModifier);shortcut.ignore();
    QApplication::sendEvent(&window,&shortcut);
    check(shortcut.isAccepted(),"a shortcut of this app took the key");
    // Shortcuts in a Cyrillic layout, by the place of the key.
#if defined(Q_OS_MACOS)
    QKeyEvent copy(QEvent::KeyPress,0x421,Qt::ControlModifier,8,8,0,QString::fromUtf8("с"));
#elif defined(Q_OS_WIN)
    QKeyEvent copy(QEvent::KeyPress,0x421,Qt::ControlModifier,0x2e,'C',0);
#else
    QKeyEvent copy(QEvent::KeyPress,0x421,Qt::ControlModifier,54,0x6d3,0);
#endif
    sent.clear();QApplication::sendEvent(&window,&copy);
    check(sent.value(0).code==Qt::Key_C,"a shortcut in another script");
}
#ifdef __APPLE__
// The real layouts that come with macOS. None is turned on.
void layouts() {
    const auto list=TISCreateInputSourceList(nullptr,true);
    int found=0;
    for (CFIndex i=0;i<CFArrayGetCount(list);++i) {
        const auto source=TISInputSourceRef(CFArrayGetValueAtIndex(list,i));
        const auto id=QString::fromCFString(CFStringRef(TISGetInputSourceProperty(source,kTISPropertyInputSourceID)));
        const auto name=id.section('.',-1);
        if (!id.startsWith("com.apple.keylayout.") || !QStringList{"US","ABC","German","French","Russian","Spanish-ISO"}.contains(name)) continue;
        const auto map=MacLayout::read(source);
        check(bool(map),"an unreadable layout");
        ++found;
        const auto is=[&](int code,int key,const char *why){check(map->key(code)==key,(name+": "+why).toStdString());};
        if (name=="US" || name=="ABC") {
            is(Qt::Key_A,0,"A");is(Qt::Key_Z,6,"Z");is(Qt::Key_1,18,"1");is(Qt::Key_Slash,44,"/");is(Qt::Key_Question,44,"?");is(0xd6,-1,"Ö");
            check(map->makes(0,false,false)=='a' && map->makes(0,true,false)=='A' && map->makes(0,false,true)=='A' && map->makes(18,true,false)=='!',"US characters");
        } else if (name=="German") {
            is(Qt::Key_Z,16,"Z");is(Qt::Key_Y,6,"Y");is(0xd6,41,"Ö");is(Qt::Key_Slash,26,"/");
            check(map->makes(26,true,false)=='/' && map->makes(24,false,false)==0,"German characters, or an accent that waits");
        } else if (name=="French") {is(Qt::Key_A,12,"A");is(Qt::Key_Q,0,"Q");check(map->makes(0,false,false)=='q',"French characters");}
        else if (name=="Russian") {is(Qt::Key_C,-1,"C");is(0x421,8,"С");}
    }
    CFRelease(list);
    check(found>=5,"the layouts of macOS are missing");
}
#endif
}
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include "localclipboard.h"
#include <QClipboard>
#include <QElapsedTimer>
#include <QProcess>
#include <QThread>
namespace {
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(2);
    }
    return true;
}
struct Pad final : QWidget {
    QString text;QPoint wheel;QStringList keys;
    void keyPressEvent(QKeyEvent *e) override {
        if (!e->text().isEmpty() && e->text()[0].isPrint() && !(e->modifiers()&(Qt::ControlModifier|Qt::AltModifier|Qt::MetaModifier))) text+=e->text();
        if (e->key()<Qt::Key_Shift || e->key()>Qt::Key_ScrollLock) keys+=QKeySequence(e->modifiers()|Qt::Key(e->key())).toString(QKeySequence::PortableText);
    }
    void wheelEvent(QWheelEvent *e) override {wheel+=e->angleDelta();}
};
// `--desktop` on an X server that nobody uses, such as Xvfb: real keys, real
// layouts and a real clipboard. `--copy` is another program that copies.
void desktop() {
    auto *x=qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->display();
    Pad pad;pad.setGeometry(0,0,400,300);pad.show();
    check(until(3000,[&]{return pad.windowHandle() && pad.windowHandle()->isExposed();}),"no window");
    XSetInputFocus(x,pad.winId(),RevertToParent,CurrentTime);XFlush(x);
    auto input=std::make_shared<SharedInput>();
    auto person=input->participant();
    const flux::Display screen{"x","X",{0,0,400,300},{400,300}};
    const auto type=[&](const QString &text,KeyboardKind kind=KeyboardKind::PC){
        pad.text.clear();
        for (const auto c:text.toUcs4()) {
            // As a US keyboard at the viewer makes them.
            const bool large=c<128 && QStringView(u"~!@#$%^&*()_+{}|:\"<>?ABCDEFGHIJKLMNOPQRSTUVWXYZ").contains(QChar(char16_t(c)));
            const int key=c<128?int(QChar(char16_t(c)).toUpper().unicode()):int(Qt::Key_unknown);
            if (large) person(screen,Input::key(Action::KeyDown,Shift,0,kind));
            person(screen,Input::key(Action::KeyDown,key,c,kind));person(screen,{Action::KeyUp,0,0,key});
            if (large) person(screen,{Action::KeyUp,0,0,Shift});
            // A program reads what is typed while it is typed.
            const auto had=pad.text.size();
            until(300,[&]{return pad.text.size()>had;});
        }
        until(4000,[&]{return pad.text.size()>=text.size();});
        return pad.text;
    };
    const auto locks=[&]{unsigned on=0;XkbGetIndicatorState(x,XkbUseCoreKbd,&on);return on&3;};
    const QString all="Zebra yaks: x/y = {1; 2} @ #5 \"why?\" [ok] <a|b> \\ `~^&*()_+";
    for (const QString layout:{"us","de","fr"}) {
        check(!QProcess::execute("setxkbmap",{layout}),"setxkbmap");
        until(300,[]{return false;});
        const auto got=type(all);
        check(got==all,(layout+" typed: "+got).toStdString());
        const auto other=QString::fromUtf8("größe ñ ж €");
        check(type(other)==other,(layout+" typed: "+pad.text).toStdString());
        // Caps Lock on at the viewer: matched, and then the key itself is enough.
        person(screen,{Action::Locks,0,0,CapsLock|(CapsLock|NumLock)<<8});
        check(until(1000,[&]{return locks()==1;}),"Caps Lock is not matched");
        pad.text.clear();
        person(screen,Input::key(Action::KeyDown,Qt::Key_B,'B',KeyboardKind::PC));person(screen,{Action::KeyUp,0,0,Qt::Key_B});
        check(until(1000,[&]{return pad.text=="B";}),"a letter with Caps Lock: "+pad.text.toStdString());
        person(screen,{Action::Locks,0,0,NumLock|(CapsLock|NumLock)<<8});
        check(until(1000,[&]{return locks()==2;}),"Num Lock is not matched");
        person(screen,{Action::Locks,0,0,(CapsLock|NumLock)<<8});
        check(until(1000,[&]{return !locks();}),"the locks stay on");
    }
    QProcess::execute("setxkbmap",{"us"});until(300,[]{return false;});
    // An Apple keyboard's shortcuts.
    const auto chord=[&](int with,int key){
        pad.keys.clear();
        person(screen,Input::key(Action::KeyDown,with,0,KeyboardKind::Apple));person(screen,Input::key(Action::KeyDown,key,0,KeyboardKind::Apple));
        person(screen,{Action::KeyUp,0,0,key});person(screen,{Action::KeyUp,0,0,with});
        until(1000,[&]{return !pad.keys.isEmpty();});
        return pad.keys.join(',').toStdString();
    };
    check(chord(Alt,Qt::Key_Left)=="Ctrl+Left","Option+Left: "+pad.keys.join(',').toStdString());
    check(chord(Ctrl,Qt::Key_Left)=="Home","Command+Left: "+pad.keys.join(',').toStdString());
    char held[32]{};XQueryKeymap(x,held);
    check(std::all_of(std::begin(held),std::end(held),[](char c){return !c;}),"a key stayed down");
    person(screen,{Action::Move,30000,30000});
    person(screen,{Action::Pan,30000,30000,-240});person(screen,{Action::Scroll,30000,30000,120});
    check(until(1000,[&]{return pad.wheel==QPoint(-240,120);}),"the wheel: "+std::to_string(pad.wheel.x())+", "+std::to_string(pad.wheel.y()));
    check(!terminalInFront(),"a terminal without a window manager");
    // Another program copies while this one is in the background.
    QObject session;int told=0;
    auto &clip=LocalClipboard::shared();
    clip.watch(&session);
    QObject::connect(&clip,&LocalClipboard::changed,&session,[&]{++told;});
    QProcess other;other.start(QCoreApplication::applicationFilePath(),{"-platform","xcb","--copy"});
    check(until(8000,[&]{return told && qApp->clipboard()->text()=="copied elsewhere";}),"a copy in another program went unnoticed");
    other.closeWriteChannel();other.waitForFinished(3000);other.kill();
    // Full screen takes the whole keyboard.
    SystemKeys::take(&pad,{},true);until(200,[]{return false;});
    auto *second=XOpenDisplay(nullptr);
    const int busy=XGrabKeyboard(second,DefaultRootWindow(second),False,GrabModeAsync,GrabModeAsync,CurrentTime);
    check(busy==AlreadyGrabbed,"the keyboard is not held");
    SystemKeys::give(&pad);until(200,[]{return false;});
    int free=busy;
    until(1000,[&]{free=XGrabKeyboard(second,DefaultRootWindow(second),False,GrabModeAsync,GrabModeAsync,CurrentTime);return free==GrabSuccess;});
    check(free==GrabSuccess,"the keyboard is not let go: "+std::to_string(free));
    XCloseDisplay(second);
    qInfo()<<"Real keys, layouts, wheel, clipboard and shortcuts work";
}
}
#endif
int main(int argc,char **argv) {
    QApplication app(argc,argv);
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    if (app.arguments().contains("--copy")) {
        qApp->clipboard()->setText("copied elsewhere");
        QTimer::singleShot(6000,&app,&QCoreApplication::quit);
        return app.exec();
    }
    if (app.arguments().contains("--desktop")) {
        try {desktop();} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
        return 0;
    }
#endif
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("KeysTest");
    try {
        viewer();
#ifdef __APPLE__
        layouts();
#endif
        // Without a display, X11 has no keys to press.
        if (nativeKey(Qt::Key_A)<0) {qInfo()<<"No keyboard here. Only the viewer was checked.";return 0;}
        pcToMac();macToWindows();unchanged();together();letters();nothingSticks();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
