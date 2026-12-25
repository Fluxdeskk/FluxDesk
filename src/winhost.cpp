#include "hostcontrol.h"
#include "log.h"
#include "../packaging/servicelink.h"
#include <QCoreApplication>
#include <QTimer>
#include <reason.h>

// Display modes as a dynamic change that Windows does not write to the
// registry, so a restart forgets it. Restart and shutdown as a planned
// shutdown that lets programs in this session ask to save their work.
namespace flux {
namespace {
DisplayMode modeOf(const DEVMODEW &m) {
    // One or zero means the hardware's default rate.
    return {{int(m.dmPelsWidth),int(m.dmPelsHeight)},m.dmDisplayFrequency>1?int(m.dmDisplayFrequency)*100:0,false};
}
// The same color depth and orientation as now. Interlaced modes flicker.
bool alike(const DEVMODEW &m,const DEVMODEW &now) {
    if (m.dmBitsPerPel!=now.dmBitsPerPel || (m.dmDisplayFlags&DM_INTERLACED)) return false;
    return !(now.dmFields&DM_DISPLAYORIENTATION) || !(m.dmFields&DM_DISPLAYORIENTATION) ||
           m.dmDisplayOrientation==now.dmDisplayOrientation;
}
template<class F> void eachMode(const std::wstring &name,F f) {
    DEVMODEW m{};
    m.dmSize=sizeof(m);
    for (DWORD i=0;EnumDisplaySettingsExW(name.c_str(),i,&m,0);++i) {
        if (!f(m)) return;
        m=DEVMODEW{};m.dmSize=sizeof(m);
    }
}
class WinModes final : public Resolutions {
public:
    QVector<DisplayMode> modes(const Display &d,int &current) override {
        current=-1;
        if (d.virtualScreen || d.portal || !d.id.startsWith("\\\\.\\")) return {};
        const auto name=d.id.toStdWString();
        DEVMODEW now{};
        now.dmSize=sizeof(now);
        if (!EnumDisplaySettingsExW(name.c_str(),ENUM_CURRENT_SETTINGS,&now,0)) return {};
        QVector<DisplayMode> result;
        eachMode(name,[&](const DEVMODEW &m){
            if (alike(m,now) && !result.contains(modeOf(m))) result.append(modeOf(m));
            return true;
        });
        current=int(result.indexOf(modeOf(now)));
        return result;
    }
    bool set(const Display &d,const DisplayMode &mode) override {
        const auto name=d.id.toStdWString();
        DEVMODEW now{};
        now.dmSize=sizeof(now);
        const auto wanted=QString("%1 to %2").arg(d.id,describe(mode));
        if (!EnumDisplaySettingsExW(name.c_str(),ENUM_CURRENT_SETTINGS,&now,0)) {
            qCWarning(lcCapture).noquote()<<"Could not change"<<wanted+": Windows does not tell its current mode.";
            return false;
        }
        bool done=false,found=false;
        eachMode(name,[&](DEVMODEW m){
            if (!alike(m,now) || modeOf(m)!=mode) return true;
            m.dmFields=DM_PELSWIDTH|DM_PELSHEIGHT|DM_BITSPERPEL|DM_DISPLAYFREQUENCY;
            const LONG result=ChangeDisplaySettingsExW(name.c_str(),&m,nullptr,0,nullptr);
            done=result==DISP_CHANGE_SUCCESSFUL;found=true;
            if (done) qCInfo(lcCapture).noquote()<<"Changed"<<wanted+".";
            else qCWarning(lcCapture).noquote()<<"Windows did not change"<<wanted+": ChangeDisplaySettingsEx gave"<<result;
            return false;
        });
        if (!found) qCWarning(lcCapture).noquote()<<"Could not change"<<wanted+": Windows no longer offers that mode.";
        return done;
    }
    QVector<Display> displays() override {return flux::displays();}
};
bool token(DWORD access,HANDLE &handle) {return OpenProcessToken(GetCurrentProcess(),access,&handle);}
bool shutdownRight() {
    HANDLE handle=nullptr;
    if (!token(TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY,handle)) {
        qCWarning(lcAccess).noquote()<<"Cannot open this process's token for the shutdown right:"<<Log::systemError(GetLastError());
        return false;
    }
    TOKEN_PRIVILEGES p{};
    p.PrivilegeCount=1;p.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;
    const bool ok=LookupPrivilegeValueW(nullptr,SE_SHUTDOWN_NAME,&p.Privileges[0].Luid) &&
        AdjustTokenPrivileges(handle,FALSE,&p,0,nullptr,nullptr) && GetLastError()==ERROR_SUCCESS;
    const auto error=GetLastError();
    CloseHandle(handle);
    if (!ok) qCWarning(lcAccess).noquote()<<"Windows did not grant the shutdown right:"<<Log::systemError(error);
    return ok;
}
// Run as administrator, or as the system from the FluxDesk service.
bool elevated() {
    HANDLE handle=nullptr;
    if (!token(TOKEN_QUERY,handle)) return false;
    TOKEN_ELEVATION e{};
    DWORD size=0;
    const bool ok=GetTokenInformation(handle,TokenElevation,&e,sizeof(e),&size) && e.TokenIsElevated;
    CloseHandle(handle);
    return ok;
}
// Only the service starts in safe mode, so only it can bring a device back.
bool serviceInstalled() {
    auto manager=OpenSCManagerW(nullptr,nullptr,SC_MANAGER_CONNECT);
    if (!manager) return false;
    auto service=OpenServiceW(manager,fluxservice::name,SERVICE_QUERY_STATUS);
    if (service) CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return service!=nullptr;
}
QString reasonText(DWORD code) {
    wchar_t *text=nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER|FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,nullptr,code,0,
                   reinterpret_cast<wchar_t *>(&text),0,nullptr);
    const auto result=text?QString::fromWCharArray(text).trimmed():QString("error %1").arg(code);
    if (text) LocalFree(text);
    return result;
}
// Restarting in safe mode changes the boot entries, which is also what programs
// do that encrypt a computer, so security software stops it or the whole app.
// A build for your own computers can have it: -DFLUX_SAFE_MODE=ON.
#ifdef FLUX_SAFE_MODE
constexpr bool safeModeOffered=true;
#else
constexpr bool safeModeOffered=false;
#endif
class WinPower final : public Power {
public:
    // Not in safe mode, where the copy of the boot entry is what runs.
    int actions() override {return Restart|ShutDown|(safeModeOffered && elevated() && serviceInstalled() && !fluxservice::safeMode()?SafeMode:0);}
    void act(PowerAction action,std::function<void(QString)> done) override {
        if (!qApp) return done("FluxDesk is not ready.");
        QMetaObject::invokeMethod(qApp,[action,done]{
            if (!shutdownRight()) return done("Windows did not let FluxDesk "+powerName(action)+" this computer.");
            std::wstring entry;
            if (action==SafeMode && !safeModeOffered) return done("This version does not restart in safe mode.");
            if constexpr (safeModeOffered) if (action==SafeMode && (!elevated() || !fluxservice::startSafeBoot(fluxservice::bootStore(),entry))) {
                qCWarning(lcAccess).noquote()<<"Could not prepare a restart in safe mode:"<<(elevated() ?
                    "the boot entry for safe mode could not be made." : "FluxDesk does not run as an administrator.");
                return done("Windows could not prepare safe mode with networking. It needs an administrator.");
            }
            const DWORD reason=SHTDN_REASON_FLAG_PLANNED|SHTDN_REASON_MAJOR_OTHER|SHTDN_REASON_MINOR_OTHER;
            // Programs of other people signed in here close without asking.
            DWORD error=InitiateShutdownW(nullptr,nullptr,0,(action==ShutDown?SHUTDOWN_POWEROFF:SHUTDOWN_RESTART)|SHUTDOWN_FORCE_OTHERS,reason);
            if (error!=ERROR_SUCCESS && ExitWindowsEx(action==ShutDown?EWX_POWEROFF:EWX_REBOOT,reason)) error=ERROR_SUCCESS;
            if (error!=ERROR_SUCCESS) {
                const auto fallback=GetLastError();
                qCWarning(lcAccess).noquote()<<QString("Windows did not %1: InitiateShutdown gave %2, ExitWindowsEx %3.")
                    .arg(powerName(action),Log::systemError(error),Log::systemError(fallback));
                if constexpr (safeModeOffered) if (action==SafeMode) fluxservice::endSafeBoot(fluxservice::bootStore(),entry);
                return done("Windows did not "+powerName(action)+": "+reasonText(error));
            }
            // Still here five minutes later, someone cancelled the restart. A
            // later restart must not end up in safe mode by surprise.
            if constexpr (safeModeOffered) if (action==SafeMode) QTimer::singleShot(300000,qApp,[entry]{
                qCInfo(lcAccess)<<"The restart did not happen within 5 minutes. The next start is an ordinary one again.";
                fluxservice::endSafeBoot(fluxservice::bootStore(),entry);
            });
            qCInfo(lcAccess).noquote()<<QString("Windows accepted the request to %1 this computer.").arg(powerName(action));
            setPowerStarting();
            done({});
        },Qt::QueuedConnection);
    }
};
}
std::shared_ptr<Resolutions> resolutions() {return std::make_shared<WinModes>();}
std::shared_ptr<Power> powerControl() {return std::make_shared<WinPower>();}
}
