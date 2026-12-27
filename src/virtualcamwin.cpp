#include "virtualcam.h"
#ifdef Q_OS_WIN
#include "log.h"
#include "virtualscreen.h"
#include "winhelper.h"
#include "../packaging/camera/wire.h"
#include "../packaging/screentask.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>
#include <sddl.h>
#include <versionhelpers.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

// Serves the pictures on a pipe for FluxCamera.dll, and on Windows 11 also
// makes the camera itself, which exists as long as this object does. On Windows
// 10 the camera is listed all the time once it was set up.
namespace flux {
namespace {
using Microsoft::WRL::ComPtr;
bool windows11() {
    static const bool yes=[]{
        // The version that Windows really has, whatever the manifest says.
        using Version=LONG(WINAPI *)(OSVERSIONINFOW *);
        const auto ask=reinterpret_cast<Version>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"RtlGetVersion")));
        OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize=sizeof(info);
        return ask && !ask(&info) && info.dwBuildNumber>=camerawire::firstWindows11;
    }();
    return yes;
}
// This account, the camera service, administrators and the system. When the
// service runs FluxDesk, also whoever is signed in.
bool access(SECURITY_ATTRIBUTES &security) {
    HANDLE token=nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    BYTE user[SECURITY_MAX_SID_SIZE+sizeof(TOKEN_USER)]{};
    DWORD size=0;
    LPWSTR sid=nullptr;
    const bool known=GetTokenInformation(token,TokenUser,user,sizeof(user),&size) &&
                     ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user)->User.Sid,&sid);
    CloseHandle(token);
    if (!known) return false;
    // Reading and writing without the right to make another pipe of this name.
    // S-1-5-33 is for services that may only write where they are named.
    std::wstring text=L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12019b;;;LS)(A;;0x12019b;;;S-1-5-33)(A;;GA;;;"+std::wstring(sid)+L")";
    if (!wcscmp(sid,L"S-1-5-18")) text+=L"(A;;0x12019b;;;IU)";
    LocalFree(sid);
    security={sizeof(security),nullptr,FALSE};
    return ConvertStringSecurityDescriptorToSecurityDescriptorW(text.c_str(),SDDL_REVISION_1,&security.lpSecurityDescriptor,nullptr);
}
class WindowsCamera final : public VirtualCamera {
public:
    ~WindowsCamera() override {
        if (camera) {camera->Remove();camera.Reset();}
        if (started) MFShutdown();
        if (stop) SetEvent(stop);
        if (door.joinable()) door.join();
        for (auto &c:clients) c.join();
        if (stop) CloseHandle(stop);
        if (news) CloseHandle(news);
        if (security.lpSecurityDescriptor) LocalFree(security.lpSecurityDescriptor);
        if (joined) CoUninitialize();
    }
    bool begin(QString *why) {
        joined=SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED));
        stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        news=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        latest.resize(camerawire::pictureBytes);
        if (!stop || !news || !access(security)) {*why=Log::systemError(GetLastError());return false;}
        // The first one makes sure that no other program serves these pictures.
        const auto first=makeDoor(true);
        if (first==INVALID_HANDLE_VALUE) {
            *why=GetLastError()==ERROR_ACCESS_DENIED?QString("another account here already uses it"):Log::systemError(GetLastError());
            return false;
        }
        door=std::thread([this,first]{answer(first);});
        return !windows11() || makeCamera(why);
    }
    bool inUse() override {return watching>0;}
    bool broken() const override {return failed;}
    void show(const QImage &picture) override {
        if (picture.size()!=QSize(camerawire::width,camerawire::height)) return;
        std::lock_guard lock(guard);
        camerapixels::nv12(picture,latest.data());
        ++number;
        SetEvent(news);
    }
private:
    bool makeCamera(QString *why) {
        const auto library=LoadLibraryExW(L"mfsensorgroup.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto create=library?reinterpret_cast<decltype(&MFCreateVirtualCamera)>(reinterpret_cast<void *>(GetProcAddress(library,"MFCreateVirtualCamera"))):nullptr;
        if (!create) {*why="this version of Windows has no virtual cameras";return false;}
        auto result=MFStartup(MF_VERSION,MFSTARTUP_LITE);
        if (FAILED(result)) {*why=Log::systemError(result);return false;}
        started=true;
        // Started by the service, this runs as the system, and the camera is for whoever signs in.
        const bool everyone=screentask::administrator();
        const auto name=label().toStdWString();
        result=create(MFVirtualCameraType_SoftwareCameraSource,MFVirtualCameraLifetime_Session,
                      everyone?MFVirtualCameraAccess_AllUsers:MFVirtualCameraAccess_CurrentUser,
                      name.c_str(),camerawire::sourceText,nullptr,0,&camera);
        if (SUCCEEDED(result)) result=camera->Start(nullptr);
        if (SUCCEEDED(result)) return true;
        camera.Reset();
        *why=result==E_ACCESSDENIED?QString("Windows does not let apps use cameras here. Allow it in Windows Settings, Privacy & security, Camera"):
                                    Log::systemError(result);
        return false;
    }
    HANDLE makeDoor(bool first) {
        return CreateNamedPipeW(camerawire::pipe,PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED|(first?FILE_FLAG_FIRST_PIPE_INSTANCE:0),
                                PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,PIPE_UNLIMITED_INSTANCES,
                                camerawire::pictureBytes,4096,0,&security);
    }
    // Lets one program after the other in, each with a thread of its own.
    void answer(HANDLE pipe) {
        const HANDLE event=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        while (event && pipe!=INVALID_HANDLE_VALUE) {
            OVERLAPPED o{};
            o.hEvent=event;
            bool came=ConnectNamedPipe(pipe,&o) || GetLastError()==ERROR_PIPE_CONNECTED;
            if (!came && GetLastError()==ERROR_IO_PENDING) {
                const HANDLE either[]{event,stop};
                DWORD none=0;
                if (WaitForMultipleObjects(2,either,FALSE,INFINITE)!=WAIT_OBJECT_0) CancelIoEx(pipe,&o);
                came=GetOverlappedResult(pipe,&o,&none,TRUE);
            }
            if (WaitForSingleObject(stop,0)!=WAIT_TIMEOUT) break;
            const auto next=makeDoor(false);
            if (came && watching<16) {
                ++watching;
                // Those that left are only collected at the end. Each is a handle and no more.
                clients.emplace_back([this,pipe]{serve(pipe);CloseHandle(pipe);--watching;});
            } else CloseHandle(pipe);
            pipe=next;
            if (!came && WaitForSingleObject(stop,50)!=WAIT_TIMEOUT) break;
        }
        if (pipe!=INVALID_HANDLE_VALUE) CloseHandle(pipe);
        if (event) CloseHandle(event);
        if (WaitForSingleObject(stop,0)==WAIT_TIMEOUT) failed=true;
    }
    bool transfer(HANDLE pipe,HANDLE event,void *data,DWORD size,bool write) {
        for (auto *at=static_cast<BYTE *>(data);size;) {
            OVERLAPPED o{};
            o.hEvent=event;
            DWORD done=0;
            const BOOL now=write?WriteFile(pipe,at,size,nullptr,&o):ReadFile(pipe,at,size,nullptr,&o);
            if (!now && GetLastError()!=ERROR_IO_PENDING) return false;
            const HANDLE either[]{event,stop};
            const bool came=WaitForMultipleObjects(2,either,FALSE,INFINITE)==WAIT_OBJECT_0;
            if (!came) CancelIoEx(pipe,&o);
            if (!GetOverlappedResult(pipe,&o,&done,TRUE) || !came || !done) return false;
            at+=done;size-=done;
        }
        return true;
    }
    void serve(HANDLE pipe) {
        const HANDLE event=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        std::vector<uchar> picture(camerawire::pictureBytes);
        quint64 sent=0;
        char ask=0;
        while (event && transfer(pipe,event,&ask,1,false) && ask==camerawire::ask) {
            camerawire::Answer head{camerawire::magic,0,0};
            for (int turn=0;turn<2 && !head.bytes;++turn) {
                {
                    std::lock_guard lock(guard);
                    if (number!=sent) {head.bytes=camerawire::pictureBytes;head.number=sent=number;picture=latest;}
                    else ResetEvent(news);
                }
                // Wait a little for the next one. Without it, say that there is no news.
                const HANDLE either[]{stop,news};
                if (!head.bytes && !turn && WaitForMultipleObjects(2,either,FALSE,100)==WAIT_OBJECT_0) break;
            }
            if (!transfer(pipe,event,&head,sizeof(head),true) ||
                (head.bytes && !transfer(pipe,event,picture.data(),head.bytes,true))) break;
        }
        if (event) CloseHandle(event);
    }
    SECURITY_ATTRIBUTES security{};
    HANDLE stop=nullptr,news=nullptr;
    std::mutex guard;
    std::vector<uchar> latest;
    quint64 number=0;
    std::atomic<int> watching{0};
    std::atomic_bool failed{false};
    std::thread door;
    std::vector<std::thread> clients;   // Only the door's thread adds to it.
    ComPtr<IMFVirtualCamera> camera;
    bool started=false,joined=false;
};
// Whether the file is still there. Security software may have taken it.
bool present() {
    const auto key=std::wstring(L"SOFTWARE\\Classes\\CLSID\\")+(windows11()?camerawire::sourceText:camerawire::filterText)+L"\\InprocServer32";
    wchar_t path[MAX_PATH]{};
    DWORD size=sizeof(path);
    return !RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),nullptr,RRF_RT_REG_SZ|RRF_SUBKEY_WOW6464KEY,nullptr,path,&size) &&
           GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES;
}
// What an administrator set up: the version, and which of the two cameras.
bool registered() {
    DWORD version=0,size=sizeof(version),kind=0,kindSize=sizeof(kind);
    return !RegGetValueW(HKEY_LOCAL_MACHINE,camerawire::registry,L"Version",RRF_RT_REG_DWORD|RRF_SUBKEY_WOW6464KEY,nullptr,&version,&size) &&
           !RegGetValueW(HKEY_LOCAL_MACHINE,camerawire::registry,L"Windows11",RRF_RT_REG_DWORD|RRF_SUBKEY_WOW6464KEY,nullptr,&kind,&kindSize) &&
           version>=camerawire::version && bool(kind)==windows11() && present();
}
bool change(const wchar_t *what,QString *why) {
    const Com com;
    DWORD code=1;
    if (!runCameraHelper(what,code)) {
        *why=GetLastError()==ERROR_CANCELLED?QString("the administrator prompt was declined"):Log::systemError(GetLastError());
        return false;
    }
    if (code) *why=QString("FluxScreen.exe ended with code %1").arg(code);
    return !code;
}
}
namespace systemcamera {
bool possible() {return true;}
VirtualCamera::Setup setup(QString *) {return registered()?VirtualCamera::Setup::Done:VirtualCamera::Setup::Needed;}
bool complete() {return registered();}
bool setUp(QString *why) {
    QString reason;
    const bool ok=change(L"camera",&reason) && registered();
    if (!ok && reason.isEmpty()) reason="FluxScreen.exe did not finish it";
    if (ok) qCInfo(lcVideo)<<"The camera for programs on this PC is set up.";
    else if (why) *why=reason;
    return ok;
}
bool tearDown(QString *why) {
    QString reason;
    const bool ok=change(L"nocamera",&reason) && !registered();
    if (!ok && reason.isEmpty()) reason="FluxScreen.exe did not finish it";
    if (!ok && why) *why=reason;
    return ok;
}
std::unique_ptr<VirtualCamera> open(QString *why) {
    QString reason;
    auto camera=std::make_unique<WindowsCamera>();
    if (camera->begin(&reason)) return camera;
    if (why) *why=reason;
    return {};
}
}
}
#endif
