#include "model.h"
#include "colorpass.h"
#include "pointershape.h"
#include "log.h"
#include "winadmin.h"
#include <windows.h>
#include <sas.h>
#include <d3d10.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <QSet>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

using Microsoft::WRL::ComPtr;
namespace flux {
HKL frontLayout(); // winfocus.cpp
bool lockOn(int key);
bool changingVirtualScreen();
namespace {
void require(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }
// An HRESULT for the log, by name where it is one that capture often meets.
QString hresult(HRESULT hr) {
    static const std::pair<HRESULT,const char *> known[]{
        {DXGI_ERROR_ACCESS_LOST,"DXGI_ERROR_ACCESS_LOST"},{DXGI_ERROR_ACCESS_DENIED,"DXGI_ERROR_ACCESS_DENIED"},
        {DXGI_ERROR_UNSUPPORTED,"DXGI_ERROR_UNSUPPORTED"},{DXGI_ERROR_NOT_CURRENTLY_AVAILABLE,"DXGI_ERROR_NOT_CURRENTLY_AVAILABLE"},
        {DXGI_ERROR_SESSION_DISCONNECTED,"DXGI_ERROR_SESSION_DISCONNECTED"},{DXGI_ERROR_INVALID_CALL,"DXGI_ERROR_INVALID_CALL"},
        {DXGI_ERROR_DEVICE_REMOVED,"DXGI_ERROR_DEVICE_REMOVED"},{DXGI_ERROR_DEVICE_HUNG,"DXGI_ERROR_DEVICE_HUNG"},
        {DXGI_ERROR_DEVICE_RESET,"DXGI_ERROR_DEVICE_RESET"},{DXGI_ERROR_DRIVER_INTERNAL_ERROR,"DXGI_ERROR_DRIVER_INTERNAL_ERROR"},
        {E_ACCESSDENIED,"E_ACCESSDENIED"},{E_INVALIDARG,"E_INVALIDARG"},{E_OUTOFMEMORY,"E_OUTOFMEMORY"}};
    for (const auto &[code,name]:known)
        if (code==hr) return QString("%1 (0x%2)").arg(QString::fromLatin1(name)).arg(quint32(hr),8,16,QChar('0'));
    return Log::systemError(hr);
}
QString monitorPath(const wchar_t *name) {
    DISPLAY_DEVICEW device{};
    device.cb=sizeof(device);
    if (!EnumDisplayDevicesW(name,0,&device,EDD_GET_DEVICE_INTERFACE_NAME) ||
        !(device.StateFlags&DISPLAY_DEVICE_ACTIVE)) return {};
    return QString::fromWCharArray(device.DeviceID);
}
std::atomic_bool following{false};
std::function<void()> askSecurity;
std::wstring desktopName(HDESK desktop) {
    wchar_t name[64]{};
    DWORD bytes=0;
    return GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name)-sizeof(wchar_t),&bytes) ? name : L"";
}
// Moves this thread to the desktop people see. The sign-in and lock screens
// have their own, and so do questions for an administrator. Fails for a moment
// while Windows switches. Never works on a thread that has windows.
thread_local DWORD desktopRefusal=0; // Why it last failed, for the log.
bool enterInputDesktop(bool *moved=nullptr) {
    struct Held {
        HDESK desktop=nullptr;
        ~Held() {if (desktop) CloseDesktop(desktop);}
    };
    thread_local Held held;
    auto input=OpenInputDesktop(0,FALSE,GENERIC_ALL);
    if (!input) {desktopRefusal=GetLastError();return false;}
    const bool same=desktopName(input)==desktopName(GetThreadDesktop(GetCurrentThreadId()));
    if (same || !SetThreadDesktop(input)) {if (!same) desktopRefusal=GetLastError();CloseDesktop(input);return same;}
    if (held.desktop) CloseDesktop(held.desktop);
    held.desktop=input;
    if (moved) *moved=true;
    return true;
}
bool defaultDesktop() {
    if (following) return enterInputDesktop();
    auto desktop=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[64]{};
    DWORD bytes=0;
    const bool active=GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name),&bytes)
        && _wcsicmp(name,L"Default")==0;
    CloseDesktop(desktop);
    return active;
}
// The desktop that Windows shows now, for the log.
QString inputDesktop() {
    auto desktop=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if (!desktop) {const auto error=GetLastError();return "an input desktop that cannot be opened ("+Log::systemError(error)+")";}
    const auto name=QString::fromStdWString(desktopName(desktop));
    CloseDesktop(desktop);
    return "the "+(name.isEmpty()?QString("unnamed"):name)+" desktop";
}
BOOL CALLBACK monitor(HMONITOR handle, HDC, LPRECT, LPARAM ptr) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(handle,&info)) return TRUE;
    // Stands in while no display is connected.
    if (!wcscmp(info.szDevice,L"WinDisc")) return TRUE;
    auto &list = *reinterpret_cast<QVector<Display> *>(ptr);
    const auto &r = info.rcMonitor;
    QRect bounds(r.left,r.top,r.right-r.left,r.bottom-r.top);
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    EnumDisplayDevicesW(info.szDevice,0,&device,0);
    Display d{QString::fromWCharArray(info.szDevice),QString::fromWCharArray(device.DeviceString),bounds,bounds.size()};
    d.hardwareId=monitorPath(info.szDevice);
    if (info.dwFlags & MONITORINFOF_PRIMARY) list.prepend(d); else list.append(d);
    return TRUE;
}
class Desktop final : public Capture {
    Display screen;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutput1> original;
    HMONITOR handle=nullptr;
    QString path;
    bool needFull=false,checkGdiOutput=false;
    qint64 retryAfter=0;
    ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> tex, staging;
    // While the display shows HDR, `tex` is linear and `flat` is the same in
    // ordinary color, converted when somebody asks for it.
    std::unique_ptr<ColorPass> pass;
    ComPtr<ID3D11Texture2D> flat;
    bool converted=false;
    float whiteNits=0;
    qint64 whiteAt=0;
    quint32 vendorId = 0;
    D3D11_MAPPED_SUBRESOURCE map{};
    HDC desktop = nullptr, memory = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    void *dib = nullptr;
    qint64 next = 0, lostAt = 0, awayAt = 0, duplicateAt = 0, placeAt = 0;
    // While a virtual screen comes or goes, Windows passes through layouts
    // that are not the final one. Waiting for the display starts over after.
    qint64 rearrangedAt = 0;
    bool rearranging = false;
    int refusals = 0;
    // For the log: tries since the display went away and why the last one
    // failed, and why an HDR desktop is captured in ordinary color.
    int attempts = 0;
    QString lastTry, deepProblem;
    bool rotated = false, unreadable = false;
    bool acquired = false;
    bool sparse = false;
    UINT metadataBytes = 0;
    std::vector<weave::Box> damageList;
    std::vector<DXGI_OUTDUPL_MOVE_RECT> moves;
    std::vector<RECT> dirty;
    void collectDamage() {
        damageList.clear();
        if (!metadataBytes || metadataBytes>1024*1024) return;
        moves.resize(1+metadataBytes/sizeof(DXGI_OUTDUPL_MOVE_RECT));
        dirty.resize(1+metadataBytes/sizeof(RECT));
        UINT mb=0,db=0;
        if (FAILED(dup->GetFrameMoveRects(metadataBytes,moves.data(),&mb)) ||
            FAILED(dup->GetFrameDirtyRects(metadataBytes,dirty.data(),&db))) return;
        auto add = [&](RECT r) {
            const int mask=weave::edge-1;
            int x=r.left & ~mask, y=r.top & ~mask;
            int right=qMin(screen.pixels.width(),int(r.right+mask)&~mask);
            int bottom=qMin(screen.pixels.height(),int(r.bottom+mask)&~mask);
            if (x>=0 && y>=0 && right>x && bottom>y) damageList.push_back({x,y,right-x,bottom-y});
        };
        for (size_t i=0;i<mb/sizeof(moves[0]);++i) add(moves[i].DestinationRect);
        for (size_t i=0;i<db/sizeof(RECT);++i) add(dirty[i]);
    }
    // The display, as the log names it.
    QString label() const {
        return QString("%1 (%2%3x%4 at %5,%6)").arg(screen.id).arg(screen.virtualScreen?"virtual screen, ":"").arg(screen.pixels.width())
            .arg(screen.pixels.height()).arg(screen.bounds.x()).arg(screen.bounds.y());
    }
    QString colors() const {
        return whiteNits>0 ? QString(", in HDR with white at %1 nits").arg(whiteNits) :
               deepProblem.isEmpty() ? QString() : ", in ordinary color although it shows HDR: "+deepProblem;
    }
    // What happened to the display while it is away, for the log.
    QString waited() const {
        QString text=lostAt ? QString("away for %1 after %2 tries").arg(Log::duration((micros()-lostAt)/1000)).arg(attempts) : "not away";
        if (rearrangedAt) text+=QString(", %1 since the last change of layout").arg(Log::duration((micros()-rearrangedAt)/1000));
        if (!lastTry.isEmpty()) text+=", last try: "+lastTry;
        if (const HRESULT removed=device?device->GetDeviceRemovedReason():S_OK;FAILED(removed)) text+=", graphics card removed: "+hresult(removed);
        for (const auto &d:displays()) if (d.id==screen.id)
            return text+QString(". Windows shows it as %1x%2 at %3,%4%5 on %6").arg(d.pixels.width()).arg(d.pixels.height()).arg(d.bounds.x())
                .arg(d.bounds.y()).arg(d.hardwareId==(original?path:screen.hardwareId)?"":" with another monitor").arg(inputDesktop());
        return text+". Windows does not list it, on "+inputDesktop();
    }
    // As require(), and the log says which check failed, with its values.
    template<class F> void keep(bool ok,const char *message,F why) const {
        if (ok) return;
        qCWarning(lcCapture).noquote()<<QString("Stopped capturing %1: %2.").arg(label(),why());
        throw std::runtime_error(message);
    }
    // The first sign that the display went away, before the code waits for it.
    void lose(const QString &why) {
        if (lostAt) return;
        qCInfo(lcCapture).noquote()<<QString("Lost %1: %2. Waiting for it to come back%3.").arg(label(),why)
            .arg(rearranging?" while a virtual screen is added or removed":following?" on the desktop Windows shows":"");
    }
    void back() {
        qCInfo(lcCapture).noquote()<<QString("Capturing %1 again after %2 and %3 tries%4.").arg(label(),Log::duration((micros()-lostAt)/1000))
            .arg(attempts).arg(colors());
        attempts=0;lastTry.clear();
    }
    // The usual interface cuts off everything above 80 nits, and windows on an
    // HDR display are brighter than that. Take its own values there.
    HRESULT openDuplication() {
        dup.Reset();
        whiteNits=hdrWhite(screen.id.toStdWString().c_str());whiteAt=micros();
        deepProblem.clear();
        ComPtr<IDXGIOutput5> modern;
        if (whiteNits>0 && SUCCEEDED(original.As(&modern))) {
            if (!pass) pass=std::make_unique<ColorPass>(device.Get());
            constexpr DXGI_FORMAT linear[]{DXGI_FORMAT_R16G16B16A16_FLOAT};
            HRESULT hr=E_FAIL;
            if (pass->ready() && SUCCEEDED(hr=modern->DuplicateOutput1(device.Get(),0,1,linear,&dup))) return S_OK;
            deepProblem=pass->ready() ? "DuplicateOutput1 failed with "+hresult(hr) : QString("its color conversion is unavailable");
        } else if (whiteNits>0) deepProblem="this Windows has no IDXGIOutput5";
        whiteNits=0;
        return original->DuplicateOutput(device.Get(),&dup);
    }
    ID3D11Texture2D *ordinary() {
        if (whiteNits<=0 || converted) return whiteNits>0 ? flat.Get() : tex.Get();
        if (!flat) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width=UINT(screen.pixels.width());desc.Height=UINT(screen.pixels.height());desc.MipLevels=desc.ArraySize=1;
            desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            const HRESULT made=device->CreateTexture2D(&desc,nullptr,&flat);
            keep(SUCCEEDED(made),"GPU allocation for an HDR display failed.",[&]{return "no texture for its ordinary colors: "+hresult(made);});
        }
        keep(pass->ordinary(tex.Get(),flat.Get(),whiteNits),"Cannot convert the colors of this HDR display.",
             []{return QString("its HDR colors could not be converted");});
        converted=true;
        return flat.Get();
    }
    bool duplicate() {
        ComPtr<IDXGIFactory1> factory;
        HRESULT hr=S_OK;
        if (FAILED(hr=CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {lastTry="CreateDXGIFactory1 failed with "+hresult(hr);return false;}
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i=0; factory->EnumAdapters1(i,adapter.ReleaseAndGetAddressOf())==S_OK; ++i) {
            ComPtr<IDXGIOutput> output;
            for (UINT j=0; adapter->EnumOutputs(j,output.ReleaseAndGetAddressOf())==S_OK; ++j) {
                DXGI_OUTPUT_DESC desc{};
                if (FAILED(output->GetDesc(&desc)) || QString::fromWCharArray(desc.DeviceName)!=screen.id) continue;
                if (desc.Rotation!=DXGI_MODE_ROTATION_IDENTITY) {
                    rotated=true;lastTry=QString("it is rotated (DXGI rotation %1)").arg(int(desc.Rotation));return false;
                }
                DXGI_ADAPTER_DESC1 gpu{};
                adapter->GetDesc1(&gpu);
                vendorId = gpu.VendorId;
                const auto card=QString::fromWCharArray(gpu.Description);
                ComPtr<IDXGIOutput1> out;
                if (FAILED(hr=output.As(&out)) || FAILED(hr=D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,
                    nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context))) {
                    lastTry="Direct3D 11 on "+card+" failed with "+hresult(hr);return false;
                }
                // An encoder uses it from threads of its own.
                ComPtr<ID3D10Multithread> threads;
                if (SUCCEEDED(device.As(&threads))) threads->SetMultithreadProtected(TRUE);
                // Copying the screen is short, and must not wait behind a game that fills the card.
                ComPtr<IDXGIDevice> shared;
                if (SUCCEEDED(device.As(&shared))) shared->SetGPUThreadPriority(7);
                // What was made with the device of an earlier attempt goes with it.
                pass.reset();flat.Reset();
                original=std::move(out);
                if (FAILED(hr=openDuplication())) {original.Reset();lastTry="DuplicateOutput on "+card+" failed with "+hresult(hr);return false;}
                handle=desc.Monitor;
                path=monitorPath(desc.DeviceName);
                qCInfo(lcCapture).noquote()<<QString("Capturing %1 by desktop duplication on %2%3.").arg(label(),card,colors());
                lastTry.clear();
                return true;
            }
        }
        lastTry="no graphics card lists it";
        return false;
    }
    // DXGI may invalidate duplication when an application toggles full
    // screen. Retry once on the original output and device only. Never
    // switch desktops, follow a replacement display or fall back to GDI.
    bool restoreOutput() {
        if (!original || !handle || path.isEmpty() || micros()<retryAfter ||
            FAILED(device->GetDeviceRemovedReason()) || !defaultDesktop()) return false;
        DXGI_OUTPUT_DESC desc{};
        if (FAILED(original->GetDesc(&desc)) || !desc.AttachedToDesktop || (desc.Monitor!=handle && !screen.virtualScreen) ||
            desc.Rotation!=DXGI_MODE_ROTATION_IDENTITY || QString::fromWCharArray(desc.DeviceName)!=screen.id ||
            monitorPath(desc.DeviceName)!=path) return false;
        const auto &r=desc.DesktopCoordinates;
        if (!placed({r.left,r.top,r.right-r.left,r.bottom-r.top})) return false;
        if (FAILED(openDuplication()) || !defaultDesktop()) return false;
        retryAfter=micros()+5000000;
        needFull=true;
        return true;
    }
    // Whether the display is still the one it was. It may move: someone may
    // arrange the displays, and Windows closes the gap when one is removed.
    // The callers check that it is the same monitor.
    bool placed(QRect now) {
        if (now.size()==screen.bounds.size()) screen.bounds=now;
        return now==screen.bounds;
    }
    // UAC and a monitor hotplug can invalidate the duplication object
    // more than once. During local setup only, wait for the same physical
    // path, bounds and device to return on the ordinary user desktop.
    bool sameOutput() {
        const auto name=screen.id.toStdWString();
        const auto &expected=original ? path : screen.hardwareId;
        if (expected.isEmpty() || monitorPath(name.c_str())!=expected) return false;
        MONITORINFOEXW info{};
        info.cbSize=sizeof(info);
        const auto center=screen.bounds.center();
        auto monitor=MonitorFromPoint({center.x(),center.y()},MONITOR_DEFAULTTONULL);
        if (monitor && GetMonitorInfoW(monitor,&info) && name==info.szDevice) {
            const auto &r=info.rcMonitor;
            return placed({r.left,r.top,r.right-r.left,r.bottom-r.top});
        }
        for (const auto &d:displays()) if (d.id==screen.id) return placed(d.bounds);
        return false;
    }
    // How long the display has been away. A virtual screen that is still being
    // added or removed doesn't count, as Windows puts the layout back after.
    qint64 away() const {return micros()-qMax(lostAt,rearrangedAt);}
    // After a change of layout Windows may hand out new objects for the same
    // output. Look for it again on the same graphics card, so that the device
    // and the encoder made with it stay valid.
    void refreshOutput() {
        ComPtr<IDXGIDevice> gpu;
        ComPtr<IDXGIAdapter> adapter;
        if (!device || FAILED(device.As(&gpu)) || FAILED(gpu->GetAdapter(&adapter))) return;
        ComPtr<IDXGIOutput> output;
        for (UINT i=0; adapter->EnumOutputs(i,output.ReleaseAndGetAddressOf())==S_OK; ++i) {
            DXGI_OUTPUT_DESC desc{};
            ComPtr<IDXGIOutput1> out;
            if (SUCCEEDED(output->GetDesc(&desc)) && QString::fromWCharArray(desc.DeviceName)==screen.id &&
                desc.AttachedToDesktop && desc.Rotation==DXGI_MODE_ROTATION_IDENTITY && SUCCEEDED(output.As(&out))) {
                // The callers found the same monitor in the same place.
                original=std::move(out);
                handle=desc.Monitor;
                return;
            }
        }
    }
    // Duplicate the display again, but only once it has its own size again.
    // While Windows adds a monitor it can show a passing resolution for a
    // moment, before or after the bounds that sameOutput() checked change.
    bool reopen() {
        refreshOutput();
        if (const HRESULT hr=openDuplication();FAILED(hr)) {lastTry="DuplicateOutput failed with "+hresult(hr);return false;}
        DXGI_OUTDUPL_DESC desc{};
        dup->GetDesc(&desc);
        // Some drivers leave these out. Only a mode that is there can differ.
        const QSize mode(int(desc.ModeDesc.Width),int(desc.ModeDesc.Height));
        if ((mode.isEmpty() || mode==screen.pixels) &&
            (desc.Rotation==DXGI_MODE_ROTATION_IDENTITY || desc.Rotation==DXGI_MODE_ROTATION_UNSPECIFIED)) return true;
        lastTry=QString("duplication offered %1x%2 with DXGI rotation %3").arg(mode.width()).arg(mode.height()).arg(int(desc.Rotation));
        dup.Reset();
        return false;
    }
    bool recoverHotplug(int ms) {
        dup.Reset();
        if (!lostAt) lostAt=micros();
        ++attempts;
        if (defaultDesktop() && sameOutput() && SUCCEEDED(device->GetDeviceRemovedReason()) && reopen()) {
            back();
            needFull=true;
            retryAfter=lostAt=0;
            closeGdi();
        } else if (following && micros()-lostAt>1500000 && defaultDesktop()) {
            // Someone who waits at the sign-in screen needs a picture. A new
            // resolution or graphics card takes a new session, but not one
            // that Windows shows only while it adds a virtual screen.
            keep((rearranging || !resized()) && (away()<12000000 || desktop),"The display on this computer changed.",[&]{
                return QString(!rearranging && resized()?"its resolution changed":"it stayed away without a GDI picture")+", "+waited();});
            if (sameOutput()) {
                if (!desktop) qCInfo(lcCapture).noquote()<<"Capturing"<<label()<<"through GDI until desktop duplication works again.";
                duplicateAt=micros()+3000000;
                openGdi();
            } else Sleep(DWORD(qBound(1,ms,50)));
        } else Sleep(DWORD(qBound(1,ms,50)));
        return false;
    }
    // A game that turns HDR on or off takes the display away for some seconds.
    // Wait for the same one only, and never while the computer is locked.
    bool regain(int ms) {
        if (!lostAt) lostAt=micros();
        ++attempts;
        keep(defaultDesktop() && away()<8000000,"The desktop was locked or changed. Start a new share.",[&]{
            return QString(defaultDesktop()?"it stayed away too long":"Windows shows another desktop")+", "+waited();});
        if (sameOutput() && reopen()) needFull=true;
        else {dup.Reset();Sleep(DWORD(qBound(1,ms,50)));}
        return false;
    }
    bool resized() const {
        const auto now=displays();
        return std::any_of(now.begin(),now.end(),[&](const Display &d){return d.id==screen.id && d.pixels!=screen.pixels;});
    }
    void closeGdi() {
        if (old) SelectObject(memory,old);
        if (bmp) DeleteObject(bmp);
        if (memory) DeleteDC(memory);
        if (desktop) ReleaseDC(nullptr,desktop);
        desktop=memory=nullptr;bmp=nullptr;old=nullptr;dib=nullptr;
    }
    void openGdi() {
        closeGdi();
        desktop = GetDC(nullptr);
        memory = CreateCompatibleDC(desktop);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = screen.pixels.width();
        bi.bmiHeader.biHeight = -screen.pixels.height();
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(desktop,&bi,DIB_RGB_COLORS,&dib,nullptr,0);
        if (memory && bmp) old = SelectObject(memory,bmp);
    }
public:
    explicit Desktop(Display d) : screen(std::move(d)) {
        // Right after a switch the new desktop can take a moment.
        for (int i=0;following && !enterInputDesktop() && i<100;++i) Sleep(50);
        if (duplicate()) return;
        for (int i=0;following && i<10;++i) {
            Sleep(150);
            if (enterInputDesktop() && duplicate()) return;
        }
        // Rotated outputs and some virtual adapters don't support duplication.
        if (rotated) qCInfo(lcCapture).noquote()<<QString("Capturing %1 through GDI, as %2.").arg(label(),lastTry);
        else qCWarning(lcCapture).noquote()<<QString("Capturing %1 through GDI, which is slower, as desktop duplication is unavailable: %2.")
            .arg(label(),lastTry.isEmpty()?"Windows did not switch this thread to the desktop it shows":lastTry);
        lastTry.clear();
        openGdi();
    }
    ~Desktop() override {
        release();
        closeGdi();
    }
    bool acquire(int ms) override {
        release();
        rearranging=changingVirtualScreen();
        if (rearranging) rearrangedAt=micros();
        const bool changing=following || rearranging;
        bool moved=false;
        if (following ? !enterInputDesktop(&moved) : changing && !defaultDesktop()) {
            // Something gave this thread a window. A new session gets a new one.
            if (following && !awayAt) awayAt=micros();
            keep(!following || micros()-awayAt<4000000,"Windows switched to another screen.",[&]{
                return QString("this thread could not follow Windows to %1 for %2: %3").arg(inputDesktop(),Log::duration((micros()-awayAt)/1000),
                    desktopRefusal?Log::systemError(desktopRefusal):QString("no reason given"));});
            Sleep(DWORD(qBound(1,ms,50)));
            return false;
        }
        awayAt=0;
        // A duplication belongs to the desktop it began on. One that began in
        // the middle of a switch would go on showing the old one.
        if (moved && dup) {lose("Windows switched to "+inputDesktop());return recoverHotplug(ms);}
        if (original && !dup && !changing && lostAt) return regain(ms);
        if (original && !dup && (!desktop || micros()>=duplicateAt)) {
            keep(changing,"The original display is no longer available.",[&]{return "its duplication ended outside a change of displays, "+waited();});
            lose("its duplication could not be opened again");
            return recoverHotplug(ms);
        }
        if (moved && desktop) openGdi(); // It belongs to the desktop it came from.
        if (!dup) {
            if (micros() < next) { Sleep(DWORD(qBound(1,int((next-micros()+999)/1000),ms))); return false; }
            next = micros()+16666;
            if (changing) checkGdiOutput=true;
            if (screen.virtualScreen || checkGdiOutput) {
                if (!defaultDesktop() || !sameOutput()) {
                    keep(!following || rearranging || !resized(),"The display on this computer changed.",[&]{
                        return "its resolution changed, "+waited();});
                    if (changing) return false;
                    qCWarning(lcCapture).noquote()<<QString("Stopped capturing %1 through GDI: %2, %3.")
                        .arg(label(),defaultDesktop()?"it is not where it was":"Windows shows another desktop",waited());
                    throw std::runtime_error("The selected display is no longer available.");
                }
                if (!changing) checkGdiOutput=false;
            } else if (micros()>=placeAt) {
                // GDI copies from a place on the desktop, and someone may arrange the displays.
                placeAt=micros()+250000;
                if (defaultDesktop()) sameOutput();
            }
            const bool read=old && dib && BitBlt(memory,0,0,screen.pixels.width(),screen.pixels.height(),desktop,
                    screen.bounds.x(),screen.bounds.y(),SRCCOPY|CAPTUREBLT);
            const DWORD error=read?0:GetLastError();
            // At the sign-in screen this goes on until the desktop allows it.
            if (read!=!unreadable && following) {
                unreadable=!read;
                if (unreadable) qCWarning(lcCapture).noquote()<<QString("GDI cannot read %1 on %2: %3. Trying again.")
                    .arg(label(),inputDesktop(),!old || !dib?QString("it has no bitmap"):Log::systemError(error));
                else qCInfo(lcCapture).noquote()<<"GDI reads"<<label()<<"again.";
            }
            if (!read && following) return false;
            keep(read,"Unable to read this display.",[&]{
                return !old || !dib ? QString("GDI could not make a bitmap of its size") : "BitBlt failed with "+Log::systemError(error);});
            GdiFlush();
            return true;
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> res;
        auto hr = dup->AcquireNextFrame(DWORD(ms),&info,&res);
        if (hr==DXGI_ERROR_WAIT_TIMEOUT) return false;
        if (hr==DXGI_ERROR_ACCESS_LOST && changing) {lose(hresult(hr));return recoverHotplug(ms);}
        // Between two desktops Windows gives other reasons too.
        if (FAILED(hr) && following && ++refusals<40) {lose(hresult(hr));return recoverHotplug(ms);}
        if (hr==DXGI_ERROR_ACCESS_LOST && restoreOutput()) {
            qCInfo(lcCapture).noquote()<<"Desktop duplication of"<<label()<<"was interrupted, and opened again on the same output.";
            return false;
        }
        // While HDR comes on, Windows gives other reasons than that one.
        if (FAILED(hr) && SUCCEEDED(device->GetDeviceRemovedReason())) {lose(hresult(hr));return regain(ms);}
        keep(SUCCEEDED(hr),"The graphics card of this display stopped. Start a new share.",[&]{
            return QString("AcquireNextFrame failed with %1 after %2 refusals, graphics card removed: %3")
                .arg(hresult(hr)).arg(refusals).arg(hresult(device->GetDeviceRemovedReason()));});
        acquired = true;
        refusals = 0;
        damageList.clear();
        if (!info.LastPresentTime.QuadPart) { release(); return false; }
        if (lostAt) back();
        lostAt = 0;
        // No dirty rectangle can cover the gap between two duplications.
        metadataBytes=needFull ? 0 : info.TotalMetadataBufferSize;
        needFull=false;
        const HRESULT texture=res.As(&tex);
        keep(SUCCEEDED(texture),"Cannot access the desktop texture.",[&]{return "its frame is no Direct3D texture: "+hresult(texture);});
        D3D11_TEXTURE2D_DESC desc{};
        tex->GetDesc(&desc);
        const bool same=QSize(int(desc.Width),int(desc.Height))==screen.pixels &&
            desc.Format==(whiteNits>0 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM);
        const auto frame=[&]{return QString("frames of %1x%2 in DXGI format %3 instead of %4").arg(desc.Width).arg(desc.Height)
            .arg(int(desc.Format)).arg(whiteNits>0 ? int(DXGI_FORMAT_R16G16B16A16_FLOAT) : int(DXGI_FORMAT_B8G8R8A8_UNORM));};
        // A passing mode while Windows adds or removes a virtual screen. The
        // layout from before comes back, so wait for it like for a lost one.
        if (!same && rearranging) {
            release();
            lose(frame());
            return recoverHotplug(ms);
        }
        keep(same,"The display resolution or color mode changed.",[&]{return frame()+", "+waited();});
        converted=false;
        // People change this with a slider.
        if (whiteNits>0 && micros()-whiteAt>3000000) {
            whiteAt=micros();
            if (const float now=hdrWhite(screen.id.toStdWString().c_str()); now>0 && now!=whiteNits) {whiteNits=now;metadataBytes=0;}
        }
        return true;
    }
    void *texture() override { return tex ? ordinary() : nullptr; }
    void *deepTexture() override { return whiteNits>0 ? tex.Get() : nullptr; }
    float white() const override { return whiteNits; }
    quint32 vendor() const override { return vendorId; }
    bool nativeDamage() const override { return dup.Get()!=nullptr; }
    std::span<const weave::Box> damage() const override { return damageList; }
    QImage sparsePixels() override {
        if (dup) collectDamage();
        sparse = !damageList.empty() && damageList.size()<64;
        return pixels();
    }
    QImage pixels() override {
        auto s = screen.pixels;
        if (!dup) return QImage(static_cast<uchar *>(dib),s.width(),s.height(),QImage::Format_RGB32);
        if (!staging) {
            D3D11_TEXTURE2D_DESC desc{};
            ordinary()->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            const HRESULT made=device->CreateTexture2D(&desc,nullptr,&staging);
            keep(SUCCEEDED(made),"GPU staging allocation failed.",[&]{return "no texture to read it back: "+hresult(made);});
        }
        if (!map.pData) {
            if (sparse) {
                for (auto r : damageList) {
                    D3D11_BOX b{UINT(r.x),UINT(r.y),0,UINT(r.x+r.width),UINT(r.y+r.height),1};
                    context->CopySubresourceRegion(staging.Get(),0,b.left,b.top,0,ordinary(),0,&b);
                }
            } else context->CopyResource(staging.Get(),ordinary());
            const HRESULT mapped=context->Map(staging.Get(),0,D3D11_MAP_READ,0,&map);
            keep(SUCCEEDED(mapped),"GPU readback failed.",[&]{
                const HRESULT removed=device->GetDeviceRemovedReason();
                return "reading it back failed with "+hresult(mapped)+(FAILED(removed)?", graphics card removed: "+hresult(removed):QString());});
        }
        return QImage(static_cast<uchar *>(map.pData),s.width(),s.height(),map.RowPitch,QImage::Format_RGB32);
    }
    void release() override {
        sparse = false;
        if (map.pData) { context->Unmap(staging.Get(),0); map = {}; }
        tex.Reset();
        if (acquired) { dup->ReleaseFrame(); acquired = false; }
    }
};
constexpr int keypadEnter=VK_RETURN|0x100;
int key(int k) {
    if (k&keypadFlag) {
        k&=~keypadFlag;
        if (k>=Qt::Key_0 && k<=Qt::Key_9) return VK_NUMPAD0+k-Qt::Key_0;
        switch (k) {
        case '+':return VK_ADD; case '-':return VK_SUBTRACT; case '*':return VK_MULTIPLY;
        case '/':return VK_DIVIDE; case '.':case ',':return VK_DECIMAL;
        case Qt::Key_Return:case Qt::Key_Enter:return keypadEnter;
        }
    }
    if ((k>=Qt::Key_A && k<=Qt::Key_Z) || (k>=Qt::Key_0 && k<=Qt::Key_9)) return k;
    if (k>=Qt::Key_F1 && k<=Qt::Key_F24) return VK_F1 + k - Qt::Key_F1;
    switch (k) {
    case Qt::Key_Shift:return VK_SHIFT; case Qt::Key_Control:return VK_CONTROL;
    case Qt::Key_Alt:return VK_MENU; case Qt::Key_AltGr:return VK_RMENU;
    case Qt::Key_Meta:case Qt::Key_Super_L:return VK_LWIN;case Qt::Key_Super_R:return VK_RWIN;
    case Qt::Key_Menu:return VK_APPS; case Qt::Key_NumLock:return VK_NUMLOCK;
    case Qt::Key_ScrollLock:return VK_SCROLL; case Qt::Key_Print:return VK_SNAPSHOT;
    case Qt::Key_Clear:return VK_CLEAR; case Qt::Key_Pause:return VK_PAUSE;
    case Qt::Key_VolumeMute:return VK_VOLUME_MUTE;case Qt::Key_VolumeUp:return VK_VOLUME_UP;
    case Qt::Key_VolumeDown:return VK_VOLUME_DOWN;
    case Qt::Key_MediaTogglePlayPause:case Qt::Key_MediaPlay:case Qt::Key_MediaPause:return VK_MEDIA_PLAY_PAUSE;
    case Qt::Key_MediaNext:return VK_MEDIA_NEXT_TRACK;case Qt::Key_MediaPrevious:return VK_MEDIA_PREV_TRACK;
    case Qt::Key_MediaStop:return VK_MEDIA_STOP;
    case Qt::Key_Backspace:return VK_BACK; case Qt::Key_Tab:case Qt::Key_Backtab:return VK_TAB;
    case Qt::Key_Enter:case Qt::Key_Return:return VK_RETURN; case Qt::Key_Escape:return VK_ESCAPE;
    case Qt::Key_Left:return VK_LEFT; case Qt::Key_Right:return VK_RIGHT;
    case Qt::Key_Down:return VK_DOWN; case Qt::Key_Up:return VK_UP;
    case Qt::Key_PageDown:return VK_NEXT; case Qt::Key_PageUp:return VK_PRIOR;
    case Qt::Key_End:return VK_END; case Qt::Key_Home:return VK_HOME;
    case Qt::Key_Insert:return VK_INSERT; case Qt::Key_Delete:return VK_DELETE;
    case Qt::Key_CapsLock:return VK_CAPITAL; case Qt::Key_Space:return VK_SPACE;
    default:
        // Where the layout of the window in front has this character.
        if (k>32 && k<0x10000) { auto v = VkKeyScanExW(WCHAR(QChar(char16_t(k)).toLower().unicode()),frontLayout()); return v==-1 ? 0 : v&255; }
    }
    return 0;
}
QSet<int> held, buttons;
// Two viewers may act at the same moment, each from a thread of its own.
std::recursive_mutex acting;
void keyboard(int vk,bool down) {
    INPUT e{}; e.type = INPUT_KEYBOARD;
    e.ki.wVk = WORD(vk&255);
    e.ki.wScan = WORD(MapVirtualKeyExW(e.ki.wVk,MAPVK_VK_TO_VSC,frontLayout()));
    if (!down) e.ki.dwFlags |= KEYEVENTF_KEYUP;
    if ((vk>=VK_PRIOR && vk<=VK_DOWN) || vk==VK_DELETE || vk==VK_INSERT || vk==VK_LWIN ||
        vk==VK_RWIN || vk==VK_RMENU || vk==VK_APPS || vk==VK_DIVIDE || vk==keypadEnter ||
        vk==VK_NUMLOCK || vk==VK_SNAPSHOT || (vk>=VK_VOLUME_MUTE && vk<=VK_MEDIA_PLAY_PAUSE))
        e.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    if (!elevatedInput(&e,1)) SendInput(1,&e,sizeof(e));
}
void mouse(DWORD flags, LONG x=0,LONG y=0,DWORD data=0) {
    INPUT e{}; e.type = INPUT_MOUSE;
    e.mi.dx = x; e.mi.dy = y; e.mi.dwFlags = flags; e.mi.mouseData = data;
    if (!elevatedInput(&e,1)) SendInput(1,&e,sizeof(e));
}
void button(int b,bool down) {
    if (b>3) return mouse(down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP,0,0,b==4 ? XBUTTON1 : XBUTTON2);
    DWORD flag = b==1 ? MOUSEEVENTF_LEFTDOWN : b==2 ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_MIDDLEDOWN;
    mouse(down ? flag : flag<<1);
}
POINT place(const QRect &area,quint16 x,quint16 y) {
    return {area.x()+LONG((area.width()-1)*x/65535.0+0.5),area.y()+LONG((area.height()-1)*y/65535.0+0.5)};
}
// A pen that programs see through Windows Ink. Windows 10 1809 added this.
class InkPen {
    using Create=HSYNTHETICPOINTERDEVICE(WINAPI *)(POINTER_INPUT_TYPE,ULONG,POINTER_FEEDBACK_MODE);
    using Inject=BOOL(WINAPI *)(HSYNTHETICPOINTERDEVICE,const POINTER_TYPE_INFO *,UINT32);
    const Create create=reinterpret_cast<Create>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"CreateSyntheticPointerDevice"));
    const Inject inject=reinterpret_cast<Inject>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"InjectSyntheticPointerInput"));
    HSYNTHETICPOINTERDEVICE device=nullptr;
    bool refused=false; // Logged once.
    std::mutex guard;
    PenState last;
    POINT at{};
    qint64 sent=0;
    void pass(POINT point,const PenState &now) {
        const bool near_=now.flags&PenState::Near,down=near_ && now.flags&PenState::Touching;
        const bool was=last.flags&PenState::Near,held=was && last.flags&PenState::Touching;
        if (!near_ && !was) return;
        if (!device && !(device=create(PT_PEN,1,POINTER_FEEDBACK_NONE))) {
            if (!refused) qCWarning(lcInput).noquote()<<"Windows did not create a pen for remote input:"<<Log::systemError(GetLastError());
            refused=true;
            return;
        }
        POINTER_TYPE_INFO info{};
        info.type=PT_PEN;
        auto &pen=info.penInfo;
        auto &pointer=pen.pointerInfo;
        pointer.pointerType=PT_PEN;
        // Positions count from the corner of the whole desktop.
        pointer.ptPixelLocation={point.x-GetSystemMetrics(SM_XVIRTUALSCREEN),point.y-GetSystemMetrics(SM_YVIRTUALSCREEN)};
        pointer.pointerFlags=(near_ ? POINTER_FLAG_INRANGE : 0)|(down ? POINTER_FLAG_INCONTACT : 0)|
            (down && !held ? POINTER_FLAG_DOWN : held && !down ? POINTER_FLAG_UP : POINTER_FLAG_UPDATE);
        pen.penMask=PEN_MASK_PRESSURE|PEN_MASK_ROTATION|PEN_MASK_TILT_X|PEN_MASK_TILT_Y;
        pen.pressure=down ? UINT32(now.pressure*1024/65535) : 0;
        pen.rotation=now.rotation;pen.tiltX=now.tiltX;pen.tiltY=now.tiltY;
        pen.penFlags=(now.flags&PenState::Barrel ? PEN_FLAG_BARREL : 0)|
            (now.flags&PenState::Eraser ? (down ? PEN_FLAG_ERASER|PEN_FLAG_INVERTED : PEN_FLAG_INVERTED) : 0);
        if (!elevatedPen(info)) inject(device,&info,1);
        last=now;at=point;sent=micros();
    }
public:
    bool available() const {return create && inject;}
    void move(POINT point,PenState now) {
        if (!available()) return;
        std::lock_guard lock(guard);
        // The other end of the pen is another tool. One has to leave before
        // the next arrives, and a tip cannot arrive already touching.
        if ((last.flags&PenState::Near) && ((last.flags^now.flags)&PenState::Eraser)) lift();
        if ((now.flags&PenState::Touching) && !(last.flags&PenState::Near)) {
            auto above=now;
            above.flags&=~PenState::Touching;above.pressure=0;
            pass(point,above);
        }
        pass(point,now);
    }
    void lift() {
        if (last.flags&PenState::Touching) {
            auto above=last;
            above.flags&=~PenState::Touching;
            pass(at,above);
        }
        pass(at,{});
    }
    void release() {std::lock_guard lock(guard);lift();}
    // A resting pen sends nothing, but Windows lifts one it does not hear from.
    void keep() {
        std::lock_guard lock(guard);
        if ((last.flags&PenState::Near) && micros()-sent>40000) pass(at,last);
    }
};
InkPen &ink() {static InkPen pen;return pen;}
}
QVector<Display> displays() {
    QVector<Display> list;
    EnumDisplayMonitors(nullptr,nullptr,monitor,reinterpret_cast<LPARAM>(&list));
    return list;
}
bool requestPermissions(bool,QString &why) {
    if (following || defaultDesktop()) return true;
    why="Sign in to your Windows desktop before sharing.";
    return false;
}
bool windowsSecurityAvailable() {
    if (askSecurity) return true;
    // A normal desktop build cannot send secure attention. Only advertise
    // this on an already authorized UIAccess installation and policy.
    HANDLE token=nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
    DWORD access=0,size=0;
    const BOOL ok=GetTokenInformation(token,TokenUIAccess,&access,sizeof(access),&size);
    CloseHandle(token);
    if (!ok || !access) return false;
    DWORD policy=0;
    size=sizeof(policy);
    return RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
                        L"SoftwareSASGeneration",RRF_RT_REG_DWORD,nullptr,&policy,&size)==ERROR_SUCCESS &&
           (policy==2 || policy==3);
}
std::unique_ptr<Capture> capture(const Display &d,int,Sound) { return std::make_unique<Desktop>(d); }
namespace {
// The transport has a window of its own, which ties its thread to the desktop
// it began on. Everything that touches the keyboard, the pointer or the pen
// runs here instead once the process follows the input desktop.
class Stage {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    bool stopping=false;
    std::thread worker{[this]{
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock,[&]{return stopping || !jobs.empty();});
                if (jobs.empty()) return;
                job=std::move(jobs.front());jobs.pop_front();
            }
            // Input that arrives in the middle of a switch is worth a short wait.
            for (int i=0;!enterInputDesktop() && i<20;++i) Sleep(10);
            job();
        }
    }};
public:
    ~Stage() {
        {std::lock_guard lock(mutex);stopping=true;wake.notify_one();}
        worker.join();
    }
    void post(std::function<void()> job) {
        std::lock_guard lock(mutex);
        jobs.push_back(std::move(job));wake.notify_one();
    }
    template<class F> auto ask(F job) {
        std::promise<decltype(job())> answer;
        auto result=answer.get_future();
        post([&]{answer.set_value(job());});
        return result.get();
    }
};
Stage &stage() {static Stage one;return one;}
void injectHere(const Display &d,const Input &in);
void releaseHere();
QPoint cursorHere();
PointerShape shapeHere(quint64 known);
PointerState stateHere();
}
void joinInputDesktop() {if (following) enterInputDesktop();}
void followInputDesktop(std::function<void()> security) {askSecurity=std::move(security);following=true;}
QRect activeWindow() {
    const HWND window=GetForegroundWindow();
    RECT r{};
    if (!window || IsIconic(window) || !GetWindowRect(window,&r)) return {};
    return QRect(QPoint(r.left,r.top),QPoint(r.right-1,r.bottom-1));
}
QPoint cursorPosition() {return following ? stage().ask([]{return cursorHere();}) : cursorHere();}
PointerShape pointerShape(quint64 known) {return following ? stage().ask([known]{return shapeHere(known);}) : shapeHere(known);}
void releaseInput() {if (following) stage().post([]{releaseHere();}); else releaseHere();}
namespace {std::atomic<quint64> passedOn{0};}
quint64 inputsPassed() {return passedOn;}
void inject(const Display &d,Input in) {
    ++passedOn;
    if (in.action==Action::WindowsSecurity && askSecurity) return askSecurity();
    if (following) stage().post([d,in]{injectHere(d,in);}); else injectHere(d,in);
}
bool penSupported() {return ink().available();}
void keepPen() {if (following) stage().post([]{ink().keep();}); else ink().keep();}
PointerState pointerState() {return following ? stage().ask([]{return stateHere();}) : stateHere();}
namespace {
QPoint cursorHere() {
    CURSORINFO ci{sizeof(CURSORINFO)};
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return {-100000,-100000};
    return QPoint(ci.ptScreenPos.x,ci.ptScreenPos.y);
}
// Where the last position from the viewer put the pointer.
std::atomic<qint64> placedAt{-1};
PointerState stateHere() {
    // Without a mouse there never is a pointer, and touch only suppresses it.
    CURSORINFO info{sizeof(CURSORINFO)};
    if (!GetCursorInfo(&info) || info.flags || !GetSystemMetrics(SM_MOUSEPRESENT)) return PointerState::Shown;
    // A program that turns a view keeps the pointer in its window, or puts it
    // back after every motion.
    const RECT all{GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),
                   GetSystemMetrics(SM_XVIRTUALSCREEN)+GetSystemMetrics(SM_CXVIRTUALSCREEN),
                   GetSystemMetrics(SM_YVIRTUALSCREEN)+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    RECT clip{};
    if (GetClipCursor(&clip) && (clip.left>all.left || clip.top>all.top || clip.right<all.right || clip.bottom<all.bottom)) return PointerState::Held;
    const auto placed=placedAt.load();
    if (placed!=-1 && (std::abs(info.ptScreenPos.x-LONG(qint32(placed>>32)))>3 || std::abs(info.ptScreenPos.y-LONG(qint32(quint32(placed))))>3))
        return PointerState::Held;
    return PointerState::Hidden;
}
// The picture of a pointer that is none of the usual ones.
QImage pictureOf(HCURSOR cursor,QPoint &hot) {
    ICONINFO icon{};
    if (!GetIconInfo(cursor,&icon)) return {};
    hot=QPoint(int(icon.xHotspot),int(icon.yHotspot));
    BITMAP about{};
    QImage picture;
    const bool colored=icon.hbmColor;
    if (GetObjectW(colored?icon.hbmColor:icon.hbmMask,sizeof(about),&about) && about.bmWidth>0 && about.bmHeight>0 && about.bmWidth<=256 && about.bmHeight<=512) {
        // Without colors the mask is twice as high: what stays, then what turns.
        const QSize size(about.bmWidth,colored?about.bmHeight:about.bmHeight/2);
        const auto read=[&](HBITMAP from,int height){
            BITMAPINFO info{};
            info.bmiHeader={sizeof(BITMAPINFOHEADER),about.bmWidth,-height,1,32,BI_RGB,0,0,0,0,0};
            std::vector<QRgb> pixels(std::size_t(about.bmWidth)*std::size_t(height));
            HDC screen=GetDC(nullptr);
            const bool ok=GetDIBits(screen,from,0,UINT(height),pixels.data(),&info,DIB_RGB_COLORS)==height;
            ReleaseDC(nullptr,screen);
            if (!ok) pixels.clear();
            return pixels;
        };
        const auto count=std::size_t(size.width())*std::size_t(size.height());
        auto mask=read(icon.hbmMask,colored?size.height():2*size.height());
        auto color=colored?read(icon.hbmColor,size.height()):std::vector<QRgb>();
        if (!colored && mask.size()==2*count) for (std::size_t i=0;i<count;++i) color.push_back(mask[count+i]&0xffffffu);
        if (mask.size()>=count && color.size()==count) {
            std::vector<bool> keep(count);
            for (std::size_t i=0;i<count;++i) keep[i]=mask[i]&0xffffffu;
            picture=pointerPicture(size,keep,color);
        }
    }
    if (icon.hbmColor) DeleteObject(icon.hbmColor);
    if (icon.hbmMask) DeleteObject(icon.hbmMask);
    return picture;
}
PointerShape shapeHere(quint64 known) {
    CURSORINFO info{sizeof(CURSORINFO)};
    // A hidden pointer keeps its last shape on the viewer.
    if (!GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING) || !info.hCursor) return {known};
    PointerShape shape{quint64(reinterpret_cast<uintptr_t>(info.hCursor))};
    if (shape.key==known) return shape;
    static const std::pair<LPCWSTR,Qt::CursorShape> standard[]{
        {IDC_ARROW,Qt::ArrowCursor},{IDC_IBEAM,Qt::IBeamCursor},{IDC_HAND,Qt::PointingHandCursor},{IDC_WAIT,Qt::WaitCursor},
        {IDC_APPSTARTING,Qt::BusyCursor},{IDC_CROSS,Qt::CrossCursor},{IDC_SIZEALL,Qt::SizeAllCursor},{IDC_SIZENS,Qt::SizeVerCursor},
        {IDC_SIZEWE,Qt::SizeHorCursor},{IDC_SIZENWSE,Qt::SizeFDiagCursor},{IDC_SIZENESW,Qt::SizeBDiagCursor},{IDC_NO,Qt::ForbiddenCursor}};
    for (const auto &[name,qt]:standard) if (LoadCursorW(nullptr,name)==info.hCursor) {shape.system=qt;return shape;}
    shape.image=pictureOf(info.hCursor,shape.hot);
    if (shape.image.isNull()) return {known};
    // Messages carry up to 128 pixels, and Accessibility can make it larger.
    if (const int most=qMax(shape.image.width(),shape.image.height());most>128) {
        shape.image=shape.image.scaled(shape.image.size()*128/most,Qt::KeepAspectRatio,Qt::SmoothTransformation);
        shape.hot=shape.hot*128/most;
    }
    shape.hot={qBound(0,shape.hot.x(),shape.image.width()-1),qBound(0,shape.hot.y(),shape.image.height()-1)};
    // One that nobody can see becomes an arrow, see Link::tellShape.
    return shape;
}
void releaseHere() {
    const std::lock_guard one(acting);
    ink().release();
    for (int k : std::as_const(held)) keyboard(k,false);
    for (int b : std::as_const(buttons)) button(b,false);
    held.clear(); buttons.clear();
}
void injectHere(const Display &d,const Input &in) {
    const std::lock_guard one(acting);
    if (in.action==Action::WindowsSecurity) {
        if (windowsSecurityAvailable() && defaultDesktop()) SendSAS(TRUE);
        return;
    }
    if (in.action==Action::Release) { releaseHere(); return; }
    if (in.action==Action::Locks) {
        for (const auto &[bit,vk]:{std::pair{int(CapsLock),VK_CAPITAL},{int(NumLock),VK_NUMLOCK},{int(ScrollLock),VK_SCROLL}})
            if ((in.code>>8&bit) && lockOn(vk)!=bool(in.code&bit)) {keyboard(vk,true);keyboard(vk,false);}
        return;
    }
    if (in.action==Action::Text) {
        if (!textScalar(in.code)) return;
        const char32_t scalar=in.code;
        const auto units=QString::fromUcs4(&scalar,1);
        INPUT events[4]{};
        UINT count=0;
        for (QChar unit:units) {
            INPUT down{};
            down.type=INPUT_KEYBOARD;
            down.ki.wScan=unit.unicode();
            down.ki.dwFlags=KEYEVENTF_UNICODE;
            events[count++]=down;
            down.ki.dwFlags|=KEYEVENTF_KEYUP;
            events[count++]=down;
        }
        if (!elevatedInput(events,count)) SendInput(count,events,sizeof(INPUT));
        return;
    }
    if (in.action==Action::KeyUp || in.action==Action::KeyDown) {
        bool down = in.action==Action::KeyDown;
        // A key goes up as it went down. Another window may have another layout.
        static QHash<int,int> pressed;
        int k = down ? key(in.code) : pressed.value(in.code,0);
        if (!down && !k) k = key(in.code);
        if (!k) return;
        if (down) pressed.insert(in.code,k); else pressed.remove(in.code);
        if (down) held.insert(k); else if (!held.remove(k)) return;
        keyboard(k,down);
        return;
    }
    if (in.action==Action::Pen) return ink().move(place(d.bounds,in.x,in.y),in.pen);
    auto norm = [](int start,int len,int x,int extent,int val){
        return LONG((start-x+(len-1)*val/65535.0+0.5)*65536.0/extent);
    };
    auto r = d.bounds;
    if (!in.free) {
        LONG x = norm(r.x(),r.width(),GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_CXVIRTUALSCREEN),in.x);
        LONG y = norm(r.y(),r.height(),GetSystemMetrics(SM_YVIRTUALSCREEN),GetSystemMetrics(SM_CYVIRTUALSCREEN),in.y);
        mouse(MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK,x,y);
        const auto spot=spotOn(r,in.x,in.y);
        placedAt=qint64(spot.x())<<32|quint32(spot.y());
    } else if (in.action==Action::Move) {
        placedAt=-1;
        mouse(MOUSEEVENTF_MOVE,in.distance().x(),in.distance().y());
    }
    // Windows counts to the right, and Qt to the left.
    if (in.action==Action::Pan) mouse(MOUSEEVENTF_HWHEEL,0,0,DWORD(-qBound(-2400,in.code,2400)));
    if (in.action==Action::Scroll) mouse(MOUSEEVENTF_WHEEL,0,0,DWORD(qBound(-2400,in.code,2400)));
    if ((in.action==Action::Down || in.action==Action::Up) && in.code>=1 && in.code<=mouseButtons) {
        bool down = in.action==Action::Down;
        if (down) buttons.insert(in.code); else if (!buttons.remove(in.code)) return;
        button(in.code,down);
    }
}
}
int nativeKey(int value) {
    int vk=key(value);
    return vk?vk:-1;
}
}
