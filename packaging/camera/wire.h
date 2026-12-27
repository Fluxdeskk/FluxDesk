#pragma once
// How pictures get from FluxDesk into the programs that use its camera on
// Windows. FluxDesk serves a named pipe. FluxCamera.dll, loaded by Windows'
// camera service or by a program, connects to it while someone takes pictures,
// asks for one after the other and gets the newest each time. A pipe needs no
// special right to reach the camera service, unlike shared global memory.
#include <windows.h>
#include <guiddef.h>

namespace camerawire {
constexpr int width=1280,height=720,rate=30;
constexpr DWORD pictureBytes=width*height*3/2;   // NV12.
inline constexpr wchar_t pipe[]=L"\\\\.\\pipe\\FluxDesk.Camera";
constexpr char ask='F';
// The answer, followed by `bytes` of picture. None if it would be the same one again.
struct Answer {
    DWORD magic,bytes;
    ULONGLONG number;
};
constexpr DWORD magic=0x434d4146;                // "FAMC"
// Media Foundation (Windows 11) and DirectShow (Windows 10).
inline constexpr GUID source={0x7a1f3c52,0x5d0e,0x4b7b,{0x9c,0x31,0x2e,0x8d,0x60,0x4f,0xb1,0x17}};
inline constexpr GUID filter={0x7a1f3c53,0x5d0e,0x4b7b,{0x9c,0x31,0x2e,0x8d,0x60,0x4f,0xb1,0x17}};
inline constexpr wchar_t sourceText[]=L"{7A1F3C52-5D0E-4B7B-9C31-2E8D604FB117}";
inline constexpr wchar_t filterText[]=L"{7A1F3C53-5D0E-4B7B-9C31-2E8D604FB117}";
// What an administrator set up, under HKLM. Raise the version when the DLL has
// to be replaced for the app to work with it.
inline constexpr wchar_t registry[]=L"SOFTWARE\\FluxDesk\\Camera";
constexpr DWORD version=1;
constexpr DWORD firstWindows11=22000;
}
