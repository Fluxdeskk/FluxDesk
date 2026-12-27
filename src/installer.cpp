#include "installer.h"
#include <windows.h>
#include <tlhelp32.h>
#include <userenv.h>
#include <wtsapi32.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#ifdef _MSC_VER
#pragma comment(lib,"userenv.lib")
#endif

namespace flux {
namespace {
constexpr wchar_t place[]=L"SOFTWARE\\FluxDesk\\Installed";
struct Program {HANDLE process=nullptr;DWORD session=0;bool app=false;};
std::wstring own() {
    std::wstring path(32768,L'\0');
    path.resize(GetModuleFileNameW(nullptr,path.data(),DWORD(path.size())));
    return path;
}
// Full and Lite are in folders of their own, and the folder names the note.
std::wstring note(const std::wstring &folder) {return folder+L" open in";}
// Whatever runs from this folder, except for this program itself.
std::vector<Program> running(const std::wstring &self,const std::wstring &folder) {
    std::vector<Program> found;
    const HANDLE list=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if (list==INVALID_HANDLE_VALUE) return found;
    PROCESSENTRY32W entry{};
    entry.dwSize=sizeof(entry);
    for (BOOL more=Process32FirstW(list,&entry);more;more=Process32NextW(list,&entry)) {
        if (entry.th32ProcessID==GetCurrentProcessId()) continue;
        const HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_TERMINATE|SYNCHRONIZE,FALSE,entry.th32ProcessID);
        if (!process) continue;
        wchar_t path[32768];
        DWORD size=32768;
        Program one{process};
        if (QueryFullProcessImageNameW(process,0,path,&size) && size>folder.size() && !_wcsnicmp(path,folder.c_str(),folder.size()) &&
            ProcessIdToSessionId(entry.th32ProcessID,&one.session)) {
            one.app=!_wcsicmp(path,self.c_str());
            found.push_back(one);
        } else CloseHandle(process);
    }
    CloseHandle(list);
    return found;
}
int close() {
    const auto self=own(),folder=self.substr(0,self.rfind(L'\\')+1);
    std::wstring sessions;
    auto programs=running(self,folder);
    // The settings are on the disk at any time, and sessions open again. A helper for a virtual
    // screen takes it away by itself once the app is gone, so that one gets a moment.
    for (const bool app:{true,false}) for (auto &one:programs) if (one.app==app) {
        if (!app && WaitForSingleObject(one.process,10000)!=WAIT_TIMEOUT) continue;
        if (app && one.session) sessions+=std::to_wstring(one.session)+L" ";
        TerminateProcess(one.process,0);
        WaitForSingleObject(one.process,5000);
    }
    for (auto &one:programs) CloseHandle(one.process);
    HKEY key=nullptr;
    if (!sessions.empty() && RegCreateKeyExW(HKEY_LOCAL_MACHINE,place,0,nullptr,0,KEY_SET_VALUE|KEY_WOW64_64KEY,nullptr,&key,nullptr)==ERROR_SUCCESS) {
        RegSetValueExW(key,note(folder).c_str(),0,REG_SZ,reinterpret_cast<const BYTE *>(sessions.c_str()),DWORD((sessions.size()+1)*sizeof(wchar_t)));
        RegCloseKey(key);
    }
    return 0;
}
int open() {
    const auto self=own(),folder=self.substr(0,self.rfind(L'\\')+1);
    wchar_t sessions[1024]{};
    DWORD size=sizeof(sessions);
    HKEY key=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,place,0,KEY_QUERY_VALUE|KEY_SET_VALUE|KEY_WOW64_64KEY,&key)!=ERROR_SUCCESS) return 0;
    const bool any=RegGetValueW(key,nullptr,note(folder).c_str(),RRF_RT_REG_SZ,nullptr,sessions,&size)==ERROR_SUCCESS;
    RegDeleteValueW(key,note(folder).c_str());
    RegCloseKey(key);
    if (!any) return 0;
    std::vector<DWORD> done;
    for (wchar_t *next=sessions;*next;) {
        wchar_t *end=nullptr;
        const DWORD session=wcstoul(next,&end,10);
        if (end==next) break;
        next=end;
        while (*next==L' ') ++next;
        HANDLE token=nullptr;
        // As the person who is signed in there, without what this process may do.
        if (!session || std::find(done.begin(),done.end(),session)!=done.end() || !WTSQueryUserToken(session,&token)) continue;
        done.push_back(session);
        void *environment=nullptr;
        CreateEnvironmentBlock(&environment,token,FALSE);
        STARTUPINFOW start{};
        start.cb=sizeof(start);
        wchar_t desktop[]=L"winsta0\\default";
        start.lpDesktop=desktop;
        PROCESS_INFORMATION info{};
        auto line=L"\""+self+L"\" --background";
        if (CreateProcessAsUserW(token,self.c_str(),line.data(),nullptr,nullptr,FALSE,CREATE_UNICODE_ENVIRONMENT,environment,folder.c_str(),&start,&info)) {
            CloseHandle(info.hThread);CloseHandle(info.hProcess);
        }
        if (environment) DestroyEnvironmentBlock(environment);
        CloseHandle(token);
    }
    return 0;
}
}
int runInstallerStep(int argc,char **argv) {
    if (argc!=2) return -1;
    if (!std::strcmp(argv[1],"--installer-close")) return close();
    if (!std::strcmp(argv[1],"--installer-open")) return open();
    return -1;
}
}
