#include "trusted.h"
#include "log.h"
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace flux::Trusted {
namespace {
#ifdef Q_OS_WIN
bool administrator(PSID who) {
    for (const auto kind:{WinLocalSystemSid,WinBuiltinAdministratorsSid,WinAccountDomainAdminsSid,WinAccountEnterpriseAdminsSid}) if (IsWellKnownSid(who,kind)) return true;
    // TrustedInstaller, to whom most of Windows belongs.
    static const PSID installer=[]{
        PSID sid=nullptr;
        return ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",&sid)?sid:nullptr;
    }();
    return installer && EqualSid(who,installer);
}
// Whether anyone but an administrator has one of these rights. What can't be read counts as yes.
bool others(const QString &path,DWORD rights) {
    PSID owner=nullptr;
    PACL list=nullptr;
    PSECURITY_DESCRIPTOR all=nullptr;
    const auto text=QDir::toNativeSeparators(path).toStdWString();
    if (GetNamedSecurityInfoW(text.c_str(),SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,&owner,nullptr,&list,nullptr,&all)!=ERROR_SUCCESS) return true;
    const auto free=qScopeGuard([&]{LocalFree(all);});
    // An owner can always change the rights. Without a list, everyone has all of them.
    if (!owner || !administrator(owner) || !list) return true;
    for (DWORD i=0;i<list->AceCount;++i) {
        void *entry=nullptr;
        if (!GetAce(list,i,&entry)) return true;
        const auto *head=static_cast<ACE_HEADER *>(entry);
        if (head->AceFlags&INHERIT_ONLY_ACE) continue;
        if (head->AceType==ACCESS_DENIED_ACE_TYPE || head->AceType==ACCESS_DENIED_OBJECT_ACE_TYPE || head->AceType==ACCESS_DENIED_CALLBACK_ACE_TYPE ||
            head->AceType==ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE) continue;
        // Any other kind has a condition or a form of its own.
        if (head->AceType!=ACCESS_ALLOWED_ACE_TYPE) return true;
        auto *allowed=static_cast<ACCESS_ALLOWED_ACE *>(entry);
        PSID who=&allowed->SidStart;
        // These stand for the owner, who was looked at above.
        if ((allowed->Mask&rights) && !administrator(who) && !IsWellKnownSid(who,WinCreatorOwnerSid) && !IsWellKnownSid(who,WinCreatorOwnerRightsSid)) return true;
    }
    return false;
}
constexpr DWORD inside=FILE_WRITE_DATA|FILE_APPEND_DATA|FILE_DELETE_CHILD|DELETE|WRITE_DAC|WRITE_OWNER|GENERIC_WRITE|GENERIC_ALL;
// Someone who may only add folders to C:\ can't put another one in the place of this one.
constexpr DWORD above=FILE_DELETE_CHILD|DELETE|WRITE_DAC|WRITE_OWNER|GENERIC_ALL;
#else
constexpr int inside=0,above=1;
bool others(const QString &path,int where) {
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(),&st)) return true;
    if (S_ISLNK(st.st_mode)) return false; // What it leads to is looked at.
    // Whoever used sudo has all rights anyway.
    const auto person=qEnvironmentVariableIntValue("SUDO_UID");
    if (st.st_uid && int(st.st_uid)!=person) return true;
    // In a folder such as /tmp nobody can replace the files of others.
    return (st.st_mode&S_IWOTH) && !(where==above && (st.st_mode&S_ISVTX));
}
#endif
}
QString changeable(const QString &path) {
    // The way it is really stored: a link could be changed as well as what it leads to.
    const QFileInfo at(path);
    const auto real=at.canonicalFilePath();
    if (real.isEmpty() || others(at.absoluteFilePath(),inside)) return at.absoluteFilePath();
    if (others(real,inside)) return real;
    if (at.isDir()) for (QDirIterator all(real,QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot,QDirIterator::Subdirectories);all.hasNext();)
        if (const auto one=all.next();others(one,inside)) return one;
    for (QDir folder=QFileInfo(real).dir();;) {
        if (others(folder.path(),above)) return folder.path();
        if (folder.isRoot() || !folder.cdUp()) return {};
    }
}
#ifdef Q_OS_WIN
bool write(const QString &path,const QByteArray &data,QString *why) {
    const auto fail=[why](DWORD error){if (why) *why=Log::systemError(error);return false;};
    PSECURITY_DESCRIPTOR access=nullptr;
    // The owner, the system and administrators, and nothing from the folder.
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)(A;;FA;;;SY)(A;;FA;;;BA)",SDDL_REVISION_1,&access,nullptr)) return fail(GetLastError());
    SECURITY_ATTRIBUTES security{sizeof(security),access,FALSE};
    const auto to=QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    const auto part=(to+"."+QString::number(QRandomGenerator::system()->generate(),16)).toStdWString();
    const auto file=CreateFileW(part.c_str(),GENERIC_WRITE,0,&security,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    const auto opened=GetLastError();
    LocalFree(access);
    if (file==INVALID_HANDLE_VALUE) return fail(opened);
    DWORD size=0;
    const bool ok=WriteFile(file,data.constData(),DWORD(data.size()),&size,nullptr) && size==DWORD(data.size()) && FlushFileBuffers(file);
    const auto written=GetLastError();
    CloseHandle(file);
    if (ok && MoveFileExW(part.c_str(),to.toStdWString().c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return true;
    const auto moved=ok?GetLastError():written;
    DeleteFileW(part.c_str());
    return fail(moved);
}
#else
bool write(const QString &path,const QByteArray &data,QString *why) {
    QSaveFile to(path);
    if (to.open(QIODevice::WriteOnly) && to.setPermissions(QFile::ReadOwner|QFile::WriteOwner) && to.write(data)==data.size() && to.commit()) return true;
    if (why) *why=to.errorString();
    return false;
}
#endif
}
