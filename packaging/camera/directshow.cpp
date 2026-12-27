// Part of FluxCamera.dll: the camera for Windows 10, as a DirectShow source
// filter with one output pin. Programs load it into their own process.
#include "pictures.h"
#include <dshow.h>
#include <algorithm>
#include <memory>

namespace {
void freeType(AM_MEDIA_TYPE &type) {
    CoTaskMemFree(type.pbFormat);
    if (type.pUnk) type.pUnk->Release();
    type={};
}
HRESULT copyType(AM_MEDIA_TYPE &to,const AM_MEDIA_TYPE &from) {
    to=from;to.pbFormat=nullptr;
    if (to.pUnk) to.pUnk->AddRef();
    if (!from.cbFormat || !from.pbFormat) {to.cbFormat=0;return S_OK;}
    to.pbFormat=static_cast<BYTE *>(CoTaskMemAlloc(from.cbFormat));
    if (!to.pbFormat) {freeType(to);return E_OUTOFMEMORY;}
    memcpy(to.pbFormat,from.pbFormat,from.cbFormat);
    return S_OK;
}
HRESULT onHeap(const AM_MEDIA_TYPE &from,AM_MEDIA_TYPE **out) {
    *out=static_cast<AM_MEDIA_TYPE *>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
    if (!*out) return E_OUTOFMEMORY;
    const auto result=copyType(**out,from);
    if (FAILED(result)) {CoTaskMemFree(*out);*out=nullptr;}
    return result;
}
constexpr int typesCount=2;
constexpr DWORD fourNv12=DWORD('N')|DWORD('V')<<8|DWORD('1')<<16|DWORD('2')<<24,
                fourYuy2=DWORD('Y')|DWORD('U')<<8|DWORD('Y')<<16|DWORD('2')<<24;
GUID subtype(DWORD four) {return {four,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};}
DWORD bytesOf(const GUID &type) {return type==subtype(fourYuy2)?w*h*2:w*h*3/2;}
HRESULT offered(int index,AM_MEDIA_TYPE &type) {
    type={};
    if (index<0) return E_INVALIDARG;
    if (index>=typesCount) return VFW_S_NO_MORE_ITEMS;
    const DWORD four=index?fourYuy2:fourNv12;
    auto *video=static_cast<VIDEOINFOHEADER *>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    if (!video) return E_OUTOFMEMORY;
    *video={};
    type.majortype=MEDIATYPE_Video;type.subtype=subtype(four);
    type.bFixedSizeSamples=TRUE;type.lSampleSize=bytesOf(type.subtype);
    type.formattype=FORMAT_VideoInfo;type.cbFormat=sizeof(VIDEOINFOHEADER);type.pbFormat=reinterpret_cast<BYTE *>(video);
    video->AvgTimePerFrame=frameTime;
    video->dwBitRate=type.lSampleSize*8*camerawire::rate;
    auto &b=video->bmiHeader;
    b.biSize=sizeof(b);b.biWidth=w;b.biHeight=h;b.biPlanes=1;b.biBitCount=index?16:12;
    b.biCompression=four;b.biSizeImage=type.lSampleSize;
    return S_OK;
}
// Rows of a picture may be longer than the picture. A program asks for that by
// changing the format while pictures flow.
LONG pitchOf(const AM_MEDIA_TYPE &type) {
    const auto *video=reinterpret_cast<const VIDEOINFOHEADER *>(type.pbFormat);
    const LONG wide=(std::max)(LONG(video->bmiHeader.biWidth),LONG(w));
    return type.subtype==subtype(fourYuy2)?wide*2:wide;
}
// `exact` leaves out longer rows.
bool acceptable(const AM_MEDIA_TYPE &type,bool exact=false) {
    if (type.majortype!=MEDIATYPE_Video || type.formattype!=FORMAT_VideoInfo || !type.pbFormat || type.cbFormat<sizeof(VIDEOINFOHEADER) ||
        (type.subtype!=subtype(fourNv12) && type.subtype!=subtype(fourYuy2))) return false;
    const auto &b=reinterpret_cast<const VIDEOINFOHEADER *>(type.pbFormat)->bmiHeader;
    return b.biWidth>=w && b.biWidth<=(exact?w:w*4) && (b.biHeight==h || b.biHeight==-h);
}

class Filter;
class Pin final : public IPin,public IAMStreamConfig,public IKsPropertySet,public IQualityControl {
public:
    explicit Pin(Filter *owner):filter(owner) {offered(0,chosen);}
    ~Pin() {freeType(chosen);freeType(current);}
    HRESULT start();
    void stop();
    // It lives and dies with its filter.
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id==IID_IUnknown || id==IID_IPin) *out=static_cast<IPin *>(this);
        else if (id==IID_IAMStreamConfig) *out=static_cast<IAMStreamConfig *>(this);
        else if (id==__uuidof(IKsPropertySet)) *out=static_cast<IKsPropertySet *>(this);
        else if (id==IID_IQualityControl) *out=static_cast<IQualityControl *>(this);
        else {*out=nullptr;return E_NOINTERFACE;}
        AddRef();
        return S_OK;
    }
    STDMETHODIMP Connect(IPin *to,const AM_MEDIA_TYPE *wanted) override;
    STDMETHODIMP ReceiveConnection(IPin *,const AM_MEDIA_TYPE *) override {return E_UNEXPECTED;}
    STDMETHODIMP Disconnect() override {
        std::lock_guard lock(guard);
        if (worker.joinable()) return VFW_E_NOT_STOPPED;
        if (!peer) return S_FALSE;
        peer.reset();input.reset();allocator.reset();freeType(current);
        return S_OK;
    }
    STDMETHODIMP ConnectedTo(IPin **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        std::lock_guard lock(guard);
        if (!peer) return VFW_E_NOT_CONNECTED;
        *out=peer;(*out)->AddRef();
        return S_OK;
    }
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE *out) override {
        if (!out) return E_POINTER;
        *out={};
        std::lock_guard lock(guard);
        return peer?copyType(*out,current):VFW_E_NOT_CONNECTED;
    }
    STDMETHODIMP QueryPinInfo(PIN_INFO *info) override;
    STDMETHODIMP QueryDirection(PIN_DIRECTION *way) override {
        if (!way) return E_POINTER;
        *way=PINDIR_OUTPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR *id) override {
        if (!id) return E_POINTER;
        *id=static_cast<LPWSTR>(CoTaskMemAlloc(sizeof(L"Capture")));
        if (!*id) return E_OUTOFMEMORY;
        memcpy(*id,L"Capture",sizeof(L"Capture"));
        return S_OK;
    }
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE *type) override {return type && acceptable(*type)?S_OK:S_FALSE;}
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes **out) override;
    STDMETHODIMP QueryInternalConnections(IPin **,ULONG *) override {return E_NOTIMPL;}
    STDMETHODIMP EndOfStream() override {return E_UNEXPECTED;}
    STDMETHODIMP BeginFlush() override {return E_UNEXPECTED;}
    STDMETHODIMP EndFlush() override {return E_UNEXPECTED;}
    STDMETHODIMP NewSegment(REFERENCE_TIME,REFERENCE_TIME,double) override {return S_OK;}
    // Which of the two formats, before it is connected.
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE *type) override {
        if (!type) return E_POINTER;
        if (!acceptable(*type,true)) return VFW_E_INVALIDMEDIATYPE;
        std::lock_guard lock(guard);
        if (peer) return VFW_E_ALREADY_CONNECTED;
        AM_MEDIA_TYPE copy{};
        TRY(copyType(copy,*type));
        freeType(chosen);chosen=copy;fixed=true;
        return S_OK;
    }
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE **out) override {
        if (!out) return E_POINTER;
        std::lock_guard lock(guard);
        return onHeap(peer?current:chosen,out);
    }
    STDMETHODIMP GetNumberOfCapabilities(int *count,int *size) override {
        if (!count || !size) return E_POINTER;
        *count=typesCount;*size=sizeof(VIDEO_STREAM_CONFIG_CAPS);
        return S_OK;
    }
    STDMETHODIMP GetStreamCaps(int index,AM_MEDIA_TYPE **out,BYTE *caps) override {
        if (!out || !caps) return E_POINTER;
        *out=nullptr;
        if (index<0) return E_INVALIDARG;
        if (index>=typesCount) return S_FALSE;
        AM_MEDIA_TYPE type;
        TRY(offered(index,type));
        const auto result=onHeap(type,out);
        const auto bits=LONG(type.lSampleSize*8*camerawire::rate);
        freeType(type);
        TRY(result);
        auto &c=*reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS *>(caps);
        c={};
        c.guid=FORMAT_VideoInfo;
        c.InputSize=c.MinCroppingSize=c.MaxCroppingSize=c.MinOutputSize=c.MaxOutputSize={w,h};
        c.CropGranularityX=c.CropGranularityY=c.OutputGranularityX=c.OutputGranularityY=1;
        c.MinFrameInterval=c.MaxFrameInterval=frameTime;
        c.MinBitsPerSecond=c.MaxBitsPerSecond=bits;
        return S_OK;
    }
    // Programs look for a pin of the capture kind.
    STDMETHODIMP Set(REFGUID,DWORD,LPVOID,DWORD,LPVOID,DWORD) override {return E_NOTIMPL;}
    STDMETHODIMP Get(REFGUID set,DWORD id,LPVOID,DWORD,LPVOID data,DWORD size,DWORD *written) override {
        if (set!=AMPROPSETID_Pin) return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
        if (id!=AMPROPERTY_PIN_CATEGORY) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        if (!data && !written) return E_POINTER;
        if (written) *written=sizeof(GUID);
        if (!data) return S_OK;
        if (size<sizeof(GUID)) return E_UNEXPECTED;
        *static_cast<GUID *>(data)=PIN_CATEGORY_CAPTURE;
        return S_OK;
    }
    STDMETHODIMP QuerySupported(REFGUID set,DWORD id,DWORD *support) override {
        if (set!=AMPROPSETID_Pin) return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
        if (id!=AMPROPERTY_PIN_CATEGORY) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        if (support) *support=1;   // It can be read.
        return S_OK;
    }
    STDMETHODIMP Notify(IBaseFilter *,Quality) override {return S_OK;}
    STDMETHODIMP SetSink(IQualityControl *) override {return S_OK;}
private:
    HRESULT join(IPin *to,const AM_MEDIA_TYPE &type);
    using Ended=std::shared_ptr<std::atomic_bool>;
    void run(Ended over);
    Filter *filter;
    // The other side may ask what it is connected to while it is being connected.
    std::recursive_mutex guard;
    Ptr<IPin> peer;
    Ptr<IMemInputPin> input;
    Ptr<IMemAllocator> allocator;
    AM_MEDIA_TYPE chosen{},current{};
    bool fixed=false;
    Ended ended;   // Of the current run. A thread that outlives its run keeps its own.
    std::thread worker;
    Pictures pictures;
};

class Filter final : public Object<IBaseFilter,IAMFilterMiscFlags> {
public:
    Filter():pin(this) {}
    ~Filter() override {pin.stop();}
    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id==IID_IUnknown || id==IID_IPersist || id==IID_IMediaFilter || id==IID_IBaseFilter) *out=static_cast<IBaseFilter *>(this);
        else if (id==IID_IAMFilterMiscFlags) *out=static_cast<IAMFilterMiscFlags *>(this);
        else {*out=nullptr;return E_NOINTERFACE;}
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) GetMiscFlags() override {return AM_FILTER_MISC_FLAGS_IS_SOURCE;}
    STDMETHODIMP GetClassID(CLSID *id) override {
        if (!id) return E_POINTER;
        *id=camerawire::filter;
        return S_OK;
    }
    STDMETHODIMP Stop() override {
        {std::lock_guard lock(guard);state=State_Stopped;}
        pin.stop();
        return S_OK;
    }
    STDMETHODIMP Pause() override {
        FILTER_STATE before;
        {std::lock_guard lock(guard);before=std::exchange(state,State_Paused);}
        return before==State_Stopped?pin.start():S_OK;
    }
    STDMETHODIMP Run(REFERENCE_TIME start) override {
        FILTER_STATE before;
        {std::lock_guard lock(guard);before=state;}
        if (before==State_Stopped) TRY(Pause());
        std::lock_guard lock(guard);
        state=State_Running;started=start;begun=std::chrono::steady_clock::now();
        return S_OK;
    }
    // A camera has nothing to show while it is paused.
    STDMETHODIMP GetState(DWORD,FILTER_STATE *out) override {
        if (!out) return E_POINTER;
        std::lock_guard lock(guard);
        *out=state;
        return state==State_Paused?VFW_S_CANT_CUE:S_OK;
    }
    STDMETHODIMP SetSyncSource(IReferenceClock *to) override {
        std::lock_guard lock(guard);
        clock=Ptr<IReferenceClock>(to);
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock **out) override {
        if (!out) return E_POINTER;
        std::lock_guard lock(guard);
        *out=clock;
        if (*out) (*out)->AddRef();
        return S_OK;
    }
    STDMETHODIMP EnumPins(IEnumPins **out) override;
    STDMETHODIMP FindPin(LPCWSTR id,IPin **out) override {
        if (!id || !out) return E_POINTER;
        *out=nullptr;
        if (wcscmp(id,L"Capture")) return VFW_E_NOT_FOUND;
        *out=&pin;pin.AddRef();
        return S_OK;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO *info) override {
        if (!info) return E_POINTER;
        std::lock_guard lock(guard);
        *info={};
        wcsncpy_s(info->achName,name,_TRUNCATE);
        info->pGraph=graph;
        if (graph) graph->AddRef();
        return S_OK;
    }
    // The graph owns its filters, so it is not counted here.
    STDMETHODIMP JoinFilterGraph(IFilterGraph *to,LPCWSTR called) override {
        std::lock_guard lock(guard);
        graph=to;
        wcsncpy_s(name,called?called:L"",_TRUNCATE);
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR *) override {return E_NOTIMPL;}
    // The time for the next picture, or nothing while it doesn't run.
    bool now(REFERENCE_TIME &at) {
        std::lock_guard lock(guard);
        if (state!=State_Running) return false;
        at=0;
        if (clock && SUCCEEDED(clock->GetTime(&at))) at-=started;
        // Without a clock in the graph, since it runs.
        else at=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-begun).count()*10;
        return true;
    }
    bool stopped() {std::lock_guard lock(guard);return state==State_Stopped;}
    Pin pin;
private:
    std::mutex guard;
    FILTER_STATE state=State_Stopped;
    REFERENCE_TIME started=0;
    std::chrono::steady_clock::time_point begun;
    Ptr<IReferenceClock> clock;
    IFilterGraph *graph=nullptr;
    wchar_t name[128]{};
};
// Both lists are short and never change.
class PinList final : public Object<IEnumPins> {
public:
    PinList(Filter *of,ULONG from):filter(of),at(from) {}
    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id!=IID_IUnknown && id!=IID_IEnumPins) {*out=nullptr;return E_NOINTERFACE;}
        *out=static_cast<IEnumPins *>(this);AddRef();
        return S_OK;
    }
    STDMETHODIMP Next(ULONG count,IPin **out,ULONG *got) override {
        if (!out || (count!=1 && !got)) return E_POINTER;
        const ULONG n=count && !at?1:0;
        if (n) {*out=&filter->pin;(*out)->AddRef();at=1;}
        if (got) *got=n;
        return n==count?S_OK:S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        const bool ok=at+count<=1;
        at=1;
        return ok?S_OK:S_FALSE;
    }
    STDMETHODIMP Reset() override {at=0;return S_OK;}
    STDMETHODIMP Clone(IEnumPins **out) override {
        if (!out) return E_POINTER;
        *out=new (std::nothrow) PinList(filter,at);
        return *out?S_OK:E_OUTOFMEMORY;
    }
private:
    Ptr<Filter> filter;
    ULONG at;
};
class TypeList final : public Object<IEnumMediaTypes> {
public:
    explicit TypeList(int from):at(from) {}
    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id!=IID_IUnknown && id!=IID_IEnumMediaTypes) {*out=nullptr;return E_NOINTERFACE;}
        *out=static_cast<IEnumMediaTypes *>(this);AddRef();
        return S_OK;
    }
    STDMETHODIMP Next(ULONG count,AM_MEDIA_TYPE **out,ULONG *got) override {
        if (!out || (count!=1 && !got)) return E_POINTER;
        ULONG n=0;
        for (;n<count && at<typesCount;++n,++at) {
            AM_MEDIA_TYPE type;
            if (FAILED(offered(at,type))) break;
            const auto result=onHeap(type,out+n);
            freeType(type);
            if (FAILED(result)) break;
        }
        if (got) *got=n;
        return n==count?S_OK:S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        const bool ok=ULONG(at)+count<=ULONG(typesCount);
        at=ok?at+int(count):typesCount;
        return ok?S_OK:S_FALSE;
    }
    STDMETHODIMP Reset() override {at=0;return S_OK;}
    STDMETHODIMP Clone(IEnumMediaTypes **out) override {
        if (!out) return E_POINTER;
        *out=new (std::nothrow) TypeList(at);
        return *out?S_OK:E_OUTOFMEMORY;
    }
private:
    int at;
};
STDMETHODIMP Filter::EnumPins(IEnumPins **out) {
    if (!out) return E_POINTER;
    *out=new (std::nothrow) PinList(this,0);
    return *out?S_OK:E_OUTOFMEMORY;
}
STDMETHODIMP Pin::EnumMediaTypes(IEnumMediaTypes **out) {
    if (!out) return E_POINTER;
    *out=new (std::nothrow) TypeList(0);
    return *out?S_OK:E_OUTOFMEMORY;
}
STDMETHODIMP_(ULONG) Pin::AddRef() {return filter->AddRef();}
STDMETHODIMP_(ULONG) Pin::Release() {return filter->Release();}
STDMETHODIMP Pin::QueryPinInfo(PIN_INFO *info) {
    if (!info) return E_POINTER;
    *info={};
    info->pFilter=filter;filter->AddRef();
    info->dir=PINDIR_OUTPUT;
    wcsncpy_s(info->achName,L"Capture",_TRUNCATE);
    return S_OK;
}
STDMETHODIMP Pin::Connect(IPin *to,const AM_MEDIA_TYPE *wanted) {
    if (!to) return E_POINTER;
    if (!filter->stopped()) return VFW_E_NOT_STOPPED;
    std::lock_guard lock(guard);
    if (peer) return VFW_E_ALREADY_CONNECTED;
    PIN_DIRECTION way;
    TRY(to->QueryDirection(&way));
    if (way!=PINDIR_INPUT) return VFW_E_INVALID_DIRECTION;
    const bool complete=wanted && wanted->formattype!=GUID_NULL && wanted->pbFormat;
    if (complete) return acceptable(*wanted,true)?join(to,*wanted):VFW_E_TYPE_NOT_ACCEPTED;
    const auto matches=[&](const AM_MEDIA_TYPE &type){
        return !wanted || ((wanted->majortype==GUID_NULL || wanted->majortype==type.majortype) &&
                           (wanted->subtype==GUID_NULL || wanted->subtype==type.subtype));
    };
    // What the program chose first, then the others unless it insisted.
    if (matches(chosen) && SUCCEEDED(join(to,chosen))) return S_OK;
    for (int i=0;i<typesCount && !fixed;++i) {
        AM_MEDIA_TYPE type;
        if (offered(i,type)!=S_OK) break;
        const bool ok=type.subtype!=chosen.subtype && matches(type) && SUCCEEDED(join(to,type));
        freeType(type);
        if (ok) return S_OK;
    }
    return VFW_E_NO_ACCEPTABLE_TYPES;
}
HRESULT Pin::join(IPin *to,const AM_MEDIA_TYPE &type) {
    AM_MEDIA_TYPE copy{};
    TRY(copyType(copy,type));
    // The other side may ask what it is connected to while it answers.
    AM_MEDIA_TYPE before=current;
    peer=Ptr<IPin>(to);current=copy;
    auto result=to->ReceiveConnection(this,&copy);
    Ptr<IMemInputPin> in;
    Ptr<IMemAllocator> memory;
    if (SUCCEEDED(result)) {
        result=to->QueryInterface(IID_IMemInputPin,in.out());
        ALLOCATOR_PROPERTIES need{},real{};
        if (SUCCEEDED(result)) {
            in->GetAllocatorRequirements(&need);
            need.cBuffers=(std::max)(need.cBuffers,3L);
            need.cbBuffer=(std::max)(need.cbBuffer,LONG(bytesOf(copy.subtype)));
            if (need.cbAlign<1) need.cbAlign=1;
            if (FAILED(in->GetAllocator(&memory)) || FAILED(memory->SetProperties(&need,&real)) || real.cbBuffer<need.cbBuffer) {
                memory.reset();
                result=CoCreateInstance(CLSID_MemoryAllocator,nullptr,CLSCTX_INPROC_SERVER,IID_IMemAllocator,memory.out());
                if (SUCCEEDED(result)) result=memory->SetProperties(&need,&real);
            }
        }
        if (SUCCEEDED(result)) result=in->NotifyAllocator(memory,FALSE);
        if (FAILED(result)) to->Disconnect();
    }
    if (FAILED(result)) {peer.reset();current=before;freeType(copy);return result;}
    input=in;allocator=memory;
    freeType(before);
    return S_OK;
}
HRESULT Pin::start() {
    std::lock_guard lock(guard);
    if (!peer || worker.joinable()) return S_OK;
    TRY(allocator->Commit());
    ended=std::make_shared<std::atomic_bool>(false);
    pictures.start();
    ++alive;   // The DLL stays as long as the thread.
    try {worker=std::thread([this,over=ended]{run(over);--alive;});} catch (...) {--alive;allocator->Decommit();return E_OUTOFMEMORY;}
    return S_OK;
}
void Pin::stop() {
    std::thread ending;
    {
        std::lock_guard lock(guard);
        if (!worker.joinable()) return;
        *ended=true;
        allocator->Decommit();   // Wakes a thread that waits for memory.
        ending.swap(worker);
    }
    // A program may stop from the thread that receives. That thread ends by itself.
    if (ending.get_id()==std::this_thread::get_id()) ending.detach();
    else ending.join();
    pictures.stop();
}
// After a stop from this thread itself, this pin may be gone. Only `over` tells.
void Pin::run(Ended over) {
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    Ptr<IMemInputPin> in;
    Ptr<IMemAllocator> memory;
    GUID type;
    LONG pitch;
    {
        std::lock_guard lock(guard);
        in=input;memory=allocator;type=current.subtype;pitch=pitchOf(current);
    }
    auto due=std::chrono::steady_clock::now();
    bool first=true;
    while (!*over && in && memory) {
        std::this_thread::sleep_until(due);
        due=(std::max)(due+std::chrono::microseconds(1000000/camerawire::rate),std::chrono::steady_clock::now());
        REFERENCE_TIME at=0;
        if (*over || !filter->now(at)) continue;
        Ptr<IMediaSample> sample;
        if (FAILED(memory->GetBuffer(&sample,nullptr,nullptr,0))) continue;
        AM_MEDIA_TYPE *changed=nullptr;
        if (sample->GetMediaType(&changed)==S_OK && changed) {
            if (acceptable(*changed)) {
                type=changed->subtype;pitch=pitchOf(*changed);
                // It holds from now on, also after the next start.
                std::lock_guard lock(guard);
                freeType(current);current=*changed;*changed={};
            }
            freeType(*changed);CoTaskMemFree(changed);
        }
        BYTE *to=nullptr;
        const bool two=type==subtype(fourYuy2);
        const LONG bytes=two?pitch*h:pitch*h*3/2;
        if (FAILED(sample->GetPointer(&to)) || sample->GetSize()<bytes) continue;
        if (two) pictures.yuy2(to,pitch);
        else pictures.nv12(to,pitch);
        auto until=at+frameTime;
        sample->SetActualDataLength(bytes);
        sample->SetTime(&at,&until);
        sample->SetSyncPoint(TRUE);
        sample->SetDiscontinuity(first?TRUE:FALSE);
        sample->SetPreroll(FALSE);
        first=false;
        // Whoever refuses pictures gets no more until the next start.
        if (in->Receive(sample)!=S_OK || *over) break;
    }
    CoUninitialize();
}
}
HRESULT makeFilter(REFIID id,void **out) {
    auto *made=new (std::nothrow) Filter;
    if (!made) return E_OUTOFMEMORY;
    const auto result=made->QueryInterface(id,out);
    made->Release();
    return result;
}
