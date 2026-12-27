#pragma once
#include <windows.h>
#include <vector>

namespace signin {
// Whether this account is an administrator. Under User Account Control its
// everyday token still names the group, but only to deny things, so what
// counts here is that it is there at all.
inline bool administrator(HANDLE token) {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size=sizeof(sid),length=0;
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid,nullptr,sid,&size)) return false;
    GetTokenInformation(token,TokenGroups,nullptr,0,&length);
    if (!length) return false;
    std::vector<BYTE> data(length);
    if (!GetTokenInformation(token,TokenGroups,data.data(),length,&length)) return false;
    const auto *groups=reinterpret_cast<const TOKEN_GROUPS *>(data.data());
    for (DWORD i=0;i<groups->GroupCount;++i) if (EqualSid(groups->Groups[i].Sid,sid)) return true;
    return false;
}
}
