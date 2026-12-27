#include "winhelper.h"
#include "log.h"
#include "virtualscreen.h"
#include "screenhash.h"
#include "../packaging/screentask.h"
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
    const auto exe=QDir::toNativeSeparators(QCoreApplication::applicationDirPath()+"/").toStdWString()+program;
    auto file=verified(exe,hash);
    if (file==INVALID_HANDLE_VALUE) {
        // Callers tell a cancelled prompt from a missing file by the error, so it stays.
        const auto error=GetLastError();
        if (error==ERROR_INVALID_DATA)
            qCWarning(lcAccess).noquote()<<QString::fromWCharArray(program)<<"beside this app does not match this build, so it was not started.";
        else qCWarning(lcAccess).noquote()<<"Could not open"<<QString::fromStdWString(exe)+":"<<Log::systemError(error);
        SetLastError(error);
        return false;
    }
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
