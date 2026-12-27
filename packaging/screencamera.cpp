// The part of FluxScreen that sets up "FluxDesk Camera" for the programs of this
// PC: it copies FluxCamera.dll, which this program carries, into Program Files
// and registers it. It takes nothing from whoever starts it.
#include "screencamera.h"
#include "camera/wire.h"
#include <windows.h>
#include <shlobj.h>
#include <objbase.h>
#include <dshow.h>
#include <wrl/client.h>
#include <string>

#ifndef FLUX_CAMERA_NAME
#define FLUX_CAMERA_NAME L"FluxDesk Camera"
#endif
namespace {
using Microsoft::WRL::ComPtr;
constexpr int resource=121;
std::wstring folder() {
    PWSTR base=nullptr;
    std::wstring path;
    // Only administrators can write there, and Windows' camera service can read it.
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles,0,nullptr,&base))) path=std::wstring(base)+L"\\FluxDesk Camera";
    CoTaskMemFree(base);
    return path;
}
bool windows11() {
    using Version=LONG(WINAPI *)(OSVERSIONINFOW *);
    const auto ask=reinterpret_cast<Version>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"RtlGetVersion")));
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize=sizeof(info);
    return ask && !ask(&info) && info.dwBuildNumber>=camerawire::firstWindows11;
}
bool text(const std::wstring &key,const wchar_t *name,const std::wstring &value) {
    HKEY at=nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,key.c_str(),0,nullptr,0,KEY_WRITE|KEY_WOW64_64KEY,nullptr,&at,nullptr)) return false;
    const bool ok=!RegSetValueExW(at,name,0,REG_SZ,reinterpret_cast<const BYTE *>(value.c_str()),DWORD((value.size()+1)*sizeof(wchar_t)));
    RegCloseKey(at);
    return ok;
}
bool number(const wchar_t *name,DWORD value) {
    HKEY at=nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,camerawire::registry,0,nullptr,0,KEY_WRITE|KEY_WOW64_64KEY,nullptr,&at,nullptr)) return false;
    const bool ok=!RegSetValueExW(at,name,0,REG_DWORD,reinterpret_cast<const BYTE *>(&value),sizeof(value));
    RegCloseKey(at);
    return ok;
}
bool removeKey(const std::wstring &key) {
    HKEY root=nullptr;
    const auto cut=key.rfind(L'\\');
    const auto opened=RegOpenKeyExW(HKEY_LOCAL_MACHINE,key.substr(0,cut).c_str(),0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,&root);
    if (opened) return opened==ERROR_FILE_NOT_FOUND;
    const auto result=RegDeleteTreeW(root,key.substr(cut+1).c_str());
    RegCloseKey(root);
    return !result || result==ERROR_FILE_NOT_FOUND;
}
std::wstring classKey(const wchar_t *id) {return std::wstring(L"SOFTWARE\\Classes\\CLSID\\")+id;}
bool registerClass(const wchar_t *id,const std::wstring &dll) {
    const auto key=classKey(id);
    return text(key,nullptr,FLUX_CAMERA_NAME) && text(key+L"\\InprocServer32",nullptr,dll) && text(key+L"\\InprocServer32",L"ThreadingModel",L"Both");
}
// Windows 10 lists the filter among its cameras from then on.
bool listFilter(bool on) {
    ComPtr<IFilterMapper2> mapper;
    if (FAILED(CoCreateInstance(CLSID_FilterMapper2,nullptr,CLSCTX_INPROC_SERVER,IID_IFilterMapper2,reinterpret_cast<void **>(mapper.GetAddressOf()))))
        return !on;
    // Without this first, a second registration would leave two of them.
    const auto gone=mapper->UnregisterFilter(&CLSID_VideoInputDeviceCategory,nullptr,camerawire::filter);
    if (!on) return SUCCEEDED(gone) || gone==HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    static const REGPINTYPES types{&MEDIATYPE_Video,&MEDIASUBTYPE_NULL};
    wchar_t pinName[]=L"Capture";
    REGFILTERPINS pin{};
    pin.strName=pinName;pin.bOutput=TRUE;pin.nMediaTypes=1;pin.lpMediaType=&types;
    REGFILTER2 filter{};
    filter.dwVersion=1;filter.dwMerit=MERIT_DO_NOT_USE;filter.cPins=1;filter.rgPins=&pin;
    return SUCCEEDED(mapper->RegisterFilter(camerawire::filter,FLUX_CAMERA_NAME,nullptr,&CLSID_VideoInputDeviceCategory,nullptr,&filter));
}
// Programs may still have an earlier copy loaded. Those go with the next restart.
void removeCopies(const std::wstring &keep) {
    const auto dir=folder();
    if (dir.empty()) return;
    WIN32_FIND_DATAW found{};
    const auto list=FindFirstFileW((dir+L"\\FluxCamera-*.dll").c_str(),&found);
    if (list==INVALID_HANDLE_VALUE) return;
    do {
        const auto path=dir+L"\\"+found.cFileName;
        if (path!=keep && !DeleteFileW(path.c_str())) MoveFileExW(path.c_str(),nullptr,MOVEFILE_DELAY_UNTIL_REBOOT);
    } while (FindNextFileW(list,&found));
    FindClose(list);
}
}
namespace {
// Two setups at once would remove each other's files.
struct Turn {
    HANDLE file=INVALID_HANDLE_VALUE;
    explicit Turn(const std::wstring &dir) {
        for (int i=0;i<300 && file==INVALID_HANDLE_VALUE;++i) {
            file=CreateFileW((dir+L"\\setup.lock").c_str(),GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_FLAG_DELETE_ON_CLOSE,nullptr);
            if (file==INVALID_HANDLE_VALUE) {
                if (GetLastError()==ERROR_PATH_NOT_FOUND) return;   // Nothing to protect yet.
                Sleep(100);
            }
        }
    }
    ~Turn() {if (file!=INVALID_HANDLE_VALUE) CloseHandle(file);}
};
bool clear() {
    bool ok=listFilter(false);
    for (const auto *id:{camerawire::sourceText,camerawire::filterText}) ok=removeKey(classKey(id)) && ok;
    ok=removeKey(camerawire::registry) && ok;
    removeCopies({});
    return ok;
}
}
bool installCamera() {
    const auto dir=folder();
    if (dir.empty()) return false;
    const auto made=SHCreateDirectoryExW(nullptr,dir.c_str(),nullptr);
    if (made!=ERROR_SUCCESS && made!=ERROR_ALREADY_EXISTS && made!=ERROR_FILE_EXISTS) return false;
    const Turn turn(dir);
    if (turn.file==INVALID_HANDLE_VALUE) return false;
    // A new name each time, because a file that a program uses cannot be replaced.
    GUID id{};
    wchar_t name[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id,name,40)) return false;
    const auto dll=dir+L"\\FluxCamera-"+std::wstring(name+1,8)+L".dll";
    const bool eleven=windows11();
    // What was set up before goes on working if this fails.
    if (!unpackResource(resource,dll)) {DeleteFileW(dll.c_str());return false;}
    const bool ok=registerClass(camerawire::sourceText,dll) && registerClass(camerawire::filterText,dll) &&
                  listFilter(!eleven) && number(L"Windows11",eleven) && number(L"Version",camerawire::version);
    if (ok) removeCopies(dll);
    else clear();
    return ok;
}
bool removeCamera() {
    const auto dir=folder();
    bool ok=false;
    {
        const Turn turn(dir);
        ok=clear();
    }
    if (!dir.empty() && !RemoveDirectoryW(dir.c_str())) MoveFileExW(dir.c_str(),nullptr,MOVEFILE_DELAY_UNTIL_REBOOT);
    return ok;
}
