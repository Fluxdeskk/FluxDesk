// The only elevated component. It takes a parent PID, a random stop-event
// token and which of its devices to add, never a path, driver name, display
// mode or command from a viewer.
//   FluxScreen <pid> <token> <n>   Keep the nth virtual monitor until the event is set.
//   FluxScreen <pid> <token> pads  Keep the gamepad bus for as long.
//   FluxScreen <pid> <token> input Inject that process's input for one session. See screeninput.cpp,
//                                  also for how it starts with an account that the viewer typed.
//   FluxScreen setup <pid>         Approve this account once, for unattended use.
//   FluxScreen remove              Withdraw that approval.
//   FluxScreen camera | nocamera   Set up the camera for programs here, or remove it. See screencamera.cpp.
#include <windows.h>
#include <wincrypt.h>
#include <taskschd.h>
#include <shlobj.h>
#include <setupapi.h>
#include <swdevice.h>
#include <sddl.h>
#include <objbase.h>
#include <string>
#include <cwchar>
#include "screentask.h"
#include "screencamera.h"

namespace {
bool unpack(int number,const std::wstring &path) {
    auto item=FindResourceW(nullptr,MAKEINTRESOURCEW(number),MAKEINTRESOURCEW(10));
    if (!item) return false;
    auto blob=LoadResource(nullptr,item);
    auto data=blob ? LockResource(blob) : nullptr;
    DWORD size=SizeofResource(nullptr,item),written=0;
    if (!data || !size) return false;
    HANDLE f=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (f==INVALID_HANDLE_VALUE) return false;
    bool ok=WriteFile(f,data,size,&written,nullptr) && written==size;
    CloseHandle(f);
    return ok;
}

// The driver has a valid public signature, but Windows shows a "Windows
// Security" prompt for any publisher it has not seen. Nobody can answer it on
// an unattended computer. Trust this catalog's signer only while staging.
class TrustPublisher {
    HCERTSTORE store=nullptr;
    PCCERT_CONTEXT added=nullptr;
public:
    explicit TrustPublisher(const std::wstring &catalog) {
        HCERTSTORE certs=nullptr;
        HCRYPTMSG message=nullptr;
        if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE,catalog.c_str(),CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED,
                CERT_QUERY_FORMAT_FLAG_BINARY,0,nullptr,nullptr,nullptr,&certs,&message,nullptr)) return;
        DWORD size=0;
        std::string signer;
        if (CryptMsgGetParam(message,CMSG_SIGNER_CERT_INFO_PARAM,0,nullptr,&size)) {
            signer.resize(size);
            auto *info=reinterpret_cast<CERT_INFO *>(signer.data());
            if (CryptMsgGetParam(message,CMSG_SIGNER_CERT_INFO_PARAM,0,info,&size)) {
                auto *cert=CertGetSubjectCertificateFromStore(certs,X509_ASN_ENCODING|PKCS_7_ASN_ENCODING,info);
                store=CertOpenStore(CERT_STORE_PROV_SYSTEM_W,0,0,CERT_SYSTEM_STORE_LOCAL_MACHINE,L"TrustedPublisher");
                // Fails if an administrator already trusts it. Leave that alone.
                if (cert && store) CertAddCertificateContextToStore(store,cert,CERT_STORE_ADD_NEW,&added);
                if (cert) CertFreeCertificateContext(cert);
            }
        }
        CryptMsgClose(message);CertCloseStore(certs,0);
    }
    ~TrustPublisher() {
        if (added) CertDeleteCertificateFromStore(added);
        if (store) CertCloseStore(store,0);
    }
};

// The two signed packages this program carries. Their files are resources in
// the order setup information, catalog, driver.
struct Package {
    int first;
    const wchar_t *name,*driver,*hardware;
};
constexpr Package display{101,L"MttVDD",L"MttVDD.dll",L"MttVDD\0"};
constexpr Package gamepads{111,L"ViGEmBus",L"ViGEmBus.sys",L"Nefarius\\ViGEmBus\\Gen1\0"};
bool stageDriver(const Package &package) {
    wchar_t windows[MAX_PATH]{},token[40]{};
    GUID guid{};
    auto size=GetWindowsDirectoryW(windows,MAX_PATH);
    if (!size || size>=MAX_PATH || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,token,40)) return false;
    const auto dir=std::wstring(windows)+L"\\Temp\\FluxScreen-"+token;
    PSECURITY_DESCRIPTOR acl=nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",SDDL_REVISION_1,&acl,nullptr)) return false;
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES),acl,FALSE};
    bool created=CreateDirectoryW(dir.c_str(),&security);
    LocalFree(acl);
    if (!created) return false;
    const auto base=dir+L"\\"+package.name;
    const auto inf=base+L".inf",cat=base+L".cat",dll=dir+L"\\"+package.driver;
    // SetupAPI checks the original catalog and stages the package. No
    // registry overrides or test-signing mode.
    bool ok=unpack(package.first,inf) && unpack(package.first+1,cat) && unpack(package.first+2,dll);
    if (ok) {
        TrustPublisher trust(cat);
        ok=SetupCopyOEMInfW(inf.c_str(),nullptr,SPOST_PATH,0,nullptr,0,nullptr,nullptr);
    }
    DeleteFileW(inf.c_str());DeleteFileW(cat.c_str());DeleteFileW(dll.c_str());
    RemoveDirectoryW(dir.c_str());
    return ok;
}

// Remember one administrator approval. A protected copy of this program and a
// task for the approving account let FluxDesk start it without another prompt.
// The task accepts the same values as above and nothing else.
std::wstring account(HANDLE process,bool *admin=nullptr) {
    HANDLE token=nullptr;
    if (!OpenProcessToken(process,TOKEN_QUERY|TOKEN_DUPLICATE,&token)) return {};
    BYTE user[SECURITY_MAX_SID_SIZE+sizeof(TOKEN_USER)]{};
    DWORD size=0;
    std::wstring result;
    LPWSTR text=nullptr;
    if (GetTokenInformation(token,TokenUser,user,sizeof(user),&size) &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user)->User.Sid,&text)) {result=text;LocalFree(text);}
    HANDLE copy=nullptr;
    if (admin) {
        if (DuplicateToken(token,SecurityIdentification,&copy)) {*admin=screentask::administrator(copy);CloseHandle(copy);}
        else result.clear();
    }
    CloseHandle(token);
    return result;
}
bool save(HANDLE source,const std::wstring &path) {
    HANDLE target=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (target==INVALID_HANDLE_VALUE) return false;
    static char block[65536];
    DWORD size=0,written=0;
    bool ok=SetFilePointer(source,0,nullptr,FILE_BEGIN)==0;
    while (ok && (ok=ReadFile(source,block,sizeof(block),&size,nullptr)) && size)
        ok=WriteFile(target,block,size,&written,nullptr) && written==size;
    CloseHandle(target);
    return ok;
}
bool remember(HANDLE parent,HANDLE self) {
    // Nothing to remember if FluxDesk already runs as administrator. With
    // another account's password, this user still needs approval each time.
    bool admin=true;
    const auto user=account(parent,&admin);
    if (user.empty() || user!=account(GetCurrentProcess())) return false;
    if (admin) return true;
    const auto exe=screentask::helper();
    if (self==INVALID_HANDLE_VALUE || exe.empty()) return false;
    const auto folder=exe.substr(0,exe.rfind(L'\\'));
    const auto result=SHCreateDirectoryExW(nullptr,folder.c_str(),nullptr);
    if (result!=ERROR_SUCCESS && result!=ERROR_ALREADY_EXISTS && result!=ERROR_FILE_EXISTS) return false;
    return save(self,exe) && screentask::install(user,exe);
}
bool forget() {
    const bool ok=screentask::uninstall();
    const auto exe=screentask::helper();
    if (exe.empty()) return false;
    DeleteFileW(exe.c_str());
    RemoveDirectoryW(exe.substr(0,exe.rfind(L'\\')).c_str());
    return ok && GetFileAttributesW(exe.c_str())==INVALID_FILE_ATTRIBUTES;
}

HANDLE created;
HRESULT status=E_PENDING;
// Each monitor hangs on a device of its own. The first has no number.
std::wstring deviceId;
void WINAPI onCreated(HSWDEVICE,HRESULT result,void *,PCWSTR instance) {
    status=SUCCEEDED(result) && instance && !_wcsicmp(instance,(L"SWD\\FluxDesk\\"+deviceId).c_str())
        ? S_OK : E_FAIL;
    SetEvent(created);
}
}
int injectInput(unsigned long pid,const std::wstring &token,const std::wstring &asker); // screeninput.cpp
int startInput(unsigned long pid,const std::wstring &token,const std::wstring &rest);
bool unpackResource(int number,const std::wstring &path) {return unpack(number,path);}

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int) {
    // Before anything loads a library, in every mode, input included. It needs
    // nothing from its own folder: no Qt, and the C runtime is linked in.
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)) return 1;
    // Keep this file from being replaced before it is copied below.
    wchar_t path[32768]{};
    const auto length=GetModuleFileNameW(nullptr,path,32768);
    const auto self=length && length<32768 ? CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr)
                                           : INVALID_HANDLE_VALUE;
    const bool remembered=!_wcsicmp(path,screentask::helper().c_str());
    if (FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) return 1;
    if (!wcscmp(args,L"remove")) return forget() ? 0 : 4;
    if (!wcscmp(args,L"camera")) return installCamera() ? 0 : 5;
    if (!wcscmp(args,L"nocamera")) return removeCamera() ? 0 : 5;
    if (!wcsncmp(args,L"setup ",6)) {
        auto parent=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,wcstoul(args+6,nullptr,10));
        if (!parent) return 1;
        return !stageDriver(display) ? 2 : remember(parent,self) ? 0 : 4;
    }
    wchar_t *end=nullptr;
    const auto pid=wcstoul(args,&end,10);
    if (!pid || *end!=L' ') return 1;
    std::wstring token(end+1);
    if (token.size()<34 || token[32]!=L' ') return 1;
    const auto what=token.substr(33);
    const bool input=what==L"input" || !what.compare(0,6,L"input ");
    if (input || !what.compare(0,8,L"account ")) {
        token.resize(32);
        // The remembered task starts this without a prompt. Administrator
        // input needs one every time.
        if (remembered || token.find_first_not_of(L"0123456789abcdef")!=std::wstring::npos) return 1;
        return input ? injectInput(pid,token,what.size()>6 ? what.substr(6) : L"") : startInput(pid,token,what.substr(8));
    }
    const bool pads=!wcscmp(token.c_str()+33,L"pads");
    if (!pads) {
        const auto number=wcstoul(token.c_str()+33,&end,10);
        if (*end || !number || number>31) return 1;
        deviceId=number>1 ? L"Screen"+std::to_wstring(number) : L"Screen";
    } else deviceId=L"Gamepads";
    const auto &package=pads ? gamepads : display;
    token.resize(32);
    if (token.find_first_not_of(L"0123456789abcdef")!=std::wstring::npos) return 1;
    HANDLE events[]{
        OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid),
        OpenEventW(SYNCHRONIZE,FALSE,(L"Local\\FluxDesk.Screen."+token).c_str()),
        created=CreateEventW(nullptr,TRUE,FALSE,nullptr)
    };
    if (!events[0] || !events[1] || !created || WaitForMultipleObjects(2,events,FALSE,0)!=WAIT_TIMEOUT) return 1;
    if (!stageDriver(package)) return 2;
    // The device still works if this fails. The next one just asks again.
    if (!remembered) remember(events[0],self);
    if (WaitForMultipleObjects(2,events,FALSE,0)!=WAIT_TIMEOUT) return 0;
    SW_DEVICE_CREATE_INFO info{};
    info.cbSize=sizeof(info);
    info.pszInstanceId=deviceId.c_str();
    info.pszzHardwareIds=package.hardware;
    info.pszDeviceDescription=pads ? L"FluxDesk Gamepads" : L"FluxDesk Virtual Screen";
    info.CapabilityFlags=SWDeviceCapabilitiesRemovable|SWDeviceCapabilitiesSilentInstall|SWDeviceCapabilitiesDriverRequired;
    HSWDEVICE device=nullptr;
    if (FAILED(SwDeviceCreate(L"FluxDesk",L"HTREE\\ROOT\\0",&info,0,nullptr,onCreated,nullptr,&device))) return 3;
    bool ok=WaitForMultipleObjects(3,events,FALSE,20000)==WAIT_OBJECT_0+2 && SUCCEEDED(status);
    if (ok) WaitForMultipleObjects(2,events,FALSE,INFINITE);
    SwDeviceClose(device);
    return ok ? 0 : 3;
}
