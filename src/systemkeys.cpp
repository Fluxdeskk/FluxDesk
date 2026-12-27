#include "systemkeys.h"
#include "model.h"
#include <QApplication>
#include <QKeyEvent>
#include <QPointer>
#include <QSet>
#include <QWindow>
#include <utility>
#if defined(Q_OS_WIN)
#include <windows.h>
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include <QtGui/qguiapplication_platform.h>
#include <X11/XKBlib.h>
#undef KeyPress
#undef KeyRelease
#endif

namespace flux::SystemKeys {
bool questioned(const QWidget *window) {
    const auto *question=QApplication::activeModalWidget();
    return question && (question->windowModality()==Qt::ApplicationModal || !question->parentWidget() ||
                        question->parentWidget()->window()==window->window());
}
int latin(const QKeyEvent *e) {
    const int key=e->key();
    if (key<0x100 || key>=0x01000000) return key;
#if defined(Q_OS_WIN)
    // Windows gives these keys the same number in every layout.
    const auto vk=int(e->nativeVirtualKey());
    if ((vk>='A' && vk<='Z') || (vk>='0' && vk<='9')) return vk;
#elif defined(Q_OS_MACOS)
    static constexpr char places[]="ASDFHGZXCV\0BQWERYT123465\0" "97\0" "80\0OU\0IP\0LJ\0K\0\0\0\0NM";
    static_assert(sizeof(places)==48);
    const auto place=e->nativeVirtualKey();
    if (place<sizeof(places)-1 && places[place]) return places[place];
#elif defined(Q_OS_LINUX)
    // Codes of the kernel plus eight, on X11 and Wayland.
    static constexpr struct {quint32 first;const char *keys;} rows[]{{10,"1234567890"},{24,"QWERTYUIOP"},{38,"ASDFGHJKL"},{52,"ZXCVBNM"}};
    for (const auto &row:rows) if (e->nativeScanCode()>=row.first && e->nativeScanCode()<row.first+qstrlen(row.keys))
        return row.keys[e->nativeScanCode()-row.first];
#endif
    return key;
}
bool written(const QKeyEvent *e,bool windows) {
    constexpr quint32 rightAlt=0x40;
    if (!windows || !(e->nativeModifiers()&rightAlt)) return false;
    // Where the key writes nothing with AltGr, Qt names the letter that it has without, and that can be a shortcut.
    const auto text=e->text();
    return text.size()==1 && text[0].unicode()>=0x80 && text[0].toUpper().unicode()==e->key();
}
#if defined(Q_OS_WIN)
namespace {
QPointer<QWidget> target;
Sink told;
HHOOK hook=nullptr;
QSet<DWORD> taken; // Down now, and Windows never saw it.
int named(DWORD vk) {
    switch (vk) {
    case VK_LWIN:case VK_RWIN:return Qt::Key_Meta;
    case VK_TAB:return Qt::Key_Tab;
    case VK_ESCAPE:return Qt::Key_Escape;
    case VK_SPACE:return Qt::Key_Space;
    case VK_F4:return Qt::Key_F4;
    case VK_SNAPSHOT:return Qt::Key_Print;
    }
    return 0;
}
LRESULT CALLBACK watch(int code,WPARAM message,LPARAM data) {
    const auto *key=reinterpret_cast<const KBDLLHOOKSTRUCT *>(data);
    if (code!=HC_ACTION || !target) return CallNextHookEx(hook,code,message,data);
    const auto vk=key->vkCode;
    if (message==WM_KEYUP || message==WM_SYSKEYUP) {
        if (!taken.remove(vk)) return CallNextHookEx(hook,code,message,data);
        told(named(vk),key->scanCode,false);
        return 1;
    }
    const bool alt=key->flags&LLKHF_ALTDOWN,ctrl=GetAsyncKeyState(VK_CONTROL)<0;
    const bool mine=vk==VK_LWIN || vk==VK_RWIN || vk==VK_SNAPSHOT || (alt && (vk==VK_TAB || vk==VK_SPACE || vk==VK_F4)) ||
                    (vk==VK_ESCAPE && (alt || ctrl));
    if (!mine || GetForegroundWindow()!=HWND(target->window()->winId()) || QApplication::activePopupWidget() || SystemKeys::questioned(target))
        return CallNextHookEx(hook,code,message,data);
    // This arrives ahead of an Alt that still waits in the queue.
    if (alt && (GetAsyncKeyState(VK_RMENU)>=0)) told(Qt::Key_Alt,0x38,true);
    taken.insert(vk);
    told(named(vk),key->scanCode,true);
    return 1;
}
}
void take(QWidget *window,Sink sink,bool everything) {
    if (!everything) return give(window);
    target=window;told=std::move(sink);
    if (!hook) hook=SetWindowsHookExW(WH_KEYBOARD_LL,watch,GetModuleHandleW(nullptr),0);
}
void give(QWidget *window) {
    if (target!=window) return;
    target.clear();told={};taken.clear();
    if (hook) UnhookWindowsHookEx(std::exchange(hook,nullptr));
}
int locks(int &have) {
    have=CapsLock|NumLock|ScrollLock;
    return (GetKeyState(VK_CAPITAL)&1?CapsLock:0)|(GetKeyState(VK_NUMLOCK)&1?NumLock:0)|(GetKeyState(VK_SCROLL)&1?ScrollLock:0);
}
bool composes() {return false;}
#elif !defined(Q_OS_MACOS)
// X11 hands every key to the window that holds the keyboard. A Wayland desktop
// keeps its own shortcuts.
namespace {QPointer<QWidget> holder;}
void take(QWidget *window,Sink,bool everything) {
    if (!everything) return give(window);
    if (auto *w=window->window()->windowHandle();w && QGuiApplication::platformName()=="xcb" && w->setKeyboardGrabEnabled(true)) holder=window;
}
void give(QWidget *window) {
    if (holder!=window) return;
    holder.clear();
    if (auto *w=window->window()->windowHandle()) w->setKeyboardGrabEnabled(false);
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    // Qt would send this when it is idle next. Other windows want their keys now.
    if (auto *x=qGuiApp->nativeInterface<QNativeInterface::QX11Application>();x && x->display()) XSync(x->display(),False);
#endif
}
int locks(int &have) {
    have=0;
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    auto *x=qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
    unsigned lights=0;
    if (!x || !x->display() || XkbGetIndicatorState(x->display(),XkbUseCoreKbd,&lights)!=Success) return 0;
    have=CapsLock|NumLock;
    return (lights&1?CapsLock:0)|(lights&2?NumLock:0);
#else
    return 0;
#endif
}
bool composes() {return false;}
#endif
}
