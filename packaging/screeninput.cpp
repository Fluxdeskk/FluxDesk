// Administrator access for one session: FluxScreen <pid> <token> input.
// Windows starts this at high integrity after its own prompt, so that what it
// injects also reaches programs that run as administrator. It serves one pipe
// that only the account of that FluxDesk process may open, takes input only
// from exactly that process once it proved the token, and ends with it, with
// the pipe, or at the first message FluxDesk would never send. Windows
// prompts on the secure desktop stay out of reach.
//   FluxScreen <pid> <token> input [account]    What serves the pipe.
//   FluxScreen <pid> <token> account <window> [account]
//     Started with the password of an administrator that the viewer typed. It
//     starts the other one, for which Windows asks once more. See startInput().
#include <windows.h>
#include <sddl.h>
#include <shellapi.h>
#include <objbase.h>
#include <string>
#include "screeninput.h"
#include "screentask.h"
#include "signintoken.h"

namespace {
namespace S=screeninput;
static_assert(S::extendedKey==KEYEVENTF_EXTENDEDKEY && S::keyUp==KEYEVENTF_KEYUP);
static_assert(S::move==MOUSEEVENTF_MOVE && S::leftDown==MOUSEEVENTF_LEFTDOWN && S::leftUp==MOUSEEVENTF_LEFTUP &&
              S::rightDown==MOUSEEVENTF_RIGHTDOWN && S::rightUp==MOUSEEVENTF_RIGHTUP && S::middleDown==MOUSEEVENTF_MIDDLEDOWN &&
              S::middleUp==MOUSEEVENTF_MIDDLEUP && S::xDown==MOUSEEVENTF_XDOWN && S::xUp==MOUSEEVENTF_XUP &&
              S::wheel==MOUSEEVENTF_WHEEL && S::virtualDesk==MOUSEEVENTF_VIRTUALDESK && S::absolute==MOUSEEVENTF_ABSOLUTE);
static_assert(S::inRange==POINTER_FLAG_INRANGE && S::inContact==POINTER_FLAG_INCONTACT && S::penDown==POINTER_FLAG_DOWN &&
              S::penUpdate==POINTER_FLAG_UPDATE && S::penUp==POINTER_FLAG_UP);
static_assert(S::barrel==PEN_FLAG_BARREL && S::inverted==PEN_FLAG_INVERTED && S::eraser==PEN_FLAG_ERASER);

struct Handle {
    HANDLE value=nullptr;
    explicit Handle(HANDLE h):value(h==INVALID_HANDLE_VALUE?nullptr:h) {}
    ~Handle() {if (value) CloseHandle(value);}
    Handle(const Handle &)=delete;
    Handle &operator=(const Handle &)=delete;
    operator HANDLE() const {return value;}
};
std::wstring account(HANDLE process) {
    HANDLE token=nullptr;
    if (!OpenProcessToken(process,TOKEN_QUERY,&token)) return {};
    BYTE user[SECURITY_MAX_SID_SIZE+sizeof(TOKEN_USER)]{};
    DWORD size=0;
    LPWSTR text=nullptr;
    std::wstring result;
    if (GetTokenInformation(token,TokenUser,user,sizeof(user),&size) &&
        ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user)->User.Sid,&text)) {result=text;LocalFree(text);}
    CloseHandle(token);
    return result;
}
// Whether this names a person or a computer's account, and none of the groups
// that Windows has everywhere, such as everyone.
bool person(const std::wstring &sid) {
    return (!sid.compare(0,9,L"S-1-5-21-") || !sid.compare(0,9,L"S-1-12-1-")) && sid.size()<190 &&
           sid.find_first_not_of(L"0123456789-",2)==std::wstring::npos;
}
// The service of FluxDesk started this. Only the system can give a process
// this right, and the service made sure itself that a FluxDesk asks which only
// administrators can change. See installedForAll() in service.cpp.
bool fromService() {
    HANDLE token=nullptr;
    DWORD yes=0,size=0;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    const bool ok=GetTokenInformation(token,TokenUIAccess,&yes,sizeof(yes),&size) && yes;
    CloseHandle(token);
    return ok;
}
// Both paths come from the same call, so they compare whatever form Windows uses.
std::wstring folder(HANDLE process) {
    static wchar_t path[32768];
    DWORD size=32768;
    if (!QueryFullProcessImageNameW(process,0,path,&size)) return {};
    const std::wstring file(path,size);
    const auto slash=file.rfind(L'\\');
    return slash==std::wstring::npos?std::wstring():file.substr(0,slash);
}
// One read or write that gives up after `ms`, or once that FluxDesk ends.
bool transfer(HANDLE pipe,HANDLE event,HANDLE parent,bool reading,void *data,DWORD size,DWORD &done,DWORD ms) {
    OVERLAPPED o{};o.hEvent=event;
    done=0;
    const BOOL started=reading?ReadFile(pipe,data,size,nullptr,&o):WriteFile(pipe,data,size,nullptr,&o);
    // A message larger than `size` fails here or below, with ERROR_MORE_DATA.
    if (!started && GetLastError()!=ERROR_IO_PENDING) return false;
    const HANDLE waits[]{event,parent};
    if (WaitForMultipleObjects(2,waits,FALSE,ms)!=WAIT_OBJECT_0) {
        CancelIoEx(pipe,&o);
        GetOverlappedResult(pipe,&o,&done,TRUE);
        return false;
    }
    return GetOverlappedResult(pipe,&o,&done,FALSE)!=FALSE;
}
// The pen of InjectSyntheticPointerInput, which Windows 10 1809 added.
class Pen {
    using Create=HSYNTHETICPOINTERDEVICE(WINAPI *)(POINTER_INPUT_TYPE,ULONG,POINTER_FEEDBACK_MODE);
    using Inject=BOOL(WINAPI *)(HSYNTHETICPOINTERDEVICE,const POINTER_TYPE_INFO *,UINT32);
    const HMODULE user=GetModuleHandleW(L"user32.dll");
    const Create create=user?reinterpret_cast<Create>(GetProcAddress(user,"CreateSyntheticPointerDevice")):nullptr;
    const Inject inject=user?reinterpret_cast<Inject>(GetProcAddress(user,"InjectSyntheticPointerInput")):nullptr;
    HSYNTHETICPOINTERDEVICE device=nullptr;
public:
    void play(const S::Record &r) {
        if (!create || !inject || (!device && !(device=create(PT_PEN,1,POINTER_FEEDBACK_NONE)))) return;
        POINTER_TYPE_INFO info{};
        info.type=PT_PEN;
        auto &pen=info.penInfo;
        pen.pointerInfo.pointerType=PT_PEN;
        pen.pointerInfo.pointerFlags=r.flags;
        pen.pointerInfo.ptPixelLocation.x=r.x;pen.pointerInfo.ptPixelLocation.y=r.y;
        pen.penMask=PEN_MASK_PRESSURE|PEN_MASK_ROTATION|PEN_MASK_TILT_X|PEN_MASK_TILT_Y;
        pen.penFlags=PEN_FLAGS(r.data);pen.pressure=r.code;pen.rotation=r.scan;pen.tiltX=r.tiltX;pen.tiltY=r.tiltY;
        inject(device,&info,1);
    }
};
void play(const S::Record *records,size_t count,Pen &pen) {
    INPUT batch[S::maxRecords]{};
    UINT n=0;
    for (size_t i=0;i<count;++i) {
        const auto &r=records[i];
        if (r.type==S::Type::Pen) {pen.play(r);continue;}
        auto &e=batch[n++];
        if (r.type==S::Type::Mouse) {
            e.type=INPUT_MOUSE;
            e.mi.dx=r.x;e.mi.dy=r.y;e.mi.mouseData=DWORD(r.data);e.mi.dwFlags=r.flags;
        } else {
            e.type=INPUT_KEYBOARD;
            if (r.type==S::Type::Text) {e.ki.wScan=r.code;e.ki.dwFlags=KEYEVENTF_UNICODE|r.flags;}
            else {e.ki.wVk=r.code;e.ki.wScan=r.scan;e.ki.dwFlags=r.flags;}
        }
    }
    // One call, so that nothing else comes between the parts of a character.
    if (n) SendInput(n,batch,sizeof(INPUT));
}
int serve(HANDLE pipe,HANDLE event,HANDLE parent,DWORD pid,const std::wstring &token) {
    // FluxDesk connects moments after Windows started this.
    OVERLAPPED o{};o.hEvent=event;
    DWORD done=0;
    bool connected=ConnectNamedPipe(pipe,&o)!=FALSE;
    if (!connected && GetLastError()==ERROR_PIPE_CONNECTED) connected=true;
    else if (!connected && GetLastError()==ERROR_IO_PENDING) {
        const HANDLE waits[]{event,parent};
        connected=WaitForMultipleObjects(2,waits,FALSE,30000)==WAIT_OBJECT_0 && GetOverlappedResult(pipe,&o,&done,FALSE);
        if (!connected) {CancelIoEx(pipe,&o);GetOverlappedResult(pipe,&o,&done,TRUE);}
    }
    // Exactly the process that asked, which also knows the token. Anyone else
    // ends this, and FluxDesk would have to ask again.
    ULONG client=0;
    char hello[S::tokenChars+1]{};
    if (!connected || !GetNamedPipeClientProcessId(pipe,&client) || client!=pid ||
        !transfer(pipe,event,parent,true,hello,DWORD(sizeof(hello)),done,5000) || done!=S::tokenChars) return 1;
    for (size_t i=0;i<S::tokenChars;++i) if (wchar_t(hello[i])!=token[i]) return 1;
    BYTE ready=S::ready;
    if (!transfer(pipe,event,parent,false,&ready,1,done,5000) || done!=1) return 1;
    S::Pressed pressed;
    Pen pen;
    uint8_t message[S::maxMessage];
    S::Record records[S::maxRecords];
    for (;;) {
        if (!transfer(pipe,event,parent,true,message,DWORD(sizeof(message)),done,INFINITE)) break;
        const auto count=S::unpack(message,done,records);
        if (!count) break;
        for (size_t i=0;i<count;++i) pressed.note(records[i]);
        play(records,count,pen);
    }
    // Nothing stays held down in a program that runs as administrator.
    pressed.release([&pen](const S::Record &r){play(&r,1,pen);});
    return 0;
}
}

// `asker` is the account that FluxDesk says it runs as.
int injectInput(unsigned long pid,const std::wstring &token,const std::wstring &asker) {
    // Pens arrive in the pixels FluxDesk sees, which knows each display's scale.
    using Aware=BOOL(WINAPI *)(DPI_AWARENESS_CONTEXT);
    if (const auto user=GetModuleHandleW(L"user32.dll"))
        if (const auto aware=reinterpret_cast<Aware>(GetProcAddress(user,"SetProcessDpiAwarenessContext")))
            aware(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const Handle parent(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid));
    if (!parent || token.size()!=S::tokenChars) return 1;
    // Only FluxDesk from this folder, and the pipe only for the account it runs
    // as. Windows may keep that from another administrator. Then what FluxDesk
    // says has to do, as only that one process gets in anyway.
    auto user=account(parent);
    if (user.empty() && person(asker)) user=asker;
    const auto here=folder(GetCurrentProcess());
    if (user.empty() || here.empty() || (!fromService() && _wcsicmp(folder(parent).c_str(),here.c_str()))) return 1;
    PSECURITY_DESCRIPTOR acl=nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW((L"D:P(A;;GA;;;"+user+L")S:(ML;;NW;;;ME)").c_str(),
                                                              SDDL_REVISION_1,&acl,nullptr)) return 1;
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES),acl,FALSE};
    // One instance, and none if someone else holds the name already.
    const Handle pipe(CreateNamedPipeW((std::wstring(S::pipePrefix)+token).c_str(),
        PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE|FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,64,DWORD(S::maxMessage*64),0,&security));
    LocalFree(acl);
    const Handle event(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    if (!pipe || !event) return 1;
    return serve(pipe,event,parent,pid,token);
}
// The first of the two steps with the account of an administrator. Windows
// checked the password and gave this process the everyday rights of that
// account, so it can do nothing here but ask for the others. The person at
// this computer sees the prompt and only has to say yes.
int startInput(unsigned long pid,const std::wstring &token,const std::wstring &rest) {
    const auto say=[](S::Step step,DWORD process) {
        uint8_t message[S::toldBytes];
        DWORD done=0;
        S::pack({step,process},message);
        return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),message,DWORD(sizeof(message)),&done,nullptr) && done==sizeof(message);
    };
    // Without a way to tell, FluxDesk would wait for nothing.
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE))!=FILE_TYPE_PIPE) return 2;
    const auto space=rest.find(L' ');
    const auto asker=space==std::wstring::npos ? std::wstring() : rest.substr(space+1);
    HANDLE own=nullptr;
    const Handle mine(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&own) ? own : nullptr);
    // Without this, Windows would ask the person here for a password after all.
    if (!mine || !signin::administrator(mine)) {say(S::Step::NoAdministrator,0);return 1;}
    // Nothing to ask for where User Account Control is off, or for the administrator that Windows brings along.
    if (screentask::administrator()) return say(S::Step::Serves,GetCurrentProcessId()) ? injectInput(pid,token,asker) : 1;
    static wchar_t self[32768];
    const auto length=GetModuleFileNameW(nullptr,self,32768);
    if (!length || length>=32768) {say(S::Step::Failed,0);return 1;}
    // Extensions of the shell expect this kind of thread.
    CoUninitialize();
    const bool com=SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE));
    const auto params=std::to_wstring(pid)+L" "+token+L" input"+(person(asker) ? L" "+asker : L"");
    SHELLEXECUTEINFOW start{};
    start.cbSize=sizeof(start);
    start.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
    start.lpVerb=L"runas";start.lpFile=self;start.lpParameters=params.c_str();start.nShow=SW_HIDE;
    // The prompt comes to the front if the window that asks for it is there.
    start.hwnd=reinterpret_cast<HWND>(UINT_PTR(wcstoul(rest.c_str(),nullptr,10)));
    const bool started=ShellExecuteExW(&start) && start.hProcess;
    const auto error=GetLastError();
    if (com) CoUninitialize(); // This waits for long, and must not hold up messages to every window.
    const Handle helper(started ? start.hProcess : nullptr);
    if (!helper) {say(error==ERROR_CANCELLED ? S::Step::Cancelled : S::Step::Failed,0);return 1;}
    // Nobody listens anymore if the request was taken back. The other process leaves by itself then.
    say(S::Step::Serves,GetProcessId(helper));
    DWORD code=1;
    WaitForSingleObject(helper,INFINITE);
    GetExitCodeProcess(helper,&code);
    return int(code);
}
