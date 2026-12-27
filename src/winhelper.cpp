#include "winhelper.h"
#include "elevation.h"
#include "log.h"
#include "virtualscreen.h"
#include "screenhash.h"
#include "../packaging/screentask.h"
#include <aclapi.h>
#include <shellapi.h>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QUuid>
#include <atomic>

using Microsoft::WRL::ComPtr;
namespace flux {
namespace {
// Open a program without sharing write or delete access, so a verified file
// cannot change before it starts. Never search PATH for it.
HANDLE verified(const std::wstring &exe,const char *expected=screenHelperHash) {
    auto file=CreateFileW(exe.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (file==INVALID_HANDLE_VALUE) return file;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buffer[65536];
    DWORD length=0;
    while (ReadFile(file,buffer,sizeof(buffer),&length,nullptr) && length)
        hash.addData(QByteArrayView(buffer,length));
    if (hash.result().toHex()==expected) return file;
    CloseHandle(file);SetLastError(ERROR_INVALID_DATA);
    return INVALID_HANDLE_VALUE;
}
std::wstring beside(const wchar_t *program) {
    return QDir::toNativeSeparators(QCoreApplication::applicationDirPath()+"/").toStdWString()+program;
}
// The same with a word in the log. The error stays, as callers tell a
// cancelled prompt from a missing file by it.
HANDLE checked(const std::wstring &exe,const wchar_t *program,const char *hash) {
    auto file=verified(exe,hash);
    if (file!=INVALID_HANDLE_VALUE) return file;
    const auto error=GetLastError();
    if (error==ERROR_INVALID_DATA)
        qCWarning(lcAccess).noquote()<<QString::fromWCharArray(program)<<"beside this app does not match this build, so it was not started.";
    else qCWarning(lcAccess).noquote()<<"Could not open"<<QString::fromStdWString(exe)+":"<<Log::systemError(error);
    SetLastError(error);
    return file;
}
// Windows starts a program for another account only if that account can read
// it, and nobody else reads what is in someone's own folder. The program is
// the same for everyone and holds no secrets, so this one file may be read.
bool letOthersRead(std::wstring exe) {
    PACL now=nullptr,next=nullptr;
    PSECURITY_DESCRIPTOR all=nullptr;
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size=sizeof(sid);
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions=FILE_GENERIC_READ|FILE_GENERIC_EXECUTE;
    entry.grfAccessMode=GRANT_ACCESS;
    entry.Trustee.TrusteeForm=TRUSTEE_IS_SID;entry.Trustee.TrusteeType=TRUSTEE_IS_WELL_KNOWN_GROUP;
    entry.Trustee.ptstrName=reinterpret_cast<LPWSTR>(sid);
    const bool ok=CreateWellKnownSid(WinAuthenticatedUserSid,nullptr,sid,&size) &&
        GetNamedSecurityInfoW(exe.c_str(),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&now,nullptr,&all)==ERROR_SUCCESS &&
        SetEntriesInAclW(1,&entry,now,&next)==ERROR_SUCCESS &&
        SetNamedSecurityInfoW(exe.data(),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,next,nullptr)==ERROR_SUCCESS;
    if (next) LocalFree(next);
    if (all) LocalFree(all);
    return ok;
}
bool elevate(const std::wstring &params,HANDLE &process) {
    return startElevated(L"FluxScreen.exe",screenHelperHash,params,process);
}
// The remembered approval only counts for this exact build of the helper.
ComPtr<IRegisteredTask> remembered() {
    auto file=verified(screentask::helper());
    if (file==INVALID_HANDLE_VALUE) {
        static std::atomic_bool told{false};
        if (GetLastError()==ERROR_INVALID_DATA && !told.exchange(true))
            qCInfo(lcAccess)<<"The remembered approval for virtual screens belongs to another build of FluxScreen.exe, so it no longer counts.";
        return {};
    }
    CloseHandle(file); // Only administrators can replace it.
    return screentask::find();
}
}

bool startElevated(const wchar_t *program,const char *hash,const std::wstring &params,HANDLE &process,HWND owner) {
    const auto exe=beside(program);
    auto file=checked(exe,program,hash);
    if (file==INVALID_HANDLE_VALUE) return false;
    bool launched=false;
    if (screentask::administrator()) {
        // Nothing to ask. This also works without a shell, before sign-in.
        auto line=L"\""+exe+L"\" "+params;
        STARTUPINFOW start{};
        start.cb=sizeof(start);
        PROCESS_INFORMATION info{};
        launched=CreateProcessW(exe.c_str(),line.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&start,&info);
        if (launched) {CloseHandle(info.hThread);process=info.hProcess;}
    } else {
        SHELLEXECUTEINFOW start{};
        start.cbSize=sizeof(start);
        start.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
        start.lpVerb=L"runas";start.lpFile=exe.c_str();start.lpParameters=params.c_str();
        start.nShow=SW_HIDE;start.hwnd=owner;
        launched=ShellExecuteExW(&start) && start.hProcess;
        if (launched) process=start.hProcess;
    }
    const auto error=GetLastError();
    CloseHandle(file);
    if (!launched) {
        if (error==ERROR_CANCELLED) qCInfo(lcAccess).noquote()<<"The administrator prompt for"<<QString::fromWCharArray(program)<<"was declined.";
        else qCWarning(lcAccess).noquote()<<"Could not start"<<QString::fromWCharArray(program)<<"as administrator:"<<Log::systemError(error);
        SetLastError(error);
    }
    return launched;
}

bool startAs(const wchar_t *program,const char *hash,const std::wstring &params,const AdminAccount &account,HANDLE output,
             PROCESS_INFORMATION &info,HANDLE &file) {
    QString user,domain;
    const auto exe=beside(program),line=L"\""+exe+L"\" "+params;
    file=INVALID_HANDLE_VALUE;
    // Windows takes no longer line for this.
    if (!account.valid() || !AdminAccount::split(account.name,user,domain) || line.size()>=1024) {SetLastError(ERROR_INVALID_PARAMETER);return false;}
    file=checked(exe,program,hash);
    if (file==INVALID_HANDLE_VALUE) return false;
    // The folder it starts in has to be one that every account can open.
    wchar_t folder[MAX_PATH]{};
    GetSystemDirectoryW(folder,MAX_PATH);
    STARTUPINFOW start{};
    start.cb=sizeof(start);start.dwFlags=STARTF_USESTDHANDLES;start.hStdOutput=output;
    const auto wide=[](const QString &text){return reinterpret_cast<const wchar_t *>(text.utf16());};
    const auto begin=[&] {
        auto text=line; // Windows may write into it.
        return CreateProcessWithLogonW(wide(user),domain.isEmpty()?nullptr:wide(domain),wide(account.password),LOGON_WITH_PROFILE,
                                       exe.c_str(),text.data(),CREATE_SUSPENDED,nullptr,folder,&start,&info)!=FALSE;
    };
    bool launched=begin();
    // The password was right if it got as far as the file.
    if (!launched && GetLastError()==ERROR_ACCESS_DENIED && letOthersRead(exe)) {
        qCInfo(lcAccess).noquote()<<"Other accounts of this computer can read"<<QString::fromWCharArray(program)<<"now, so that Windows can start it for one of them.";
        launched=begin();
    }
    if (!launched) {
        const auto error=GetLastError();
        // Without the name of the account, which is the viewer's.
        qCInfo(lcAccess).noquote()<<"Windows did not start"<<QString::fromWCharArray(program)<<"with the account that the viewer typed:"<<Log::systemError(error);
        CloseHandle(std::exchange(file,INVALID_HANDLE_VALUE));
        SetLastError(error);
    }
    return launched;
}

bool HelperRun::start(HelperLease &lease,const std::wstring &device,bool ask) {
    const auto token=QUuid::createUuid().toString(QUuid::Id128).toStdWString();
    lease.stop=CreateEventW(nullptr,TRUE,FALSE,(L"Local\\FluxDesk.Screen."+token).c_str());
    if (!lease.stop || GetLastError()==ERROR_ALREADY_EXISTS) {
        const DWORD error=lease.stop?DWORD(ERROR_ALREADY_EXISTS):GetLastError();
        qCWarning(lcAccess).noquote()<<"Could not create the stop event of the administrator helper:"<<Log::systemError(error);
        SetLastError(error);
        return false;
    }
    const auto params=std::to_wstring(GetCurrentProcessId())+L" "+token+L" "+device;
    const bool administrator=screentask::administrator();
    if (!administrator && (task=remembered())) {
        const screentask::Text text(params);
        VARIANT value{};
        value.vt=VT_BSTR;value.bstrVal=text;
        const auto ran=task->Run(value,&running);
        if (SUCCEEDED(ran) && running) return true;
        qCWarning(lcAccess).noquote()<<"The remembered approval for the administrator helper did not run"
                                     <<(ask?"and Windows asks instead:":"and is not used:")<<Log::systemError(ran);
        task.Reset();
    }
    if (!administrator && !ask) {SetLastError(ERROR_ELEVATION_REQUIRED);return false;}
    if (!elevate(params,process)) return false;
    lease.process=process;
    return true;
}
bool HelperRun::finished(DWORD &code) {
    if (process) return WaitForSingleObject(process,0)!=WAIT_TIMEOUT && GetExitCodeProcess(process,&code);
    TASK_STATE state=TASK_STATE_UNKNOWN;
    if (SUCCEEDED(running->Refresh()) && SUCCEEDED(running->get_State(&state)) &&
        (state==TASK_STATE_RUNNING || state==TASK_STATE_QUEUED)) return false;
    LONG result=0;
    code=SUCCEEDED(task->get_LastTaskResult(&result)) ? DWORD(result) : 1;
    return true;
}
bool runCameraHelper(const wchar_t *what,DWORD &code) {
    HelperLease lease;
    ComPtr<IRunningTask> running;
    if (const auto task=screentask::administrator()?ComPtr<IRegisteredTask>{}:remembered()) {
        const screentask::Text text(what);
        VARIANT value{};
        value.vt=VT_BSTR;value.bstrVal=text;
        if (SUCCEEDED(task->Run(value,&running)) && running) {
            TASK_STATE state=TASK_STATE_RUNNING;
            for (int i=0;i<300 && SUCCEEDED(running->Refresh()) && SUCCEEDED(running->get_State(&state)) &&
                         (state==TASK_STATE_RUNNING || state==TASK_STATE_QUEUED);++i) Sleep(100);
            // Its result may be that of another helper of the same task. The caller looks at what is there now.
            code=0;
            return true;
        }
    }
    if (!elevate(what,lease.process)) return false;
    if (WaitForSingleObject(lease.process,120000)!=WAIT_OBJECT_0) {SetLastError(ERROR_TIMEOUT);return false;}
    return GetExitCodeProcess(lease.process,&code);
}

ScreenApproval screenApproval() {
    if (screentask::administrator()) return ScreenApproval::NotNeeded;
    const Com com;
    return remembered() ? ScreenApproval::Remembered : ScreenApproval::Missing;
}
bool setScreenApproval(bool remember) {
    const Com com;
    HANDLE process=nullptr;
    if (!elevate(remember ? L"setup "+std::to_wstring(GetCurrentProcessId()) : L"remove",process)) return false;
    DWORD code=1;
    const bool ended=WaitForSingleObject(process,90000)==WAIT_OBJECT_0 && GetExitCodeProcess(process,&code);
    const bool ok=ended && !code;
    CloseHandle(process);
    if (ok) qCInfo(lcAccess)<<(remember?"Virtual screens now open without asking for an administrator.":
                                         "Virtual screens ask for an administrator again.");
    else qCWarning(lcAccess).noquote()<<"FluxScreen.exe could not"<<(remember?"remember":"remove")<<"the approval for virtual screens:"
                                      <<(ended?QString("exit code %1.").arg(code):QString("no answer within 90 s."));
    return ok;
}
}
