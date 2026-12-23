// The FluxDesk microphone for macOS: a CoreAudio driver (an AudioServerPlugIn)
// that coreaudiod loads from /Library/Audio/Plug-Ins/HAL.
//
// It adds two devices that share one clock and one ring of samples:
// - "<name> Microphone", an input that other programs record from, and
// - "<name> Microphone Feed", an output that FluxDesk plays the other
//   computer's microphone into. It can never be a default device, so the
//   Sound settings do not offer it as speakers.
// What the feed plays for a sample time, the microphone records for the same
// sample time. Nothing is stored and nothing leaves this computer.
//
// The build passes FLUX_MIC_NAME, FLUX_MIC_MANUFACTURER and FLUX_MIC_UID as
// string literals, so a branded client gets its own devices.
#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifndef FLUX_MIC_NAME
#define FLUX_MIC_NAME "FluxDesk"
#endif
#ifndef FLUX_MIC_MANUFACTURER
#define FLUX_MIC_MANUFACTURER "FluxDesk"
#endif
#ifndef FLUX_MIC_UID
#define FLUX_MIC_UID "io.github.fluxdeskk.FluxDesk.microphone"
#endif

#define EXPORT __attribute__((visibility("default")))

enum {
    PlugIn=kAudioObjectPlugInObject,
    Mic=2, MicStream=3,
    Feed=4, FeedStream=5,
};
static const Float64 rate=48000;
// Frames between two zero time stamps, and frames in the ring: 341 ms each.
enum { Period=16384, Ring=16384 };
// Both devices report this, so programs know that they never drift apart.
static const UInt32 clockDomain=0x464c5544; // 'FLUD'

static pthread_mutex_t guard=PTHREAD_MUTEX_INITIALIZER;
static AudioServerPlugInHostRef host;
static _Atomic UInt32 references=1;
static UInt32 running[2];     // StartIO calls per device, Mic then Feed.
static UInt64 anchor;         // Host time of sample time 0 while either device runs.
static Float64 ticksPerFrame;
static _Atomic bool active[2]={true,true};

// The samples that the feed played, at their sample time modulo Ring. Only
// sample times in [from, end) hold what the feed played for them. Every other
// time records as silence, also after the feed stops or skips ahead.
static float ring[Ring];
static _Atomic int64_t writtenFrom, writtenEnd;

static int device(AudioObjectID object) {
    return object==Mic?0:object==Feed?1:-1;
}
static int stream(AudioObjectID object) {
    return object==MicStream?0:object==FeedStream?1:-1;
}
static AudioStreamBasicDescription format(void) {
    AudioStreamBasicDescription f;
    memset(&f,0,sizeof f);
    f.mSampleRate=rate;
    f.mFormatID=kAudioFormatLinearPCM;
    f.mFormatFlags=kAudioFormatFlagsNativeFloatPacked;
    f.mBytesPerPacket=sizeof(float);
    f.mFramesPerPacket=1;
    f.mBytesPerFrame=sizeof(float);
    f.mChannelsPerFrame=1;
    f.mBitsPerChannel=32;
    return f;
}
static bool sameFormat(const AudioStreamBasicDescription *f) {
    const AudioStreamBasicDescription ours=format();
    return f->mSampleRate==ours.mSampleRate && f->mFormatID==ours.mFormatID &&
           (f->mFormatFlags&~kAudioFormatFlagIsNonInterleaved)==ours.mFormatFlags &&
           f->mChannelsPerFrame==ours.mChannelsPerFrame && f->mBitsPerChannel==ours.mBitsPerChannel;
}

// Writes one block that the feed plays for sample times [time, time+frames).
static void feed(const float *in,UInt32 frames,Float64 time) {
    if (!in || !frames || frames>Ring || time<0) return;
    const int64_t start=(int64_t)time,end=atomic_load(&writtenEnd);
    if (start>end || start<end-Ring || start<atomic_load(&writtenFrom)) {
        // Not where the last block ended: a new run. Nothing older counts,
        // and the window stays empty while this block goes in.
        atomic_store(&writtenEnd,start);
        atomic_store(&writtenFrom,start);
    }
    for (UInt32 i=0;i<frames;++i) ring[(start+i)%Ring]=in[i];
    if (start+(int64_t)frames>atomic_load(&writtenEnd)) atomic_store(&writtenEnd,start+(int64_t)frames);
}
// Reads what the feed played for sample times [time, time+frames).
static void record(float *out,UInt32 frames,Float64 time) {
    if (!out) return;
    const int64_t start=(int64_t)time,end=atomic_load(&writtenEnd);
    int64_t from=atomic_load(&writtenFrom);
    if (from<end-Ring) from=end-Ring;
    for (UInt32 i=0;i<frames;++i) {
        const int64_t t=start+(int64_t)i;
        out[i]=t>=0 && t>=from && t<end?ring[t%Ring]:0.f;
    }
}

// Copies a value into a property buffer. Lists give as many items as fit.
typedef struct {
    void *out;          // Null when only the size is asked.
    UInt32 capacity,size;
} Answer;
static OSStatus give(Answer *a,const void *value,UInt32 size) {
    a->size=size;
    if (!a->out) return kAudioHardwareNoError;
    if (a->capacity<size) return kAudioHardwareBadPropertySizeError;
    memcpy(a->out,value,size);
    return kAudioHardwareNoError;
}
static OSStatus giveList(Answer *a,const AudioObjectID *items,UInt32 count) {
    if (!a->out) {a->size=count*(UInt32)sizeof(AudioObjectID);return kAudioHardwareNoError;}
    UInt32 fit=a->capacity/(UInt32)sizeof(AudioObjectID);
    if (fit>count) fit=count;
    if (fit) memcpy(a->out,items,fit*sizeof(AudioObjectID));
    a->size=fit*(UInt32)sizeof(AudioObjectID);
    return kAudioHardwareNoError;
}
static OSStatus giveNumber(Answer *a,UInt32 value) {return give(a,&value,sizeof value);}
// The constant strings live as long as the program, so the caller may release them.
static OSStatus giveText(Answer *a,CFStringRef text) {return give(a,&text,sizeof text);}

static OSStatus plugInProperty(const AudioObjectPropertyAddress *p,UInt32 qualifierSize,const void *qualifier,Answer *a) {
    static const AudioObjectID devices[]={Mic,Feed};
    switch (p->mSelector) {
    case kAudioObjectPropertyBaseClass: return giveNumber(a,kAudioObjectClassID);
    case kAudioObjectPropertyClass: return giveNumber(a,kAudioPlugInClassID);
    case kAudioObjectPropertyOwner: return giveNumber(a,kAudioObjectUnknown);
    case kAudioObjectPropertyManufacturer: return giveText(a,CFSTR(FLUX_MIC_MANUFACTURER));
    case kAudioObjectPropertyOwnedObjects:
    case kAudioPlugInPropertyDeviceList: return giveList(a,devices,2);
    case kAudioPlugInPropertyBoxList:
    case kAudioPlugInPropertyClockDeviceList: return giveList(a,NULL,0);
    case kAudioObjectPropertyCustomPropertyInfoList: a->size=0;return kAudioHardwareNoError;
    case kAudioPlugInPropertyResourceBundle: return giveText(a,CFSTR(""));
    case kAudioPlugInPropertyTranslateUIDToDevice:
    case kAudioPlugInPropertyTranslateUIDToBox:
    case kAudioPlugInPropertyTranslateUIDToClockDevice: {
        AudioObjectID found=kAudioObjectUnknown;
        if (qualifierSize!=sizeof(CFStringRef) || !qualifier) return kAudioHardwareBadPropertySizeError;
        const CFStringRef uid=*(const CFStringRef *)qualifier;
        if (p->mSelector==kAudioPlugInPropertyTranslateUIDToDevice && uid && CFGetTypeID(uid)==CFStringGetTypeID()) {
            if (CFStringCompare(uid,CFSTR(FLUX_MIC_UID),0)==kCFCompareEqualTo) found=Mic;
            else if (CFStringCompare(uid,CFSTR(FLUX_MIC_UID ".feed"),0)==kCFCompareEqualTo) found=Feed;
        }
        return giveNumber(a,found);
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus deviceProperty(int d,const AudioObjectPropertyAddress *p,Answer *a) {
    const AudioObjectID self=d?Feed:Mic,own=d?FeedStream:MicStream;
    // The microphone has only an input stream, the feed only an output stream.
    const bool input=!d;
    const bool scoped=p->mScope==kAudioObjectPropertyScopeGlobal ||
        p->mScope==(input?kAudioObjectPropertyScopeInput:kAudioObjectPropertyScopeOutput);
    switch (p->mSelector) {
    case kAudioObjectPropertyBaseClass: return giveNumber(a,kAudioObjectClassID);
    case kAudioObjectPropertyClass: return giveNumber(a,kAudioDeviceClassID);
    case kAudioObjectPropertyOwner: return giveNumber(a,PlugIn);
    case kAudioObjectPropertyName:
        return giveText(a,d?CFSTR(FLUX_MIC_NAME " Microphone Feed"):CFSTR(FLUX_MIC_NAME " Microphone"));
    case kAudioObjectPropertyManufacturer: return giveText(a,CFSTR(FLUX_MIC_MANUFACTURER));
    case kAudioObjectPropertyOwnedObjects:
    case kAudioDevicePropertyStreams: return giveList(a,&own,scoped?1:0);
    case kAudioObjectPropertyControlList:
    case kAudioObjectPropertyCustomPropertyInfoList: return giveList(a,NULL,0);
    case kAudioDevicePropertyDeviceUID: return giveText(a,d?CFSTR(FLUX_MIC_UID ".feed"):CFSTR(FLUX_MIC_UID));
    case kAudioDevicePropertyModelUID: return giveText(a,CFSTR(FLUX_MIC_UID ".model"));
    case kAudioDevicePropertyTransportType: return giveNumber(a,kAudioDeviceTransportTypeVirtual);
    case kAudioDevicePropertyRelatedDevices: return giveList(a,&self,1);
    case kAudioDevicePropertyClockDomain: return giveNumber(a,clockDomain);
    case kAudioDevicePropertyDeviceIsAlive: return giveNumber(a,1);
    case kAudioDevicePropertyDeviceIsRunning: {
        pthread_mutex_lock(&guard);
        const UInt32 on=running[d]>0;
        pthread_mutex_unlock(&guard);
        return giveNumber(a,on);
    }
    case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        return giveNumber(a,input && p->mScope==kAudioObjectPropertyScopeInput);
    case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: return giveNumber(a,0);
    case kAudioDevicePropertyIsHidden: return giveNumber(a,0);
    case kAudioDevicePropertyLatency:
    case kAudioDevicePropertySafetyOffset: return giveNumber(a,0);
    case kAudioDevicePropertyZeroTimeStampPeriod: return giveNumber(a,Period);
    case kAudioDevicePropertyNominalSampleRate: return give(a,&rate,sizeof rate);
    case kAudioDevicePropertyAvailableNominalSampleRates: {
        const AudioValueRange range={rate,rate};
        if (a->out && a->capacity<sizeof range) {a->size=0;return kAudioHardwareNoError;}
        return give(a,&range,sizeof range);
    }
    case kAudioDevicePropertyPreferredChannelsForStereo: {
        const UInt32 pair[2]={1,1};
        return give(a,pair,sizeof pair);
    }
    case kAudioDevicePropertyPreferredChannelLayout: {
        AudioChannelLayout layout;
        memset(&layout,0,sizeof layout);
        layout.mChannelLayoutTag=kAudioChannelLayoutTag_UseChannelDescriptions;
        layout.mNumberChannelDescriptions=1;
        layout.mChannelDescriptions[0].mChannelLabel=kAudioChannelLabel_Mono;
        return give(a,&layout,sizeof layout);
    }
    case kAudioDevicePropertyConfigurationApplication: return giveText(a,CFSTR("com.apple.audio.AudioMIDISetup"));
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus streamProperty(int s,const AudioObjectPropertyAddress *p,Answer *a) {
    const AudioStreamBasicDescription f=format();
    switch (p->mSelector) {
    case kAudioObjectPropertyBaseClass: return giveNumber(a,kAudioObjectClassID);
    case kAudioObjectPropertyClass: return giveNumber(a,kAudioStreamClassID);
    case kAudioObjectPropertyOwner: return giveNumber(a,s?Feed:Mic);
    case kAudioObjectPropertyOwnedObjects: return giveList(a,NULL,0);
    case kAudioObjectPropertyName: return giveText(a,s?CFSTR("Feed"):CFSTR("Microphone"));
    case kAudioStreamPropertyIsActive: return giveNumber(a,atomic_load(&active[s]));
    case kAudioStreamPropertyDirection: return giveNumber(a,s?0:1);
    case kAudioStreamPropertyTerminalType:
        return giveNumber(a,s?kAudioStreamTerminalTypeLine:kAudioStreamTerminalTypeMicrophone);
    case kAudioStreamPropertyStartingChannel: return giveNumber(a,1);
    case kAudioStreamPropertyLatency: return giveNumber(a,0);
    case kAudioStreamPropertyVirtualFormat:
    case kAudioStreamPropertyPhysicalFormat: return give(a,&f,sizeof f);
    case kAudioStreamPropertyAvailableVirtualFormats:
    case kAudioStreamPropertyAvailablePhysicalFormats: {
        const AudioStreamRangedDescription ranged={f,{rate,rate}};
        if (a->out && a->capacity<sizeof ranged) {a->size=0;return kAudioHardwareNoError;}
        return give(a,&ranged,sizeof ranged);
    }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus property(AudioObjectID object,const AudioObjectPropertyAddress *p,UInt32 qualifierSize,
                         const void *qualifier,Answer *a) {
    if (!p) return kAudioHardwareIllegalOperationError;
    if (object==PlugIn) return plugInProperty(p,qualifierSize,qualifier,a);
    if (device(object)>=0) return deviceProperty(device(object),p,a);
    if (stream(object)>=0) return streamProperty(stream(object),p,a);
    return kAudioHardwareBadObjectError;
}

static HRESULT QueryInterface(void *driver,REFIID uuid,LPVOID *out);
static ULONG AddRef(void *driver) {(void)driver;return atomic_fetch_add(&references,1)+1;}
static ULONG Release(void *driver) {
    (void)driver;
    UInt32 now=atomic_load(&references);
    // The driver is static and lives as long as coreaudiod. Never below zero.
    while (now && !atomic_compare_exchange_weak(&references,&now,now-1)) {}
    return now?now-1:0;
}
static OSStatus Initialize(AudioServerPlugInDriverRef driver,AudioServerPlugInHostRef with) {
    (void)driver;
    host=with;
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    ticksPerFrame=1e9*(Float64)base.denom/(Float64)base.numer/rate;
    return kAudioHardwareNoError;
}
static OSStatus CreateDevice(AudioServerPlugInDriverRef d,CFDictionaryRef description,const AudioServerPlugInClientInfo *client,
                             AudioObjectID *out) {
    (void)d;(void)description;(void)client;(void)out;
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d,AudioObjectID object) {
    (void)d;(void)object;
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d,AudioObjectID object,const AudioServerPlugInClientInfo *client) {
    (void)d;(void)client;
    return device(object)>=0?kAudioHardwareNoError:kAudioHardwareBadObjectError;
}
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d,AudioObjectID object,const AudioServerPlugInClientInfo *client) {
    (void)d;(void)client;
    return device(object)>=0?kAudioHardwareNoError:kAudioHardwareBadObjectError;
}
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d,AudioObjectID object,UInt64 action,void *info) {
    (void)d;(void)action;(void)info;
    return device(object)>=0?kAudioHardwareNoError:kAudioHardwareBadObjectError;
}
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d,AudioObjectID object,UInt64 action,void *info) {
    (void)d;(void)action;(void)info;
    return device(object)>=0?kAudioHardwareNoError:kAudioHardwareBadObjectError;
}
static Boolean HasProperty(AudioServerPlugInDriverRef d,AudioObjectID object,pid_t client,const AudioObjectPropertyAddress *p) {
    (void)d;(void)client;
    Answer a={NULL,0,0};
    // Asking for the size needs no qualifier, except to translate a UID.
    if (object==PlugIn && p && (p->mSelector==kAudioPlugInPropertyTranslateUIDToDevice ||
                                p->mSelector==kAudioPlugInPropertyTranslateUIDToBox ||
                                p->mSelector==kAudioPlugInPropertyTranslateUIDToClockDevice)) return true;
    return property(object,p,0,NULL,&a)==kAudioHardwareNoError;
}
static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d,AudioObjectID object,pid_t client,
                                   const AudioObjectPropertyAddress *p,Boolean *settable) {
    if (!settable) return kAudioHardwareIllegalOperationError;
    if (!HasProperty(d,object,client,p)) return object==PlugIn || device(object)>=0 || stream(object)>=0 ?
        kAudioHardwareUnknownPropertyError : kAudioHardwareBadObjectError;
    *settable=stream(object)>=0 && p->mSelector==kAudioStreamPropertyIsActive;
    return kAudioHardwareNoError;
}
static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d,AudioObjectID object,pid_t client,
                                    const AudioObjectPropertyAddress *p,UInt32 qualifierSize,const void *qualifier,UInt32 *size) {
    (void)d;(void)client;
    if (!size) return kAudioHardwareIllegalOperationError;
    Answer a={NULL,0,0};
    if (object==PlugIn && p && (p->mSelector==kAudioPlugInPropertyTranslateUIDToDevice ||
                                p->mSelector==kAudioPlugInPropertyTranslateUIDToBox ||
                                p->mSelector==kAudioPlugInPropertyTranslateUIDToClockDevice)) {
        *size=sizeof(AudioObjectID);
        return kAudioHardwareNoError;
    }
    const OSStatus status=property(object,p,qualifierSize,qualifier,&a);
    if (status==kAudioHardwareNoError) *size=a.size;
    return status;
}
static OSStatus GetPropertyData(AudioServerPlugInDriverRef d,AudioObjectID object,pid_t client,
                                const AudioObjectPropertyAddress *p,UInt32 qualifierSize,const void *qualifier,
                                UInt32 capacity,UInt32 *size,void *out) {
    (void)d;(void)client;
    if (!size || !out) return kAudioHardwareIllegalOperationError;
    Answer a={out,capacity,0};
    const OSStatus status=property(object,p,qualifierSize,qualifier,&a);
    *size=status==kAudioHardwareNoError?a.size:0;
    return status;
}
static OSStatus SetPropertyData(AudioServerPlugInDriverRef d,AudioObjectID object,pid_t client,
                                const AudioObjectPropertyAddress *p,UInt32 qualifierSize,const void *qualifier,
                                UInt32 size,const void *data) {
    (void)d;(void)client;(void)qualifierSize;(void)qualifier;
    if (!p) return kAudioHardwareIllegalOperationError;
    if (object!=PlugIn && device(object)<0 && stream(object)<0) return kAudioHardwareBadObjectError;
    const int s=stream(object);
    if (s>=0 && p->mSelector==kAudioStreamPropertyIsActive) {
        if (size!=sizeof(UInt32) || !data) return kAudioHardwareBadPropertySizeError;
        atomic_store(&active[s],*(const UInt32 *)data!=0);
        if (host) host->PropertiesChanged(host,object,1,p);
        return kAudioHardwareNoError;
    }
    // Only one format and rate. Asking for exactly those changes nothing.
    if (s>=0 && (p->mSelector==kAudioStreamPropertyVirtualFormat || p->mSelector==kAudioStreamPropertyPhysicalFormat)) {
        if (size!=sizeof(AudioStreamBasicDescription) || !data) return kAudioHardwareBadPropertySizeError;
        return sameFormat(data)?kAudioHardwareNoError:kAudioDeviceUnsupportedFormatError;
    }
    if (device(object)>=0 && p->mSelector==kAudioDevicePropertyNominalSampleRate) {
        if (size!=sizeof(Float64) || !data) return kAudioHardwareBadPropertySizeError;
        return *(const Float64 *)data==rate?kAudioHardwareNoError:kAudioDeviceUnsupportedFormatError;
    }
    Answer a={NULL,0,0};
    return property(object,p,qualifierSize,qualifier,&a)==kAudioHardwareNoError?
        kAudioHardwareUnsupportedOperationError:kAudioHardwareUnknownPropertyError;
}
static OSStatus StartIO(AudioServerPlugInDriverRef drv,AudioObjectID object,UInt32 client) {
    (void)drv;(void)client;
    const int d=device(object);
    if (d<0) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&guard);
    if (!running[0] && !running[1]) {
        // A new time line. Samples of the last one must never record.
        anchor=mach_absolute_time();
        atomic_store(&writtenEnd,0);
        atomic_store(&writtenFrom,0);
    }
    if (running[d]==UINT32_MAX) {pthread_mutex_unlock(&guard);return kAudioHardwareIllegalOperationError;}
    ++running[d];
    pthread_mutex_unlock(&guard);
    return kAudioHardwareNoError;
}
static OSStatus StopIO(AudioServerPlugInDriverRef drv,AudioObjectID object,UInt32 client) {
    (void)drv;(void)client;
    const int d=device(object);
    if (d<0) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&guard);
    const bool was=running[d]>0;
    if (was) --running[d];
    pthread_mutex_unlock(&guard);
    return was?kAudioHardwareNoError:kAudioHardwareNotRunningError;
}
static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef drv,AudioObjectID object,UInt32 client,
                                 Float64 *sampleTime,UInt64 *hostTime,UInt64 *seed) {
    (void)drv;(void)client;
    if (device(object)<0) return kAudioHardwareBadObjectError;
    if (!sampleTime || !hostTime || !seed) return kAudioHardwareIllegalOperationError;
    pthread_mutex_lock(&guard);
    // Both devices count periods from the same anchor, so their sample times match.
    const Float64 ticksPerPeriod=ticksPerFrame*Period;
    const UInt64 now=mach_absolute_time(),start=anchor;
    pthread_mutex_unlock(&guard);
    const UInt64 periods=now>start && ticksPerPeriod>0?(UInt64)((Float64)(now-start)/ticksPerPeriod):0;
    *sampleTime=(Float64)periods*Period;
    *hostTime=start+(UInt64)((Float64)periods*ticksPerPeriod);
    *seed=1;
    return kAudioHardwareNoError;
}
static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef drv,AudioObjectID object,UInt32 client,UInt32 operation,
                                  Boolean *willDo,Boolean *inPlace) {
    (void)drv;(void)client;
    const int d=device(object);
    if (d<0) return kAudioHardwareBadObjectError;
    if (willDo) *willDo=operation==(d?kAudioServerPlugInIOOperationWriteMix:kAudioServerPlugInIOOperationReadInput);
    if (inPlace) *inPlace=true;
    return kAudioHardwareNoError;
}
static OSStatus BeginIOOperation(AudioServerPlugInDriverRef drv,AudioObjectID object,UInt32 client,UInt32 operation,
                                 UInt32 frames,const AudioServerPlugInIOCycleInfo *cycle) {
    (void)drv;(void)client;(void)operation;(void)frames;(void)cycle;
    return device(object)>=0?kAudioHardwareNoError:kAudioHardwareBadObjectError;
}
static OSStatus DoIOOperation(AudioServerPlugInDriverRef drv,AudioObjectID object,AudioObjectID streamObject,UInt32 client,
                              UInt32 operation,UInt32 frames,const AudioServerPlugInIOCycleInfo *cycle,
                              void *main,void *secondary) {
    (void)drv;(void)client;(void)secondary;
    const int d=device(object);
    if (d<0 || stream(streamObject)!=d) return kAudioHardwareBadObjectError;
    if (!cycle || !main || frames>Ring) return kAudioHardwareIllegalOperationError;
    if (d && operation==kAudioServerPlugInIOOperationWriteMix) feed(main,frames,cycle->mOutputTime.mSampleTime);
    else if (!d && operation==kAudioServerPlugInIOOperationReadInput) record(main,frames,cycle->mInputTime.mSampleTime);
    return kAudioHardwareNoError;
}
static OSStatus EndIOOperation(AudioServerPlugInDriverRef drv,AudioObjectID object,UInt32 client,UInt32 operation,
                               UInt32 frames,const AudioServerPlugInIOCycleInfo *cycle) {
    (void)drv;(void)client;(void)operation;(void)frames;(void)cycle;
    return device(object)>=0?kAudioHardwareNoError:kAudioHardwareBadObjectError;
}

static AudioServerPlugInDriverInterface interface={
    NULL,QueryInterface,AddRef,Release,
    Initialize,CreateDevice,DestroyDevice,AddDeviceClient,RemoveDeviceClient,
    PerformDeviceConfigurationChange,AbortDeviceConfigurationChange,
    HasProperty,IsPropertySettable,GetPropertyDataSize,GetPropertyData,SetPropertyData,
    StartIO,StopIO,GetZeroTimeStamp,WillDoIOOperation,BeginIOOperation,DoIOOperation,EndIOOperation,
};
static AudioServerPlugInDriverInterface *interfacePointer=&interface;
static AudioServerPlugInDriverRef driverRef=&interfacePointer;

static HRESULT QueryInterface(void *driver,REFIID uuid,LPVOID *out) {
    if (!out) return E_POINTER;
    *out=NULL;
    if (driver!=driverRef) return E_NOINTERFACE;
    CFUUIDRef asked=CFUUIDCreateFromUUIDBytes(NULL,uuid);
    if (!asked) return E_NOINTERFACE;
    const bool known=CFEqual(asked,IUnknownUUID) || CFEqual(asked,kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(asked);
    if (!known) return E_NOINTERFACE;
    AddRef(driver);
    *out=driverRef;
    return S_OK;
}

// Named in Info.plist under CFPlugInFactories.
EXPORT void *FluxMicrophone_Create(CFAllocatorRef allocator,CFUUIDRef type) {
    (void)allocator;
    return type && CFEqual(type,kAudioServerPlugInTypeUUID)?driverRef:NULL;
}
