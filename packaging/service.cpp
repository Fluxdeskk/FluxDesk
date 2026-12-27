// The part of FluxDesk that Windows starts by itself. It keeps one FluxDesk
// process on whichever screen people would see at this computer, also before
// anyone signs in, and starts it again after a restart, a sign-out, a change of
// user or a crash. Everything here that needs an administrator takes a process
// number and a random token, and nothing a viewer could choose.
//   FluxService                          Started by Windows.
//   FluxService install <pid> <token>    Copy this version and set it up.
//   FluxService update <pid> <token>     Replace its settings.
//   FluxService remove                   Take everything away again.
//   FluxService curtain <pid> <token> [name]  Cover the displays for that process.
#include "servicelink.h"
#include "curtain.h"
#include <winsvc.h>
#include <wincrypt.h>
#include <dpapi.h>
#include <netfw.h>
#include <sddl.h>
#include <userenv.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

// A branded build (packaging/brand.py) renames the program the service starts.
#ifndef FLUX_PROGRAM
#define FLUX_PROGRAM L"FluxDesk.exe"
#endif

using Microsoft::WRL::ComPtr;
namespace {
using fluxservice::folder;
struct Handle {
    HANDLE value=nullptr;
    Handle(HANDLE h=nullptr):value(h==INVALID_HANDLE_VALUE?nullptr:h) {}
    Handle(const Handle &)=delete;
    Handle &operator=(const Handle &)=delete;
    ~Handle() {if (value) CloseHandle(value);}
    operator HANDLE() const {return value;}
    HANDLE *operator&() {return &value;}
};
struct Bstr {
    BSTR value;
    explicit Bstr(const std::wstring &s):value(SysAllocStringLen(s.data(),UINT(s.size()))) {}
    ~Bstr() {SysFreeString(value);}
    operator BSTR() const {return value;}
};

// ---------------------------------------------------------------- settings
constexpr wchar_t systemOnly[]=L"D:P(A;CI;KA;;;SY)(A;CI;KA;;;BA)";
bool set(HKEY key,const wchar_t *name,DWORD type,const void *data,DWORD size) {
    return RegSetValueExW(key,name,0,type,static_cast<const BYTE *>(data),size)==ERROR_SUCCESS;
}
// A copy of the registry on another computer must not hold usable keys.
bool seal(HKEY key,const wchar_t *name,const BYTE *data,DWORD size) {
    DATA_BLOB plain{size,const_cast<BYTE *>(data)},result{};
    if (!CryptProtectData(&plain,L"FluxDesk unattended access",nullptr,nullptr,nullptr,
                          CRYPTPROTECT_LOCAL_MACHINE|CRYPTPROTECT_UI_FORBIDDEN,&result)) return false;
    const bool ok=set(key,name,REG_BINARY,result.pbData,result.cbData);
    LocalFree(result.pbData);
    return ok;
}
// Leaves a saved device only what is in `keep`.
bool restrict(HKEY devices,const wchar_t *name,WORD keep) {
    BYTE data[8192];
    DWORD size=sizeof(data),type=0;
    if (RegQueryValueExW(devices,name,nullptr,&type,data,&size)!=ERROR_SUCCESS || type!=REG_BINARY) return false;
    DATA_BLOB sealed{size,data},plain{};
    if (!CryptUnprotectData(&sealed,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain)) return false;
    fluxservice::Grant grant{};
    bool ok=plain.cbData>=sizeof(grant);
    if (ok) {
        memcpy(&grant,plain.pbData,sizeof(grant));
        ok=grant.version==fluxservice::grantVersion;
        grant.flags&=WORD(keep|fluxservice::ByItself); // How it came in stays true, and the password decides about it.
        memcpy(plain.pbData,&grant,sizeof(grant));
        ok=ok && seal(devices,name,plain.pbData,plain.cbData);
    }
    LocalFree(plain.pbData);
    return ok;
}
HKEY openStore(REGSAM access,const wchar_t *part=L"") {
    HKEY key=nullptr;
    const auto path=std::wstring(fluxservice::store)+(*part?L"\\":L"")+part;
    return RegOpenKeyExW(HKEY_LOCAL_MACHINE,path.c_str(),0,access|KEY_WOW64_64KEY,&key)==ERROR_SUCCESS?key:nullptr;
}
DWORD allowedDevices() {
    DWORD count=0;
    if (auto key=openStore(KEY_QUERY_VALUE,L"Devices")) {
        RegQueryInfoKeyW(key,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,&count,nullptr,nullptr,nullptr,nullptr);
        RegCloseKey(key);
    }
    return count;
}
// Someone who types the address of this computer can come in, or people of a workspace.
bool openToOthers() {
    bool open=false;
    if (auto key=openStore(KEY_QUERY_VALUE)) {
        open=RegQueryValueExW(key,fluxservice::entrance,nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS ||
             RegQueryValueExW(key,fluxservice::teamKey,nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS;
        RegCloseKey(key);
    }
    return open;
}
std::wstring storedText(const wchar_t *name) {
    wchar_t text[512]{};
    DWORD size=sizeof(text);
    return RegGetValueW(HKEY_LOCAL_MACHINE,fluxservice::store,name,RRF_RT_REG_SZ|RRF_SUBKEY_WOW6464KEY,nullptr,text,&size)==ERROR_SUCCESS ? text : L"";
}
std::vector<std::wstring> deviceKeys() {
    std::vector<std::wstring> list;
    auto key=openStore(KEY_QUERY_VALUE,L"Devices");
    if (!key) return list;
    for (DWORD i=0;i<4096;++i) {
        wchar_t name[80]{};
        DWORD size=80;
        if (RegEnumValueW(key,i,name,&size,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS) break;
        list.push_back(name);
    }
    RegCloseKey(key);
    return list;
}
// What a device may do, or nothing for a record that this version can't read.
bool grantOf(HKEY devices,const std::wstring &name,fluxservice::Grant &head,std::vector<BYTE> *grant=nullptr) {
    BYTE data[8192];
    DWORD size=sizeof(data),type=0;
    if (RegQueryValueExW(devices,name.c_str(),nullptr,&type,data,&size)!=ERROR_SUCCESS || type!=REG_BINARY) return false;
    DATA_BLOB sealed{size,data},plain{};
    if (!CryptUnprotectData(&sealed,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain)) return false;
    const bool whole=plain.cbData>=sizeof(head);
    if (whole) memcpy(&head,plain.pbData,sizeof(head));
    const bool yes=whole && head.version==fluxservice::grantVersion;
    if (yes && grant) grant->assign(plain.pbData,plain.pbData+plain.cbData);
    LocalFree(plain.pbData);
    return yes;
}
// Read what the application sends. The pipe has a random name, belongs to the
// process that asked for this and is readable by administrators only.
std::vector<BYTE> received(DWORD parent,const std::wstring &token) {
    std::vector<BYTE> data;
    const auto path=L"\\\\.\\pipe\\FluxDesk.Setup."+token;
    Handle pipe(CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr));
    DWORD owner=0;
    if (!pipe || !GetNamedPipeServerProcessId(pipe,&owner) || owner!=parent) return data;
    // The length comes first.
    DWORD total=0,size=0;
    if (!ReadFile(pipe,&total,sizeof(total),&size,nullptr) || size!=sizeof(total) || !total || total>256*1024) return data;
    data.resize(total);
    for (DWORD done=0;done<total;done+=size)
        if (!ReadFile(pipe,data.data()+done,total-done,&size,nullptr) || !size) return {};
    return data;
}
bool writeStore(const std::vector<BYTE> &data) {
    PSECURITY_DESCRIPTOR access=nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(systemOnly,SDDL_REVISION_1,&access,nullptr)) return false;
    SECURITY_ATTRIBUTES security{sizeof(security),access,FALSE};
    // Start over, so that nothing of an earlier setup or its access remains.
    RegDeleteTreeW(HKEY_LOCAL_MACHINE,fluxservice::store);
    HKEY key=nullptr,devices=nullptr;
    bool ok=RegCreateKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,nullptr,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,&security,&key,nullptr)==ERROR_SUCCESS &&
            RegCreateKeyExW(key,L"Devices",0,nullptr,0,KEY_ALL_ACCESS,&security,&devices,nullptr)==ERROR_SUCCESS;
    LocalFree(access);
    for (size_t at=0;ok && at<data.size();) {
        fluxservice::Record head;
        if (data.size()-at<sizeof(head)) {ok=false;break;}
        memcpy(&head,data.data()+at,sizeof(head));
        at+=sizeof(head);
        if (head.name>400 || head.name%2 || head.value>8192 || data.size()-at<size_t(head.name)+head.value) {ok=false;break;}
        const std::wstring name(reinterpret_cast<const wchar_t *>(data.data()+at),head.name/2);
        const auto *value=data.data()+at+head.name;
        at+=size_t(head.name)+head.value;
        const auto is=[&](std::initializer_list<const wchar_t *> names){
            return std::any_of(names.begin(),names.end(),[&](const wchar_t *n){return name==n;});
        };
        if (is({L"Local",L"Internet"})) ok=head.value==32 && seal(key,name.c_str(),value,32);
        else if (is({L"Mode",L"Fps",L"Mbps",L"Resolution",L"Relays",L"Awake",L"Lend"})) ok=head.value==4 && set(key,name.c_str(),REG_DWORD,value,4);
        else if (is({fluxservice::entrance,fluxservice::teamKey,fluxservice::teamInfo})) ok=head.value && seal(key,name.c_str(),value,head.value);
        else if (is({L"RelayUrl",L"Owner",fluxservice::entranceMark,fluxservice::teamMark})) {
            std::wstring text(reinterpret_cast<const wchar_t *>(value),head.value/2);
            ok=set(key,name.c_str(),REG_SZ,text.c_str(),DWORD((text.size()+1)*2));
        } else if (name.size()==71 && name.compare(0,7,L"Device.")==0 && fluxservice::hex(name.substr(7),64))
            ok=head.value>=sizeof(fluxservice::Grant) && seal(devices,name.c_str()+7,value,head.value);
        else ok=false;
    }
    if (devices) RegCloseKey(devices);
    if (key) RegCloseKey(key);
    if (!ok) RegDeleteTreeW(HKEY_LOCAL_MACHINE,fluxservice::store);
    return ok;
}

// ------------------------------------------------------------------- setup
std::wstring selfPath() {
    wchar_t path[32768]{};
    const auto length=GetModuleFileNameW(nullptr,path,32768);
    return length && length<32768 ? path : L"";
}
bool copyMatching(const std::wstring &from,const std::wstring &to,const wchar_t *pattern) {
    WIN32_FIND_DATAW found{};
    auto search=FindFirstFileW((from+L"\\"+pattern).c_str(),&found);
    if (search==INVALID_HANDLE_VALUE) return false;
    bool ok=true;
    do {
        if (found.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        ok=CopyFileW((from+L"\\"+found.cFileName).c_str(),(to+L"\\"+found.cFileName).c_str(),FALSE);
    } while (ok && FindNextFileW(search,&found));
    FindClose(search);
    return ok;
}
void removeFolder(const std::wstring &path) {
    WIN32_FIND_DATAW found{};
    auto search=FindFirstFileW((path+L"\\*").c_str(),&found);
    if (search!=INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name=found.cFileName;
            if (name==L"." || name==L"..") continue;
            const auto item=path+L"\\"+name;
            if (found.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(item.c_str());
            else if (found.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) removeFolder(item);
            else {SetFileAttributesW(item.c_str(),FILE_ATTRIBUTE_NORMAL);DeleteFileW(item.c_str());}
        } while (FindNextFileW(search,&found));
        FindClose(search);
    }
    RemoveDirectoryW(path.c_str());
}
// The application with the libraries beside it, as in the portable package.
bool copyProgram() {
    const auto self=selfPath();
    const auto from=self.substr(0,self.rfind(L'\\')),to=folder();
    if (to.empty() || !_wcsicmp(from.c_str(),to.c_str())) return false;
    removeFolder(to);
    const auto made=SHCreateDirectoryExW(nullptr,to.c_str(),nullptr);
    if (made!=ERROR_SUCCESS && made!=ERROR_ALREADY_EXISTS) return false;
    for (const wchar_t *file:{FLUX_PROGRAM,L"FluxService.exe",L"FluxScreen.exe",L"*.dll"}) if (!copyMatching(from,to,file)) return false;
    copyMatching(from,to,L"qt.conf");
    for (const wchar_t *part:{L"platforms",L"tls",L"imageformats",L"multimedia"}) {
        CreateDirectoryW((to+L"\\"+part).c_str(),nullptr);
        copyMatching(from+L"\\"+part,to+L"\\"+part,L"*.dll");
    }
    return true;
}
// A build without its libraries would otherwise fail where nobody sees it.
bool runs() {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOOPENFILEERRORBOX);
    auto line=L"\""+folder()+L"\\" FLUX_PROGRAM L"\" --check-runtime";
    const auto path=folder();
    STARTUPINFOW start{};
    start.cb=sizeof(start);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(nullptr,line.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,path.c_str(),&start,&info)) return false;
    const Handle process(info.hProcess),thread(info.hThread);
    DWORD code=1;
    if (WaitForSingleObject(process,30000)!=WAIT_OBJECT_0) {TerminateProcess(process,1);return false;}
    return GetExitCodeProcess(process,&code) && !code;
}
// Let saved devices on private networks reach it without a relay.
bool firewall(bool allow) {
    ComPtr<INetFwPolicy2> policy;
    ComPtr<INetFwRules> rules;
    if (FAILED(CoCreateInstance(__uuidof(NetFwPolicy2),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&policy))) ||
        FAILED(policy->get_Rules(&rules))) return false;
    const Bstr name(fluxservice::title);
    rules->Remove(name);
    if (!allow) return true;
    ComPtr<INetFwRule> rule;
    if (FAILED(CoCreateInstance(__uuidof(NetFwRule),nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&rule)))) return false;
    rule->put_Name(name);
    rule->put_Grouping(Bstr(L"FluxDesk"));
    rule->put_Description(Bstr(L"Direct connections from devices that are allowed in FluxDesk. Every connection proves its saved key."));
    rule->put_ApplicationName(Bstr(folder()+L"\\" FLUX_PROGRAM));
    // UDP for sessions, and TCP for people who come with an address and a password.
    rule->put_Protocol(256); // NET_FW_IP_PROTOCOL_ANY, which some headers lack.
    rule->put_Direction(NET_FW_RULE_DIR_IN);
    rule->put_Action(NET_FW_ACTION_ALLOW);
    rule->put_Profiles(NET_FW_PROFILE2_DOMAIN|NET_FW_PROFILE2_PRIVATE);
    rule->put_Enabled(VARIANT_TRUE);
    return SUCCEEDED(rules->Add(rule.Get()));
}
struct Manager {
    SC_HANDLE value=OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT|SC_MANAGER_CREATE_SERVICE);
    ~Manager() {if (value) CloseServiceHandle(value);}
};
// Waits until Windows has really let go of it.
bool stopService(SC_HANDLE service) {
    SERVICE_STATUS state{};
    ControlService(service,SERVICE_CONTROL_STOP,&state);
    for (int i=0;i<150;++i) {
        if (!QueryServiceStatus(service,&state) || state.dwCurrentState==SERVICE_STOPPED) return true;
        Sleep(100);
    }
    return false;
}
bool startService() {
    Manager manager;
    const auto path=L"\""+folder()+L"\\FluxService.exe\"";
    auto service=OpenServiceW(manager.value,fluxservice::name,SERVICE_ALL_ACCESS);
    if (service) ChangeServiceConfigW(service,SERVICE_WIN32_OWN_PROCESS,SERVICE_AUTO_START,SERVICE_ERROR_NORMAL,path.c_str(),
                                      nullptr,nullptr,nullptr,nullptr,nullptr,fluxservice::title);
    else service=CreateServiceW(manager.value,fluxservice::name,fluxservice::title,SERVICE_ALL_ACCESS,SERVICE_WIN32_OWN_PROCESS,
                                SERVICE_AUTO_START,SERVICE_ERROR_NORMAL,path.c_str(),nullptr,nullptr,nullptr,nullptr,nullptr);
    if (!service) return false;
    wchar_t about[]=L"Lets devices that are allowed in FluxDesk connect before anyone signs in, and covers the displays in privacy mode. "
                    L"Turn it off in FluxDesk under Settings, Startup and sign-in.";
    SERVICE_DESCRIPTIONW description{about};
    ChangeServiceConfig2W(service,SERVICE_CONFIG_DESCRIPTION,&description);
    SC_ACTION again[]{{SC_ACTION_RESTART,2000},{SC_ACTION_RESTART,10000},{SC_ACTION_RESTART,60000}};
    SERVICE_FAILURE_ACTIONSW recover{86400,nullptr,nullptr,3,again};
    ChangeServiceConfig2W(service,SERVICE_CONFIG_FAILURE_ACTIONS,&recover);
    // Time to tell viewers that this computer comes back.
    SERVICE_PRESHUTDOWN_INFO before{6000};
    ChangeServiceConfig2W(service,SERVICE_CONFIG_PRESHUTDOWN_INFO,&before);
    bool running=StartServiceW(service,0,nullptr) || GetLastError()==ERROR_SERVICE_ALREADY_RUNNING;
    for (int i=0;running && i<100;++i) {
        SERVICE_STATUS state{};
        if (!QueryServiceStatus(service,&state) || state.dwCurrentState==SERVICE_STOPPED) running=false;
        if (state.dwCurrentState==SERVICE_RUNNING) break;
        Sleep(100);
    }
    CloseServiceHandle(service);
    return running;
}
void stopExisting(bool forget) {
    Manager manager;
    if (auto service=OpenServiceW(manager.value,fluxservice::name,SERVICE_ALL_ACCESS)) {
        stopService(service);
        if (forget) DeleteService(service);
        CloseServiceHandle(service);
    }
}
int install(DWORD parent,const std::wstring &token,bool files) {
    const auto settings=received(parent,token);
    if (settings.empty()) return 2;
    stopExisting(false);
    if (files && !copyProgram()) return 3;
    if (files && !runs()) {removeFolder(folder());return 7;}
    if (!writeStore(settings)) return 4;
    if (files) firewall(true); // A relay still connects if this fails.
    return startService() ? 0 : 5;
}
int remove() {
    stopExisting(true);
    firewall(false);
    // Safe mode without the service would leave nobody a way back in.
    fluxservice::endSafeBoot(fluxservice::bootStore());
    RegDeleteTreeW(HKEY_LOCAL_MACHINE,fluxservice::store);
    // The key around it goes too, unless something else is in there.
    std::wstring around=fluxservice::store;
    around.resize(around.rfind(L'\\'));
    DWORD keys=1,values=1;
    HKEY key=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,around.c_str(),0,KEY_QUERY_VALUE|KEY_WOW64_64KEY,&key)==ERROR_SUCCESS) {
        RegQueryInfoKeyW(key,nullptr,nullptr,nullptr,&keys,nullptr,nullptr,&values,nullptr,nullptr,nullptr,nullptr);
        RegCloseKey(key);
    }
    if (!keys && !values) RegDeleteKeyExW(HKEY_LOCAL_MACHINE,around.c_str(),KEY_WOW64_64KEY,0);
    for (int i=0;i<30;++i) {
        removeFolder(folder());
        if (GetFileAttributesW(folder().c_str())==INVALID_FILE_ATTRIBUTES) return 0;
        Sleep(100); // A program that just ended can hold its files a moment longer.
    }
    return 6;
}

// ----------------------------------------------------------------- service
SERVICE_STATUS_HANDLE control=nullptr;
HANDLE stopping=nullptr,wake=nullptr;
std::atomic<DWORD> hostProcess{0};
void report(DWORD state,DWORD patience=0) {
    SERVICE_STATUS now{SERVICE_WIN32_OWN_PROCESS,state,0,0,0,0,patience};
    if (state==SERVICE_RUNNING) now.dwControlsAccepted=SERVICE_ACCEPT_STOP|SERVICE_ACCEPT_PRESHUTDOWN|SERVICE_ACCEPT_SESSIONCHANGE;
    SetServiceStatus(control,&now);
}
DWORD WINAPI receive(DWORD code,DWORD,void *,void *) {
    switch (code) {
    case SERVICE_CONTROL_STOP: case SERVICE_CONTROL_PRESHUTDOWN:
        report(SERVICE_STOP_PENDING,9000);SetEvent(stopping);return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE: SetEvent(wake);return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE: return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}
// Starts a program on the screen of a session. With `above`, its topmost
// windows stay above the taskbar, the Start menu and notifications.
bool launch(HANDLE owner,std::wstring line,const wchar_t *desktop,bool above,PROCESS_INFORMATION &info,const DWORD *session=nullptr) {
    Handle token;
    if (!DuplicateTokenEx(owner,MAXIMUM_ALLOWED,nullptr,SecurityIdentification,TokenPrimary,&token)) return false;
    if (session && !SetTokenInformation(token,TokenSessionId,const_cast<DWORD *>(session),sizeof(DWORD))) return false;
    if (above) {
        // That right also reaches into the windows of administrators. Other
        // programs of the same person must not be able to borrow it.
        BYTE sid[SECURITY_MAX_SID_SIZE];
        DWORD size=sizeof(sid),yes=1;
        BYTE label[256];
        DWORD length=0;
        if (!GetTokenInformation(token,TokenIntegrityLevel,label,sizeof(label),&length) ||
            !CreateWellKnownSid(WinHighLabelSid,nullptr,sid,&size)) return false;
        const auto own=reinterpret_cast<TOKEN_MANDATORY_LABEL *>(label)->Label.Sid;
        if (*GetSidSubAuthority(own,*GetSidSubAuthorityCount(own)-1u)<SECURITY_MANDATORY_HIGH_RID) {
            TOKEN_MANDATORY_LABEL high{{sid,SE_GROUP_INTEGRITY}};
            if (!SetTokenInformation(token,TokenIntegrityLevel,&high,sizeof(high)+size)) return false;
        }
        if (!SetTokenInformation(token,TokenUIAccess,&yes,sizeof(yes))) return false;
    }
    void *environment=nullptr;
    CreateEnvironmentBlock(&environment,token,FALSE);
    STARTUPINFOW start{};
    start.cb=sizeof(start);start.lpDesktop=const_cast<wchar_t *>(desktop);
    const auto path=folder();
    const bool ok=CreateProcessAsUserW(token,nullptr,line.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT|CREATE_NO_WINDOW,
                                       environment,path.c_str(),&start,&info);
    if (environment) DestroyEnvironmentBlock(environment);
    return ok;
}
// The FluxDesk process that answers allowed devices, on one session's screen.
struct Host {
    HANDLE process=nullptr,leave=nullptr,job=nullptr;
    DWORD session=0xffffffff;
    ULONGLONG since=0;
    bool start(DWORD where) {
        Handle own;
        GUID id{};
        wchar_t text[40]{};
        if (!OpenProcessToken(GetCurrentProcess(),TOKEN_ALL_ACCESS,&own) || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id,text,40)) return false;
        const auto name=std::wstring(L"Global\\FluxDesk.Leave.")+text;
        leave=CreateEventW(nullptr,TRUE,FALSE,name.c_str());
        PROCESS_INFORMATION info{};
        const auto line=L"\""+folder()+L"\\" FLUX_PROGRAM L"\" --agent "+text;
        if (!leave || !launch(own,line,L"winsta0\\default",true,info,&where)) {clear();return false;}
        // It ends with this service, however that happens.
        if (!job) {
            job=CreateJobObjectW(nullptr,nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE|JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK;
            SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits));
        }
        AssignProcessToJobObject(job,info.hProcess);
        CloseHandle(info.hThread);
        process=info.hProcess;session=where;since=GetTickCount64();hostProcess=info.dwProcessId;
        return true;
    }
    void clear() {
        hostProcess=0;
        if (process) CloseHandle(process);
        if (leave) CloseHandle(leave);
        process=leave=nullptr;session=0xffffffff;
    }
    // It tells a viewer that this computer comes back, then ends.
    void end() {
        if (!process) return;
        SetEvent(leave);
        if (WaitForSingleObject(process,4000)==WAIT_TIMEOUT) {TerminateProcess(process,1);WaitForSingleObject(process,2000);}
        clear();
    }
};
// Windows lets a service open its security screen if policy agrees. Where
// nobody set that policy, allow it for this one request.
DWORD WINAPI attention(void *) {
    HKEY key=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",0,
                      KEY_QUERY_VALUE|KEY_SET_VALUE|KEY_WOW64_64KEY,&key)!=ERROR_SUCCESS) return 1;
    constexpr wchar_t policy[]=L"SoftwareSASGeneration";
    DWORD value=0,size=sizeof(value);
    const bool decided=RegQueryValueExW(key,policy,nullptr,nullptr,reinterpret_cast<BYTE *>(&value),&size)==ERROR_SUCCESS;
    if (!decided || (value&1)) {
        value=1;
        if (!decided) RegSetValueExW(key,policy,0,REG_DWORD,reinterpret_cast<const BYTE *>(&value),sizeof(value));
        auto library=LoadLibraryExW(L"sas.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto send=library ? reinterpret_cast<void(WINAPI *)(BOOL)>(GetProcAddress(library,"SendSAS")) : nullptr;
        if (send) send(FALSE);
        if (!decided) {Sleep(1000);RegDeleteValueW(key,policy);}
        if (library) FreeLibrary(library);
    }
    RegCloseKey(key);
    return 0;
}
// Any program of the person at this computer may ask. Requests can only take
// access away, change how allowed devices connect or cover the displays.
std::wstring answer(HANDLE pipe,const std::wstring &request) {
    DWORD client=0,session=0;
    if (!GetNamedPipeClientProcessId(pipe,&client) || !ProcessIdToSessionId(client,&session)) return L"error";
    const bool here=session==WTSGetActiveConsoleSessionId(),host=client && client==hostProcess;
    // Also over Remote Desktop, someone can end what lets others in.
    const auto present=[&] {
        WTS_CONNECTSTATE_CLASS *state=nullptr;
        DWORD size=0;
        const bool active=here || host || (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,session,WTSConnectState,reinterpret_cast<LPWSTR *>(&state),&size) &&
                                           size>=sizeof(*state) && *state==WTSActive);
        if (state) WTSFreeMemory(state);
        return active;
    };
    // The app asks for an administrator again while something that was set up is missing.
    const auto lessened=[] {
        if (auto key=openStore(KEY_SET_VALUE)) {
            const DWORD yes=1;
            set(key,fluxservice::lessened,REG_DWORD,&yes,sizeof(yes));
            RegCloseKey(key);
        }
    };
    const auto space=request.find(L' ');
    const auto word=request.substr(0,space),rest=space==std::wstring::npos ? L"" : request.substr(space+1);
    if (word==L"status") {
        auto text=L"" FLUX_VERSION L"\n"+storedText(L"Owner");
        // An app that knows another format of the store can't use this one, whatever its version says.
        text+=L"\nstore:"+std::to_wstring(fluxservice::grantVersion);
        const auto devices=openStore(KEY_QUERY_VALUE,L"Devices");
        for (const auto &key:deviceKeys()) {
            fluxservice::Grant grant{};
            if (text.size()>fluxservice::longest-256) break;
            if (devices && grantOf(devices,key,grant)) text+=L"\n"+key+L"="+std::to_wstring(grant.flags);
        }
        if (devices) RegCloseKey(devices);
        if (const auto mark=storedText(fluxservice::entranceMark);!mark.empty()) text+=L"\nentrance:"+mark;
        if (const auto mark=storedText(fluxservice::teamMark);!mark.empty()) text+=L"\nteam:"+mark;
        DWORD less=0,size=sizeof(less);
        if (RegGetValueW(HKEY_LOCAL_MACHINE,fluxservice::store,fluxservice::lessened,RRF_RT_REG_DWORD|RRF_SUBKEY_WOW6464KEY,nullptr,&less,&size)==ERROR_SUCCESS && less)
            text+=L"\nlessened";
        return text;
    }
    // The password is another one now, or it is off. Whoever came in with it goes too.
    if (word==L"shut" && present()) {
        bool ok=true;
        lessened();
        if (auto key=openStore(KEY_SET_VALUE)) {
            for (auto *name:{fluxservice::entrance,fluxservice::entranceMark}) {
                const auto gone=RegDeleteValueW(key,name);
                ok=ok && (gone==ERROR_SUCCESS || gone==ERROR_FILE_NOT_FOUND);
            }
            RegCloseKey(key);
        }
        if (auto key=openStore(KEY_QUERY_VALUE|KEY_SET_VALUE,L"Devices")) {
            // What can't be read lets nobody in, and goes as well.
            for (const auto &device:deviceKeys()) {
                fluxservice::Grant grant{};
                if (!grantOf(key,device,grant) || (grant.flags&fluxservice::ByItself)) ok=RegDeleteValueW(key,device.c_str())==ERROR_SUCCESS && ok;
            }
            RegCloseKey(key);
        }
        return ok ? L"ok" : L"error";
    }
    // This computer no longer answers its workspace.
    if (word==L"leave" && present()) {
        bool ok=true;
        lessened();
        if (auto key=openStore(KEY_SET_VALUE)) {
            for (auto *name:{fluxservice::teamKey,fluxservice::teamInfo,fluxservice::teamMark}) {
                const auto gone=RegDeleteValueW(key,name);
                ok=ok && (gone==ERROR_SUCCESS || gone==ERROR_FILE_NOT_FOUND);
            }
            RegCloseKey(key);
        }
        return ok ? L"ok" : L"error";
    }
    // Who came in that way while nobody was here, for the list in FluxDesk.
    if (word==L"guests" && here) {
        std::wstring text;
        if (auto key=openStore(KEY_QUERY_VALUE,L"Devices")) {
            for (const auto &device:deviceKeys()) {
                fluxservice::Grant head{};
                std::vector<BYTE> grant;
                if (!grantOf(key,device,head,&grant) || !(head.flags&fluxservice::ByItself)) continue;
                if (text.size()>fluxservice::longest-2048) break;
                text+=device+L" ";
                static constexpr wchar_t digit[]=L"0123456789abcdef";
                for (const auto b:grant) {text+=digit[b>>4];text+=digit[b&15];}
                text+=L"\n";
            }
            RegCloseKey(key);
        }
        return text.empty() ? L"none" : text;
    }
    if ((word==L"revoke" || word==L"restrict") && present() && fluxservice::hex(rest.substr(0,64),64)) {
        const auto device=rest.substr(0,64);
        auto key=openStore(KEY_QUERY_VALUE|KEY_SET_VALUE,L"Devices");
        const bool known=key && RegQueryValueExW(key,device.c_str(),nullptr,nullptr,nullptr,nullptr)==ERROR_SUCCESS;
        bool ok=!known;
        if (known && word==L"revoke") ok=RegDeleteValueW(key,device.c_str())==ERROR_SUCCESS;
        if (known && word==L"restrict") ok=restrict(key,device.c_str(),WORD(wcstoul(rest.c_str()+64,nullptr,10)));
        if (key) RegCloseKey(key);
        return ok ? L"ok" : L"error";
    }
    if (word==L"settings" && here) {
        // An app from before sends five.
        DWORD v[7]{};
        const int count=swscanf_s(rest.c_str(),L"%lu %lu %lu %lu %lu %lu %lu",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&v[6]);
        if (count<5 || v[5]>1 || v[6]>1 || v[0]>3 || v[1]<1 || v[1]>120 ||
            v[2]<5 || v[2]>500 || v[3]>2160 || v[4]>2) return L"error";
        auto key=openStore(KEY_SET_VALUE);
        if (!key) return L"error";
        const wchar_t *names[]{L"Mode",L"Fps",L"Mbps",L"Resolution",L"Relays",L"Awake",L"Lend"};
        for (int i=0;i<count;++i) set(key,names[i],REG_DWORD,&v[i],4);
        RegCloseKey(key);
        return L"ok";
    }
    if (word==L"attention" && host) {
        Handle thread(CreateThread(nullptr,0,&attention,nullptr,0,nullptr));
        return thread ? L"ok" : L"error";
    }
    if (word==L"curtain" && (here || host) && rest.size()>=32 && fluxservice::hex(rest.substr(0,32),32)) {
        std::wstring who;
        for (auto c:rest.substr(32,60)) if (iswalnum(c) || wcschr(L" ._-",c)) who+=c;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,client)),token;
        if (!process || !OpenProcessToken(process,TOKEN_DUPLICATE|TOKEN_QUERY|TOKEN_ASSIGN_PRIMARY,&token)) return L"error";
        const auto line=L"\""+folder()+L"\\FluxService.exe\" curtain "+std::to_wstring(client)+L" "+rest.substr(0,32)+who;
        std::wstring reply=L"ok";
        // The host works on the sign-in screen as well, which needs its own.
        for (const wchar_t *desktop:{L"winsta0\\default",L"winsta0\\winlogon"}) {
            PROCESS_INFORMATION info{};
            if (!launch(token,line,desktop,true,info)) return L"error";
            CloseHandle(info.hThread);CloseHandle(info.hProcess);
            reply+=L" "+std::to_wstring(info.dwProcessId);
            if (!host) break;
        }
        return reply;
    }
    if (word==L"companion" && host && fluxservice::hex(rest,32)) {
        Handle user;
        if (!WTSQueryUserToken(session,&user)) return L"nobody";
        PROCESS_INFORMATION info{};
        if (!launch(user,L"\""+folder()+L"\\" FLUX_PROGRAM L"\" --companion "+rest,L"winsta0\\default",false,info)) return L"error";
        CloseHandle(info.hThread);CloseHandle(info.hProcess);
        return L"ok "+std::to_wstring(info.dwProcessId);
    }
    return L"error";
}
DWORD WINAPI talk(void *) {
    PSECURITY_DESCRIPTOR access=nullptr;
    // People at this computer may connect but not add another end to the pipe.
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12019b;;;IU)S:(ML;;NW;;;ME)",
                                                              SDDL_REVISION_1,&access,nullptr)) return 1;
    SECURITY_ATTRIBUTES security{sizeof(security),access,FALSE};
    Handle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    const auto finish=[&](HANDLE pipe,OVERLAPPED &state,DWORD ms,DWORD &size) {
        // The other side may have hung up already. Then nobody signals the event.
        if (const DWORD e=GetLastError();e!=ERROR_SUCCESS && e!=ERROR_IO_PENDING) return false;
        const HANDLE waits[]{stopping,event};
        if (GetLastError()==ERROR_IO_PENDING && WaitForMultipleObjects(2,waits,FALSE,ms)!=WAIT_OBJECT_0+1) {
            CancelIoEx(pipe,&state);
            GetOverlappedResult(pipe,&state,&size,TRUE);
            return false;
        }
        return GetOverlappedResult(pipe,&state,&size,TRUE)!=FALSE;
    };
    for (DWORD first=FILE_FLAG_FIRST_PIPE_INSTANCE;WaitForSingleObject(stopping,0)==WAIT_TIMEOUT;) {
        Handle pipe(CreateNamedPipeW(fluxservice::pipe,PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED|first,
            PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_REJECT_REMOTE_CLIENTS,1,8192,1024,0,&security));
        if (!pipe) {WaitForSingleObject(stopping,1000);continue;}
        OVERLAPPED state{};
        state.hEvent=event;
        DWORD size=0;
        ResetEvent(event);
        const bool waiting=!ConnectNamedPipe(pipe,&state) && GetLastError()!=ERROR_PIPE_CONNECTED;
        if (waiting && !finish(pipe,state,INFINITE,size)) continue;
        wchar_t text[512]{};
        ResetEvent(event);
        SetLastError(ReadFile(pipe,text,sizeof(text)-sizeof(wchar_t),nullptr,&state) ? ERROR_SUCCESS : GetLastError());
        if (finish(pipe,state,2000,size)) {
            const auto reply=answer(pipe,std::wstring(text,size/sizeof(wchar_t)));
            ResetEvent(event);
            SetLastError(WriteFile(pipe,reply.data(),DWORD(reply.size()*sizeof(wchar_t)),nullptr,&state) ? ERROR_SUCCESS : GetLastError());
            if (finish(pipe,state,2000,size)) {
                // Wait for the other side to take it and hang up.
                ResetEvent(event);
                SetLastError(ReadFile(pipe,text,sizeof(text),nullptr,&state) ? ERROR_SUCCESS : GetLastError());
                finish(pipe,state,2000,size);
            }
        }
        DisconnectNamedPipe(pipe);
    }
    LocalFree(access);
    return 0;
}
void WINAPI serve(DWORD,wchar_t **) {
    control=RegisterServiceCtrlHandlerExW(fluxservice::name,&receive,nullptr);
    if (!control) return;
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    stopping=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    Handle listener(CreateThread(nullptr,0,&talk,nullptr,0,nullptr));
    report(SERVICE_RUNNING);
    // After a restart in safe mode, the next normal start takes its copy of the
    // boot entry and the registration for safe mode away.
#ifdef FLUX_SAFE_MODE
    fluxservice::settleSafeBoot();
#endif
    Host host;
    int failures=0;
    ULONGLONG again=0;
    for (;;) {
        const HANDLE events[]{stopping,wake,host.process};
        const auto which=WaitForMultipleObjects(host.process ? 3 : 2,events,FALSE,1000);
        if (which==WAIT_OBJECT_0) break;
        const auto now=GetTickCount64();
        if (host.process && WaitForSingleObject(host.process,0)==WAIT_OBJECT_0) {
            DWORD code=1;
            GetExitCodeProcess(host.process,&code);
            failures=!code || now-host.since>60000 ? 0 : std::min(failures+1,5);
            again=now+(failures ? 1000ull<<failures : 200);
            host.clear();
        }
        // The host ends by itself when its last device is gone.
        const bool wanted=allowedDevices()>0 || openToOthers();
        const auto session=WTSGetActiveConsoleSessionId();
        if (host.process && session!=host.session) host.end();
        if (!host.process && wanted && session!=0xffffffff && now>=again && !host.start(session)) {
            failures=std::min(failures+1,5);
            again=now+(1000ull<<failures);
        }
    }
    host.end();
    WaitForSingleObject(listener,3000);
    report(SERVICE_STOPPED);
}
int coverFor(DWORD parent,const std::wstring &rest) {
    const auto token=rest.substr(0,32);
    if (!fluxservice::hex(token,32)) return 1;
    Handle owner(OpenProcess(SYNCHRONIZE,FALSE,parent));
    const auto base=L"Local\\FluxDesk.Curtain."+token;
    const auto open=[&](DWORD access,const wchar_t *name){return OpenEventW(access,FALSE,(base+name).c_str());};
    const bool signIn=curtain::desktopName(GetThreadDesktop(GetCurrentThreadId()))!=L"Default";
    Handle lift(open(SYNCHRONIZE,L".lift")),lock(open(SYNCHRONIZE,L".lock")),pen(open(SYNCHRONIZE,L".pen")),
        up(open(EVENT_MODIFY_STATE,signIn?L".signin":L".up")),ended(open(EVENT_MODIFY_STATE,L".ended"));
    if (!owner || !lift || !lock || !up || !ended || !pen) return 1;
    auto name=rest.substr(32);
    while (!name.empty() && name.front()==L' ') name.erase(0,1);
    const HANDLE events[5]{lift,lock,up,ended,pen};
    return curtain::run(owner,events,name);
}
}

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    const std::wstring line=args;
    if (line.empty()) {
        SERVICE_TABLE_ENTRYW table[]{{const_cast<wchar_t *>(fluxservice::name),&serve},{nullptr,nullptr}};
        return StartServiceCtrlDispatcherW(table) ? 0 : 1;
    }
    if (FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) return 1;
    if (line==L"remove") return remove();
    const auto space=line.find(L' ');
    const auto word=line.substr(0,space);
    if (space==std::wstring::npos) return 1;
    wchar_t *end=nullptr;
    const auto pid=wcstoul(line.c_str()+space+1,&end,10);
    if (!pid || *end!=L' ') return 1;
    const std::wstring rest(end+1);
    if (word==L"curtain" && rest.size()>=32) return coverFor(pid,rest);
    if ((word==L"install" || word==L"update") && fluxservice::hex(rest,32)) return install(pid,rest,word==L"install");
    return 1;
}
