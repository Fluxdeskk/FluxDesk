// What the keyboard makes for the window in front, for keymapper.h. Windows
// keeps a layout for each thread, so ask for the one that gets the keys.
#include "keymapper.h"
#include <windows.h>

namespace flux {
HKL frontLayout() {return GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(),nullptr));}
// Whether a lock key is on. A thread learns about it when it looks for messages.
bool lockOn(int key) {
    MSG message;
    PeekMessageW(&message,nullptr,WM_NULL,WM_NULL,PM_NOREMOVE);
    return GetKeyState(key)&1;
}
std::optional<char32_t> keyMakes(int code,bool shift) {
    const int key=nativeKey(code)&0xff;
    if (nativeKey(code)<0) return std::nullopt;
    const HKL layout=frontLayout();
    BYTE state[256]{};
    if (shift) state[VK_SHIFT]=state[VK_LSHIFT]=0x80;
    if (lockOn(VK_CAPITAL)) state[VK_CAPITAL]=1;
    WCHAR text[8]{};
    // The flag leaves an accent that waits in another program alone.
    const int length=ToUnicodeEx(UINT(key),MapVirtualKeyExW(UINT(key),MAPVK_VK_TO_VSC,layout),state,text,8,1<<2,layout);
    if (length<=0) return char32_t(0);
    const auto scalars=QString::fromWCharArray(text,length).toUcs4();
    return scalars.size()==1?char32_t(scalars[0]):char32_t(0);
}
bool terminalInFront() {
    WCHAR name[64]{};
    const HWND window=GetForegroundWindow();
    if (!window || !GetClassNameW(window,name,64)) return false;
    for (const auto *terminal:{L"ConsoleWindowClass",L"CASCADIA_HOSTING_WINDOW_CLASS",L"mintty",L"PuTTY",L"VirtualConsoleClass"})
        if (!wcscmp(name,terminal)) return true;
    return false;
}
std::optional<bool> textSelected() {return std::nullopt;}
std::optional<bool> editingText() {return std::nullopt;}
}
