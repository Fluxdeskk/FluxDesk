#pragma once
// Stand-in for the parts of Media Foundation that MinGW-w64 lacks and that
// packaging/camera and src/virtualcamwin.cpp use. Only for crosscheck.sh, which
// links nothing. The Windows SDK has the real ones.
#include <mfidl.h>
#include <ks.h>
#include <ksproxy.h>
enum MFSampleAllocatorUsage {MFSampleAllocatorUsage_UsesProvidedAllocator,MFSampleAllocatorUsage_UsesCustomAllocator,MFSampleAllocatorUsage_DoesNotAllocate};
enum MFFrameSourceTypes {MFFrameSourceTypes_Color=1};
struct __declspec(uuid("c5bc37d6-75c7-46a1-a132-81b5f723c20f")) IMFMediaStream2 : public IMFMediaStream {
    virtual HRESULT STDMETHODCALLTYPE SetStreamState(MF_STREAM_STATE value)=0;
    virtual HRESULT STDMETHODCALLTYPE GetStreamState(MF_STREAM_STATE *value)=0;
};
struct __declspec(uuid("da62b958-3a38-4a97-bd27-149c640c0771")) IMFSampleAllocatorControl : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetDefaultAllocator(DWORD id,IUnknown *allocator)=0;
    virtual HRESULT STDMETHODCALLTYPE GetAllocatorUsage(DWORD id,DWORD *input,MFSampleAllocatorUsage *usage)=0;
};
struct IMFSensorProfile : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetProfileId(void *id)=0;
    virtual HRESULT STDMETHODCALLTYPE AddProfileFilter(UINT32 stream,LPCWSTR filter)=0;
};
struct IMFSensorProfileCollection : public IUnknown {
    virtual DWORD STDMETHODCALLTYPE GetProfileCount()=0;
    virtual HRESULT STDMETHODCALLTYPE GetProfile(DWORD index,IMFSensorProfile **profile)=0;
    virtual HRESULT STDMETHODCALLTYPE AddProfile(IMFSensorProfile *profile)=0;
};
extern "C" const GUID MF_DEVICESTREAM_STREAM_CATEGORY,MF_DEVICESTREAM_STREAM_ID,MF_DEVICESTREAM_FRAMESERVER_SHARED,
    MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,MF_DEVICEMFT_SENSORPROFILE_COLLECTION,KSCAMERAPROFILE_Legacy;
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IMFMediaStream2,0xc5bc37d6,0x75c7,0x46a1,0xa1,0x32,0x81,0xb5,0xf7,0x23,0xc2,0x0f)
__CRT_UUID_DECL(IMFSampleAllocatorControl,0xda62b958,0x3a38,0x4a97,0xbd,0x27,0x14,0x9c,0x64,0x0c,0x07,0x71)
__CRT_UUID_DECL(IKsControl,0x28f54685,0x06fd,0x11d2,0xb2,0x7a,0x00,0xa0,0xc9,0x22,0x31,0x96)
#endif
