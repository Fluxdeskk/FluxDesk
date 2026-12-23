/* Declarations from the Windows SDK's swdevice.h, which MinGW-w64 lacks, written from
   Microsoft's public documentation. packaging/crosscheck.sh uses them only to
   compile-check packaging/screen.cpp; real builds use the Windows SDK. */
#pragma once
#include <windows.h>
typedef struct HSWDEVICE__ *HSWDEVICE;
typedef enum _SW_DEVICE_CAPABILITIES {
    SWDeviceCapabilitiesNone=0, SWDeviceCapabilitiesRemovable=1, SWDeviceCapabilitiesSilentInstall=2,
    SWDeviceCapabilitiesNoDisplayInUI=4, SWDeviceCapabilitiesDriverRequired=8
} SW_DEVICE_CAPABILITIES;
typedef struct _SW_DEVICE_CREATE_INFO {
    ULONG cbSize; PCWSTR pszInstanceId; PCZZWSTR pszzHardwareIds; PCZZWSTR pszzCompatibleIds;
    const GUID *pContainerId; ULONG CapabilityFlags; PCWSTR pszDeviceDescription; PCWSTR pszDeviceLocation;
    const SECURITY_DESCRIPTOR *pSecurityDescriptor;
} SW_DEVICE_CREATE_INFO;
typedef VOID (WINAPI *SW_DEVICE_CREATE_CALLBACK)(HSWDEVICE,HRESULT,PVOID,PCWSTR);
extern "C" HRESULT WINAPI SwDeviceCreate(PCWSTR,PCWSTR,const SW_DEVICE_CREATE_INFO *,ULONG,const struct _DEVPROPERTY *,
                                         SW_DEVICE_CREATE_CALLBACK,PVOID,HSWDEVICE *);
extern "C" void WINAPI SwDeviceClose(HSWDEVICE);
