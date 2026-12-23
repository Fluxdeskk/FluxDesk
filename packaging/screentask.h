#pragma once
// The scheduled task that starts the virtual screen helper after an
// administrator approved it once. Shared by the helper and the application.
#include <windows.h>
#include <taskschd.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <string>

namespace screentask {
using Microsoft::WRL::ComPtr;
struct Text {
    BSTR value;
    explicit Text(const std::wstring &s):value(SysAllocStringLen(s.data(),UINT(s.size()))) {}
    ~Text() {SysFreeString(value);}
    Text(const Text &)=delete;
    Text &operator=(const Text &)=delete;
    operator BSTR() const {return value;}
};
// Whether this token can act as an administrator right now. Membership is
// denied in the everyday token of an administrator's account under UAC.
inline bool administrator(HANDLE impersonation=nullptr) {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size=sizeof(sid);
    BOOL member=FALSE;
    return CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,sid,&size) &&
           CheckTokenMembership(impersonation,sid,&member) && member;
}
inline constexpr wchar_t name[]=L"FluxDesk virtual screen";

// Only administrators can write here, so a task may safely run it elevated.
inline std::wstring helper() {
    PWSTR base=nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles,0,nullptr,&base)))
        path=std::wstring(base)+L"\\FluxDesk Virtual Screen\\FluxScreen.exe";
    CoTaskMemFree(base);
    return path;
}
inline ComPtr<ITaskFolder> folder() {
    ComPtr<ITaskService> service;
    ComPtr<ITaskFolder> root;
    const VARIANT none{};
    if (FAILED(CoCreateInstance(__uuidof(TaskScheduler),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&service))) ||
        FAILED(service->Connect(none,none,none,none)) || FAILED(service->GetFolder(Text(L"\\"),&root))) return {};
    return root;
}
inline ComPtr<IRegisteredTask> find() {
    ComPtr<IRegisteredTask> task;
    auto root=folder();
    if (root) root->GetTask(Text(name),&task);
    return task;
}
inline bool install(const std::wstring &sid,const std::wstring &exe) {
    auto root=folder();
    if (!root) return false;
    const auto xml=L"<?xml version=\"1.0\"?><Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
        L"<RegistrationInfo><Description>Adds a temporary FluxDesk virtual screen without asking for an administrator each time. "
        L"Remove it in FluxDesk under Settings, Startup and sign-in.</Description></RegistrationInfo>"
        L"<Principals><Principal id=\"User\"><UserId>"+sid+L"</UserId><LogonType>InteractiveToken</LogonType>"
        L"<RunLevel>HighestAvailable</RunLevel></Principal></Principals>"
        L"<Settings><MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy>"
        L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
        L"<AllowHardTerminate>true</AllowHardTerminate><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority></Settings>"
        L"<Actions Context=\"User\"><Exec><Command>\""+exe+L"\"</Command><Arguments>$(Arg0)</Arguments></Exec></Actions></Task>";
    // Administrators own the task. The approving account may read and run it.
    const Text access(L"O:BAG:BAD:(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;"+sid+L")");
    VARIANT none{},security{};
    security.vt=VT_BSTR;security.bstrVal=access;
    ComPtr<IRegisteredTask> task;
    return SUCCEEDED(root->RegisterTask(Text(name),Text(xml),TASK_CREATE_OR_UPDATE,none,none,
                                        TASK_LOGON_INTERACTIVE_TOKEN,security,&task));
}
inline bool uninstall() {
    auto root=folder();
    if (!root) return false;
    const auto result=root->DeleteTask(Text(name),0);
    return SUCCEEDED(result) || result==HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}
}
