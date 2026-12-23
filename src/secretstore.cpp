#include "secretstore.h"
#include "log.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <mutex>
#ifdef Q_OS_MACOS
#include <Security/Security.h>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#else
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace flux::Secrets {
namespace {
constexpr qsizetype limit=65536;
QString chosenService,chosenFolder;
QString service() {return chosenService.isEmpty()?QCoreApplication::applicationName():chosenService;}
// Names on disk and in settings are digests, so they reveal neither the service nor the account.
QString hashed(const QString &text) {
    return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(),QCryptographicHash::Sha256).toHex().left(32));
}
// Background jobs read the store before each request, so one failure is logged at most once an hour.
void failed(const char *doing,const QString &problem) {
    static std::mutex lock;
    static QHash<QString,qint64> noted;
    const std::lock_guard guard(lock);
    const auto key=QString::fromLatin1(doing)+problem;
    const auto now=QDateTime::currentMSecsSinceEpoch();
    if (const auto it=noted.constFind(key);it!=noted.cend() && now-*it<3600000) return;
    noted.insert(key,now);
    qCWarning(lcTeam).noquote()<<QString("Could not use %1 for %2 a secret: %3.").arg(location(),QString::fromLatin1(doing),problem);
}
#ifdef Q_OS_WIN
QString name(const QString &account) {return "secrets/"+hashed(service())+"/"+hashed(account);}
// Binds each sealed value to its name, so values cannot be swapped between entries.
QByteArray entropy(const QString &account) {return (service()+'\n'+account).toUtf8();}
#else
QString directory() {
    const auto base=chosenFolder.isEmpty()?QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("secrets")
                                          :chosenFolder;
    return QDir(base).filePath(hashed(service()));
}
QByteArray path(const QString &account) {return QFile::encodeName(QDir(directory()).filePath(hashed(account)));}
Item loadFile(const QString &account) {
    Item item;
    const auto file=path(account);
    const int fd=::open(file.constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) {
        if (const int error=errno;error!=ENOENT) {item.state=State::Failed;failed("reading",Log::systemError(error));}
        return item;
    }
    // Refuse a file that another account could have written or read.
    struct stat info{};
    bool ok=::fstat(fd,&info)==0 && S_ISREG(info.st_mode) && info.st_uid==::geteuid() && !(info.st_mode&0077) && info.st_size<=limit;
    QByteArray data;
    auto problem=ok?QString():QString("refused %1, which is not a private file of this user").arg(QString::fromLocal8Bit(file));
    if (ok) {
        data.resize(qsizetype(info.st_size));
        ok=::read(fd,data.data(),size_t(data.size()))==ssize_t(data.size());
        if (!ok) problem=Log::systemError(errno);
    }
    ::close(fd);
    item.state=ok?State::Found:State::Failed;
    if (ok) item.value=data;
    else failed("reading",problem);
    return item;
}
bool saveFile(const QString &account,const QByteArray &value) {
    const auto folder=directory();
    if (!QDir().mkpath(folder) || ::chmod(QFile::encodeName(folder).constData(),0700)!=0) {
        const int error=errno;
        failed("saving",folder+": "+Log::systemError(error));
        return false;
    }
    // The new file replaces the old one in one step, so an interrupted write never leaves half a secret.
    const auto target=path(account),staged=target+".new";
    ::unlink(staged.constData());
    const int fd=::open(staged.constData(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if (fd<0) {failed("saving",Log::systemError(errno));return false;}
    bool ok=::write(fd,value.constData(),size_t(value.size()))==ssize_t(value.size()) && ::fsync(fd)==0;
    ok=::close(fd)==0 && ok;
    if (ok && ::rename(staged.constData(),target.constData())==0) return true;
    const int error=errno;
    ::unlink(staged.constData());
    failed("saving",Log::systemError(error));
    return false;
}
bool removeFile(const QString &account) {
    const auto target=path(account);
    if (::unlink(target.constData())==0 || errno==ENOENT) return true;
    failed("removing",Log::systemError(errno));
    return false;
}
#endif
#ifdef Q_OS_MACOS
// "User interaction is not allowed. (OSStatus -25308)"
QString keychainError(OSStatus status) {
    QString text;
    if (const auto message=SecCopyErrorMessageString(status,nullptr)) {text=QString::fromCFString(message);CFRelease(message);}
    return text+QString(text.isEmpty()?"OSStatus %1":" (OSStatus %1)").arg(status);
}
// A generic password item of the login keychain, named by service and account. The caller releases it.
CFMutableDictionaryRef query(const QString &account) {
    auto *items=CFDictionaryCreateMutable(nullptr,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const auto owner=service().toCFString(),user=account.toCFString();
    CFDictionarySetValue(items,kSecClass,kSecClassGenericPassword);
    CFDictionarySetValue(items,kSecAttrService,owner);
    CFDictionarySetValue(items,kSecAttrAccount,user);
    CFRelease(owner);CFRelease(user);
    return items;
}
constexpr UInt8 erased=0; // The whole value of an item that this version could not delete.
Item loadKeychain(const QString &account) {
    Item item;
    auto *search=query(account);
    CFDictionarySetValue(search,kSecReturnData,kCFBooleanTrue);
    CFDictionarySetValue(search,kSecMatchLimit,kSecMatchLimitOne);
    CFTypeRef found=nullptr;
    const auto status=SecItemCopyMatching(search,&found);
    CFRelease(search);
    if (status==errSecItemNotFound) return item;
    if (status==errSecSuccess && found && CFGetTypeID(found)==CFDataGetTypeID() && CFDataGetLength(static_cast<CFDataRef>(found))==1 &&
        *CFDataGetBytePtr(static_cast<CFDataRef>(found))==erased) {
        CFRelease(found);
        return item; // Overwritten by removeKeychain().
    }
    item.state=State::Failed;
    if (status==errSecSuccess && found && CFGetTypeID(found)==CFDataGetTypeID()) {
        const auto data=static_cast<CFDataRef>(found);
        if (CFDataGetLength(data)<=limit) {
            item.state=State::Found;
            item.value=QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(data)),qsizetype(CFDataGetLength(data)));
        }
    }
    if (found) CFRelease(found);
    if (item.state==State::Failed) failed("reading",status==errSecSuccess?QStringLiteral("the item is not data of up to 64 KiB"):keychainError(status));
    return item;
}
bool saveKeychain(const QString &account,const QByteArray &value) {
    auto *search=query(account);
    auto *data=CFDataCreate(nullptr,reinterpret_cast<const UInt8 *>(value.constData()),CFIndex(value.size()));
    auto *change=CFDictionaryCreateMutable(nullptr,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(change,kSecValueData,data);
    auto status=SecItemUpdate(search,change);
    if (status==errSecItemNotFound) {
        const auto label=(service()+" · "+account).toCFString();
        CFDictionarySetValue(search,kSecValueData,data);
        CFDictionarySetValue(search,kSecAttrLabel,label);
        status=SecItemAdd(search,nullptr);
        CFRelease(label);
    }
    CFRelease(change);CFRelease(data);CFRelease(search);
    if (status!=errSecSuccess) failed("saving",keychainError(status));
    return status==errSecSuccess;
}
bool removeKeychain(const QString &account) {
    auto *search=query(account);
    auto status=SecItemDelete(search);
    if (status==errSecInvalidOwnerEdit) {
        // Without a Developer ID, macOS lets only the very build that made an item delete it.
        // A later version may still change it, so nothing of the secret stays. An empty value
        // would not do: the keychain reports success and keeps the old one.
        const void *key=kSecValueData;
        const auto nothing=CFDataCreate(nullptr,&erased,1);
        const void *value=nothing;
        const auto change=CFDictionaryCreate(nullptr,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        status=SecItemUpdate(search,change);
        CFRelease(change);CFRelease(nothing);
    }
    CFRelease(search);
    if (status!=errSecSuccess && status!=errSecItemNotFound) failed("removing",keychainError(status));
    return status==errSecSuccess || status==errSecItemNotFound;
}
#endif
}

void setService(const QString &name) {chosenService=name;}
void setFolder(const QString &path) {chosenFolder=path;}
QString location() {
#if defined(Q_OS_WIN)
    return "Windows DPAPI for this user";
#elif defined(Q_OS_MACOS)
    return chosenFolder.isEmpty()?"the login keychain":"a private file";
#else
    return "a private file readable only by this user";
#endif
}
Item load(const QString &account) {
#ifdef Q_OS_WIN
    Item item;
    QSettings prefs;
    const auto sealed=prefs.value(name(account)).toByteArray();
    if (sealed.isEmpty()) return item;
    auto extra=entropy(account);
    DATA_BLOB input{DWORD(sealed.size()),reinterpret_cast<BYTE *>(const_cast<char *>(sealed.constData()))},
              salt{DWORD(extra.size()),reinterpret_cast<BYTE *>(extra.data())},output{};
    item.state=State::Failed;
    if (sealed.size()>4*limit || !CryptUnprotectData(&input,nullptr,&salt,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output)) {
        failed("reading",sealed.size()>4*limit?QStringLiteral("the sealed value is too large"):Log::systemError(GetLastError()));
        return item;
    }
    if (output.cbData<=DWORD(limit)) {
        item.state=State::Found;
        item.value=QByteArray(reinterpret_cast<const char *>(output.pbData),qsizetype(output.cbData));
    }
    SecureZeroMemory(output.pbData,output.cbData);
    LocalFree(output.pbData);
    return item;
#else
#ifdef Q_OS_MACOS
    if (chosenFolder.isEmpty()) return loadKeychain(account);
#endif
    return loadFile(account);
#endif
}
bool save(const QString &account,const QByteArray &value) {
    if (value.size()>limit) return false;
#ifdef Q_OS_WIN
    auto extra=entropy(account);
    DATA_BLOB input{DWORD(value.size()),reinterpret_cast<BYTE *>(const_cast<char *>(value.constData()))},
              salt{DWORD(extra.size()),reinterpret_cast<BYTE *>(extra.data())},output{};
    if (!CryptProtectData(&input,L"FluxDesk secret",&salt,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output)) {
        failed("saving",Log::systemError(GetLastError()));
        return false;
    }
    QSettings prefs;
    prefs.setValue(name(account),QByteArray(reinterpret_cast<const char *>(output.pbData),qsizetype(output.cbData)));
    LocalFree(output.pbData);
    prefs.sync();
    if (prefs.status()!=QSettings::NoError) failed("saving","could not write "+prefs.fileName());
    return prefs.status()==QSettings::NoError;
#else
#ifdef Q_OS_MACOS
    if (chosenFolder.isEmpty()) return saveKeychain(account,value);
#endif
    return saveFile(account,value);
#endif
}
bool remove(const QString &account) {
#ifdef Q_OS_WIN
    QSettings prefs;
    prefs.remove(name(account));
    prefs.sync();
    if (prefs.status()!=QSettings::NoError) failed("removing","could not write "+prefs.fileName());
    return prefs.status()==QSettings::NoError;
#else
#ifdef Q_OS_MACOS
    if (chosenFolder.isEmpty()) return removeKeychain(account);
#endif
    return removeFile(account);
#endif
}
void carry(const QString &path) {
#ifdef Q_OS_MACOS
    if (!chosenFolder.isEmpty()) return;
    auto *search=CFDictionaryCreateMutable(nullptr,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    const auto owner=service().toCFString();
    CFDictionarySetValue(search,kSecClass,kSecClassGenericPassword);
    CFDictionarySetValue(search,kSecAttrService,owner);
    CFDictionarySetValue(search,kSecMatchLimit,kSecMatchLimitAll);
    CFDictionarySetValue(search,kSecReturnAttributes,kCFBooleanTrue);
    CFTypeRef found=nullptr;
    const auto status=SecItemCopyMatching(search,&found);
    CFRelease(owner);CFRelease(search);
    QJsonObject all;
    if (status==errSecSuccess && found && CFGetTypeID(found)==CFArrayGetTypeID()) {
        // An item this build may not read stays as it is, without a question.
        Boolean asks=true;
        SecKeychainGetUserInteractionAllowed(&asks);
        SecKeychainSetUserInteractionAllowed(false);
        const auto list=static_cast<CFArrayRef>(found);
        for (CFIndex i=0;i<CFArrayGetCount(list);++i) {
            const auto name=static_cast<CFStringRef>(CFDictionaryGetValue(static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list,i)),kSecAttrAccount));
            if (!name || CFGetTypeID(name)!=CFStringGetTypeID()) continue;
            const auto account=QString::fromCFString(name);
            if (const auto item=loadKeychain(account);item.state==State::Found) all.insert(account,QString::fromLatin1(item.value.toBase64()));
        }
        SecKeychainSetUserInteractionAllowed(asks);
    }
    if (found) CFRelease(found);
    const auto file=QFile::encodeName(path);
    ::unlink(file.constData());
    if (all.isEmpty()) return;
    const auto data=QJsonDocument(all).toJson(QJsonDocument::Compact);
    const int fd=::open(file.constData(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if (fd<0) return failed("handing over",Log::systemError(errno));
    if (::write(fd,data.constData(),size_t(data.size()))!=ssize_t(data.size())) failed("handing over",Log::systemError(errno));
    ::close(fd);
#else
    Q_UNUSED(path)
#endif
}
void takeCarried(const QString &path) {
#ifdef Q_OS_MACOS
    const int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) return;
    struct stat info{};
    QByteArray data;
    if (::fstat(fd,&info)==0 && S_ISREG(info.st_mode) && info.st_uid==::geteuid() && !(info.st_mode&0077) && info.st_size<=64*limit) {
        data.resize(qsizetype(info.st_size));
        if (::read(fd,data.data(),size_t(data.size()))!=ssize_t(data.size())) data.clear();
    }
    ::close(fd);
    const auto all=QJsonDocument::fromJson(data).object();
    for (auto it=all.begin();it!=all.end();++it) save(it.key(),QByteArray::fromBase64(it.value().toString().toLatin1()));
    if (!all.isEmpty()) qCInfo(lcTeam)<<"Stored"<<all.size()<<"secret(s) again for this version.";
#else
    Q_UNUSED(path)
#endif
}
}
