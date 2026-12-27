// FluxCamera.dll as programs use it, without installing anything: this program
// loads it, serves pictures on its pipe as FluxDesk does, and takes them through
// a Media Foundation source reader and through a DirectShow graph.
//   FluxWindowsCameraCheck path\to\FluxCamera.dll [mf|dshow]
#include "../packaging/camera/wire.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <dshow.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {
int failed=0;
void check(bool ok,const char *why,long code=0) {if (!ok) {printf("FAILED: %s (%08lx)\n",why,static_cast<unsigned long>(code));++failed;}}
std::atomic<int> clients{0},sent{0};
std::atomic_bool over{false};
// Light is `value` in the left half and 200 in the right half. Color says red or blue.
std::atomic<int> value{60};
void serve() {
    std::vector<BYTE> picture(camerawire::pictureBytes);
    while (!over) {
        HANDLE pipe=CreateNamedPipeW(camerawire::pipe,PIPE_ACCESS_DUPLEX,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,8,camerawire::pictureBytes,4096,0,nullptr);
        if (pipe==INVALID_HANDLE_VALUE) {printf("no pipe: %lu\n",GetLastError());return;}
        if (ConnectNamedPipe(pipe,nullptr) || GetLastError()==ERROR_PIPE_CONNECTED) {
            ++clients;
            const auto all=[&](void *data,DWORD size,bool write){
                for (auto *at=static_cast<BYTE *>(data);size;) {
                    DWORD done=0;
                    if (!(write?WriteFile(pipe,at,size,&done,nullptr):ReadFile(pipe,at,size,&done,nullptr)) || !done) return false;
                    at+=done;size-=done;
                }
                return true;
            };
            char ask=0;
            while (!over && all(&ask,1,false) && ask==camerawire::ask) {
                Sleep(15);
                const int light=value;
                for (int y=0;y<camerawire::height;++y) {
                    memset(picture.data()+size_t(y)*camerawire::width,light,camerawire::width/2);
                    memset(picture.data()+size_t(y)*camerawire::width+camerawire::width/2,200,camerawire::width/2);
                }
                auto *color=picture.data()+size_t(camerawire::width)*camerawire::height;
                for (int i=0;i<camerawire::width*camerawire::height/2;i+=2) {color[i]=90;color[i+1]=170;}
                camerawire::Answer head{camerawire::magic,camerawire::pictureBytes,ULONGLONG(++sent)};
                if (!all(&head,sizeof(head),true) || !all(picture.data(),camerawire::pictureBytes,true)) break;
            }
            --clients;
        }
        DisconnectNamedPipe(pipe);CloseHandle(pipe);
    }
}
using Get=HRESULT(STDAPICALLTYPE *)(REFCLSID,REFIID,void **);
IUnknown *create(Get get,const GUID &which,REFIID id) {
    IClassFactory *factory=nullptr;
    void *made=nullptr;
    auto result=get(which,IID_IClassFactory,reinterpret_cast<void **>(&factory));
    if (SUCCEEDED(result)) {result=factory->CreateInstance(nullptr,id,&made);factory->Release();}
    check(SUCCEEDED(result),"the DLL makes no object",result);
    return static_cast<IUnknown *>(made);
}
void mediaFoundation(Get get) {
    if (!LoadLibraryW(L"mfplat.dll") || !LoadLibraryW(L"mfreadwrite.dll")) {puts("SKIPPED: no Media Foundation here");return;}
    if (const auto r=MFStartup(MF_VERSION,MFSTARTUP_LITE);FAILED(r)) {printf("SKIPPED: no Media Foundation here (%08lx)\n",static_cast<unsigned long>(r));return;}
    auto *activate=static_cast<IMFActivate *>(static_cast<void *>(create(get,camerawire::source,__uuidof(IMFActivate))));
    if (!activate) return;
    IMFMediaSource *source=nullptr;
    auto result=activate->ActivateObject(__uuidof(IMFMediaSource),reinterpret_cast<void **>(&source));
    check(SUCCEEDED(result) && source,"no source",result);
    if (!source) return;
    IMFSourceReader *reader=nullptr;
    result=MFCreateSourceReaderFromMediaSource(source,nullptr,&reader);
    check(SUCCEEDED(result),"no reader",result);
    const GUID formats[]{MFVideoFormat_NV12,MFVideoFormat_YUY2,MFVideoFormat_RGB32};
    for (int f=0;reader && f<3;++f) {
        IMFMediaType *type=nullptr;
        result=reader->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),DWORD(f),&type);
        GUID sub{};
        if (SUCCEEDED(result)) type->GetGUID(MF_MT_SUBTYPE,&sub);
        check(SUCCEEDED(result) && sub==formats[f],"another format",result);
        if (FAILED(result)) break;
        result=reader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),nullptr,type);
        type->Release();
        check(SUCCEEDED(result),"the format is refused",result);
        value=60+f*20;
        const DWORD began=GetTickCount();
        int got=0;
        LONGLONG before=0;
        bool right=false;
        for (int i=0;i<45;++i) {
            DWORD flags=0;
            LONGLONG at=0;
            IMFSample *sample=nullptr;
            result=reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM),0,nullptr,&flags,&at,&sample);
            if (FAILED(result) || flags&MF_SOURCE_READERF_ERROR) {check(false,"no picture",result);break;}
            if (!sample) continue;
            ++got;
            check(at>before,"time stands still");before=at;
            IMFMediaBuffer *buffer=nullptr;
            BYTE *data=nullptr;
            DWORD size=0;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)) && SUCCEEDED(buffer->Lock(&data,nullptr,&size))) {
                const int row=360,w=camerawire::width;
                const DWORD want=DWORD(f==0?w*720*3/2:f==1?w*720*2:w*720*4);
                check(size==want,"a picture of another size",long(size));
                if (size==want && f==0) right=std::abs(data[row*w+100]-value)<2 && std::abs(data[row*w+w-100]-200)<2 && data[w*720+100]==90 && data[w*720+101]==170;
                if (size==want && f==1) right=std::abs(data[(row*w+100)*2]-value)<2 && data[(row*w+100)*2+1]==90 && data[(row*w+100)*2+3]==170;
                if (size==want && f==2) right=data[(row*w+100)*4+2]>data[(row*w+100)*4] && data[(row*w+w-100)*4+1]>data[(row*w+100)*4+1];
                buffer->Unlock();
            }
            if (buffer) buffer->Release();
            sample->Release();
        }
        const DWORD took=GetTickCount()-began;
        printf("Media Foundation, format %d: %d pictures in %lu ms, right %d\n",f,got,took,right);
        check(got>=30 && right,"wrong pictures through Media Foundation");
        check(took>800,"pictures come faster than from a camera");
        check(clients==1,"the pipe is not in use while pictures are taken");
    }
    if (reader) reader->Release();
    source->Shutdown();source->Release();
    for (int i=0;i<100 && clients;++i) Sleep(20);
    check(!clients,"the pipe stays in use after the end");
    activate->Release();
    MFShutdown();
}
// qedit.h is gone from the Windows SDK, but its parts are still in Windows.
struct __declspec(uuid("0579154A-2B53-4994-B0D0-E773148EFF85")) ISampleGrabberCB : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SampleCB(double time,IMediaSample *sample)=0;
    virtual HRESULT STDMETHODCALLTYPE BufferCB(double time,BYTE *data,long size)=0;
};
struct __declspec(uuid("6B652FFF-11FE-4fce-92AD-0266B5D7C78F")) ISampleGrabber : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL on)=0;
    virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *type)=0;
    virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *type)=0;
    virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL on)=0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *size,long *data)=0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **sample)=0;
    virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB *callback,long which)=0;
};
const GUID grabberClass={0xC1F400A0,0x3F08,0x11d3,{0x9F,0x0B,0x00,0x60,0x08,0x03,0x9E,0x37}};
const GUID grabberId={0x6B652FFF,0x11FE,0x4fce,{0x92,0xAD,0x02,0x66,0xB5,0xD7,0xC7,0x8F}};
const GUID nullClass={0xC1F400A4,0x3F08,0x11d3,{0x9F,0x0B,0x00,0x60,0x08,0x03,0x9E,0x37}};
struct Watcher final : ISampleGrabberCB {
    std::atomic<int> got{0};
    std::atomic_bool right{false};
    long size=0;
    bool yuy2=false;
    STDMETHODIMP_(ULONG) AddRef() override {return 2;}
    STDMETHODIMP_(ULONG) Release() override {return 1;}
    STDMETHODIMP QueryInterface(REFIID,void **out) override {*out=this;return S_OK;}
    STDMETHODIMP SampleCB(double,IMediaSample *) override {return S_OK;}
    STDMETHODIMP BufferCB(double,BYTE *data,long bytes) override {
        const int row=360,w=camerawire::width;
        size=bytes;++got;
        right=yuy2?bytes==w*720*2 && std::abs(data[(row*w+100)*2]-value)<2 && data[(row*w+100)*2+1]==90:
                   bytes==w*720*3/2 && std::abs(data[row*w+100]-value)<2 && data[w*720+101]==170;
        return S_OK;
    }
};
void directShow(Get get) {
    for (const bool yuy2:{false,true}) {
        IGraphBuilder *graph=nullptr;
        IBaseFilter *grabber=nullptr,*end=nullptr;
        ISampleGrabber *look=nullptr;
        auto result=CoCreateInstance(CLSID_FilterGraph,nullptr,CLSCTX_INPROC_SERVER,IID_IGraphBuilder,reinterpret_cast<void **>(&graph));
        if (SUCCEEDED(result)) result=CoCreateInstance(grabberClass,nullptr,CLSCTX_INPROC_SERVER,IID_IBaseFilter,reinterpret_cast<void **>(&grabber));
        if (SUCCEEDED(result)) result=CoCreateInstance(nullClass,nullptr,CLSCTX_INPROC_SERVER,IID_IBaseFilter,reinterpret_cast<void **>(&end));
        if (FAILED(result)) {printf("SKIPPED: no DirectShow here (%08lx)\n",static_cast<unsigned long>(result));return;}
        auto *camera=static_cast<IBaseFilter *>(static_cast<void *>(create(get,camerawire::filter,IID_IBaseFilter)));
        if (!camera) return;
        const auto pin=[](IBaseFilter *of,PIN_DIRECTION way)->IPin * {
            IEnumPins *all=nullptr;
            IPin *one=nullptr;
            if (FAILED(of->EnumPins(&all))) return nullptr;
            while (all->Next(1,&one,nullptr)==S_OK) {
                PIN_DIRECTION is;
                if (SUCCEEDED(one->QueryDirection(&is)) && is==way) break;
                one->Release();one=nullptr;
            }
            all->Release();
            return one;
        };
        check(SUCCEEDED(graph->AddFilter(camera,L"Camera")) && SUCCEEDED(graph->AddFilter(grabber,L"Grabber")) && SUCCEEDED(graph->AddFilter(end,L"End")),"no graph");
        auto *out=pin(camera,PINDIR_OUTPUT);
        IAMStreamConfig *config=nullptr;
        int count=0,size=0;
        check(out && SUCCEEDED(out->QueryInterface(IID_IAMStreamConfig,reinterpret_cast<void **>(&config))) &&
              config->GetNumberOfCapabilities(&count,&size)==S_OK && count==2 && size==sizeof(VIDEO_STREAM_CONFIG_CAPS),"no capabilities");
        if (!config) return;
        AM_MEDIA_TYPE *type=nullptr;
        VIDEO_STREAM_CONFIG_CAPS caps{};
        result=config->GetStreamCaps(yuy2,&type,reinterpret_cast<BYTE *>(&caps));
        check(result==S_OK && caps.MaxOutputSize.cx==camerawire::width && config->SetFormat(type)==S_OK,"the format is refused",result);
        IKsPropertySet *kind=nullptr;
        GUID category{};
        DWORD wrote=0;
        check(SUCCEEDED(out->QueryInterface(__uuidof(IKsPropertySet),reinterpret_cast<void **>(&kind))) &&
              kind->Get(AMPROPSETID_Pin,AMPROPERTY_PIN_CATEGORY,nullptr,0,&category,sizeof(category),&wrote)==S_OK && category==PIN_CATEGORY_CAPTURE,"not a capture pin");
        if (kind) kind->Release();
        Watcher watcher;
        watcher.yuy2=yuy2;value=yuy2?120:60;
        check(SUCCEEDED(grabber->QueryInterface(grabberId,reinterpret_cast<void **>(&look))) && SUCCEEDED(look->SetMediaType(type)) && SUCCEEDED(look->SetCallback(&watcher,1)),"no grabber");
        auto *in=pin(grabber,PINDIR_INPUT),*next=pin(grabber,PINDIR_OUTPUT),*last=pin(end,PINDIR_INPUT);
        result=graph->ConnectDirect(out,in,nullptr);
        check(SUCCEEDED(result),"the camera does not connect",result);
        const auto second=graph->ConnectDirect(next,last,nullptr);
        check(SUCCEEDED(second),"the end does not connect",second);
        IMediaControl *run=nullptr;
        graph->QueryInterface(IID_IMediaControl,reinterpret_cast<void **>(&run));
        const DWORD began=GetTickCount();
        result=run->Run();
        check(SUCCEEDED(result),"it does not run",result);
        for (int i=0;i<300 && watcher.got<60;++i) Sleep(20);
        const DWORD took=GetTickCount()-began;
        check(clients==1,"the pipe is not in use while the graph runs");
        run->Stop();
        printf("DirectShow, %s: %d pictures of %ld bytes in %lu ms, right %d\n",yuy2?"YUY2":"NV12",watcher.got.load(),watcher.size,took,bool(watcher.right));
        check(watcher.got>=60 && watcher.right && took>1500,"wrong pictures through DirectShow");
        for (int i=0;i<100 && clients;++i) Sleep(20);
        check(!clients,"the pipe stays in use after the graph stopped");
        // Again, as programs do when they show their settings.
        const int before=watcher.got;
        check(SUCCEEDED(run->Run()),"it does not run again");
        for (int i=0;i<200 && watcher.got<before+10;++i) Sleep(20);
        check(watcher.got>=before+10,"no pictures after a second start");
        run->Stop();
        look->SetCallback(nullptr,1);
        for (IUnknown *u:{static_cast<IUnknown *>(run),static_cast<IUnknown *>(in),static_cast<IUnknown *>(next),static_cast<IUnknown *>(last),static_cast<IUnknown *>(out),
                          static_cast<IUnknown *>(config),static_cast<IUnknown *>(look)}) if (u) u->Release();
        graph->RemoveFilter(camera);
        const auto left=camera->Release();
        check(!left,"the camera is not let go",long(left));
        for (IUnknown *u:{static_cast<IUnknown *>(grabber),static_cast<IUnknown *>(end),static_cast<IUnknown *>(graph)}) u->Release();
    }
}
}
int wmain(int argc,wchar_t **argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    if (argc<2) return 2;
    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    const auto module=LoadLibraryW(argv[1]);
    const auto get=module?reinterpret_cast<Get>(reinterpret_cast<void *>(GetProcAddress(module,"DllGetClassObject"))):nullptr;
    if (!get) {printf("the DLL does not load: %lu\n",GetLastError());return 1;}
    std::thread(serve).detach();
    const bool all=argc<3;
    if (all || !wcscmp(argv[2],L"mf")) mediaFoundation(get);
    if (all || !wcscmp(argv[2],L"dshow")) directShow(get);
    using Can=HRESULT(STDAPICALLTYPE *)();
    const auto can=reinterpret_cast<Can>(reinterpret_cast<void *>(GetProcAddress(module,"DllCanUnloadNow")));
    check(can && can()==S_OK,"something is left in the DLL");
    puts(failed?"failed":"ok");
    over=true;
    ExitProcess(failed?1:0);
}
