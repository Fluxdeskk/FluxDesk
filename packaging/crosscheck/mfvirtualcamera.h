#pragma once
// Stand-in for the header of the Windows 11 SDK, in the same order. See mfcamera.h.
#include <mfidl.h>
#include <devpropdef.h>
enum MFVirtualCameraType {MFVirtualCameraType_SoftwareCameraSource};
enum MFVirtualCameraLifetime {MFVirtualCameraLifetime_Session,MFVirtualCameraLifetime_System};
enum MFVirtualCameraAccess {MFVirtualCameraAccess_CurrentUser,MFVirtualCameraAccess_AllUsers};
struct __declspec(uuid("1c08a864-ef6c-4c75-af59-5f2d68da9563")) IMFVirtualCamera : public IMFAttributes {
    virtual HRESULT STDMETHODCALLTYPE AddDeviceSourceInfo(LPCWSTR info)=0;
    virtual HRESULT STDMETHODCALLTYPE AddProperty(const DEVPROPKEY *key,DEVPROPTYPE type,const BYTE *data,ULONG size)=0;
    virtual HRESULT STDMETHODCALLTYPE AddRegistryEntry(LPCWSTR name,LPCWSTR path,DWORD type,const BYTE *data,ULONG size)=0;
    virtual HRESULT STDMETHODCALLTYPE Start(IMFAsyncCallback *callback)=0;
    virtual HRESULT STDMETHODCALLTYPE Stop()=0;
    virtual HRESULT STDMETHODCALLTYPE Remove()=0;
    virtual HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource **source)=0;
    virtual HRESULT STDMETHODCALLTYPE SendCameraProperty(REFGUID set,ULONG id,ULONG flags,void *in,ULONG inSize,void *data,ULONG size,ULONG *written)=0;
    virtual HRESULT STDMETHODCALLTYPE CreateSyncEvent(REFGUID set,ULONG id,ULONG flags,HANDLE event,IUnknown **object)=0;
    virtual HRESULT STDMETHODCALLTYPE CreateSyncSemaphore(REFGUID set,ULONG id,ULONG flags,HANDLE semaphore,LONG by,IUnknown **object)=0;
    virtual HRESULT STDMETHODCALLTYPE Shutdown()=0;
};
extern "C" HRESULT WINAPI MFCreateVirtualCamera(MFVirtualCameraType,MFVirtualCameraLifetime,MFVirtualCameraAccess,LPCWSTR,LPCWSTR,const GUID *,ULONG,IMFVirtualCamera **);
#ifdef __CRT_UUID_DECL
__CRT_UUID_DECL(IMFVirtualCamera,0x1c08a864,0xef6c,0x4c75,0xaf,0x59,0x5f,0x2d,0x68,0xda,0x95,0x63)
#endif
