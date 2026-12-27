#include "signedin.h"
#include "log.h"
#include <windows.h>
#include <wtsapi32.h>

// Who is signed in to this PC, as Windows lists it. See signedin.h.
namespace flux::Sessions {
QList<Found> found() {
    QList<Found> list;
    DWORD level=1,count=0;
    WTS_SESSION_INFO_1W *all=nullptr;
    if (!WTSEnumerateSessionsExW(WTS_CURRENT_SERVER_HANDLE,&level,0,&all,&count)) {
        qCWarning(lcAccess).noquote()<<"Windows did not say who is signed in:"<<Log::systemError(GetLastError());
        return list;
    }
    for (DWORD i=0;i<count;++i)
        list.append({all[i].SessionId,QString::fromWCharArray(all[i].pUserName?all[i].pUserName:L""),
                     QString::fromWCharArray(all[i].pDomainName?all[i].pDomainName:L""),all[i].State==WTSActive});
    WTSFreeMemoryExW(WTSTypeSessionInfoLevel1,all,count);
    return list;
}
quint32 own() {
    DWORD id=0;
    return ProcessIdToSessionId(GetCurrentProcessId(),&id)?id:0xffffffff;
}
quint32 screen() {return WTSGetActiveConsoleSessionId();}
}
