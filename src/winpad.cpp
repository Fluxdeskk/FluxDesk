#include "gamepad.h"
#include "log.h"
#include "winhelper.h"
#include <windows.h>
#include <xinput.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <winioctl.h>
#include <algorithm>
#include <thread>

// Virtual controllers use ViGEmBus. Its requests are small, so they are stated
// here. Names and numbers follow BusShared.h of that project.
// Copyright (c) 2016-2023 Nefarius Software Solutions e.U. and Contributors, MIT.
namespace flux {
namespace {
constexpr GUID busClass{0x96E42B22,0xF5E9,0x42F8,{0xB0,0x43,0xED,0x0F,0x93,0x2F,0x01,0x4F}};
constexpr DWORD request(DWORD number,DWORD access) {
    return CTL_CODE(FILE_DEVICE_BUS_EXTENDER,0x801+number,METHOD_BUFFERED,access);
}
constexpr DWORD plugIn=request(0,FILE_WRITE_DATA),unplug=request(1,FILE_WRITE_DATA),checkVersion=request(2,FILE_WRITE_DATA),
    waitReady=request(3,FILE_WRITE_DATA),nextRumble=request(0x200,FILE_READ_DATA|FILE_WRITE_DATA),submit=request(0x201,FILE_WRITE_DATA);
struct Number {ULONG size=sizeof(Number),value=0;};             // A version, or the number of a controller.
struct Plug {ULONG size=sizeof(Plug),serial=0;int kind=0;USHORT vendor=0x045e,product=0x028e;};
struct Report {ULONG size=sizeof(Report),serial=0;USHORT buttons=0;UCHAR left=0,right=0;SHORT sticks[4]{};};
struct Feedback {ULONG size=sizeof(Feedback),serial=0;UCHAR strong=0,weak=0,light=0;};
static_assert(sizeof(Plug)==16 && sizeof(Report)==20 && sizeof(Feedback)==12);

QStringList deviceInterfaces(const GUID &kind) {
    ULONG size=0;
    auto id=kind;
    if (CM_Get_Device_Interface_List_SizeW(&size,&id,nullptr,CM_GET_DEVICE_INTERFACE_LIST_PRESENT)!=CR_SUCCESS || size<2) return {};
    QString list(qsizetype(size),QChar::Null);
    if (CM_Get_Device_Interface_ListW(&id,nullptr,reinterpret_cast<wchar_t *>(list.data()),size,CM_GET_DEVICE_INTERFACE_LIST_PRESENT)!=CR_SUCCESS)
        return {};
    return list.split(QChar::Null,Qt::SkipEmptyParts);
}
struct Handle {
    HANDLE value=nullptr;
    explicit Handle(HANDLE h=nullptr):value(h==INVALID_HANDLE_VALUE?nullptr:h) {}
    Handle(Handle &&other) noexcept:value(std::exchange(other.value,nullptr)) {}
    Handle &operator=(Handle &&other) noexcept {std::swap(value,other.value);return *this;}
    ~Handle() {if (value) CloseHandle(value);}
    explicit operator bool() const {return value!=nullptr;}
};
// One request that may take a while to come back.
struct Pending {
    Handle done{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    OVERLAPPED state{};
    bool waiting=false;
    bool start(HANDLE device,DWORD code,void *in,DWORD inSize,void *out,DWORD outSize) {
        state={};state.hEvent=done.value;ResetEvent(done.value);
        waiting=DeviceIoControl(device,code,in,inSize,out,outSize,nullptr,&state) || GetLastError()==ERROR_IO_PENDING;
        return waiting;
    }
    bool finish(HANDLE device) {
        DWORD size=0;
        waiting=false;
        return GetOverlappedResult(device,&state,&size,TRUE);
    }
    void cancel(HANDLE device) {
        if (!waiting) return;
        CancelIoEx(device,&state);finish(device);
    }
};
class Bus {
    Handle device;
    Pending step;
    HANDLE quit;
public:
    // Setting up a controller can take seconds. `stop` ends the wait.
    explicit Bus(HANDLE stop):quit(stop) {}
    bool open() {
        for (const auto &path:deviceInterfaces(busClass)) {
            device=Handle(CreateFileW(path.toStdWString().c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
                                      OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OVERLAPPED,nullptr));
            Number version;version.value=1;
            if (device && call(checkVersion,version)) return true;
        }
        device=Handle();
        return false;
    }
    template<class T> bool call(DWORD code,T &data,DWORD ms=5000) {
        if (!step.start(device.value,code,&data,sizeof(T),nullptr,0)) return false;
        const HANDLE events[]{step.done.value,quit};
        if (WaitForMultipleObjects(quit?2:1,events,FALSE,ms)!=WAIT_OBJECT_0) {step.cancel(device.value);return false;}
        return step.finish(device.value);
    }
    void unstoppable() {quit=nullptr;}
    HANDLE handle() const {return device.value;}
};
class ViGEmPads final : public VirtualPads {
    struct Slot {
        bool wanted=false;
        PadState state;
    };
    struct Plugged {
        ULONG serial=0;
        PadState sent;
        Pending feedback;
        Feedback motors;
        bool listening=false;
        bool refused=false; // Plugging it in failed, and was logged.
    };
    Rumble rumble;
    std::mutex mutex;
    std::array<Slot,maxPads> slots_;
    Handle changed{CreateEventW(nullptr,FALSE,FALSE,nullptr)},quit{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    std::atomic_bool stopping{false};
    std::thread worker;
    static bool connect(Bus &bus,Plugged &pad) {
        // Other programs may have controllers on the same bus.
        for (ULONG serial=1;serial<=16;++serial) {
            Plug plug;plug.serial=serial;
            if (!bus.call(plugIn,plug)) continue;
            pad.serial=serial;pad.sent={};
            Number ready;ready.value=serial;
            // The driver answers once Windows has set the controller up.
            bus.call(waitReady,ready,15000);
            return true;
        }
        return false;
    }
    void run() {
        Bus bus(quit.value);
        if (!bus.open()) {
            const DWORD error=GetLastError();
            qCWarning(lcInput).noquote()<<"Could not open the ViGEmBus driver, so no virtual controllers appear:"<<Log::systemError(error);
            return;
        }
        std::array<Plugged,maxPads> pads;
        auto remove=[&](Plugged &pad){
            pad.feedback.cancel(bus.handle());pad.listening=false;
            Number gone;gone.value=std::exchange(pad.serial,0);
            bus.call(unplug,gone);
        };
        auto listen=[&](Plugged &pad){
            pad.motors={};pad.motors.serial=pad.serial;
            pad.listening=pad.feedback.start(bus.handle(),nextRumble,&pad.motors,sizeof(pad.motors),&pad.motors,sizeof(pad.motors));
        };
        while (!stopping) {
            std::array<Slot,maxPads> now;
            {
                std::lock_guard lock(mutex);
                now=slots_;
            }
            for (int i=0;i<maxPads && !stopping;++i) {
                auto &pad=pads[size_t(i)];
                const auto &slot=now[size_t(i)];
                if (!slot.wanted && pad.serial) {
                    qCInfo(lcInput)<<"Unplugged virtual controller"<<i+1;
                    remove(pad);rumble(i,0,0);
                }
                if (slot.wanted && !pad.serial) {
                    // Tried again with every change. Logged once until it works.
                    if (connect(bus,pad)) {
                        qCInfo(lcInput)<<"Plugged in virtual controller"<<i+1<<"on ViGEmBus as number"<<pad.serial;
                        pad.refused=false;listen(pad);
                    } else if (!std::exchange(pad.refused,true)) {
                        const DWORD error=GetLastError();
                        qCWarning(lcInput).noquote()<<QString("Could not plug in virtual controller %1: ViGEmBus refused all 16 places, last with %2")
                            .arg(i+1).arg(Log::systemError(error));
                    }
                }
                if (!pad.serial || slot.state==pad.sent) continue;
                Report report;report.serial=pad.serial;
                const auto &s=slot.state;
                report.buttons=s.buttons;report.left=s.left;report.right=s.right;
                report.sticks[0]=s.leftX;report.sticks[1]=s.leftY;report.sticks[2]=s.rightX;report.sticks[3]=s.rightY;
                if (bus.call(submit,report)) pad.sent=s;
            }
            HANDLE events[1+maxPads]{changed.value};
            int owner[1+maxPads]{},count=1;
            for (int i=0;i<maxPads;++i) if (pads[size_t(i)].listening) {events[count]=pads[size_t(i)].feedback.done.value;owner[count++]=i;}
            const auto which=WaitForMultipleObjects(DWORD(count),events,FALSE,1000);
            for (int k=1;k<count;++k) if (which==WAIT_OBJECT_0+DWORD(k)) {
                auto &pad=pads[size_t(owner[k])];
                pad.listening=false;
                if (pad.feedback.finish(bus.handle())) {
                    rumble(owner[k],pad.motors.strong,pad.motors.weak);
                    listen(pad);
                }
            }
        }
        bus.unstoppable();
        for (auto &pad:pads) if (pad.serial) remove(pad);
    }
public:
    explicit ViGEmPads(Rumble r):rumble(std::move(r)) {
        try {worker=std::thread([this]{run();});}
        catch (const std::system_error &) {} // Then there are no gamepads.
    }
    ~ViGEmPads() override {
        stopping=true;SetEvent(quit.value);SetEvent(changed.value);
        if (worker.joinable()) worker.join();
    }
    void set(int index,bool connected,const PadState &state) override {
        {
            std::lock_guard lock(mutex);
            slots_[size_t(index)]={connected,state};
        }
        SetEvent(changed.value);
    }
};

// Xbox controllers and everything that acts like one.
class XboxSource final : public PadSource {
    struct Extended {DWORD packet;XINPUT_GAMEPAD pad;DWORD reserved;};
    using Get=DWORD(WINAPI *)(DWORD,Extended *);
    using Set=DWORD(WINAPI *)(DWORD,XINPUT_VIBRATION *);
    HMODULE library=LoadLibraryExW(L"xinput1_4.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    // The hundredth entry also reports the Guide button. It takes the same
    // arguments and has room for one more field.
    Get get=library ? reinterpret_cast<Get>(GetProcAddress(library,MAKEINTRESOURCEA(100))) : nullptr;
    Set set=library ? reinterpret_cast<Set>(GetProcAddress(library,"XInputSetState")) : nullptr;
    std::array<ULONGLONG,maxPads> absent{};
public:
    XboxSource() {if (!get && library) get=reinterpret_cast<Get>(GetProcAddress(library,"XInputGetState"));}
    ~XboxSource() override {if (library) FreeLibrary(library);}
    void poll(std::array<Pad,maxPads> &pads) override {
        if (!get) return;
        const auto now=GetTickCount64();
        for (int i=0;i<maxPads;++i) {
            // Asking for a missing controller is slow. Look again now and then.
            if (absent[size_t(i)] && now-absent[size_t(i)]<2000) continue;
            Extended x{};
            if (get(DWORD(i),&x)!=ERROR_SUCCESS) {absent[size_t(i)]=now;continue;}
            absent[size_t(i)]=0;
            const auto &p=x.pad;
            pads[size_t(i)]={true,{p.wButtons,p.bLeftTrigger,p.bRightTrigger,p.sThumbLX,p.sThumbLY,p.sThumbRX,p.sThumbRY}};
        }
    }
    void rumble(int index,quint8 strong,quint8 weak) override {
        XINPUT_VIBRATION v{WORD(strong*257),WORD(weak*257)};
        if (set && !absent[size_t(index)]) set(DWORD(index),&v);
    }
};
// DualShock 4 and DualSense, which Windows only knows as HID devices.
class SonySource final : public PadSource {
    struct Device {
        QString path;
        Handle file;
        quint16 product=0;
        bool wireless=false;
        Pending read;
        QByteArray report;
        Pad pad;
    };
    std::vector<std::unique_ptr<Device>> devices;
    std::array<Device *,maxPads> place{};
    ULONGLONG looked=0;
    bool await(Device &d) {
        d.read.state={};d.read.state.hEvent=d.read.done.value;ResetEvent(d.read.done.value);
        d.read.waiting=ReadFile(d.file.value,d.report.data(),DWORD(d.report.size()),nullptr,&d.read.state) || GetLastError()==ERROR_IO_PENDING;
        return d.read.waiting;
    }
    void look() {
        GUID hid{};
        HidD_GetHidGuid(&hid);
        for (const auto &path:deviceInterfaces(hid)) {
            if (!path.contains("054c",Qt::CaseInsensitive) ||
                std::any_of(devices.begin(),devices.end(),[&](const auto &d){return d->path==path;})) continue;
            auto d=std::make_unique<Device>();
            d->path=path;
            d->file=Handle(CreateFileW(path.toStdWString().c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
                                       OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr));
            HIDD_ATTRIBUTES about{};about.Size=sizeof(about);
            PHIDP_PREPARSED_DATA data=nullptr;
            HIDP_CAPS caps{};
            if (!d->file || !HidD_GetAttributes(d->file.value,&about) || about.VendorID!=0x054c ||
                (about.ProductID!=0x05c4 && about.ProductID!=0x09cc && about.ProductID!=0x0ba0 &&
                 about.ProductID!=0x0ce6 && about.ProductID!=0x0df2) || !HidD_GetPreparsedData(d->file.value,&data)) continue;
            HidP_GetCaps(data,&caps);
            HidD_FreePreparsedData(data);
            if (caps.UsagePage!=1 || caps.Usage!=5 || caps.InputReportByteLength<10) continue;
            d->product=about.ProductID;
            d->wireless=caps.InputReportByteLength!=64;
            d->report.resize(caps.InputReportByteLength);
            // Only the latest report matters.
            HidD_SetNumInputBuffers(d->file.value,2);
            if (await(*d)) devices.push_back(std::move(d));
        }
    }
public:
    ~SonySource() override {for (auto &d:devices) d->read.cancel(d->file.value);}
    void poll(std::array<Pad,maxPads> &pads) override {
        if (const auto now=GetTickCount64();!looked || now-looked>2000) {looked=now;look();}
        std::erase_if(devices,[&](const auto &d){
            for (int n=0;n<16 && WaitForSingleObject(d->read.done.value,0)==WAIT_OBJECT_0;++n) {
                if (!d->read.finish(d->file.value)) {
                    for (auto &p:place) if (p==d.get()) p=nullptr;
                    return true;
                }
                if (parsePlayStation(d->product,d->wireless,d->report,d->pad.state)) d->pad.connected=true;
                if (!await(*d)) break;
            }
            return false;
        });
        // After the Xbox controllers, and never moving once in place.
        for (int i=0;i<maxPads;++i) if (place[size_t(i)] && pads[size_t(i)].connected) place[size_t(i)]=nullptr;
        for (const auto &d:devices) {
            if (!d->pad.connected) continue;
            auto mine=std::find(place.begin(),place.end(),d.get());
            for (int i=0;mine==place.end() && i<maxPads;++i)
                if (!place[size_t(i)] && !pads[size_t(i)].connected) {place[size_t(i)]=d.get();mine=place.begin()+i;}
            if (mine!=place.end()) pads[size_t(mine-place.begin())]=d->pad;
        }
    }
    void rumble(int index,quint8 strong,quint8 weak) override {
        auto *d=place[size_t(index)];
        if (!d || d->wireless) return; // Bluetooth reports need a checksum and turn on other features.
        const bool sense=d->product==0x0ce6 || d->product==0x0df2;
        QByteArray out(sense?48:32,0);
        out[0]=char(sense?0x02:0x05);out[1]=char(sense?0x03:0x01);
        out[sense?3:4]=char(weak);out[sense?4:5]=char(strong);
        Pending write;
        write.state.hEvent=write.done.value;
        write.waiting=WriteFile(d->file.value,out.constData(),DWORD(out.size()),nullptr,&write.state) || GetLastError()==ERROR_IO_PENDING;
        if (write.waiting && WaitForSingleObject(write.done.value,50)!=WAIT_OBJECT_0) write.cancel(d->file.value);
        else if (write.waiting) write.finish(d->file.value);
    }
};
}
std::vector<std::unique_ptr<PadSource>> padSources() {
    std::vector<std::unique_ptr<PadSource>> list;
    list.push_back(std::make_unique<XboxSource>());
    list.push_back(std::make_unique<SonySource>());
    return list;
}
bool padsSupported() {return true;}
bool padsReady() {return !deviceInterfaces(busClass).isEmpty();}
std::unique_ptr<VirtualPads> createVirtualPads(VirtualPads::Rumble rumble) {
    if (!padsReady()) {qCWarning(lcInput)<<"Could not create virtual controllers: the ViGEmBus driver is not present.";return {};}
    return std::make_unique<ViGEmPads>(std::move(rumble));
}
PadBus openPadBus(bool ask,const CancelScreen &cancelled) {
    // Viewers of one share use the same bus. The last one to leave removes it.
    static std::mutex one;
    static std::weak_ptr<void> current;
    static std::atomic<qint64> released{0};
    const std::lock_guard lock(one);
    if (auto lease=current.lock()) return {true,lease,{}};
    while (released && micros()-released<5000000 && padsReady()) Sleep(50);
    // Another program may have installed the same driver for good.
    if (padsReady()) return {true,{},{}};
    const Com com;
    HelperRun helper;
    auto lease=std::shared_ptr<HelperLease>(new HelperLease,[](HelperLease *old){delete old;released=micros();});
    if (!helper.start(*lease,L"pads",ask)) {
        const DWORD error=GetLastError();
        qCWarning(lcInput).noquote()<<"Could not start the gamepad helper that installs the ViGEmBus driver:"<<Log::systemError(error);
        return {false,{},
            error==ERROR_CANCELLED ? "Administrator approval was cancelled. Gamepads are off." :
            error==ERROR_ELEVATION_REQUIRED ? "Gamepads need an administrator once. Choose Settings > Startup and sign-in on this computer." :
            "Cannot start the gamepad helper. Extract the complete FluxDesk package and try again."};
    }
    // The first use installs the driver.
    for (const auto until=micros()+60000000;micros()<until && !cancelled->load();Sleep(100)) {
        if (padsReady()) {
            qCInfo(lcInput)<<"The gamepad helper started the ViGEmBus driver.";
            current=lease;return {true,lease,{}};
        }
        DWORD code=0;
        if (helper.finished(code)) {
            qCWarning(lcInput).noquote()<<QString("The gamepad helper ended with exit code %1 before the ViGEmBus driver was ready%2.")
                .arg(code).arg(code==2?QString(": Windows could not install the signed driver"):QString());
            return {false,{},code==2 ? "Windows could not install the signed gamepad driver." :
                                       "Windows could not start the gamepad driver."};
        }
    }
    if (!cancelled->load()) qCWarning(lcInput)<<"The ViGEmBus driver did not start within 60 s.";
    return {false,{},"The gamepad driver did not start in time."};
}
}
