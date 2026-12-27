#pragma once
#include <windows.h>
#include <objbase.h>
#include <taskschd.h>
#include <wrl/client.h>
#include <string>

namespace flux {
struct Com {
    const HRESULT result=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
    ~Com() {if (SUCCEEDED(result)) CoUninitialize();}
};
// The elevated helper adds a device and removes it when this lease ends, or
// when this process does.
struct HelperLease {
    HANDLE stop=nullptr,process=nullptr;
    HelperLease()=default;
    HelperLease(const HelperLease &)=delete;
    HelperLease &operator=(const HelperLease &)=delete;
    ~HelperLease() {release();}
    void release() {
        if (stop) {SetEvent(stop);CloseHandle(stop);stop=nullptr;}
        if (process) {CloseHandle(process);process=nullptr;}
    }
};
// Starts a program beside this one as an administrator, but only if it is the
// one this build came with. Windows shows its prompt in front of `owner`.
bool startElevated(const wchar_t *program,const char *hash,const std::wstring &params,HANDLE &process,HWND owner=nullptr);
// Starts it as another account, with the password that Windows checks. It does
// not run before the caller resumes its thread, and `output` is where it
// writes. Until the caller closes `file`, nothing can take the place of the
// program. False with GetLastError, as for the other one.
struct AdminAccount;
bool startAs(const wchar_t *program,const char *hash,const std::wstring &params,const AdminAccount &account,HANDLE output,
             PROCESS_INFORMATION &info,HANDLE &file);
// Has the helper set up the camera for programs here ("camera") or remove it
// ("nocamera"), and waits for it. False, with GetLastError, when it did not
// run. An approval remembered for virtual screens covers it. Needs COM.
bool runCameraHelper(const wchar_t *what,DWORD &code);
// Starts the helper and watches it, whether the task scheduler or an elevation
// prompt ran it. Needs COM and stays on one thread.
class HelperRun {
public:
    // `device` is a word the helper knows. Without `ask`, fails rather than
    // show a prompt. GetLastError tells a cancelled prompt from a missing file.
    bool start(HelperLease &lease,const std::wstring &device,bool ask=true);
    // The device is gone again or never appeared.
    bool finished(DWORD &code);
private:
    Microsoft::WRL::ComPtr<IRegisteredTask> task;
    Microsoft::WRL::ComPtr<IRunningTask> running;
    HANDLE process=nullptr; // Owned by the lease.
};
}
