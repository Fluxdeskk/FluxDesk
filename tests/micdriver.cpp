// The microphone driver for macOS (packaging/microphone/driver.c), loaded the
// way coreaudiod loads it: CFPlugIn finds the factory in the bundle's
// Info.plist. Checks the objects and properties that programs see, size and
// object errors, the clock, and that what the feed plays at a sample time is
// what the microphone records at that time, and nothing else.
//
//   FluxMicDriverCheck <path to the .driver bundle> <device UID>
//   FLUX_MIC_DRIVER=1 FluxMicDriverCheck --installed <device UID>
// The second form needs the driver installed in /Library/Audio/Plug-Ins/HAL.
// It plays a tone into the feed and records it from the microphone through
// coreaudiod. Terminal may need microphone permission. Exits 77 without
// FLUX_MIC_DRIVER=1 or when the driver is not installed.
#include <CoreAudio/AudioHardware.h>
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {
int failures=0;
void check(bool ok,const char *what) {
    if (!ok) {std::fprintf(stderr,"FAIL: %s\n",what);++failures;}
}
CFStringRef text(const std::string &s) {return CFStringCreateWithCString(nullptr,s.c_str(),kCFStringEncodingUTF8);}
std::string utf8(CFStringRef s) {
    if (!s) return {};
    char buffer[512]{};
    CFStringGetCString(s,buffer,sizeof buffer,kCFStringEncodingUTF8);
    return buffer;
}

// What coreaudiod offers a driver. The driver asks for nothing at start.
std::atomic<int> changes{0};
OSStatus propertiesChanged(AudioServerPlugInHostRef,AudioObjectID,UInt32,const AudioObjectPropertyAddress *) {++changes;return 0;}
OSStatus copyFromStorage(AudioServerPlugInHostRef,CFStringRef,CFPropertyListRef *out) {if (out) *out=nullptr;return 0;}
OSStatus writeToStorage(AudioServerPlugInHostRef,CFStringRef,CFPropertyListRef) {return 0;}
OSStatus deleteFromStorage(AudioServerPlugInHostRef,CFStringRef) {return 0;}
OSStatus requestChange(AudioServerPlugInHostRef,AudioObjectID,UInt64,void *) {return 0;}
const AudioServerPlugInHostInterface hostInterface{propertiesChanged,copyFromStorage,writeToStorage,deleteFromStorage,requestChange};

struct Driver {
    AudioServerPlugInDriverRef ref=nullptr;
    AudioServerPlugInDriverInterface &operator*() const {return **ref;}
    UInt32 number(AudioObjectID object,AudioObjectPropertySelector selector,
                  AudioObjectPropertyScope scope=kAudioObjectPropertyScopeGlobal,OSStatus *status=nullptr) const {
        const AudioObjectPropertyAddress a{selector,scope,kAudioObjectPropertyElementMain};
        UInt32 value=0xdeadbeef,size=0;
        const auto s=(*ref)->GetPropertyData(ref,object,0,&a,0,nullptr,sizeof value,&size,&value);
        if (status) *status=s;
        return s==0 && size==sizeof value?value:0xdeadbeef;
    }
    std::string string(AudioObjectID object,AudioObjectPropertySelector selector) const {
        const AudioObjectPropertyAddress a{selector,kAudioObjectPropertyScopeGlobal,kAudioObjectPropertyElementMain};
        CFStringRef value=nullptr;
        UInt32 size=0;
        if ((*ref)->GetPropertyData(ref,object,0,&a,0,nullptr,sizeof value,&size,&value) || size!=sizeof value) return "<error>";
        auto result=utf8(value);
        if (value) CFRelease(value);
        return result;
    }
    std::vector<AudioObjectID> list(AudioObjectID object,AudioObjectPropertySelector selector,
                                    AudioObjectPropertyScope scope=kAudioObjectPropertyScopeGlobal) const {
        const AudioObjectPropertyAddress a{selector,scope,kAudioObjectPropertyElementMain};
        UInt32 size=0;
        if ((*ref)->GetPropertyDataSize(ref,object,0,&a,0,nullptr,&size)) return {9999};
        std::vector<AudioObjectID> items(size/sizeof(AudioObjectID));
        if (items.empty()) return {};
        if ((*ref)->GetPropertyData(ref,object,0,&a,0,nullptr,size,&size,items.data())) return {9999};
        items.resize(size/sizeof(AudioObjectID));
        return items;
    }
    AudioObjectID translate(const std::string &uid) const {
        const AudioObjectPropertyAddress a{kAudioPlugInPropertyTranslateUIDToDevice,kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
        CFStringRef q=text(uid);
        AudioObjectID id=9999;
        UInt32 size=0;
        const auto s=(*ref)->GetPropertyData(ref,kAudioObjectPlugInObject,0,&a,sizeof q,&q,sizeof id,&size,&id);
        CFRelease(q);
        return s?9999:id;
    }
};

std::vector<float> tone(UInt32 frames,int64_t at) {
    std::vector<float> out(frames);
    for (UInt32 i=0;i<frames;++i) out[i]=float(0.5*std::sin(2*M_PI*440.0*double(at+i)/48000.0));
    return out;
}
bool silent(const std::vector<float> &v) {
    for (float f:v) if (f!=0.f) return false;
    return true;
}

int driverChecks(const char *bundlePath,const std::string &uid) {
    CFURLRef url=CFURLCreateFromFileSystemRepresentation(nullptr,reinterpret_cast<const UInt8 *>(bundlePath),
                                                         CFIndex(std::strlen(bundlePath)),true);
    CFPlugInRef plugin=url?CFPlugInCreate(nullptr,url):nullptr;
    if (!plugin) {std::fprintf(stderr,"FAIL: cannot open %s\n",bundlePath);return 1;}
    CFArrayRef factories=CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID,plugin);
    if (!factories || CFArrayGetCount(factories)!=1) {std::fprintf(stderr,"FAIL: one factory expected\n");return 1;}
    auto *factory=static_cast<CFUUIDRef>(CFArrayGetValueAtIndex(factories,0));
    auto **unknown=static_cast<IUnknownVTbl **>(CFPlugInInstanceCreate(nullptr,factory,kAudioServerPlugInTypeUUID));
    if (!unknown) {std::fprintf(stderr,"FAIL: the factory made nothing\n");return 1;}
    Driver d;
    if ((*unknown)->QueryInterface(unknown,CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID),
                                   reinterpret_cast<LPVOID *>(&d.ref)) || !d.ref) {
        std::fprintf(stderr,"FAIL: no driver interface\n");return 1;
    }
    (*unknown)->Release(unknown);
    LPVOID other=reinterpret_cast<LPVOID>(1);
    check((*unknown)->QueryInterface(unknown,CFUUIDGetUUIDBytes(kAudioServerPlugInTypeUUID),&other)==E_NOINTERFACE && !other,
          "unknown interfaces are refused");
    static AudioServerPlugInHostInterface host=hostInterface;
    check((*d).Initialize(d.ref,&host)==0,"Initialize");

    const AudioObjectID plug=kAudioObjectPlugInObject;
    check(d.number(plug,kAudioObjectPropertyClass)==kAudioPlugInClassID,"plug-in class");
    const auto devices=d.list(plug,kAudioPlugInPropertyDeviceList);
    check(devices.size()==2,"two devices");
    if (devices.size()!=2) return 1;
    const AudioObjectID mic=d.translate(uid),feed=d.translate(uid+".feed");
    check(mic==devices[0] && feed==devices[1] && mic!=feed,"UIDs translate to the devices");
    check(d.translate("com.example.other")==kAudioObjectUnknown,"another UID is unknown");
    check(d.string(mic,kAudioDevicePropertyDeviceUID)==uid && d.string(feed,kAudioDevicePropertyDeviceUID)==uid+".feed",
          "device UIDs");
    const auto micName=d.string(mic,kAudioObjectPropertyName);
    check(micName.size()>11 && micName.compare(micName.size()-11,11," Microphone")==0,"microphone name");
    check(d.string(feed,kAudioObjectPropertyName)==micName+" Feed","feed name");
    for (auto device:{mic,feed}) {
        check(d.number(device,kAudioObjectPropertyClass)==kAudioDeviceClassID,"device class");
        check(d.number(device,kAudioObjectPropertyOwner)==plug,"device owner");
        check(d.number(device,kAudioDevicePropertyTransportType)==kAudioDeviceTransportTypeVirtual,"virtual transport");
        check(d.number(device,kAudioDevicePropertyDeviceIsAlive)==1,"alive");
        check(d.number(device,kAudioDevicePropertyDeviceIsRunning)==0,"not running at first");
        check(d.number(device,kAudioDevicePropertyDeviceCanBeDefaultSystemDevice)==0,"never the system sound device");
        check(d.number(device,kAudioDevicePropertyClockDomain)==d.number(mic,kAudioDevicePropertyClockDomain) &&
              d.number(device,kAudioDevicePropertyClockDomain)!=0,"one clock domain");
        check(d.number(device,kAudioDevicePropertyZeroTimeStampPeriod)>=4096,"zero time stamp period");
        check(d.list(device,kAudioObjectPropertyControlList).empty(),"no controls");
        const AudioObjectPropertyAddress rate{kAudioDevicePropertyNominalSampleRate,kAudioObjectPropertyScopeGlobal,
                                              kAudioObjectPropertyElementMain};
        Float64 hz=0;
        UInt32 size=0;
        check(!(*d).GetPropertyData(d.ref,device,0,&rate,0,nullptr,sizeof hz,&size,&hz) && hz==48000,"48 kHz");
        Boolean settable=true;
        check(!(*d).IsPropertySettable(d.ref,device,0,&rate,&settable) && !settable,"rate fixed");
        Float64 other=44100;
        check((*d).SetPropertyData(d.ref,device,0,&rate,0,nullptr,sizeof other,&other)==kAudioDeviceUnsupportedFormatError,
              "other rates refused");
        check((*d).SetPropertyData(d.ref,device,0,&rate,0,nullptr,sizeof hz,&hz)==0,"same rate accepted");
    }
    // The microphone can be the default input. The feed is never offered as speakers.
    check(d.number(mic,kAudioDevicePropertyDeviceCanBeDefaultDevice,kAudioObjectPropertyScopeInput)==1,"default input");
    check(d.number(mic,kAudioDevicePropertyDeviceCanBeDefaultDevice,kAudioObjectPropertyScopeOutput)==0,"mic not output");
    check(d.number(feed,kAudioDevicePropertyDeviceCanBeDefaultDevice,kAudioObjectPropertyScopeOutput)==0,"feed not default");
    check(d.number(feed,kAudioDevicePropertyDeviceCanBeDefaultDevice,kAudioObjectPropertyScopeInput)==0,"feed not input");
    const auto micIn=d.list(mic,kAudioDevicePropertyStreams,kAudioObjectPropertyScopeInput);
    const auto feedOut=d.list(feed,kAudioDevicePropertyStreams,kAudioObjectPropertyScopeOutput);
    check(micIn.size()==1 && d.list(mic,kAudioDevicePropertyStreams,kAudioObjectPropertyScopeOutput).empty(),"mic streams");
    check(feedOut.size()==1 && d.list(feed,kAudioDevicePropertyStreams,kAudioObjectPropertyScopeInput).empty(),"feed streams");
    if (micIn.size()!=1 || feedOut.size()!=1) return 1;
    check(d.number(micIn[0],kAudioStreamPropertyDirection)==1 && d.number(feedOut[0],kAudioStreamPropertyDirection)==0,
          "stream directions");
    check(d.number(micIn[0],kAudioStreamPropertyTerminalType)==kAudioStreamTerminalTypeMicrophone,"microphone terminal");
    for (auto stream:{micIn[0],feedOut[0]}) {
        const AudioObjectPropertyAddress a{kAudioStreamPropertyVirtualFormat,kAudioObjectPropertyScopeGlobal,
                                           kAudioObjectPropertyElementMain};
        AudioStreamBasicDescription f{};
        UInt32 size=0;
        check(!(*d).GetPropertyData(d.ref,stream,0,&a,0,nullptr,sizeof f,&size,&f) && size==sizeof f,"format read");
        check(f.mSampleRate==48000 && f.mFormatID==kAudioFormatLinearPCM && f.mChannelsPerFrame==1 &&
              f.mBitsPerChannel==32 && (f.mFormatFlags&kAudioFormatFlagIsFloat),"48 kHz mono float");
        AudioStreamBasicDescription stereo=f;
        stereo.mChannelsPerFrame=2;stereo.mBytesPerFrame=stereo.mBytesPerPacket=8;
        check((*d).SetPropertyData(d.ref,stream,0,&a,0,nullptr,sizeof stereo,&stereo)==kAudioDeviceUnsupportedFormatError,
              "other formats refused");
        const AudioObjectPropertyAddress formats{kAudioStreamPropertyAvailableVirtualFormats,kAudioObjectPropertyScopeGlobal,
                                                 kAudioObjectPropertyElementMain};
        AudioStreamRangedDescription ranged[2]{};
        check(!(*d).GetPropertyData(d.ref,stream,0,&formats,0,nullptr,sizeof ranged,&size,ranged) &&
              size==sizeof ranged[0] && ranged[0].mFormat.mSampleRate==48000,"one available format");
        const AudioObjectPropertyAddress activity{kAudioStreamPropertyIsActive,kAudioObjectPropertyScopeGlobal,
                                                  kAudioObjectPropertyElementMain};
        Boolean settable=false;
        const UInt32 on=1;
        const int before=changes;
        check(!(*d).IsPropertySettable(d.ref,stream,0,&activity,&settable) && settable &&
              !(*d).SetPropertyData(d.ref,stream,0,&activity,0,nullptr,sizeof on,&on) && changes==before+1,
              "stream activity settable and announced");
    }
    // Errors that the HAL relies on.
    {
        const AudioObjectPropertyAddress a{kAudioDevicePropertyLatency,kAudioObjectPropertyScopeGlobal,kAudioObjectPropertyElementMain};
        UInt16 small=0;
        UInt32 size=0;
        check((*d).GetPropertyData(d.ref,mic,0,&a,0,nullptr,sizeof small,&size,&small)==kAudioHardwareBadPropertySizeError,
              "small buffer refused");
        check((*d).GetPropertyData(d.ref,77,0,&a,0,nullptr,4,&size,&small)==kAudioHardwareBadObjectError,"bad object");
        const AudioObjectPropertyAddress unknown{'zzzz',kAudioObjectPropertyScopeGlobal,kAudioObjectPropertyElementMain};
        check(!(*d).HasProperty(d.ref,mic,0,&unknown),"unknown property absent");
        UInt32 value=0;
        check((*d).GetPropertyData(d.ref,mic,0,&unknown,0,nullptr,sizeof value,&size,&value)==kAudioHardwareUnknownPropertyError,
              "unknown property refused");
        check((*d).HasProperty(d.ref,mic,0,&a) && (*d).HasProperty(d.ref,plug,0,&a)==false,"has property by object");
        AudioObjectID one=0;
        const AudioObjectPropertyAddress list{kAudioPlugInPropertyDeviceList,kAudioObjectPropertyScopeGlobal,
                                              kAudioObjectPropertyElementMain};
        check(!(*d).GetPropertyData(d.ref,plug,0,&list,0,nullptr,sizeof one,&size,&one) && size==sizeof one && one==mic,
              "lists give what fits");
        check((*d).StopIO(d.ref,mic,1)==kAudioHardwareNotRunningError,"stop without start");
        check((*d).StartIO(d.ref,99,1)==kAudioHardwareBadObjectError,"start of another object");
    }
    // Operations: the feed writes, the microphone reads.
    {
        Boolean will=false,inPlace=false;
        check(!(*d).WillDoIOOperation(d.ref,feed,1,kAudioServerPlugInIOOperationWriteMix,&will,&inPlace) && will,"feed writes");
        check(!(*d).WillDoIOOperation(d.ref,feed,1,kAudioServerPlugInIOOperationReadInput,&will,&inPlace) && !will,"feed reads nothing");
        check(!(*d).WillDoIOOperation(d.ref,mic,1,kAudioServerPlugInIOOperationReadInput,&will,&inPlace) && will,"mic reads");
        check(!(*d).WillDoIOOperation(d.ref,mic,1,kAudioServerPlugInIOOperationWriteMix,&will,&inPlace) && !will,"mic writes nothing");
    }
    // One clock: both devices give the same time line from one anchor.
    check(!(*d).StartIO(d.ref,feed,1) && !(*d).StartIO(d.ref,mic,2),"start");
    check(d.number(mic,kAudioDevicePropertyDeviceIsRunning)==1 && d.number(feed,kAudioDevicePropertyDeviceIsRunning)==1,"running");
    {
        mach_timebase_info_data_t base;
        mach_timebase_info(&base);
        const double ticksPerFrame=1e9*base.denom/base.numer/48000.0;
        std::this_thread::sleep_for(std::chrono::milliseconds(400)); // longer than one period of 341 ms
        Float64 t1=0,t2=0;
        UInt64 h1=0,h2=0,s1=0,s2=0;
        check(!(*d).GetZeroTimeStamp(d.ref,mic,2,&t1,&h1,&s1) && !(*d).GetZeroTimeStamp(d.ref,feed,1,&t2,&h2,&s2),"zero time stamps");
        check(t1==t2 && h1==h2 && s1==s2 && t1>=16384,"same time line on both devices");
        const UInt64 now=mach_absolute_time();
        check(h1<=now && double(now-h1)<ticksPerFrame*16384*1.01,"time stamp within one period");
        Float64 t3=0;
        UInt64 h3=0,s3=0;
        (*d).GetZeroTimeStamp(d.ref,mic,2,&t3,&h3,&s3);
        check(t3==t1 || t3==t1+16384,"time stamps advance by periods");
    }
    auto io=[&](AudioObjectID device,AudioObjectID stream,UInt32 op,int64_t time,std::vector<float> &buffer) {
        AudioServerPlugInIOCycleInfo cycle{};
        cycle.mNominalIOBufferFrameSize=UInt32(buffer.size());
        cycle.mInputTime.mSampleTime=cycle.mOutputTime.mSampleTime=Float64(time);
        return (*d).DoIOOperation(d.ref,device,stream,1,op,UInt32(buffer.size()),&cycle,buffer.data(),nullptr);
    };
    auto play=[&](int64_t at,UInt32 frames) {
        auto block=tone(frames,at);
        check(!io(feed,feedOut[0],kAudioServerPlugInIOOperationWriteMix,at,block),"feed write");
    };
    auto hear=[&](int64_t at,UInt32 frames) {
        std::vector<float> block(frames,1.f);
        check(!io(mic,micIn[0],kAudioServerPlugInIOOperationReadInput,at,block),"mic read");
        return block;
    };
    check(silent(hear(100,512)),"silence before anything plays");
    play(1000,512);
    check(hear(1000,512)==tone(512,1000),"recorded what played");
    check(silent(hear(1512,512)),"silence after what played");
    check(silent(hear(488,512)),"silence before what played");
    play(1512,512);
    {
        const auto mixed=hear(1256,512);
        check(mixed==tone(512,1256),"contiguous blocks join");
    }
    // Continuous play across the end of the ring, in odd block sizes.
    int64_t at=2024;
    for (int i=0;i<200;++i) {play(at,333);at+=333;}
    check(hear(at-4000,4000)==tone(4000,at-4000),"continuous across the ring's end");
    check(silent(hear(at-40000,512)),"older than the ring is silence");
    // The feed stops and starts again later: the gap is silence, old samples do not come back.
    const int64_t later=at+100000;
    play(later,256);
    check(silent(hear(later-512,512)),"gap is silence");
    check(silent(hear(at-1000,512)),"samples before a new run are gone");
    check(hear(later,256)==tone(256,later),"new run records");
    // Wrong pairs of device and stream are refused.
    std::vector<float> spare(64);
    check(io(mic,feedOut[0],kAudioServerPlugInIOOperationReadInput,0,spare)==kAudioHardwareBadObjectError,"wrong stream");
    check(!(*d).StopIO(d.ref,mic,2) && !(*d).StopIO(d.ref,feed,1),"stop");
    check(d.number(mic,kAudioDevicePropertyDeviceIsRunning)==0,"stopped");
    // A new time line after both stop: nothing from the last one records.
    check(!(*d).StartIO(d.ref,mic,2),"restart");
    check(silent(hear(later,256)) && silent(hear(1000,512)),"nothing from the last time line");
    check(!(*d).StopIO(d.ref,mic,2),"stop again");
    CFRelease(factories);
    return failures?1:0;
}

// --installed: through coreaudiod with the installed driver.
AudioObjectID deviceFor(const std::string &uid) {
    CFStringRef q=text(uid);
    AudioObjectID id=kAudioObjectUnknown;
    UInt32 size=sizeof id;
    const AudioObjectPropertyAddress a{kAudioHardwarePropertyTranslateUIDToDevice,kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    AudioObjectGetPropertyData(kAudioObjectSystemObject,&a,sizeof q,&q,&size,&id);
    CFRelease(q);
    return id;
}
struct Recording {
    std::atomic<int64_t> played{0};
    std::vector<float> heard;
    std::atomic<bool> full{false};
};
OSStatus playTone(AudioObjectID,const AudioTimeStamp *,const AudioBufferList *,const AudioTimeStamp *,
                  AudioBufferList *out,const AudioTimeStamp *,void *context) {
    auto &r=*static_cast<Recording *>(context);
    for (UInt32 b=0;out && b<out->mNumberBuffers;++b) {
        auto &buffer=out->mBuffers[b];
        const UInt32 channels=buffer.mNumberChannels?buffer.mNumberChannels:1;
        const UInt32 frames=buffer.mDataByteSize/(sizeof(float)*channels);
        auto *samples=static_cast<float *>(buffer.mData);
        const int64_t start=r.played.load();
        for (UInt32 i=0;i<frames;++i)
            for (UInt32 c=0;c<channels;++c) samples[i*channels+c]=float(0.5*std::sin(2*M_PI*1000.0*double(start+i)/48000.0));
        if (b==0) r.played+=frames;
    }
    return 0;
}
OSStatus recordInput(AudioObjectID,const AudioTimeStamp *,const AudioBufferList *in,const AudioTimeStamp *,
                     AudioBufferList *,const AudioTimeStamp *,void *context) {
    auto &r=*static_cast<Recording *>(context);
    if (!in || !in->mNumberBuffers || r.full) return 0;
    const auto &buffer=in->mBuffers[0];
    const UInt32 channels=buffer.mNumberChannels?buffer.mNumberChannels:1;
    const auto *samples=static_cast<const float *>(buffer.mData);
    for (UInt32 i=0;i<buffer.mDataByteSize/(sizeof(float)*channels) && r.heard.size()<r.heard.capacity();++i)
        r.heard.push_back(samples[i*channels]);
    if (r.heard.size()==r.heard.capacity()) r.full=true;
    return 0;
}
// Strength of one frequency relative to the whole signal (Goertzel).
double share(const std::vector<float> &v,double hz) {
    if (v.empty()) return 0;
    const double w=2*M_PI*hz/48000.0,c=2*std::cos(w);
    double s1=0,s2=0,energy=0;
    for (float x:v) {const double s=x+c*s1-s2;s2=s1;s1=s;energy+=double(x)*x;}
    const double power=s1*s1+s2*s2-c*s1*s2;
    return energy>0?2*power/(energy*double(v.size())):0;
}
int installedChecks(const std::string &uid) {
    if (const char *on=std::getenv("FLUX_MIC_DRIVER");!on || std::strcmp(on,"1")) {
        std::printf("Set FLUX_MIC_DRIVER=1 to check the installed driver. Skipped.\n");
        return 77;
    }
    const AudioObjectID mic=deviceFor(uid),feed=deviceFor(uid+".feed");
    if (mic==kAudioObjectUnknown || feed==kAudioObjectUnknown) {
        std::printf("The microphone driver is not installed. Skipped.\n");
        return 77;
    }
    Recording r;
    r.heard.reserve(48000);
    AudioDeviceIOProcID out=nullptr,in=nullptr;
    check(!AudioDeviceCreateIOProcID(feed,playTone,&r,&out) && !AudioDeviceCreateIOProcID(mic,recordInput,&r,&in),"IO procs");
    check(!AudioDeviceStart(feed,out),"feed starts");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    check(!AudioDeviceStart(mic,in),"microphone starts");
    for (int i=0;i<60 && !r.full;++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    AudioDeviceStop(mic,in);AudioDeviceStop(feed,out);
    AudioDeviceDestroyIOProcID(mic,in);AudioDeviceDestroyIOProcID(feed,out);
    check(r.full,"one second recorded (Terminal may need microphone permission)");
    // Skip the start, where the microphone may record silence before the tone arrives.
    std::vector<float> tail(r.heard.begin()+std::min<size_t>(r.heard.size(),12000),r.heard.end());
    const double tone=share(tail,1000),other=share(tail,1500);
    std::printf("played %lld frames, recorded %zu, 1 kHz share %.3f, 1.5 kHz share %.4f\n",
                static_cast<long long>(r.played.load()),r.heard.size(),tone,other);
    check(tone>0.8 && other<0.01,"the microphone records the tone that the feed plays");
    return failures?1:0;
}
}

int main(int argc,char **argv) {
    int code=0;
    if (argc==3 && std::strcmp(argv[1],"--installed")==0) code=installedChecks(argv[2]);
    else if (argc==3) code=driverChecks(argv[1],argv[2]);
    else {std::fprintf(stderr,"usage: FluxMicDriverCheck <driver bundle> <uid> | --installed <uid>\n");return 2;}
    if (code==0) std::printf("microphone driver checks passed\n");
    return code;
}
