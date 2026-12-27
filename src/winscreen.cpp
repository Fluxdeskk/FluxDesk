#include "rescue.h"
#include "virtualscreen.h"
#include "arrange.h"
#include "log.h"
#include "winhelper.h"
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <QSet>
#include <QThreadPool>
#include <algorithm>
#include <mutex>
#include <vector>

namespace flux {
namespace {
std::atomic<int> changes{0};
std::atomic<qint64> calmAfter{0};
struct Change {
    Change() {++changes;}
    ~Change() {calmAfter=micros()+5000000;--changes;}
};
// One change to the desktop at a time. The bits are the screens this process
// has open, and those it has closed but Windows still shows.
std::mutex desk;
std::atomic<quint32> opened{0},closing{0};
constexpr quint32 bit(int slot) {return 1u<<slot;}
constexpr wchar_t instance[]=L"SWD\\FluxDesk\\Screen";
// Screens as "1, 3", for the log.
QString slotList(quint32 bits) {
    QStringList list;
    for (int slot=1;slot<32;++slot) if (bits&bit(slot)) list<<QString::number(slot);
    return list.isEmpty() ? QString("none") : list.join(", ");
}
QString place(const Display &d) {
    return QString("%1 %2x%3 at %4,%5").arg(d.id).arg(d.pixels.width()).arg(d.pixels.height()).arg(d.bounds.x()).arg(d.bounds.y());
}

// Every screen has a software device of its own, numbered from the second one.
// Identify the device behind a monitor, or zero. A newly connected physical
// display must never be substituted for it.
int slotOf(const wchar_t *monitor) {
    if (!*monitor) return 0;
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    ULONG size=sizeof(id);
    DEVPROPTYPE type=0;
    DEVINST device{};
    if (CM_Get_Device_Interface_PropertyW(monitor,&DEVPKEY_Device_InstanceId,
            &type,reinterpret_cast<PBYTE>(id),&size,0)!=CR_SUCCESS || type!=DEVPROP_TYPE_STRING ||
        CM_Locate_DevNodeW(&device,id,CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS) return 0;
    constexpr size_t length=std::size(instance)-1;
    for (int level=0;level<4;++level) {
        DEVINST parent{};
        if (CM_Get_Parent(&parent,device,0)!=CR_SUCCESS ||
            CM_Get_Device_IDW(parent,id,MAX_DEVICE_ID_LEN,0)!=CR_SUCCESS) break;
        if (!_wcsnicmp(id,instance,length)) {
            if (!id[length]) return 1;
            const int slot=_wtoi(id+length);
            return slot>1 && slot<32?slot:0;
        }
        device=parent;
    }
    return 0;
}
int slotOf(const DISPLAYCONFIG_PATH_INFO &path) {
    if (!path.targetInfo.targetAvailable) return 0;
    DISPLAYCONFIG_TARGET_DEVICE_NAME name{};
    name.header={DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,sizeof(name),path.targetInfo.adapterId,path.targetInfo.id};
    return DisplayConfigGetDeviceInfo(&name.header)==ERROR_SUCCESS ? slotOf(name.monitorDevicePath) : 0;
}
// The display configuration. Windows often starts by duplicating an existing
// desktop onto a new monitor. While duplicated, it lists the monitor under the
// graphics card of that desktop, with no other source to extend onto. Find the
// monitor by its own device path, never by adapter.
struct Layout {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    std::vector<int> owners; // The FluxDesk screen each active path leads to.
    static Layout query(UINT32 flags) {
        // Hotplug can invalidate the buffer sizes between the two calls.
        for (int attempt=0;attempt<5;++attempt) {
            Layout now;
            UINT32 paths=0,modes=0;
            if (GetDisplayConfigBufferSizes(flags,&paths,&modes)!=ERROR_SUCCESS) return {};
            now.paths.resize(paths);now.modes.resize(modes);
            const auto result=QueryDisplayConfig(flags,&paths,now.paths.data(),&modes,now.modes.data(),nullptr);
            now.paths.resize(paths);now.modes.resize(modes);
            if (result==ERROR_SUCCESS) return now;
            if (result!=ERROR_INSUFFICIENT_BUFFER) return {};
        }
        return {};
    }
    static Layout active() {
        auto now=query(QDC_ONLY_ACTIVE_PATHS);
        for (const auto &path:now.paths) now.owners.push_back(slotOf(path));
        return now;
    }
    const DISPLAYCONFIG_SOURCE_MODE *source(size_t path) const {
        const auto index=paths[path].sourceInfo.modeInfoIdx;
        return index<modes.size() && modes[index].infoType==DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ? &modes[index].sourceMode : nullptr;
    }
    // Only these screens besides the physical displays. Those that no longer
    // hang together move up to fill the gap that another one leaves.
    Layout only(quint32 which) const {
        Layout result;
        std::vector<UINT32> moved(modes.size(),DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
        for (size_t i=0;i<paths.size();++i) {
            if (owners[i] && !(which&bit(owners[i]))) continue;
            auto path=paths[i];
            const auto keep=[&](UINT32 &index) {
                if (index>=modes.size()) return;
                if (moved[index]==DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
                    moved[index]=UINT32(result.modes.size());
                    result.modes.push_back(modes[index]);
                }
                index=moved[index];
            };
            keep(path.sourceInfo.modeInfoIdx);
            keep(path.targetInfo.modeInfoIdx);
            result.paths.push_back(path);result.owners.push_back(owners[i]);
        }
        result.close();
        return result;
    }
    // Every desktop once, the one to stay in place first: the main display, or
    // else a physical one.
    std::vector<UINT32> desktops() const {
        std::vector<UINT32> found;
        std::vector<int> rank;
        for (size_t i=0;i<paths.size();++i) {
            const auto *here=source(i);
            const auto index=paths[i].sourceInfo.modeInfoIdx;
            if (!here || std::find(found.begin(),found.end(),index)!=found.end()) continue;
            const int order=!here->position.x && !here->position.y ? 0 : owners[i] ? 2 : 1;
            const auto at=std::upper_bound(rank.begin(),rank.end(),order)-rank.begin();
            found.insert(found.begin()+at,index);rank.insert(rank.begin()+at,order);
        }
        return found;
    }
    void close() {
        const auto list=desktops();
        QVector<QRect> areas;
        for (const auto index:list) {
            const auto &m=modes[index].sourceMode;
            areas.append(QRect(m.position.x,m.position.y,int(m.width),int(m.height)));
        }
        areas=Arrange::around(Arrange::settle(areas),0);
        for (size_t i=0;i<list.size();++i) modes[list[i]].sourceMode.position={areas[qsizetype(i)].x(),areas[qsizetype(i)].y()};
    }
    // Whether the same monitors show the same parts of the desktop.
    bool matches(const Layout &other) const {
        if (paths.size()!=other.paths.size()) return false;
        for (size_t i=0;i<paths.size();++i) {
            const auto &target=paths[i].targetInfo;
            size_t k=0;
            while (k<other.paths.size() && (other.paths[k].targetInfo.id!=target.id ||
                   memcmp(&other.paths[k].targetInfo.adapterId,&target.adapterId,sizeof(LUID)))) ++k;
            if (k==other.paths.size()) return false;
            const auto *a=source(i),*b=other.source(k);
            if (!a || !b || a->position.x!=b->position.x || a->position.y!=b->position.y ||
                a->width!=b->width || a->height!=b->height) return false;
        }
        return true;
    }
};
bool sameSource(const DISPLAYCONFIG_PATH_INFO &a,const DISPLAYCONFIG_PATH_INFO &b) {
    const auto &x=a.sourceInfo,&y=b.sourceInfo;
    return x.id==y.id && x.adapterId.LowPart==y.adapterId.LowPart && x.adapterId.HighPart==y.adapterId.HighPart;
}
// Screens that Windows shows or could show, whoever added them.
quint32 connected() {
    quint32 result=0;
    const auto all=Layout::query(QDC_ALL_PATHS);
    // A monitor is listed once for every source it could use.
    QSet<quint64> seen;
    for (const auto &path:all.paths) {
        const auto &t=path.targetInfo;
        const auto key=quint64(t.adapterId.LowPart)<<32|t.id;
        if (!t.targetAvailable || seen.contains(key)) continue;
        seen.insert(key);
        if (const int slot=slotOf(path)) result|=bit(slot);
    }
    return result;
}
// The monitor's own desktop, or empty while it is detached or a duplicate.
QString extendedName(int slot) {
    const auto active=Layout::active();
    for (size_t i=0;i<active.paths.size();++i) {
        if (active.owners[i]!=slot) continue;
        const auto &path=active.paths[i];
        if (std::count_if(active.paths.begin(),active.paths.end(),[&](const auto &other){return sameSource(path,other);})!=1) return {};
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(name),path.sourceInfo.adapterId,path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&name.header)==ERROR_SUCCESS) return QString::fromWCharArray(name.viewGdiDeviceName);
    }
    return {};
}
// Windows forgets it when a monitor comes or goes, unless it is to stay.
bool apply(Layout layout,bool lasting=false) {
    joinInputDesktop();
    const LONG result=SetDisplayConfig(UINT32(layout.paths.size()),layout.paths.data(),UINT32(layout.modes.size()),layout.modes.data(),
                                       SDC_APPLY|SDC_USE_SUPPLIED_DISPLAY_CONFIG|SDC_ALLOW_CHANGES|(lasting?SDC_SAVE_TO_DATABASE:0));
    // Refusals are part of finding a layout that Windows takes.
    if (result!=ERROR_SUCCESS)
        qCDebug(lcCapture).noquote()<<"Windows refused a layout of"<<layout.paths.size()<<"paths:"<<Log::systemError(result);
    return result==ERROR_SUCCESS;
}
// One of several screens was closed. Windows chooses its own layout for what
// remains and may duplicate a desktop. Put the others back beside each other.
void closeGap(int slot,const Layout &before) {
    Change changing;
    const std::lock_guard lock(desk);
    auto until=micros()+10000000;
    while (connected()&bit(slot)) {
        if (micros()>=until) {
            qCWarning(lcCapture).noquote()<<QString("Virtual screen slot %1 was still connected 10 s after it closed. "
                                                    "The other displays keep the layout Windows gave them.").arg(slot);
            return;
        }
        Sleep(100);
    }
    closing&=~bit(slot);
    until=micros()+12000000;
    int calm=0;
    for (;calm<3 && micros()<until;Sleep(250)) {
        // Another one may have been closed in the meantime.
        const auto wanted=before.only(opened);
        if (std::none_of(wanted.owners.begin(),wanted.owners.end(),[](int owner){return owner!=0;})) return;
        if (Layout::active().matches(wanted)) ++calm;
        else {calm=0;apply(wanted);}
    }
    if (calm<3) qCWarning(lcCapture).noquote()<<QString("Could not put virtual screen slots %1 back beside each other within 12 s "
                                                         "after slot %2 closed.").arg(slotList(opened)).arg(slot);
}
QRect areaOf(const QString &id) {
    for (const auto &d:displays()) if (!id.isEmpty() && d.id==id) return d.bounds;
    return {};
}
struct Lease {
    HelperLease helper;
    int slot=0;
    ~Lease() {
        if (!helper.stop) return;
        if (slot) qCInfo(lcCapture).noquote()<<QString("Removing virtual screen slot %1.").arg(slot);
        calmAfter=micros()+5000000;
        Layout before;
        if (slot) {
            closing|=bit(slot);
            if (opened&=~bit(slot)) before=Layout::active();
        }
        // Windows would minimise what is on it, and remember it for the screen.
        if (slot) if (const auto area=areaOf(extendedName(slot));!area.isEmpty()) Rescue::bringHome(QString::number(slot),area);
        helper.release();
        if (!before.paths.empty()) QThreadPool::globalInstance()->start([slot=slot,before]{closeGap(slot,before);});
    }
};
// Apply the layout from before the monitor arrived plus one screen beside it.
// This also undoes a resolution change made to duplicate the desktop. The
// layout is temporary, so Windows forgets it when the monitor is removed.
// Gives the size it applied, or none. Without `detach`, a screen that already
// extends the desktop stays as it is when Windows refuses every size.
QSize extend(const Layout &original,QPoint place,int slot,bool detach=true) {
    const auto all=Layout::query(QDC_ALL_PATHS);
    for (auto path:all.paths) {
        if (std::any_of(original.paths.begin(),original.paths.end(),
            [&](const auto &used){return sameSource(path,used);}) || slotOf(path)!=slot) continue;
        // At 120 Hz a change waits half as long for the picture it appears in.
        for (const QSize size:virtualSizes()) for (const UINT32 rate:{120u,60u}) {
            auto next=original;
            DISPLAYCONFIG_MODE_INFO mode{};
            mode.infoType=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
            mode.id=path.sourceInfo.id;mode.adapterId=path.sourceInfo.adapterId;
            mode.sourceMode={UINT32(size.width()),UINT32(size.height()),DISPLAYCONFIG_PIXELFORMAT_32BPP,{place.x(),place.y()}};
            path.sourceInfo.modeInfoIdx=UINT32(next.modes.size());
            path.targetInfo.modeInfoIdx=DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
            path.targetInfo.rotation=DISPLAYCONFIG_ROTATION_IDENTITY;
            path.targetInfo.scaling=DISPLAYCONFIG_SCALING_PREFERRED;
            // A rate is only valid together with a scan line order.
            path.targetInfo.refreshRate={rate,1};
            path.targetInfo.scanLineOrdering=DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
            path.flags=DISPLAYCONFIG_PATH_ACTIVE;
            next.modes.push_back(mode);next.paths.push_back(path);
            if (apply(std::move(next))) return size;
        }
    }
    // Only a duplicate is on offer. Restoring the original layout detaches the
    // monitor, which then gets a source of its own for the next attempt.
    if (detach && !original.paths.empty()) apply(original);
    return {};
}
// Why a new screen is not yet in place beside the others, for the log.
QString unsettled(int slot,const QVector<Display> &before,QSize wanted) {
    const auto name=extendedName(slot);
    if (name.isEmpty()) return "Windows shows its monitor only as a duplicate or detached";
    const auto current=displays();
    const auto added=std::find_if(current.begin(),current.end(),[&](const Display &d){return d.id==name;});
    if (added==current.end()) return "Windows lists no display named "+name;
    QStringList problems;
    if (added->hardwareId.isEmpty()) problems<<"it has no monitor path";
    if (added->pixels!=wanted) problems<<QString("it is not %1x%2").arg(wanted.width()).arg(wanted.height());
    for (const auto &old:before) {
        const auto now=std::find_if(current.begin(),current.end(),[&](const Display &d){return d.id==old.id;});
        if (now==current.end()) problems<<old.id+" is gone";
        else if (now->bounds!=old.bounds || now->pixels!=old.pixels || now->hardwareId!=old.hardwareId)
            problems<<place(old)+" became "+place(*now);
        else if (now->bounds.intersects(added->bounds)) problems<<"it overlaps "+old.id;
    }
    if (current.size()!=before.size()+1) problems<<QString("Windows lists %1 displays, not %2").arg(current.size()).arg(before.size()+1);
    return place(*added)+": "+(problems.isEmpty()?QString("it did not stay in place"):problems.join(", "));
}
}

bool changingVirtualScreen() {return changes.load()>0 || micros()<calmAfter.load();}

void wakeDisplays() {SetThreadExecutionState(ES_DISPLAY_REQUIRED|ES_SYSTEM_REQUIRED);}
VirtualScreen createVirtualScreen(const CancelScreen &cancelled) {
    joinInputDesktop();
    std::unique_lock turn(desk,std::defer_lock);
    while (!turn.try_lock()) {
        if (cancelled->load()) return {};
        Sleep(50);
    }
    if (cancelled->load()) return {};
    // Windows takes a moment to drop a screen that was just removed. Wait for
    // the same displays twice in a row, because this layout is restored later.
    auto before=displays();
    const auto begun=micros();
    quint32 taken=0;
    for (int calm=0;calm<2;) {
        Sleep(200);
        if (cancelled->load()) return {};
        if (micros()-begun>=10000000) {
            qCWarning(lcCapture).noquote()<<QString("The displays kept changing for 10 s before a virtual screen could be added: %1 displays, "
                "FluxDesk screens connected: %2, open here: %3, closing: %4.").arg(before.size()).arg(slotList(taken),slotList(opened),slotList(closing));
            return VirtualScreen::failed("The displays on this computer are changing. Try again in a moment.");
        }
        auto now=displays();
        taken=connected();
        closing&=taken;
        // A screen nobody here knows is either about to go, after a restart of
        // this app, or belongs to another edition. The first takes no time.
        const bool going=(taken&closing) || ((taken&~opened) && micros()-begun<3000000);
        calm=!going && now.size()==before.size() && (now.isEmpty() || displaysIntact(before,now)) ? calm+1 : 0;
        before=std::move(now);
    }
    int slot=1;
    while (slot<31 && ((taken|opened)&bit(slot))) ++slot;
    const auto beside=Arrange::beside(before);
    // A separate VDD installation may be configured for multiple monitors
    // or a custom EDID. Leave its machine-wide settings untouched.
    DWORD bytes=0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver",L"VDDPATH",
            RRF_RT_ANY,nullptr,nullptr,&bytes)==ERROR_SUCCESS ||
        GetFileAttributesW(L"C:\\VirtualDisplayDriver\\vdd_settings.xml")!=INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(L"C:\\VirtualDisplayDriver\\option.txt")!=INVALID_FILE_ATTRIBUTES)
        return VirtualScreen::failed("A separately configured Virtual Display Driver is already installed.");
    // Both are empty on a computer without a monitor. This becomes its only one.
    const auto original=Layout::active();
    if (before.isEmpty()!=original.paths.empty()) {
        qCWarning(lcCapture).noquote()<<QString("Cannot add a virtual screen: Windows lists %1 displays but %2 active display paths.")
            .arg(before.size()).arg(original.paths.size());
        return VirtualScreen::failed("Windows has no active display to extend.");
    }
    Change changing;
    auto lease=std::make_shared<Lease>();
    const Com com;
    HelperRun helper;
    const auto others=opened.load();
    qCInfo(lcCapture).noquote()<<QString("Adding virtual screen slot %1 beside %2 displays at %3,%4.").arg(slot).arg(before.size())
                               .arg(beside.x()).arg(beside.y());
    if (!helper.start(lease->helper,std::to_wstring(slot))) {
        const auto error=GetLastError();
        if (error==ERROR_CANCELLED) qCInfo(lcCapture)<<"The administrator prompt for the display helper was declined.";
        else qCWarning(lcCapture).noquote()<<"Could not start the display helper FluxScreen.exe:"<<(error==ERROR_INVALID_DATA ?
            QString("it is not the one this build came with") : Log::systemError(error));
        return VirtualScreen::failed(error==ERROR_CANCELLED ? "Administrator approval was cancelled." :
            "Cannot start the display helper. Extract the complete FluxDesk package and try again.",error==ERROR_CANCELLED);
    }
    bool identified=false;
    qint64 seen=0; // When Windows showed the monitor, for the log.
    qint64 retry=0,steadySince=0;
    QRect steady;
    // The size the screen should have. Windows refusing all of them three
    // times leaves the one it chose.
    QSize applied=virtualSizes()[0];
    int refused=0,agreed=0;
    // The first use installs the driver, which can take a while on a slow disk.
    const auto deadline=micros()+60000000;
    while (!cancelled->load() && micros()<deadline) {
        Sleep(150);
        DWORD code=0;
        if (helper.finished(code)) {
            // 1: it could not start, 2: no driver, 3: no device. Others come from the task scheduler.
            const char *meaning[]{"","it could not start","the driver could not be installed","Windows did not create the device"};
            qCWarning(lcCapture).noquote()<<QString("The display helper for virtual screen slot %1 ended after %2 with %3.").arg(slot)
                .arg(Log::duration((micros()-begun)/1000),code>0xffff ? Log::systemError(code) : code>=1 && code<=3 ?
                     QString("exit code %1 (%2)").arg(code).arg(meaning[code]) : QString("exit code %1").arg(code));
            return VirtualScreen::failed(code==2 ? "Windows could not install the signed virtual display driver." :
                "Windows could not start the virtual display adapter.");
        }
        // The session removes a screen only between two changes, but one that
        // fails can go at any time and takes its place in the layout with it.
        if (opened!=others) {
            qCWarning(lcCapture).noquote()<<QString("Virtual screen slots open here changed from %1 to %2 while slot %3 was added.")
                .arg(slotList(others),slotList(opened)).arg(slot);
            return VirtualScreen::failed("The displays on this computer changed. Try again.");
        }
        if (!identified && !(connected()&bit(slot))) continue;
        if (!identified) seen=micros();
        identified=true;
        const auto name=extendedName(slot);
        const auto current=displays();
        const auto added=std::find_if(current.begin(),current.end(),[&](const Display &d){return d.id==name;});
        const bool placed=added!=current.end() && !added->hardwareId.isEmpty() && supported(added->pixels) &&
            current.size()==before.size()+1 && (before.isEmpty() || displaysIntact(before,current)) &&
            std::none_of(before.begin(),before.end(),[&](const Display &old){return old.bounds.intersects(added->bounds);});
        if (placed && added->pixels==applied) {
            // Windows may still apply a layout of its own a moment later, and
            // nobody would put the displays back after that. Wait until this
            // one has stayed in place for a while.
            if (!steadySince || added->bounds!=steady) {steadySince=micros();steady=added->bounds;}
            if (micros()-steadySince<1500000) continue;
            Display d=*added;
            d.name="Virtual screen";
            lease->slot=slot;
            opened|=bit(slot);
            qCInfo(lcCapture).noquote()<<QString("Virtual screen slot %1 is ready as %2 after %3; Windows showed its monitor after %4.")
                .arg(slot).arg(place(d),Log::duration((micros()-begun)/1000),Log::duration((seen-begun)/1000));
            // What was on this screen when it went away returns to it.
            Rescue::welcome(QString::number(slot),[id=d.id]{return areaOf(id);});
            return {d,lease,{}};
        }
        steadySince=0;
        // Windows can apply its own layout a moment after the monitor
        // arrives, so check again instead of configuring only once. A screen
        // in place but at another size keeps its place while it is resized.
        if (micros()>=retry) {
            const auto size=extend(original,beside,slot,!placed);
            // Windows may agree to a size and then use another one after all. A
            // common one is better than none.
            if (!size.isEmpty() && size==wishedScreen() && ++agreed>=2) {
                qCInfo(lcCapture).noquote()<<QString("Windows does not use %1x%2 for virtual screen slot %3. Trying the usual sizes.")
                    .arg(size.width()).arg(size.height()).arg(slot);
                wishedScreen()={};
            }
            if (!size.isEmpty()) applied=size;
            else if (placed && ++refused>=3) {
                if (refused==3) qCInfo(lcCapture).noquote()<<QString("Windows refused 1920x1080 and 1280x720 for virtual screen slot %1 "
                    "three times. Keeping the %2x%3 it chose.").arg(slot).arg(added->pixels.width()).arg(added->pixels.height());
                applied=added->pixels;
            }
            retry=micros()+(!size.isEmpty()?1500000:500000);
        }
    }
    if (cancelled->load()) qCInfo(lcCapture).noquote()<<QString("Adding virtual screen slot %1 was cancelled after %2.").arg(slot)
        .arg(Log::duration((micros()-begun)/1000));
    else if (!identified) qCWarning(lcCapture).noquote()<<QString("Windows showed no monitor for virtual screen slot %1 within 60 s. "
        "FluxDesk screens connected: %2.").arg(slot).arg(slotList(connected()));
    else qCWarning(lcCapture).noquote()<<QString("Virtual screen slot %1 did not settle beside the other displays within 60 s: %2.")
        .arg(slot).arg(unsettled(slot,before,applied));
    if (!identified) return VirtualScreen::failed("Windows did not expose the FluxDesk adapter. Check Display adapters in Device Manager.");
    return VirtualScreen::failed("Windows could not extend your desktop without changing the existing displays.");
}

namespace {
// What someone does under Display in the Windows settings.
class WinArranger final : public Arranger {
public:
    QVector<Display> displays() override {joinInputDesktop();return flux::displays();}
    bool place(const QVector<Display> &wanted) override {
        Change changing;
        const std::lock_guard lock(desk);
        auto layout=Layout::active();
        size_t moved=0;
        bool lasting=true;
        for (size_t i=0;i<layout.paths.size();++i) {
            const auto &from=layout.paths[i].sourceInfo;
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(name),from.adapterId,from.id};
            if (!layout.source(i) || DisplayConfigGetDeviceInfo(&name.header)!=ERROR_SUCCESS) break;
            const auto id=QString::fromWCharArray(name.viewGdiDeviceName);
            const auto to=std::find_if(wanted.begin(),wanted.end(),[&](const Display &d){return d.id==id;});
            if (to==wanted.end()) break;
            layout.modes[from.modeInfoIdx].sourceMode.position={to->bounds.x(),to->bounds.y()};
            // An arrangement of real monitors stays, as it does there. One
            // with a virtual screen is kept by Arrange::remember().
            lasting&=!layout.owners[i];++moved;
        }
        if (!moved || moved<layout.paths.size()) {
            qCWarning(lcCapture).noquote()<<QString("Only %1 of %2 displays could be found to arrange them.").arg(moved).arg(layout.paths.size());
            return false;
        }
        return apply(std::move(layout),lasting);
    }
};
}
std::shared_ptr<Arranger> arranger() {return std::make_shared<WinArranger>();}
}
