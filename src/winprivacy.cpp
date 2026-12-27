#include "privacy.h"
#include "log.h"
#include "../packaging/servicelink.h"
#include <QStringList>
#include <QUuid>
#include <atomic>
#include <system_error>
#include <thread>

namespace flux {
namespace {
// The cover itself is a process that the FluxDesk service starts, because
// Windows lets only that stay above the taskbar and the Start menu.
class WindowsCover final : public Cover {
public:
    WindowsCover(const QString &who,Style style,std::function<void(Event)> tell):clear(style==Clear) {
        token=QUuid::createUuid().toString(QUuid::Id128).toStdWString();
        const auto base=L"Local\\FluxDesk.Curtain."+token;
        const wchar_t *names[]{L".lift",L".lock",L".up",L".ended",L".pen",L".signin"};
        for (int i=0;i<count;++i) events[i]=CreateEventW(nullptr,TRUE,FALSE,(base+names[i]).c_str());
        quit=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        worker=std::thread([this,who=who.left(60).toStdWString(),tell=std::move(tell)]{watch(who,tell);});
    }
    ~WindowsCover() override {
        if (!locked) SetEvent(events[Lift]);
        SetEvent(quit);
        worker.join();
        for (auto event:events) if (event) CloseHandle(event);
        CloseHandle(quit);
    }
    void lock() override {
        // It finishes this on its own, also if this process ends first.
        if (!locked.exchange(true)) SetEvent(events[Lock]);
    }
    void pen(bool used) override {if (used) SetEvent(events[Pen]);else ResetEvent(events[Pen]);}
private:
    enum { Lift, Lock, Shown, Ended, Pen, SignIn, count };
    void watch(const std::wstring &who,const std::function<void(Event)> &tell) {
        const auto reply=fluxservice::ask((clear?L"block ":L"curtain ")+token+who); // A service of an earlier version knows only the first one.
        const DWORD asked=reply.empty()?GetLastError():ERROR_SUCCESS;
        const auto answer=QString::fromStdWString(reply);
        // One process for each desktop that this session can show.
        HANDLE waits[4]{quit,events[Ended]};
        int total=2;
        const auto words=answer.split(' ');
        if (reply.empty()) qCWarning(lcInput).noquote()<<"Privacy mode could not reach the FluxDesk service:"<<Log::systemError(asked);
        else if (words.value(0)!="ok") qCWarning(lcInput).noquote()<<"The FluxDesk service could not start the privacy cover. It answered:"<<answer.left(40);
        if (words.value(0)=="ok") for (const auto &id:words.mid(1,2)) {
            if (auto process=OpenProcess(SYNCHRONIZE,FALSE,id.toULong())) waits[total++]=process;
            else {
                const DWORD error=GetLastError();
                qCWarning(lcInput).noquote()<<"Privacy mode could not watch its cover process"<<id+":"<<Log::systemError(error);
            }
        }
        const bool two=words.size()>2;
        bool up=false;
        Event event=Failed;
        const HANDLE shown[]{events[Shown],events[SignIn]};
        for (int i=0;total==1+words.size() && total>2 && !up && i<300 && WaitForSingleObject(quit,0)!=WAIT_OBJECT_0;++i)
            up=WaitForMultipleObjects(two?2:1,shown,TRUE,20)==WAIT_OBJECT_0;
        if (up) {
            tell(Up);
            const auto which=WaitForMultipleObjects(DWORD(total),waits,FALSE,INFINITE)-WAIT_OBJECT_0;
            event=which==1 || WaitForSingleObject(events[Ended],0)==WAIT_OBJECT_0?EndedHere:Lost;
            if (event==Lost && which>=2 && which<DWORD(total))
                qCWarning(lcInput).noquote()<<"Privacy mode lost its cover: the cover process"<<words.value(int(which)-1)<<"ended.";
            // Someone can end it from the security screen too. The ordinary
            // desktop behind that must lock all the same.
            if (event==EndedHere && !clear) locked=true;
            if (which) SetEvent(events[locked?Lock:Lift]); // Nothing stays half covered.
        } else {
            if (total==1+words.size() && total>2 && WaitForSingleObject(quit,0)!=WAIT_OBJECT_0)
                qCWarning(lcInput)<<"Privacy mode could not cover the displays: the cover did not report that it is up within 6 s.";
            SetEvent(events[Lift]);
        }
        for (int i=2;i<total;++i) CloseHandle(waits[i]);
        if (WaitForSingleObject(quit,0)!=WAIT_OBJECT_0) tell(event);
    }
    const bool clear; // Only the input here is ignored. Nothing is hidden, so nothing gets locked.
    std::wstring token;
    HANDLE events[count]{},quit=nullptr;
    std::atomic_bool locked{false};
    std::thread worker;
};
}
std::unique_ptr<Cover> coverDisplays(const QString &who,Cover::Style style,std::function<void(Cover::Event)> tell) {
    try {return std::make_unique<WindowsCover>(who,style,std::move(tell));}
    catch (const std::system_error &) {return {};} // Windows has no more threads.
}
bool coverSupported() {
    // Earlier versions would show the cover to the viewer too.
    OSVERSIONINFOW version{sizeof(version)};
    using Version=LONG(WINAPI *)(OSVERSIONINFOW *);
    static const bool ok=[&]{
        const auto get=reinterpret_cast<Version>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"RtlGetVersion")));
        const bool recent=get && !get(&version) && version.dwBuildNumber>=19041;
        if (!recent) qCInfo(lcInput)<<"Privacy mode is not available: it needs Windows 10 version 2004 (build 19041) or later.";
        return recent;
    }();
    return ok;
}
}
