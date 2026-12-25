#include "elevation.h"
#include "log.h"
#include "winadmin.h"
#include "winhelper.h"
#include "screenhash.h"
#include "../packaging/screeninput.h"
#include "../packaging/screentask.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QUuid>
#include <algorithm>
#include <mutex>
#include <thread>

// The client side of administrator access. FluxDesk without administrator
// rights asks Windows to start its own helper, FluxScreen.exe as checked
// against the hash of this build, and Windows shows its prompt for that. The
// helper serves a pipe that only this account may open and only this process
// may use, and injects what arrives there until the pipe or this process ends.
namespace flux {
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

// One request. Its thread may outlive it while Windows still shows the prompt,
// and then says nothing.
struct Watch {
    std::mutex mutex;
    std::function<void(Elevation::Event)> tell;
    bool gone=false;
    const std::wstring token=QUuid::createUuid().toString(QUuid::Id128).toStdWString();
    const HANDLE quit=CreateEventW(nullptr,TRUE,FALSE,nullptr),broken=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    ~Watch() {
        if (quit) CloseHandle(quit);
        if (broken) CloseHandle(broken);
    }
    void say(Elevation::Event event) {std::lock_guard lock(mutex);if (!gone && tell) tell(event);}
    bool ended() {std::lock_guard lock(mutex);return gone;}
};
// Where input goes while it is on. Never destroyed, because that thread may
// still run while this process ends.
struct Route {
    std::mutex mutex;
    HANDLE pipe=nullptr;
    const HANDLE written=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    std::shared_ptr<Watch> owner;
};
Route &route() {static auto *one=new Route;return *one;}

// One read or write that gives up after `ms`, or once the request or the helper ends.
bool transfer(HANDLE pipe,HANDLE event,bool reading,void *data,DWORD size,DWORD &done,DWORD ms,
              HANDLE quit=nullptr,HANDLE helper=nullptr) {
    OVERLAPPED o{};o.hEvent=event;
    done=0;
    const BOOL started=reading?ReadFile(pipe,data,size,nullptr,&o):WriteFile(pipe,data,size,nullptr,&o);
    if (!started && GetLastError()!=ERROR_IO_PENDING) return false;
    HANDLE waits[3]{event};
    DWORD count=1;
    if (quit) waits[count++]=quit;
    if (helper) waits[count++]=helper;
    if (WaitForMultipleObjects(count,waits,FALSE,ms)!=WAIT_OBJECT_0) {
        CancelIoEx(pipe,&o);
        GetOverlappedResult(pipe,&o,&done,TRUE);
        return false;
    }
    return GetOverlappedResult(pipe,&o,&done,FALSE)!=FALSE;
}
bool record(const INPUT &e,S::Record &r) {
    if (e.type==INPUT_KEYBOARD && (e.ki.dwFlags&KEYEVENTF_UNICODE)) {
        r.type=S::Type::Text;r.code=e.ki.wScan;r.flags=e.ki.dwFlags&~DWORD(KEYEVENTF_UNICODE);
    } else if (e.type==INPUT_KEYBOARD) {
        r.type=S::Type::Key;r.code=e.ki.wVk;r.scan=e.ki.wScan;r.flags=e.ki.dwFlags;
    } else if (e.type==INPUT_MOUSE) {
        r.type=S::Type::Mouse;r.flags=e.mi.dwFlags;r.data=int32_t(e.mi.mouseData);
        r.x=e.mi.dx;r.y=e.mi.dy;
        // A display that moved a moment ago can put a position just outside.
        if (r.flags&S::absolute) {r.x=std::clamp<int32_t>(r.x,0,65535);r.y=std::clamp<int32_t>(r.y,0,65535);}
    } else return false;
    return S::valid(r);
}
bool deliver(const S::Record *records,size_t count) {
    auto &r=route();
    std::lock_guard lock(r.mutex);
    if (!r.pipe) return false;
    // This process injects others' input the same way, such as a browser guest's, so the helper ends before any
    // of it could arrive, even before the session hears of it. See ElevationBar.
    if (!ElevationBar::held()) {
        uint8_t message[S::maxMessage];
        const auto size=S::pack(records,count,message);
        DWORD done=0;
        if (!size) return false;
        // A helper that stops reading must not hold up the session.
        if (transfer(r.pipe,r.written,false,message,DWORD(size),done,500) && done==size) return true;
    }
    // It is gone or has to go. Its watcher says so, and input goes the ordinary way.
    CloseHandle(std::exchange(r.pipe,nullptr));
    SetEvent(r.owner->broken);
    r.owner.reset();
    return false;
}
bool install(HANDLE pipe,const std::shared_ptr<Watch> &owner) {
    auto &r=route();
    std::lock_guard lock(r.mutex);
    if (r.pipe || owner->ended() || ElevationBar::held()) return false;
    r.pipe=pipe;r.owner=owner;
    return true;
}
void clear(const std::shared_ptr<Watch> &owner) {
    auto &r=route();
    std::lock_guard lock(r.mutex);
    if (!r.pipe || r.owner!=owner) return;
    // Closing the pipe ends the helper, which lets go of what it still holds.
    CloseHandle(std::exchange(r.pipe,nullptr));
    r.owner.reset();
}
// The helper's pipe once it is there. Only the process Windows started for
// this request may serve it, and it answers only after it checked the token
// and that this process is at the other end.
HANDLE open(const Watch &w,HANDLE helper) {
    const auto name=std::wstring(S::pipePrefix)+w.token;
    const auto expected=GetProcessId(helper);
    const HANDLE waits[]{w.quit,helper};
    HANDLE pipe=INVALID_HANDLE_VALUE;
    for (int i=0;i<200 && pipe==INVALID_HANDLE_VALUE;++i) {
        if (const auto which=WaitForMultipleObjects(2,waits,FALSE,i?50:0);which!=WAIT_TIMEOUT) {
            DWORD code=0;
            if (which==WAIT_OBJECT_0+1 && GetExitCodeProcess(helper,&code))
                qCWarning(lcAccess).noquote()<<QString("The administrator input helper ended with exit code %1 before its pipe opened.").arg(code);
            return nullptr;
        }
        // Identification only, so that no other server could act as this account.
        pipe=CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION|FILE_FLAG_OVERLAPPED,nullptr);
    }
    if (pipe==INVALID_HANDLE_VALUE) {
        qCWarning(lcAccess).noquote()<<"The pipe of the administrator input helper did not open within 10 s:"<<Log::systemError(GetLastError());
        return nullptr;
    }
    ULONG server=0;
    DWORD mode=PIPE_READMODE_MESSAGE,done=0;
    auto token=QString::fromStdWString(w.token).toLatin1();
    char answer=0;
    const HANDLE event=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    const bool ok=event && expected && token.size()==qsizetype(S::tokenChars) &&
        GetNamedPipeServerProcessId(pipe,&server) && server==expected && SetNamedPipeHandleState(pipe,&mode,nullptr,nullptr) &&
        transfer(pipe,event,false,token.data(),DWORD(token.size()),done,5000,w.quit,helper) && done==DWORD(token.size()) &&
        transfer(pipe,event,true,&answer,1,done,5000,w.quit,helper) && done==1 && quint8(answer)==S::ready;
    if (event) CloseHandle(event);
    if (!ok && WaitForSingleObject(w.quit,0)!=WAIT_OBJECT_0) {
        if (server && server!=expected)
            qCWarning(lcAccess).noquote()<<QString("Refused the pipe of the administrator input helper: process %1 serves it, not %2.").arg(server).arg(expected);
        else qCWarning(lcAccess)<<"The administrator input helper did not confirm its pipe.";
    }
    if (!ok) {CloseHandle(pipe);return nullptr;}
    return pipe;
}
void watch(std::shared_ptr<Watch> w,HWND owner) {
    const Com com;
    HANDLE helper=nullptr;
    const auto params=std::to_wstring(GetCurrentProcessId())+L" "+w->token+L" input";
    // Windows asks here, for as long as the person takes.
    if (!startElevated(L"FluxScreen.exe",screenHelperHash,params,helper,owner)) {
        const auto error=GetLastError();
        return w->say(error==ERROR_CANCELLED?Elevation::Cancelled:Elevation::Failed);
    }
    // A helper nobody connects to leaves by itself.
    HANDLE pipe=w->ended()?nullptr:open(*w,helper);
    if (!pipe || !install(pipe,w)) {
        if (pipe && !w->ended())
            qCInfo(lcAccess)<<"Administrator access did not start:"<<(ElevationBar::held()?"another participant's input reaches this computer now.":
                                                                      "another administrator access is on.");
        if (pipe) CloseHandle(pipe);
        CloseHandle(helper);
        return w->say(Elevation::Failed);
    }
    w->say(Elevation::Up);
    const HANDLE waits[]{w->quit,helper,w->broken};
    const auto which=WaitForMultipleObjects(3,waits,FALSE,INFINITE);
    clear(w);
    DWORD code=0;
    if (which==WAIT_OBJECT_0+1 && GetExitCodeProcess(helper,&code))
        qCWarning(lcAccess).noquote()<<QString("The administrator input helper ended by itself with exit code %1.").arg(code);
    else if (which==WAIT_OBJECT_0+2 && !w->ended())
        qCWarning(lcAccess)<<"Input stopped reaching the administrator input helper:"<<(ElevationBar::held()?
            "another participant's input reaches this computer.":"its pipe took nothing within 500 ms.");
    CloseHandle(helper);
    if (which!=WAIT_OBJECT_0) w->say(Elevation::Lost);
}
class WindowsElevation final : public Elevation {
public:
    WindowsElevation(HWND owner,std::function<void(Event)> tell) {
        w->tell=std::move(tell);
        try {std::thread([w=w,owner]{watch(w,owner);}).detach();}
        catch (const std::system_error &) {
            // Once whoever asked for this has it.
            if (qApp) QMetaObject::invokeMethod(qApp,[w=w]{w->say(Elevation::Lost);},Qt::QueuedConnection);
        }
    }
    ~WindowsElevation() override {
        {std::lock_guard lock(w->mutex);w->gone=true;w->tell={};}
        SetEvent(w->quit);
        clear(w);
    }
private:
    const std::shared_ptr<Watch> w=std::make_shared<Watch>();
};
}

std::unique_ptr<Elevation> elevateInput(quintptr owner,std::function<void(Elevation::Event)> tell) {
    return std::make_unique<WindowsElevation>(reinterpret_cast<HWND>(owner),std::move(tell));
}
bool elevationSupported() {
    // FluxDesk that runs as administrator reaches those programs anyway.
    return !screentask::administrator() && QFileInfo::exists(QCoreApplication::applicationDirPath()+"/FluxScreen.exe");
}
bool elevatedInput(const INPUT *events,UINT count) {
    S::Record records[S::maxRecords];
    if (!count || count>S::maxRecords) return false;
    for (UINT i=0;i<count;++i) if (!record(events[i],records[i])) return false;
    return deliver(records,count);
}
bool elevatedPen(const POINTER_TYPE_INFO &info) {
    const auto &pen=info.penInfo;
    if (info.type!=PT_PEN || pen.pressure>1024 || pen.rotation>=360 || pen.tiltX<-90 || pen.tiltX>90 ||
        pen.tiltY<-90 || pen.tiltY>90) return false;
    S::Record r;
    r.type=S::Type::Pen;r.flags=pen.pointerInfo.pointerFlags;r.data=int32_t(pen.penFlags);
    r.code=uint16_t(pen.pressure);r.scan=uint16_t(pen.rotation);
    r.x=pen.pointerInfo.ptPixelLocation.x;r.y=pen.pointerInfo.ptPixelLocation.y;
    r.tiltX=int8_t(pen.tiltX);r.tiltY=int8_t(pen.tiltY);
    return deliver(&r,1);
}
}
