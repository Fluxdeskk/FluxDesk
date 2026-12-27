#pragma once
// What the service and the application agree on. See service.cpp. Only the
// decisions about safe mode are portable, so that tests run everywhere.
#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#include <winsvc.h>
#endif

namespace fluxservice {
#ifdef _WIN32
inline constexpr wchar_t name[]=L"FluxDeskHost";
inline constexpr wchar_t title[]=L"FluxDesk unattended access";
// Requests from this computer. One message each way.
inline constexpr wchar_t pipe[]=L"\\\\.\\pipe\\FluxDesk.Service";
// Keys and allowed devices. Only the system and administrators can read it.
inline constexpr wchar_t store[]=L"SOFTWARE\\FluxDesk\\Unattended";

// Only administrators can write here, so Windows may run it as the system.
inline std::wstring folder() {
    PWSTR base=nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles,0,nullptr,&base))) path=std::wstring(base)+L"\\FluxDesk Service";
    CoTaskMemFree(base);
    return path;
}
inline constexpr size_t longest=24576; // Characters in an answer.
// What Windows itself knows of the service: whether it is there at all, and its
// process while it runs. One that is there and does not answer is not the same
// as none, as it still lets in whom it knows. A test that plays the service puts
// its own number into `played`, which counts only within that test.
inline DWORD played=0;
struct Known {bool installed=false;DWORD process=0;};
inline Known known() {
    if (played) return {true,played};
    Known now;
    if (auto manager=OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT)) {
        if (auto service=OpenServiceW(manager,name,SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS_PROCESS state{};
            DWORD size=0;
            now.installed=true;
            if (QueryServiceStatusEx(service,SC_STATUS_PROCESS_INFO,reinterpret_cast<BYTE *>(&state),sizeof(state),&size) &&
                (state.dwCurrentState==SERVICE_RUNNING || state.dwCurrentState==SERVICE_START_PENDING)) now.process=state.dwProcessId;
            CloseServiceHandle(service);
        } else now.installed=GetLastError()!=ERROR_SERVICE_DOES_NOT_EXIST;
        CloseServiceHandle(manager);
    }
    return now;
}
// The answer of the service, or nothing if it does not run. While it does not,
// any program could take the name of its pipe and answer in its place, and
// even learn a password. So this looks first which process is at the other end.
inline std::wstring ask(const std::wstring &request,DWORD ms=3000) {
    std::wstring answer;
    const DWORD expected=known().process;
    if (!expected) {SetLastError(ERROR_SERVICE_NOT_ACTIVE);return answer;}
    HANDLE end=INVALID_HANDLE_VALUE;
    // It listens to a few at a time. These are the rights that people at this
    // computer have there, and it cannot act for whoever asks.
    for (const auto until=GetTickCount64()+ms;;) {
        end=CreateFileW(pipe,FILE_GENERIC_READ|FILE_WRITE_DATA|FILE_WRITE_ATTRIBUTES,0,nullptr,OPEN_EXISTING,
                        SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,nullptr);
        if (end!=INVALID_HANDLE_VALUE || GetTickCount64()>=until) break;
        if (GetLastError()!=ERROR_PIPE_BUSY || !WaitNamedPipeW(pipe,20)) Sleep(5);
    }
    if (end==INVALID_HANDLE_VALUE) return answer;
    ULONG server=0;
    DWORD mode=PIPE_READMODE_MESSAGE,size=0;
    answer.resize(longest);
    bool ok=GetNamedPipeServerProcessId(end,&server)!=FALSE;
    if (ok && server!=expected) {ok=false;SetLastError(ERROR_ACCESS_DENIED);}
    ok=ok && SetNamedPipeHandleState(end,&mode,nullptr,nullptr) &&
        TransactNamedPipe(end,const_cast<wchar_t *>(request.data()),DWORD(request.size()*sizeof(wchar_t)),
                          answer.data(),DWORD(answer.size()*sizeof(wchar_t)),&size,nullptr);
    const DWORD error=GetLastError();
    CloseHandle(end);
    answer.resize(ok?size/sizeof(wchar_t):0);
    if (!ok) SetLastError(error);
    return answer;
}
// A line of the status from a service that checks the account of an
// administrator, so that an earlier one never gets to see a password.
inline constexpr wchar_t accounts[]=L"accounts";
inline bool hex(const std::wstring &text,size_t size) {
    return text.size()==size && text.find_first_not_of(L"0123456789abcdef")==std::wstring::npos;
}
// Settings travel to the administrator's process as records: the length of a
// name and of a value, then both. A value is bytes, and a number has four.
// What a device may do starts with a Grant. Its name and watermark follow.
#pragma pack(push,1)
struct Record {WORD name;DWORD value;};
struct Grant {BYTE version;WORD flags;DWORD duration,idle;LONGLONG until;WORD name,watermark;};
#pragma pack(pop)
enum : WORD {Control=1,Files=2,Gamepads=4,Privacy=8,Local=16,DisplayChanges=32,PowerControls=64,Clipboard=128,
             EveryDisplay=256,ByItself=512,Terminal=1024,Recording=2048,LockAfter=4096,EverySession=8192}; // See Saved::Device.
inline constexpr BYTE grantVersion=2;
// A workspace for which this computer answers with its own key. See src/teamhost.h.
inline constexpr wchar_t teamKey[]=L"TeamKey",teamInfo[]=L"TeamInfo",teamMark[]=L"TeamMark";
// The relays and the proxy of the person who set it up, sealed. See src/relays.h.
inline constexpr wchar_t ways[]=L"Ways";
// The way to the terminal, files and ports that this person's own FluxDesk offers. See src/shelldoor.h.
inline constexpr wchar_t doors[]=L"Doors";
// From which addresses visitors may come: as it was when an administrator set
// this up, and as this person wants it by now. Both count. See src/guard.h.
inline constexpr wchar_t guard[]=L"Guard",guardNow[]=L"GuardNow";
// The permanent password and the Tailscale accounts, sealed, and a digest that
// tells the application whether they are the present ones. See src/entrance.h.
inline constexpr wchar_t entrance[]=L"Entrance",entranceMark[]=L"EntranceMark";
// Who controls this computer through the service now. See src/loopguard.h.
inline constexpr wchar_t visitors[]=L"Visitors";
// Without an administrator someone took a way in away, and may want the new one there.
inline constexpr wchar_t lessened[]=L"Lessened";
#endif

// Safe mode with networking for one start. FluxDesk copies the boot entry that
// runs now, turns on safe mode for the copy only and starts the copy once
// through the boot sequence. The entry that Windows starts by default never
// changes, so the start after that is normal even if FluxDesk does not run in
// safe mode. The service is registered for safe mode while the copy exists,
// and the registration remembers which entry the copy is.
inline constexpr std::string_view safeModeEntry="FluxDesk safe mode";
// What the steps need from Windows, so that a test can play the boot store.
struct BootStore {
    bool safeMode=false; // Windows runs in safe mode now.
    std::function<bool(const std::wstring &arguments,std::string *output)> bcdedit;
    // FluxDesk's registration for safe mode, and the entry it remembers if any.
    std::function<bool(std::wstring &entry)> recall;
    std::function<bool(const std::wstring &entry)> remember;
    std::function<void()> forget;
};
// An identifier as bcdedit writes one, {8-4-4-4-12} hexadecimal digits.
// Nothing else may reach its command line.
template<class Text> bool bootId(const Text &id) {
    if (id.size()!=38 || id[0]!='{' || id[37]!='}') return false;
    for (size_t i=1;i<37;++i) {
        const auto c=id[i];
        const bool dash=i==9 || i==14 || i==19 || i==24;
        if (dash ? c!='-' : !((c>='0' && c<='9') || (c>='a' && c<='f') || (c>='A' && c<='F'))) return false;
    }
    return true;
}
// Every identifier in what bcdedit printed, in lower case and once. Its words
// are translated and in the console's code page, so only identifiers count.
// Zero bytes go first, which makes UTF-16 read the same.
inline std::vector<std::wstring> bootIds(std::string_view text) {
    std::string plain;
    for (char c:text) if (c) plain+=c;
    std::vector<std::wstring> ids;
    for (auto at=plain.find('{');at!=std::string::npos;at=plain.find('{',at+1)) {
        const auto id=std::string_view(plain).substr(at,38);
        if (!bootId(id)) continue;
        std::wstring lower;
        for (char c:id) lower+=wchar_t(c>='A' && c<='F' ? c+32 : c);
        if (std::find(ids.begin(),ids.end(),lower)==ids.end()) ids.push_back(lower);
    }
    return ids;
}
// The entry that `bcdedit /copy` made, or nothing unless it names exactly one.
inline std::wstring copiedEntry(std::string_view text) {
    const auto ids=bootIds(text);
    return ids.size()==1 ? ids[0] : std::wstring();
}
// The entries in `bcdedit /enum` output by identifier, which is the whole value
// on the line under the dashes of a heading, and whether a line of the entry
// has exactly this value after its name. Without /v, bcdedit shows the running
// and the default entry as {current} and {default}, so those are never here.
inline std::vector<std::pair<std::wstring,bool>> bootEntries(std::string_view text,std::string_view value) {
    std::vector<std::pair<std::wstring,bool>> found;
    bool rule=false,inside=false;
    for (size_t at=0;at<text.size();) {
        auto end=text.find('\n',at);
        if (end==std::string_view::npos) end=text.size();
        std::string line;
        for (char c:text.substr(at,end-at)) if (c && c!='\r') line+=c;
        at=end+1;
        while (!line.empty() && (line.back()==' ' || line.back()=='\t')) line.pop_back();
        if (line.empty()) {rule=inside=false;continue;}
        if (line.find_first_not_of('-')==std::string::npos) {rule=true;continue;}
        // The names are translated, so only what follows the first word counts.
        const auto start=line.find_first_not_of(" \t",line.find_first_of(" \t",line.find_first_not_of(" \t")));
        const auto data=start==std::string::npos ? std::string_view() : std::string_view(line).substr(start);
        if (std::exchange(rule,false)) {
            inside=bootId(data);
            if (inside) found.emplace_back(bootIds(data)[0],false);
        } else if (inside && data==value) found.back().second=true;
    }
    return found;
}
// Takes FluxDesk's copy away and then the registration that belongs to it, and
// tells whether both are gone. With `only`, nothing but that copy. Without a
// remembered entry, as after a crash while making one, entries with FluxDesk's
// description go. Never the running or the default entry.
inline bool endSafeBoot(const BootStore &s,const std::wstring &only={}) {
    std::wstring entry;
    if (!s.recall(entry)) return true;
    for (auto &c:entry) if (c>=L'A' && c<=L'F') c=wchar_t(c+32);
    if (!only.empty() && entry!=only) return true;
    std::string text;
    if (!s.bcdedit(L"/enum osloader",&text)) return false;
    const bool known=bootId(entry);
    bool gone=true,listed=false;
    for (const auto &[id,ours]:bootEntries(text,safeModeEntry)) {
        if (known ? id!=entry : !ours) continue;
        listed=true;
        gone=s.bcdedit(L"/delete "+id,nullptr) && gone;
    }
    // Missing from that list, it may have become the running or default entry.
    if (known && !listed) {
        const auto ids=s.bcdedit(L"/enum all /v",&text) ? bootIds(text) : std::vector<std::wstring>{entry};
        gone=std::find(ids.begin(),ids.end(),entry)==ids.end();
    }
    if (gone) s.forget();
    return gone;
}
// Prepares the next start in safe mode with networking. Whatever an earlier
// request left goes first, and a step that fails takes back the ones before.
// The registration comes before the copy, so that a copy whose identifier got
// lost is still known to be FluxDesk's.
inline bool startSafeBoot(const BootStore &s,std::wstring &made) {
    if (s.safeMode || !endSafeBoot(s) || !s.remember(std::wstring())) return false;
    std::string text;
    const auto copy=L"/copy {current} /d \""+std::wstring(safeModeEntry.begin(),safeModeEntry.end())+L"\"";
    const auto entry=s.bcdedit(copy,&text) ? copiedEntry(text) : std::wstring();
    const bool ok=!entry.empty() && s.remember(entry) && s.bcdedit(L"/set "+entry+L" safeboot network",nullptr);
    // Out of the boot menu, so that nobody picks it and normal starts do not wait.
    if (ok) s.bcdedit(L"/displayorder "+entry+L" /remove",nullptr);
    if (ok && s.bcdedit(L"/bootsequence "+entry,nullptr)) {made=entry;return true;}
    if (!entry.empty()) s.bcdedit(L"/delete "+entry,nullptr);
    endSafeBoot(s);
    return false;
}
// The service calls this as it starts. In safe mode the copy is what runs, and
// the start after it is normal by itself, so the copy stays until then.
inline void settleSafeBoot(const BootStore &s) {if (!s.safeMode) endSafeBoot(s);}

#ifdef _WIN32
inline std::wstring safeBootKey() {return std::wstring(L"SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Network\\")+name;}
// bcdedit from the system folder, without a shell. It gets the pipe for what it
// prints and no other handle of this process.
inline bool bcdedit(const std::wstring &arguments,std::string *output) {
    wchar_t system[MAX_PATH]{};
    const auto length=GetSystemDirectoryW(system,MAX_PATH);
    if (!length || length>=MAX_PATH) return false;
    std::wstring line=L"\""+std::wstring(system)+L"\\bcdedit.exe\" "+arguments;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit),nullptr,TRUE};
    HANDLE read=nullptr,write=nullptr;
    if (!CreatePipe(&read,&write,&inherit,0)) return false;
    SetHandleInformation(read,HANDLE_FLAG_INHERIT,0);
    SIZE_T size=0;
    InitializeProcThreadAttributeList(nullptr,1,0,&size);
    std::vector<char> attributes(size);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb=sizeof(start);
    start.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
    start.StartupInfo.hStdOutput=start.StartupInfo.hStdError=write;
    start.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    PROCESS_INFORMATION info{};
    bool ok=false;
    if (size && InitializeProcThreadAttributeList(start.lpAttributeList,1,0,&size)) {
        ok=UpdateProcThreadAttribute(start.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,&write,sizeof(write),nullptr,nullptr) &&
           CreateProcessW(nullptr,line.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|EXTENDED_STARTUPINFO_PRESENT,nullptr,system,
                          &start.StartupInfo,&info);
        DeleteProcThreadAttributeList(start.lpAttributeList);
    }
    CloseHandle(write);
    std::string text;
    if (ok) {
        // Read while it runs, so that a full pipe cannot hold it up.
        const auto until=GetTickCount64()+30000;
        for (bool ended=false;!ended;) {
            ended=WaitForSingleObject(info.hProcess,20)==WAIT_OBJECT_0;
            char part[4096];
            DWORD ready=0,got=0;
            while (PeekNamedPipe(read,nullptr,0,nullptr,&ready,nullptr) && ready && ReadFile(read,part,sizeof(part),&got,nullptr) && got)
                if (text.size()<(1u<<20)) text.append(part,got);
            if (!ended && GetTickCount64()>until) {TerminateProcess(info.hProcess,1);break;}
        }
        DWORD code=1;
        ok=WaitForSingleObject(info.hProcess,0)==WAIT_OBJECT_0 && GetExitCodeProcess(info.hProcess,&code) && !code;
        CloseHandle(info.hThread);CloseHandle(info.hProcess);
    }
    CloseHandle(read);
    if (output) *output=std::move(text);
    return ok;
}
// Windows creates the Option key only in safe mode.
inline bool safeMode() {
    HKEY key=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Option",0,KEY_QUERY_VALUE|KEY_WOW64_64KEY,&key)!=ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}
// The registration lives under HKLM\SYSTEM, which only administrators and the
// system can change, so the entry it remembers can be trusted that far.
inline BootStore bootStore() {
    BootStore s;
    s.safeMode=safeMode();
    s.bcdedit=bcdedit;
    s.recall=[](std::wstring &entry){
        wchar_t text[40]{};
        DWORD type=0,size=sizeof(text);
        const auto found=RegGetValueW(HKEY_LOCAL_MACHINE,safeBootKey().c_str(),L"FluxDesk",RRF_RT_ANY|RRF_SUBKEY_WOW6464KEY,&type,text,&size);
        entry=found==ERROR_SUCCESS && type==REG_SZ ? text : L"";
        // Without that value, an administrator registered the service, not FluxDesk.
        return found==ERROR_SUCCESS || found==ERROR_MORE_DATA;
    };
    s.remember=[](const std::wstring &entry){
        HKEY key=nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,safeBootKey().c_str(),0,nullptr,0,KEY_SET_VALUE|KEY_WOW64_64KEY,nullptr,&key,nullptr)!=ERROR_SUCCESS) return false;
        static constexpr wchar_t kind[]=L"Service";
        const bool ok=RegSetValueExW(key,nullptr,0,REG_SZ,reinterpret_cast<const BYTE *>(kind),sizeof(kind))==ERROR_SUCCESS &&
            RegSetValueExW(key,L"FluxDesk",0,REG_SZ,reinterpret_cast<const BYTE *>(entry.c_str()),DWORD((entry.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS;
        RegCloseKey(key);
        return ok;
    };
    s.forget=[]{RegDeleteKeyExW(HKEY_LOCAL_MACHINE,safeBootKey().c_str(),KEY_WOW64_64KEY,0);};
    return s;
}
inline void settleSafeBoot() {settleSafeBoot(bootStore());}
#endif
}
