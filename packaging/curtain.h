#pragma once
// Covers the displays of this computer while someone works on it from afar,
// and ignores its own keyboard, mouse and touch screen. Capture does not see
// the cover, and input that FluxDesk injects passes through it.
//
// The service starts this with the right to stay above the taskbar, the Start
// menu and notifications. Windows gives that right to no ordinary program.
#include <windows.h>
#include <wtsapi32.h>
#include <algorithm>
#include <string>
#include <vector>

namespace curtain {
constexpr DWORD holdToEnd=3000; // Escape, in milliseconds.
inline std::wstring who;
inline std::vector<HWND> sheets;
inline std::vector<RECT> covered;
inline ULONGLONG escape=0;
// Keys and buttons someone here held down when the cover went up. Let them go.
inline bool heldKeys[256]{};
inline bool ended=false;
// Everybody sees the displays. Only the input here is ignored, and a notice says so.
inline bool clear=false;

inline std::wstring desktopName(HDESK desktop) {
    wchar_t name[64]{};
    DWORD size=0;
    return desktop && GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name)-sizeof(wchar_t),&size) ? name : L"";
}
// Whether people still see the desktop this process belongs to.
inline bool onScreen() {
    auto input=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    const bool same=input && desktopName(input)==desktopName(GetThreadDesktop(GetCurrentThreadId()));
    if (input) CloseDesktop(input);
    return same;
}
inline void paintNotice(HWND window,HDC dc,RECT area) {
    auto back=CreateSolidBrush(RGB(17,19,23));
    FillRect(dc,&area,back);DeleteObject(back);
    SetBkMode(dc,TRANSPARENT);
    const auto held=escape ? GetTickCount64()-escape : 0;
    const std::wstring lines[]{(who.empty()?std::wstring(L"Someone"):who)+L" uses this computer from another device. The keyboard and mouse here are blocked.",
        held ? L"Keep holding. They work again in "+std::to_wstring((holdToEnd-std::min(held,ULONGLONG(holdToEnd)))/1000+1)+L"."
             : std::wstring(L"To use them again, hold Esc for three seconds.")};
    const auto dp=[window](int n){return MulDiv(n,int(GetDpiForWindow(window)),96);};
    for (int i=0;i<2;++i) {
        auto font=CreateFontW(-dp(14),0,0,0,i?400:600,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        auto old=SelectObject(dc,font);
        SetTextColor(dc,i?RGB(178,185,196):RGB(255,255,255));
        RECT row{dp(16),dp(9+i*22),area.right-dp(16),dp(31+i*22)};
        DrawTextW(dc,lines[i].c_str(),int(lines[i].size()),&row,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
        SelectObject(dc,old);DeleteObject(font);
    }
}
inline void paint(HWND window) {
    PAINTSTRUCT state;
    auto dc=BeginPaint(window,&state);
    RECT area;
    GetClientRect(window,&area);
    if (clear) {
        paintNotice(window,dc,area);
        EndPaint(window,&state);
        return;
    }
    FillRect(dc,&area,HBRUSH(GetStockObject(BLACK_BRUSH)));
    SetBkMode(dc,TRANSPARENT);
    const int unit=MulDiv(16,int(GetDpiForWindow(window)),96);
    const auto held=escape ? GetTickCount64()-escape : 0;
    struct Line {std::wstring text;int size,weight;COLORREF color;};
    const Line lines[]{
        {L"FluxDesk  \u00b7  Made by TLK Industries",unit,600,RGB(34,211,238)},
        {L"This computer is in use from another device",unit*3/2,600,RGB(235,238,242)},
        {who.empty() ? L"" : who+L" is connected.",unit,400,RGB(150,158,170)},
        {held ? L"Keep holding. The session ends in "+std::to_wstring((holdToEnd-std::min(held,ULONGLONG(holdToEnd)))/1000+1)+L"."
              : L"To end the session and lock Windows, hold Esc for three seconds.",unit,400,RGB(150,158,170)}
    };
    // Move a little every minute, so that nothing burns into the panel.
    const int drift=int(GetTickCount64()/60000%5-2)*unit;
    int y=(area.bottom-unit*9)/2+drift;
    for (const auto &line:lines) {
        auto font=CreateFontW(-line.size,0,0,0,line.weight,0,0,0,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Segoe UI");
        auto old=SelectObject(dc,font);
        SetTextColor(dc,line.color);
        RECT row{drift,y,area.right+drift,y+line.size*2};
        DrawTextW(dc,line.text.c_str(),int(line.text.size()),&row,DT_CENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
        SelectObject(dc,old);DeleteObject(font);
        y+=line.size*2+unit/2;
    }
    EndPaint(window,&state);
}
inline LRESULT CALLBACK receive(HWND window,UINT message,WPARAM w,LPARAM l) {
    switch (message) {
    case WM_PAINT: paint(window);return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    // Fingers on the screen here end up in this window and go no further.
    case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP: return 0;
    }
    return DefWindowProcW(window,message,w,l);
}
inline LRESULT CALLBACK keyboard(int code,WPARAM w,LPARAM l) {
    if (code!=HC_ACTION) return CallNextHookEx(nullptr,code,w,l);
    const auto &key=*reinterpret_cast<KBDLLHOOKSTRUCT *>(l);
    if (key.flags&LLKHF_INJECTED) return CallNextHookEx(nullptr,code,w,l);
    const bool up=key.flags&LLKHF_UP;
    if (key.vkCode==VK_ESCAPE) {
        if (up) escape=0;
        else if (!escape) escape=GetTickCount64();
    }
    if (up && key.vkCode<256 && heldKeys[key.vkCode]) {
        heldKeys[key.vkCode]=false;
        return CallNextHookEx(nullptr,code,w,l);
    }
    return 1;
}
inline LRESULT CALLBACK mouse(int code,WPARAM w,LPARAM l) {
    if (code!=HC_ACTION) return CallNextHookEx(nullptr,code,w,l);
    const auto &event=*reinterpret_cast<MSLLHOOKSTRUCT *>(l);
    // Windows makes mouse events out of a pen's, also of the one that
    // FluxDesk injects, and marks them like this.
    const bool pen=(event.dwExtraInfo&0xffffff00)==0xff515700;
    if (pen || (event.flags&LLMHF_INJECTED)) return CallNextHookEx(nullptr,code,w,l);
    const int button=w==WM_LBUTTONUP ? VK_LBUTTON : w==WM_RBUTTONUP ? VK_RBUTTON : w==WM_MBUTTONUP ? VK_MBUTTON : 0;
    if (button && heldKeys[button]) {
        heldKeys[button]=false;
        return CallNextHookEx(nullptr,code,w,l);
    }
    return 1;
}
inline std::vector<RECT> monitors() {
    std::vector<RECT> list;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR,HDC,LPRECT area,LPARAM to)->BOOL {
        reinterpret_cast<std::vector<RECT> *>(to)->push_back(*area);return TRUE;
    },reinterpret_cast<LPARAM>(&list));
    return list;
}
// False if Windows cannot keep a window out of what is captured.
inline bool cover() {
    const auto areas=monitors();
    std::vector<HWND> next;
    bool ok=!areas.empty();
    for (auto r:areas) {
        if (clear) { // At the top, in the middle.
            const int width=std::min<int>(MulDiv(660,int(GetDpiForSystem()),96),r.right-r.left-32),height=MulDiv(62,int(GetDpiForSystem()),96);
            r.left+=(r.right-r.left-width)/2;r.right=r.left+width;r.top+=10;r.bottom=r.top+height;
        }
        auto window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,
            L"FluxDeskCurtain",L"FluxDesk privacy mode",WS_POPUP,r.left,r.top,r.right-r.left,r.bottom-r.top,
            nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if (!window) {ok=false;break;}
        next.push_back(window);
        SetLayeredWindowAttributes(window,0,255,LWA_ALPHA);
        if (!SetWindowDisplayAffinity(window,0x11 /* WDA_EXCLUDEFROMCAPTURE */)) {ok=false;break;}
        ShowWindow(window,SW_SHOWNOACTIVATE);
        UpdateWindow(window);
    }
    // The old sheets stay until all the new ones are up, or if one of them fails.
    if (ok) {std::swap(sheets,next);covered=areas;}
    for (auto window:next) DestroyWindow(window);
    return ok;
}
inline bool same(const std::vector<RECT> &a,const std::vector<RECT> &b) {
    if (a.size()!=b.size()) return false;
    for (size_t i=0;i<a.size();++i) if (!EqualRect(&a[i],&b[i])) return false;
    return true;
}
inline void lock() {
    // Nobody may look at what the other person leaves open.
    if (!LockWorkStation()) WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE,WTS_CURRENT_SESSION,FALSE);
    for (int i=0;i<60 && onScreen();++i) {
        MSG m;
        while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&m);
        Sleep(50);
    }
}
// `parent` asked for the cover. `events` are its wish to lift it, to lock
// Windows first, our answers that the cover is up and that someone here ended
// it, and whether the viewer has a pen near. Returns what to exit with.
enum {Lift,Lock,Up,Ended,Pen};
inline int run(HANDLE parent,const HANDLE (&events)[5],const std::wstring &name,bool onlyInput=false) {
    who=name;clear=onlyInput;
    OSVERSIONINFOW version{sizeof(version)};
    using Version=LONG(WINAPI *)(OSVERSIONINFOW *);
    if (auto get=reinterpret_cast<Version>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"RtlGetVersion"))) get(&version);
    if (version.dwBuildNumber<19041) return 10; // It would be black on the other side too.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW type{};
    type.lpfnWndProc=&receive;type.hInstance=GetModuleHandleW(nullptr);type.lpszClassName=L"FluxDeskCurtain";
    type.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512 /* IDC_ARROW */));
    RegisterClassW(&type);
    for (int k=1;k<256;++k) heldKeys[k]=GetAsyncKeyState(k)&0x8000;
    const bool signIn=desktopName(GetThreadDesktop(GetCurrentThreadId()))!=L"Default";
    // Windows drops a hook that answers late.
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_TIME_CRITICAL);
    auto keys=SetWindowsHookExW(WH_KEYBOARD_LL,&keyboard,GetModuleHandleW(nullptr),0);
    auto mice=SetWindowsHookExW(WH_MOUSE_LL,&mouse,GetModuleHandleW(nullptr),0);
    if (!keys || !mice || !cover()) return 11;
    // Send every touch and pen to the cover. Needs the right to stay on top.
    // It would take the pen that FluxDesk injects for the viewer as well.
    bool holdingPen=false;
    const auto redirect=[&]{
        const bool viewer=WaitForSingleObject(events[Pen],0)==WAIT_OBJECT_0;
        if (viewer!=holdingPen) return;
        holdingPen=!viewer;
        if (holdingPen) RegisterPointerInputTarget(sheets.front(),PT_PEN);
        else UnregisterPointerInputTarget(sheets.front(),PT_PEN);
    };
    RegisterPointerInputTarget(sheets.front(),PT_TOUCH);
    redirect();
    SetEvent(events[Up]);
    const HANDLE waits[]{parent,events[Lock],events[Lift]}; // Locking wins if both are set.
    auto shown=escape;
    auto drawn=GetTickCount64();
    for (;;) {
        const auto which=MsgWaitForMultipleObjectsEx(3,waits,40,QS_ALLINPUT,0);
        MSG m;
        while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {TranslateMessage(&m);DispatchMessageW(&m);}
        if (which==WAIT_OBJECT_0+2) break;
        ended=escape && GetTickCount64()-escape>=holdToEnd;
        if (ended) SetEvent(events[Ended]);
        if (ended || which==WAIT_OBJECT_0 || which==WAIT_OBJECT_0+1) {
            // The other cover, on the ordinary desktop, locks if this one is
            // in front of the sign-in or security screen.
            if (!signIn && !clear) lock();
            break;
        }
        redirect();
        // Another program may have come to the front, or a display changed.
        for (auto window:sheets)
            SetWindowPos(window,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOSENDCHANGING|SWP_SHOWWINDOW);
        if (!same(covered,monitors())) {
            if (cover()) {holdingPen=false;RegisterPointerInputTarget(sheets.front(),PT_TOUCH);redirect();}
        }
        const auto now=GetTickCount64();
        if (escape!=shown || (escape && now-drawn>200) || now-drawn>60000) {
            shown=escape;drawn=now;
            for (auto window:sheets) InvalidateRect(window,nullptr,FALSE);
        }
    }
    UnhookWindowsHookEx(keys);UnhookWindowsHookEx(mice);
    for (auto window:sheets) DestroyWindow(window);
    return 0;
}
}
