// FluxCamera.dll: "FluxDesk Camera" for the programs of a Windows computer.
//
// Windows 11 loads a Media Foundation source from it into its camera service
// (Local Service, session 0) and offers it to every program. Windows 10 has no
// such interface, so there programs load a DirectShow filter from it. Both show
// what FluxDesk serves on a pipe (wire.h), or a dark picture while nothing comes.
//
// It runs inside other programs. It starts one thread while pictures are
// taken, writes nothing anywhere and needs only libraries of Windows.
#include "pictures.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <ks.h>
#include <ksproxy.h>
#include <ksmedia.h>
#include <propidl.h>
#include <algorithm>
#include <deque>
#ifdef __MINGW32__
#include "mfcamera.h"   // packaging/crosscheck: what MinGW's headers lack.
#endif

namespace {
// ---- Windows 11 -------------------------------------------------------------
const HRESULT noSet=HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
// Which library has these differs between versions of Windows, and Windows 10
// must be able to load this file without them.
template<class F> F *lookUp(const char *name) {
    for (const auto *library:{L"mfplat.dll",L"mfsensorgroup.dll",L"mf.dll"})
        if (const auto module=LoadLibraryExW(library,nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32))
            if (const auto found=GetProcAddress(module,name)) return reinterpret_cast<F *>(reinterpret_cast<void *>(found));
    return nullptr;
}
class Source;
class Stream final : public Object<IMFMediaStream2,IKsControl> {
public:
    explicit Stream(Source *owner):source(owner) {}
    HRESULT prepare();
    void leave();   // The source is shut down.
    HRESULT start(IMFMediaType *type);
    HRESULT stop(bool tell=true);
    HRESULT useAllocator(IUnknown *given);
    HRESULT useManager(IUnknown *manager);
    Ptr<IMFAttributes> attributes;
    Ptr<IMFStreamDescriptor> descriptor;

    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id==IID_IUnknown || id==__uuidof(IMFMediaEventGenerator) || id==__uuidof(IMFMediaStream) || id==__uuidof(IMFMediaStream2))
            *out=static_cast<IMFMediaStream2 *>(this);
        else if (id==__uuidof(IKsControl)) *out=static_cast<IKsControl *>(this);
        else {*out=nullptr;return E_NOINTERFACE;}
        AddRef();
        return S_OK;
    }
    // Events. The queue does the work and ends with the stream.
    STDMETHODIMP GetEvent(DWORD flags,IMFMediaEvent **event) override {
        const auto q=events();
        return q?q->GetEvent(flags,event):MF_E_SHUTDOWN;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *back,IUnknown *state) override {
        const auto q=events();
        return q?q->BeginGetEvent(back,state):MF_E_SHUTDOWN;
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *result,IMFMediaEvent **event) override {
        const auto q=events();
        return q?q->EndGetEvent(result,event):MF_E_SHUTDOWN;
    }
    STDMETHODIMP QueueEvent(MediaEventType type,REFGUID extended,HRESULT status,const PROPVARIANT *value) override {
        const auto q=events();
        return q?q->QueueEventParamVar(type,extended,status,value):MF_E_SHUTDOWN;
    }
    STDMETHODIMP GetMediaSource(IMFMediaSource **out) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        std::lock_guard lock(guard);
        if (!queue) return MF_E_SHUTDOWN;
        *out=descriptor;(*out)->AddRef();
        return S_OK;
    }
    STDMETHODIMP RequestSample(IUnknown *token) override;
    STDMETHODIMP SetStreamState(MF_STREAM_STATE value) override {
        MF_STREAM_STATE now;
        {std::lock_guard lock(guard);now=state;}
        if (value==now) return S_OK;
        if (value==MF_STREAM_STATE_RUNNING) return start(nullptr);
        if (value==MF_STREAM_STATE_STOPPED) return stop();
        if (value!=MF_STREAM_STATE_PAUSED || now!=MF_STREAM_STATE_RUNNING) return MF_E_INVALID_STATE_TRANSITION;
        std::lock_guard lock(guard);
        state=value;
        return S_OK;
    }
    STDMETHODIMP GetStreamState(MF_STREAM_STATE *value) override {
        if (!value) return E_POINTER;
        std::lock_guard lock(guard);
        *value=state;
        return S_OK;
    }
    STDMETHODIMP KsProperty(PKSPROPERTY,ULONG,LPVOID,ULONG,ULONG *) override {return noSet;}
    STDMETHODIMP KsMethod(PKSMETHOD,ULONG,LPVOID,ULONG,ULONG *) override {return noSet;}
    STDMETHODIMP KsEvent(PKSEVENT,ULONG,LPVOID,ULONG,ULONG *) override {return noSet;}
private:
    Ptr<IMFMediaEventQueue> events() {std::lock_guard lock(guard);return queue;}
    void pace();
    void rest();
    HRESULT deliver(IUnknown *token);   // With the lock held.
    // Starting, stopping and leaving happen one after the other. The pacer
    // never waits for this one, because they wait for the pacer.
    std::mutex turns;
    std::mutex guard;
    std::condition_variable news;
    std::deque<Ptr<IUnknown>> requests;
    std::thread pacer;
    bool resting=true;
    Source *source;   // Owns this stream until leave().
    Ptr<IMFMediaEventQueue> queue;
    Ptr<IMFVideoSampleAllocator> allocator;
    MF_STREAM_STATE state=MF_STREAM_STATE_STOPPED;
    GUID format=MFVideoFormat_NV12;
    bool allocating=false;
    Pictures pictures;
};

class Source final : public Object<IMFMediaSourceEx,IMFGetService,IKsControl,IMFSampleAllocatorControl> {
public:
    ~Source() override {if (stream) {stream->leave();stream->Release();}}
    HRESULT prepare(IMFAttributes *from) {
        TRY(MFCreateAttributes(&attributes,4));
        if (from) TRY(from->CopyAllItems(attributes));
        // Every camera has to name at least the old profile.
        const auto newCollection=lookUp<HRESULT WINAPI(IMFSensorProfileCollection **)>("MFCreateSensorProfileCollection");
        const auto newProfile=lookUp<HRESULT WINAPI(REFGUID,UINT32,LPCWSTR,IMFSensorProfile **)>("MFCreateSensorProfile");
        if (newCollection && newProfile) {
            Ptr<IMFSensorProfileCollection> profiles;
            TRY(newCollection(&profiles));
            Ptr<IMFSensorProfile> profile;
            TRY(newProfile(KSCAMERAPROFILE_Legacy,0,nullptr,&profile));
            TRY(profile->AddProfileFilter(0,L"((RES==;FRT<=30,1;SUT==))"));
            TRY(profiles->AddProfile(profile));
            TRY(attributes->SetUnknown(MF_DEVICEMFT_SENSORPROFILE_COLLECTION,profiles));
        }
        TRY(MFCreateEventQueue(&queue));
        stream=new (std::nothrow) Stream(this);
        if (!stream) return E_OUTOFMEMORY;
        TRY(stream->prepare());
        IMFStreamDescriptor *all[]{stream->descriptor};
        TRY(MFCreatePresentationDescriptor(1,all,&presentation));
        // Whoever changes nothing gets the one stream there is.
        return presentation->SelectStream(0);
    }
    bool ended() {return !events();}

    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id==IID_IUnknown || id==__uuidof(IMFMediaEventGenerator) || id==__uuidof(IMFMediaSource) || id==__uuidof(IMFMediaSourceEx))
            *out=static_cast<IMFMediaSourceEx *>(this);
        else if (id==__uuidof(IMFGetService)) *out=static_cast<IMFGetService *>(this);
        else if (id==__uuidof(IKsControl)) *out=static_cast<IKsControl *>(this);
        else if (id==__uuidof(IMFSampleAllocatorControl)) *out=static_cast<IMFSampleAllocatorControl *>(this);
        else {*out=nullptr;return E_NOINTERFACE;}
        AddRef();
        return S_OK;
    }
    STDMETHODIMP GetEvent(DWORD flags,IMFMediaEvent **event) override {
        const auto q=events();
        return q?q->GetEvent(flags,event):MF_E_SHUTDOWN;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *back,IUnknown *state) override {
        const auto q=events();
        return q?q->BeginGetEvent(back,state):MF_E_SHUTDOWN;
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult *result,IMFMediaEvent **event) override {
        const auto q=events();
        return q?q->EndGetEvent(result,event):MF_E_SHUTDOWN;
    }
    STDMETHODIMP QueueEvent(MediaEventType type,REFGUID extended,HRESULT status,const PROPVARIANT *value) override {
        const auto q=events();
        return q?q->QueueEventParamVar(type,extended,status,value):MF_E_SHUTDOWN;
    }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        std::lock_guard lock(guard);
        return queue?presentation->Clone(out):MF_E_SHUTDOWN;
    }
    STDMETHODIMP GetCharacteristics(DWORD *flags) override {
        if (!flags) return E_POINTER;
        *flags=MFMEDIASOURCE_IS_LIVE;
        return events()?S_OK:MF_E_SHUTDOWN;
    }
    STDMETHODIMP Pause() override {return events()?MF_E_INVALID_STATE_TRANSITION:MF_E_SHUTDOWN;}
    STDMETHODIMP Shutdown() override {
        Ptr<IMFMediaEventQueue> q;
        {std::lock_guard lock(guard);q=queue;queue.reset();}
        if (!q) return MF_E_SHUTDOWN;
        q->Shutdown();
        stream->leave();
        return S_OK;
    }
    STDMETHODIMP Start(IMFPresentationDescriptor *wanted,const GUID *timeFormat,const PROPVARIANT *position) override {
        if (!wanted || !position) return E_INVALIDARG;
        if (timeFormat && *timeFormat!=GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
        const auto q=events();
        if (!q) return MF_E_SHUTDOWN;
        DWORD count=0;
        TRY(wanted->GetStreamDescriptorCount(&count));
        if (count!=1) return E_INVALIDARG;
        BOOL selected=FALSE;
        Ptr<IMFStreamDescriptor> description;
        TRY(wanted->GetStreamDescriptorByIndex(0,&selected,&description));
        MF_STREAM_STATE state;
        TRY(stream->GetStreamState(&state));
        PROPVARIANT now;
        PropVariantInit(&now);
        now.vt=VT_I8;now.hVal.QuadPart=MFGetSystemTime();
        if (selected) {
            Ptr<IMFMediaTypeHandler> types;
            Ptr<IMFMediaType> type;
            TRY(description->GetMediaTypeHandler(&types));
            TRY(types->GetCurrentMediaType(&type));
            TRY(presentation->SelectStream(0));
            // Known to the caller from before, or new to it.
            TRY(q->QueueEventParamUnk(std::exchange(introduced,true)?MEUpdatedStream:MENewStream,GUID_NULL,S_OK,
                                      static_cast<IMFMediaStream2 *>(stream)));
            // Another format while it runs. Windows did not ask for a stop then, and gives up when it hears of one.
            if (state!=MF_STREAM_STATE_STOPPED) TRY(stream->stop(false));
            TRY(stream->start(type));
        } else if (state!=MF_STREAM_STATE_STOPPED) {
            TRY(presentation->DeselectStream(0));
            TRY(stream->stop());
        }
        return q->QueueEventParamVar(MESourceStarted,GUID_NULL,S_OK,&now);
    }
    STDMETHODIMP Stop() override {
        const auto q=events();
        if (!q) return MF_E_SHUTDOWN;
        PROPVARIANT now;
        PropVariantInit(&now);
        now.vt=VT_I8;now.hVal.QuadPart=MFGetSystemTime();
        TRY(stream->stop());
        return q->QueueEventParamVar(MESourceStopped,GUID_NULL,S_OK,&now);
    }
    STDMETHODIMP GetSourceAttributes(IMFAttributes **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        if (!events()) return MF_E_SHUTDOWN;
        // The store itself, as the camera service adds to it.
        *out=attributes;(*out)->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetStreamAttributes(DWORD id,IMFAttributes **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        if (!events()) return MF_E_SHUTDOWN;
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        *out=stream->attributes;(*out)->AddRef();
        return S_OK;
    }
    STDMETHODIMP SetD3DManager(IUnknown *manager) override {return manager?stream->useManager(manager):S_OK;}
    STDMETHODIMP GetService(REFGUID,REFIID,void **out) override {
        if (out) *out=nullptr;
        return MF_E_UNSUPPORTED_SERVICE;
    }
    STDMETHODIMP SetDefaultAllocator(DWORD id,IUnknown *allocator) override {
        return !allocator?E_POINTER:id?MF_E_INVALIDSTREAMNUMBER:stream->useAllocator(allocator);
    }
    STDMETHODIMP GetAllocatorUsage(DWORD id,DWORD *input,MFSampleAllocatorUsage *usage) override {
        if (!input || !usage) return E_POINTER;
        if (id) return MF_E_INVALIDSTREAMNUMBER;
        *input=id;*usage=MFSampleAllocatorUsage_UsesProvidedAllocator;
        return S_OK;
    }
    STDMETHODIMP KsProperty(PKSPROPERTY,ULONG,LPVOID,ULONG,ULONG *) override {return noSet;}
    STDMETHODIMP KsMethod(PKSMETHOD,ULONG,LPVOID,ULONG,ULONG *) override {return noSet;}
    STDMETHODIMP KsEvent(PKSEVENT,ULONG,LPVOID,ULONG,ULONG *) override {return noSet;}
private:
    Ptr<IMFMediaEventQueue> events() {std::lock_guard lock(guard);return queue;}
    std::mutex guard;
    Ptr<IMFMediaEventQueue> queue;
    Ptr<IMFAttributes> attributes;
    Ptr<IMFPresentationDescriptor> presentation;
    Stream *stream=nullptr;
    bool introduced=false;
};
HRESULT videoType(REFGUID format,DWORD pitch,DWORD bytes,IMFMediaType **out) {
    Ptr<IMFMediaType> type;
    TRY(MFCreateMediaType(&type));
    TRY(type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video));
    TRY(type->SetGUID(MF_MT_SUBTYPE,format));
    TRY(MFSetAttributeSize(type,MF_MT_FRAME_SIZE,w,h));
    TRY(MFSetAttributeRatio(type,MF_MT_FRAME_RATE,camerawire::rate,1));
    TRY(MFSetAttributeRatio(type,MF_MT_PIXEL_ASPECT_RATIO,1,1));
    TRY(type->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive));
    TRY(type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT,TRUE));
    TRY(type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES,TRUE));
    TRY(type->SetUINT32(MF_MT_DEFAULT_STRIDE,pitch));
    TRY(type->SetUINT32(MF_MT_SAMPLE_SIZE,bytes));
    TRY(type->SetUINT32(MF_MT_AVG_BITRATE,bytes*8*camerawire::rate));
    if (format!=MFVideoFormat_RGB32) {
        TRY(type->SetUINT32(MF_MT_YUV_MATRIX,MFVideoTransferMatrix_BT601));
        TRY(type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE,MFNominalRange_16_235));
    }
    *out=type;(*out)->AddRef();
    return S_OK;
}
HRESULT Stream::prepare() {
    TRY(MFCreateAttributes(&attributes,4));
    TRY(attributes->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY,PINNAME_VIDEO_CAPTURE));
    TRY(attributes->SetUINT32(MF_DEVICESTREAM_STREAM_ID,0));
    // Several programs may use it at once.
    TRY(attributes->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED,1));
    TRY(attributes->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,MFFrameSourceTypes_Color));
    TRY(MFCreateEventQueue(&queue));
    // Most programs prefer NV12. Old ones expect YUY2.
    Ptr<IMFMediaType> types[3];
    TRY(videoType(MFVideoFormat_NV12,w,w*h*3/2,&types[0]));
    TRY(videoType(MFVideoFormat_YUY2,w*2,w*h*2,&types[1]));
    TRY(videoType(MFVideoFormat_RGB32,w*4,w*h*4,&types[2]));
    IMFMediaType *all[]{types[0],types[1],types[2]};
    TRY(MFCreateStreamDescriptor(0,3,all,&descriptor));
    TRY(attributes->CopyAllItems(descriptor));
    Ptr<IMFMediaTypeHandler> handler;
    TRY(descriptor->GetMediaTypeHandler(&handler));
    return handler->SetCurrentMediaType(types[0]);
}
// Whoever wants pictures asks for the next one as soon as it has one. This
// gives them out at the pace of a camera.
void Stream::pace() {
    using namespace std::chrono;
    std::unique_lock lock(guard);
    for (auto due=steady_clock::now();;) {
        news.wait(lock,[this]{return resting || (!requests.empty() && state==MF_STREAM_STATE_RUNNING);});
        if (resting || news.wait_until(lock,due,[this]{return resting;})) return;
        if (requests.empty()) continue;
        const auto token=requests.front();
        // Without a free buffer, the same request again a little later.
        if (SUCCEEDED(deliver(token)) && !requests.empty()) requests.pop_front();
        due=std::max(due+microseconds(1000000/camerawire::rate),steady_clock::now());
    }
}
void Stream::rest() {
    std::thread ending;
    {
        std::lock_guard lock(guard);
        resting=true;requests.clear();
        ending.swap(pacer);
    }
    news.notify_all();
    if (ending.joinable()) ending.join();
    pictures.stop();
}
void Stream::leave() {
    std::lock_guard turn(turns);
    rest();
    std::lock_guard lock(guard);
    if (allocating && allocator) allocator->UninitializeSampleAllocator();
    allocating=false;state=MF_STREAM_STATE_STOPPED;
    if (queue) queue->Shutdown();
    queue.reset();allocator.reset();source=nullptr;
}
HRESULT Stream::start(IMFMediaType *type) {
    std::lock_guard turn(turns);
    std::lock_guard lock(guard);
    if (!queue) return MF_E_SHUTDOWN;
    if (state==MF_STREAM_STATE_PAUSED && !type) {
        state=MF_STREAM_STATE_RUNNING;
        news.notify_all();
        return S_OK;
    }
    Ptr<IMFMediaType> current=type;
    if (!current) {
        Ptr<IMFMediaTypeHandler> handler;
        TRY(descriptor->GetMediaTypeHandler(&handler));
        TRY(handler->GetCurrentMediaType(&current));
    }
    TRY(current->GetGUID(MF_MT_SUBTYPE,&format));
    if (format!=MFVideoFormat_NV12 && format!=MFVideoFormat_YUY2 && format!=MFVideoFormat_RGB32) return MF_E_INVALIDMEDIATYPE;
    // Without one from Windows, pictures go into ordinary memory.
    if (allocator) {
        if (allocating) allocator->UninitializeSampleAllocator();
        allocating=false;
        TRY(allocator->InitializeSampleAllocator(10,current));
        allocating=true;
    }
    pictures.start();
    if (!pacer.joinable()) {
        resting=false;
        try {pacer=std::thread([this]{pace();});} catch (...) {resting=true;return E_OUTOFMEMORY;}
    }
    TRY(queue->QueueEventParamVar(MEStreamStarted,GUID_NULL,S_OK,nullptr));
    state=MF_STREAM_STATE_RUNNING;
    return S_OK;
}
HRESULT Stream::stop(bool tell) {
    std::lock_guard turn(turns);
    rest();
    std::lock_guard lock(guard);
    if (!queue) return MF_E_SHUTDOWN;
    if (state==MF_STREAM_STATE_STOPPED) return S_OK;
    if (allocating && allocator) allocator->UninitializeSampleAllocator();
    allocating=false;state=MF_STREAM_STATE_STOPPED;
    if (!tell) return S_OK;
    return queue->QueueEventParamVar(MEStreamStopped,GUID_NULL,S_OK,nullptr);
}
HRESULT Stream::useAllocator(IUnknown *given) {
    std::lock_guard lock(guard);
    if (!queue) return MF_E_SHUTDOWN;
    if (state==MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
    allocator.reset();
    return given->QueryInterface(__uuidof(IMFVideoSampleAllocator),allocator.out());
}
HRESULT Stream::useManager(IUnknown *manager) {
    std::lock_guard lock(guard);
    if (!queue) return MF_E_SHUTDOWN;
    return allocator?allocator->SetDirectXManager(manager):S_OK;
}
STDMETHODIMP Stream::GetMediaSource(IMFMediaSource **out) {
    if (!out) return E_POINTER;
    *out=nullptr;
    std::lock_guard lock(guard);
    if (!source) return MF_E_SHUTDOWN;
    *out=static_cast<IMFMediaSourceEx *>(source);(*out)->AddRef();
    return S_OK;
}
STDMETHODIMP Stream::RequestSample(IUnknown *token) {
    {
        std::lock_guard lock(guard);
        if (!queue) return MF_E_SHUTDOWN;
        if (state!=MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
        // Nobody needs this many at once.
        if (requests.size()>=64) return MF_E_NOTACCEPTING;
        try {requests.emplace_back(token);} catch (...) {return E_OUTOFMEMORY;}
    }
    news.notify_all();
    return S_OK;
}
HRESULT Stream::deliver(IUnknown *token) {
    Ptr<IMFSample> sample;
    Ptr<IMFMediaBuffer> buffer;
    if (allocator) {
        TRY(allocator->AllocateSample(&sample));
        TRY(sample->GetBufferByIndex(0,&buffer));
    } else {
        TRY(MFCreateSample(&sample));
        const DWORD code=format==MFVideoFormat_NV12?FCC('NV12'):format==MFVideoFormat_YUY2?FCC('YUY2'):DWORD(22)/*D3DFMT_X8R8G8B8*/;
        TRY(MFCreate2DMediaBuffer(w,h,code,FALSE,&buffer));
        TRY(sample->AddBuffer(buffer));
    }
    const auto draw=[this](BYTE *to,LONG pitch){
        if (format==MFVideoFormat_NV12) pictures.nv12(to,pitch);
        else if (format==MFVideoFormat_YUY2) pictures.yuy2(to,pitch);
        else pictures.rgb32(to,pitch);
    };
    const DWORD bytes=DWORD(format==MFVideoFormat_NV12?w*h*3/2:format==MFVideoFormat_YUY2?w*h*2:w*h*4);
    Ptr<IMF2DBuffer2> flat;
    if (SUCCEEDED(buffer->QueryInterface(__uuidof(IMF2DBuffer2),flat.out()))) {
        BYTE *top=nullptr,*start=nullptr;
        LONG pitch=0;
        DWORD size=0;
        TRY(flat->Lock2DSize(MF2DBuffer_LockFlags_Write,&top,&pitch,&start,&size));
        draw(top,pitch);
        flat->Unlock2D();
    } else {
        BYTE *top=nullptr;
        DWORD size=0;
        TRY(buffer->Lock(&top,&size,nullptr));
        const bool fits=size>=bytes;
        if (fits) draw(top,LONG(format==MFVideoFormat_NV12?w:format==MFVideoFormat_YUY2?w*2:w*4));
        buffer->Unlock();
        if (!fits) return MF_E_BUFFERTOOSMALL;
    }
    TRY(buffer->SetCurrentLength(bytes));
    TRY(sample->SetSampleTime(MFGetSystemTime()));
    TRY(sample->SetSampleDuration(frameTime));
    if (token) TRY(sample->SetUnknown(MFSampleExtension_Token,token));
    return queue->QueueEventParamUnk(MEMediaSample,GUID_NULL,S_OK,sample);
}

// What Windows creates by the class ID, and asks for the source.
class Activator final : public Object<IMFActivate> {
public:
    HRESULT prepare() {return MFCreateAttributes(&store,2);}
    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id!=IID_IUnknown && id!=__uuidof(IMFAttributes) && id!=__uuidof(IMFActivate)) {*out=nullptr;return E_NOINTERFACE;}
        *out=static_cast<IMFActivate *>(this);AddRef();
        return S_OK;
    }
    STDMETHODIMP ActivateObject(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        std::lock_guard lock(guard);
        if (source && source->ended()) source.reset();
        if (!source) {
            auto *made=new (std::nothrow) Source;
            if (!made) return E_OUTOFMEMORY;
            const auto result=made->prepare(store);
            if (SUCCEEDED(result)) source=Ptr<Source>(made);
            made->Release();
            TRY(result);
        }
        return source->QueryInterface(id,out);
    }
    STDMETHODIMP ShutdownObject() override {return S_OK;}
    STDMETHODIMP DetachObject() override {
        std::lock_guard lock(guard);
        source.reset();
        return S_OK;
    }
    // Attributes, all kept by the store.
    STDMETHODIMP GetItem(REFGUID k,PROPVARIANT *v) override {return store->GetItem(k,v);}
    STDMETHODIMP GetItemType(REFGUID k,MF_ATTRIBUTE_TYPE *t) override {return store->GetItemType(k,t);}
    STDMETHODIMP CompareItem(REFGUID k,REFPROPVARIANT v,BOOL *r) override {return store->CompareItem(k,v,r);}
    STDMETHODIMP Compare(IMFAttributes *o,MF_ATTRIBUTES_MATCH_TYPE t,BOOL *r) override {return store->Compare(o,t,r);}
    STDMETHODIMP GetUINT32(REFGUID k,UINT32 *v) override {return store->GetUINT32(k,v);}
    STDMETHODIMP GetUINT64(REFGUID k,UINT64 *v) override {return store->GetUINT64(k,v);}
    STDMETHODIMP GetDouble(REFGUID k,double *v) override {return store->GetDouble(k,v);}
    STDMETHODIMP GetGUID(REFGUID k,GUID *v) override {return store->GetGUID(k,v);}
    STDMETHODIMP GetStringLength(REFGUID k,UINT32 *n) override {return store->GetStringLength(k,n);}
    STDMETHODIMP GetString(REFGUID k,LPWSTR v,UINT32 n,UINT32 *l) override {return store->GetString(k,v,n,l);}
    STDMETHODIMP GetAllocatedString(REFGUID k,LPWSTR *v,UINT32 *n) override {return store->GetAllocatedString(k,v,n);}
    STDMETHODIMP GetBlobSize(REFGUID k,UINT32 *n) override {return store->GetBlobSize(k,n);}
    STDMETHODIMP GetBlob(REFGUID k,UINT8 *b,UINT32 n,UINT32 *l) override {return store->GetBlob(k,b,n,l);}
    STDMETHODIMP GetAllocatedBlob(REFGUID k,UINT8 **b,UINT32 *n) override {return store->GetAllocatedBlob(k,b,n);}
    STDMETHODIMP GetUnknown(REFGUID k,REFIID id,LPVOID *o) override {return store->GetUnknown(k,id,o);}
    STDMETHODIMP SetItem(REFGUID k,REFPROPVARIANT v) override {return store->SetItem(k,v);}
    STDMETHODIMP DeleteItem(REFGUID k) override {return store->DeleteItem(k);}
    STDMETHODIMP DeleteAllItems() override {return store->DeleteAllItems();}
    STDMETHODIMP SetUINT32(REFGUID k,UINT32 v) override {return store->SetUINT32(k,v);}
    STDMETHODIMP SetUINT64(REFGUID k,UINT64 v) override {return store->SetUINT64(k,v);}
    STDMETHODIMP SetDouble(REFGUID k,double v) override {return store->SetDouble(k,v);}
    STDMETHODIMP SetGUID(REFGUID k,REFGUID v) override {return store->SetGUID(k,v);}
    STDMETHODIMP SetString(REFGUID k,LPCWSTR v) override {return store->SetString(k,v);}
    STDMETHODIMP SetBlob(REFGUID k,const UINT8 *b,UINT32 n) override {return store->SetBlob(k,b,n);}
    STDMETHODIMP SetUnknown(REFGUID k,IUnknown *v) override {return store->SetUnknown(k,v);}
    STDMETHODIMP LockStore() override {return store->LockStore();}
    STDMETHODIMP UnlockStore() override {return store->UnlockStore();}
    STDMETHODIMP GetCount(UINT32 *n) override {return store->GetCount(n);}
    STDMETHODIMP GetItemByIndex(UINT32 i,GUID *k,PROPVARIANT *v) override {return store->GetItemByIndex(i,k,v);}
    STDMETHODIMP CopyAllItems(IMFAttributes *to) override {return store->CopyAllItems(to);}
private:
    std::mutex guard;
    Ptr<IMFAttributes> store;
    Ptr<Source> source;
};
template<class T> HRESULT make(REFIID id,void **out) {
    auto *made=new (std::nothrow) T;
    if (!made) return E_OUTOFMEMORY;
    auto result=made->prepare();
    if (SUCCEEDED(result)) result=made->QueryInterface(id,out);
    made->Release();
    return result;
}
class Factory final : public Object<IClassFactory> {
public:
    explicit Factory(HRESULT (*how)(REFIID,void **)):create(how) {}
    COUNTED
    STDMETHODIMP QueryInterface(REFIID id,void **out) override {
        if (!out) return E_POINTER;
        if (id!=IID_IUnknown && id!=IID_IClassFactory) {*out=nullptr;return E_NOINTERFACE;}
        *out=static_cast<IClassFactory *>(this);AddRef();
        return S_OK;
    }
    STDMETHODIMP CreateInstance(IUnknown *outer,REFIID id,void **out) override {
        if (!out) return E_POINTER;
        *out=nullptr;
        return outer?CLASS_E_NOAGGREGATION:create(id,out);
    }
    STDMETHODIMP LockServer(BOOL lock) override {alive+=lock?1:-1;return S_OK;}
private:
    HRESULT (*create)(REFIID,void **);
};
}

STDAPI DllGetClassObject(REFCLSID which,REFIID id,void **out) {
    if (!out) return E_POINTER;
    *out=nullptr;
    HRESULT (*create)(REFIID,void **)=nullptr;
    if (which==camerawire::source) create=&make<Activator>;
    else if (which==camerawire::filter) create=&makeFilter;
    else return CLASS_E_CLASSNOTAVAILABLE;
    auto *factory=new (std::nothrow) Factory(create);
    if (!factory) return E_OUTOFMEMORY;
    const auto result=factory->QueryInterface(id,out);
    factory->Release();
    return result;
}
STDAPI DllCanUnloadNow() {return alive?S_FALSE:S_OK;}
