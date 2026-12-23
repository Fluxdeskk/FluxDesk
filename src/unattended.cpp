#include "unattended.h"
#ifdef Q_OS_WIN
#include "log.h"
#include "winhelper.h"
#include "screenhash.h"
#include "../packaging/servicelink.h"
#include <QMessageAuthenticationCode>
#include <QScopeGuard>
#include <QUuid>
#include <atomic>
#include <dpapi.h>
#include <sddl.h>

namespace flux::Unattended {
namespace {
QString hex(const QByteArray &key) {return QString::fromLatin1(key.toHex());}
// Tells the saved access of one person and edition from another without
// giving anything away.
QString owner() {
    const auto key=Saved::seed(Saved::Identity::GrantIntegrity);
    return key.isEmpty() ? QString() :
        hex(QMessageAuthenticationCode::hash("FluxDesk unattended access",key,QCryptographicHash::Sha256));
}
quint8 flags(const Saved::Device &d) {
    return quint8((d.control?fluxservice::Control:0)|(d.files?fluxservice::Files:0)|(d.gamepads?fluxservice::Gamepads:0)|
                  (d.privacy && d.control?fluxservice::Privacy:0)|(d.local?fluxservice::Local:0)|
                  (d.displayChanges?fluxservice::DisplayChanges:0)|(d.powerControls?fluxservice::PowerControls:0));
}
QByteArray grant(const Saved::Device &d) {
    const auto name=d.name.left(64),mark=d.watermark.left(256);
    const fluxservice::Grant head{1,flags(d),DWORD(d.duration),DWORD(d.idle),WORD(name.size()),WORD(mark.size())};
    return QByteArray(reinterpret_cast<const char *>(&head),sizeof(head))+
        QByteArray(reinterpret_cast<const char *>(name.utf16()),name.size()*2)+
        QByteArray(reinterpret_cast<const char *>(mark.utf16()),mark.size()*2);
}
std::optional<Saved::Device> fromGrant(const QByteArray &key,const QByteArray &data) {
    fluxservice::Grant head;
    if (key.size()!=32 || data.size()<qsizetype(sizeof(head))) return {};
    memcpy(&head,data.constData(),sizeof(head));
    if (head.version!=1 || data.size()!=qsizetype(sizeof(head))+2*(head.name+head.watermark)) return {};
    const auto text=[&](qsizetype at,int size) {
        QString result(size,Qt::Uninitialized);
        memcpy(result.data(),data.constData()+at,size_t(size)*2);
        return result;
    };
    Saved::Device d;
    d.key=key;
    d.name=text(sizeof(head),head.name);d.watermark=text(sizeof(head)+head.name*2,head.watermark);
    d.local=head.flags&fluxservice::Local;d.control=head.flags&fluxservice::Control;
    d.files=head.flags&fluxservice::Files;d.gamepads=head.flags&fluxservice::Gamepads;
    d.privacy=d.control && (head.flags&fluxservice::Privacy);
    d.displayChanges=head.flags&fluxservice::DisplayChanges;d.powerControls=head.flags&fluxservice::PowerControls;
    d.duration=int(qMin<DWORD>(head.duration,0x7fffffff));d.idle=int(qMin<DWORD>(head.idle,0x7fffffff));
    return d;
}
void add(QByteArray &records,const QString &name,const QByteArray &value) {
    const fluxservice::Record head{WORD(name.size()*2),DWORD(value.size())};
    records.append(reinterpret_cast<const char *>(&head),sizeof(head));
    records.append(reinterpret_cast<const char *>(name.utf16()),name.size()*2).append(value);
}
void add(QByteArray &records,const QString &name,int value) {
    const DWORD number=DWORD(value);
    add(records,name,QByteArray(reinterpret_cast<const char *>(&number),sizeof(number)));
}
// The keys go through a pipe that only administrators can read, and only the
// process that Windows just approved gets an answer from it.
Outcome run(const std::wstring &word,const QByteArray &settings) {
    const auto token=QUuid::createUuid().toString(QUuid::Id128).toStdWString();
    PSECURITY_DESCRIPTOR access=nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GR;;;BA)(A;;GR;;;SY)",SDDL_REVISION_1,&access,nullptr)) {
        qCWarning(lcAccess).noquote()<<"Could not describe who may read the setup pipe:"<<Log::systemError(GetLastError());
        return Outcome::Failed;
    }
    SECURITY_ATTRIBUTES security{sizeof(security),access,FALSE};
    auto pipe=CreateNamedPipeW((L"\\\\.\\pipe\\FluxDesk.Setup."+token).c_str(),
        PIPE_ACCESS_OUTBOUND|FILE_FLAG_FIRST_PIPE_INSTANCE|FILE_FLAG_OVERLAPPED,PIPE_TYPE_BYTE|PIPE_REJECT_REMOTE_CLIENTS,
        1,65536,0,0,&security);
    const auto pipeError=GetLastError();
    LocalFree(access);
    OVERLAPPED state{};
    state.hEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    HANDLE process=nullptr;
    const auto close=qScopeGuard([&]{
        if (pipe!=INVALID_HANDLE_VALUE) {CancelIo(pipe);CloseHandle(pipe);}
        if (state.hEvent) CloseHandle(state.hEvent);
        if (process) CloseHandle(process);
    });
    if (pipe==INVALID_HANDLE_VALUE || !state.hEvent) {
        qCWarning(lcAccess).noquote()<<"Could not create the setup pipe:"<<Log::systemError(pipe==INVALID_HANDLE_VALUE?pipeError:GetLastError());
        return Outcome::Failed;
    }
    auto params=word;
    if (!settings.isEmpty()) params+=L" "+std::to_wstring(GetCurrentProcessId())+L" "+token;
    if (!startElevated(L"FluxService.exe",serviceHash,params,process))
        return GetLastError()==ERROR_CANCELLED ? Outcome::Cancelled : Outcome::Failed;
    const auto ready=[&](BOOL done) {
        DWORD size=0;
        const HANDLE waits[]{state.hEvent,process};
        if (done) return true;
        if (GetLastError()!=ERROR_IO_PENDING) return GetLastError()==ERROR_PIPE_CONNECTED;
        return WaitForMultipleObjects(2,waits,FALSE,30000)==WAIT_OBJECT_0 && GetOverlappedResult(pipe,&state,&size,FALSE);
    };
    // Why the service's setup did not take its settings, for the log.
    const auto stuck=[&] {
        DWORD code=STILL_ACTIVE;
        return GetExitCodeProcess(process,&code) && code!=STILL_ACTIVE ? QString("it ended with exit code %1").arg(code) :
            QString("no answer within 30 s");
    };
    if (!settings.isEmpty()) {
        ULONG client=0;
        if (!ready(ConnectNamedPipe(pipe,&state)) || !GetNamedPipeClientProcessId(pipe,&client) || client!=GetProcessId(process)) {
            if (client && client!=GetProcessId(process))
                qCWarning(lcAccess).noquote()<<QString("Refused process %1 on the setup pipe of FluxService.exe (process %2).").arg(client).arg(GetProcessId(process));
            else qCWarning(lcAccess).noquote()<<"FluxService.exe did not connect to its setup pipe:"<<stuck()+".";
            return Outcome::Failed;
        }
        const DWORD size=DWORD(settings.size());
        const auto data=QByteArray(reinterpret_cast<const char *>(&size),sizeof(size))+settings;
        ResetEvent(state.hEvent);
        if (!ready(WriteFile(pipe,data.constData(),DWORD(data.size()),nullptr,&state))) {
            qCWarning(lcAccess).noquote()<<"Could not hand the settings to FluxService.exe:"<<stuck()+".";
            return Outcome::Failed;
        }
    }
    DWORD code=1;
    const bool ended=WaitForSingleObject(process,240000)==WAIT_OBJECT_0 && GetExitCodeProcess(process,&code);
    if (ended && !code) return Outcome::Done;
    qCWarning(lcAccess).noquote()<<"FluxService.exe"<<QString::fromStdWString(word)
                                 <<(ended?QString("failed with exit code %1.").arg(code):QString("did not finish within 4 minutes."));
    return Outcome::Failed;
}
QByteArray unseal(const QByteArray &data,const char *what) {
    DATA_BLOB sealed{DWORD(data.size()),reinterpret_cast<BYTE *>(const_cast<char *>(data.constData()))},plain{};
    if (data.isEmpty()) return {};
    if (!CryptUnprotectData(&sealed,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plain)) {
        qCWarning(lcAccess).noquote()<<"Could not unseal"<<what<<"in the service's store:"<<Log::systemError(GetLastError());
        return {};
    }
    QByteArray result(reinterpret_cast<const char *>(plain.pbData),plain.cbData);
    SecureZeroMemory(plain.pbData,plain.cbData);
    LocalFree(plain.pbData);
    return result;
}
}

QByteArray request(const QString &text) {
    return QString::fromStdWString(fluxservice::ask(text.toStdWString())).toUtf8();
}
Status status() {
    const auto lines=QString::fromUtf8(request("status")).split('\n');
    Status now;
    if (lines.size()<2) return now;
    now.running=true;
    now.ours=!lines[1].isEmpty() && lines[1]==owner();
    now.current=lines[0]==QLatin1String(FLUX_VERSION);
    // Asked often, so only a change in how the service differs is noted.
    static std::atomic<int> differs{0};
    if (const int kind=!now.ours?2:!now.current?1:0;differs.exchange(kind)!=kind && kind)
        qCInfo(lcAccess).noquote()<<(kind==2?QString("The service for access before sign-in belongs to another account or edition."):
            QString("The service for access before sign-in runs version %1, not %2.").arg(lines[0].left(32),QString::fromLatin1(FLUX_VERSION)));
    for (const auto &line:lines.mid(2)) now.devices.append(QByteArray::fromHex(line.toLatin1()));
    return now;
}
Outcome setUp(const Settings &settings,const QList<Saved::Device> &allowed) {
    QByteArray records;
    if (Saved::seed(Saved::Identity::GrantIntegrity,true).isEmpty()) return Outcome::Failed;
    const auto local=Saved::seed(Saved::Identity::LocalHost),internet=Saved::seed(Saved::Identity::InternetHost);
    if (!local.isEmpty()) add(records,"Local",local);
    if (!internet.isEmpty()) add(records,"Internet",internet);
    add(records,"Owner",QByteArray(reinterpret_cast<const char *>(owner().utf16()),owner().size()*2));
    add(records,"Mode",int(settings.mode));add(records,"Fps",settings.fps);add(records,"Mbps",settings.mbps);
    add(records,"Resolution",settings.resolution);add(records,"Relays",int(settings.relays));
    const auto relay=qEnvironmentVariable("FLUXDESK_RELAY_URL").left(500);
    if (!relay.isEmpty()) add(records,"RelayUrl",QByteArray(reinterpret_cast<const char *>(relay.utf16()),relay.size()*2));
    for (const auto &device:allowed) add(records,"Device."+hex(device.key),grant(device));
    const auto now=status();
    const auto result=run(now.running && now.current?L"update":L"install",records);
    if (result==Outcome::Done) qCInfo(lcAccess)<<"Access before sign-in is set up for"<<allowed.size()<<"device(s).";
    return result;
}
Outcome turnOff() {
    const auto result=run(L"remove",{});
    if (result==Outcome::Done) qCInfo(lcAccess)<<"Access before sign-in is turned off.";
    return result;
}
namespace {
// What the service said instead of "ok". Its answers carry no secrets.
QString unexpected(const QByteArray &answer) {
    return answer.isEmpty()?QString("the service did not answer."):"the service answered \""+QString::fromUtf8(answer.left(40))+"\".";
}
}
bool revoke(const QByteArray &key) {
    const auto answer=request("revoke "+hex(key));
    if (answer!="ok") qCWarning(lcAccess).noquote()<<"Could not take away access before sign-in from device"<<Log::fingerprint(key)+":"<<unexpected(answer);
    return answer=="ok";
}
bool restrict(const Saved::Device &device) {
    const auto answer=request("restrict "+hex(device.key)+" "+QString::number(flags(device)));
    if (answer!="ok") qCWarning(lcAccess).noquote()<<"Could not narrow access before sign-in for device"<<Log::fingerprint(device.key)+":"<<unexpected(answer);
    return answer=="ok";
}
void apply(const Settings &s) {
    const auto answer=request(QString("settings %1 %2 %3 %4 %5").arg(int(s.mode)).arg(s.fps).arg(s.mbps).arg(s.resolution).arg(int(s.relays)));
    if (answer!="ok") qCWarning(lcAccess).noquote()<<"Access before sign-in keeps its earlier stream settings:"<<unexpected(answer);
}
std::optional<Store> store() {
    HKEY key=nullptr,list=nullptr;
    if (const auto opened=RegOpenKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,KEY_READ|KEY_WOW64_64KEY,&key);opened!=ERROR_SUCCESS) {
        // Missing means access before sign-in was turned off.
        if (opened!=ERROR_FILE_NOT_FOUND) qCWarning(lcAccess).noquote()<<"Could not read the service's store:"<<Log::systemError(opened);
        return {};
    }
    const auto close=qScopeGuard([&]{if (list) RegCloseKey(list);RegCloseKey(key);});
    const auto value=[](HKEY from,const wchar_t *name,DWORD type) {
        QByteArray data(8192,Qt::Uninitialized);
        DWORD size=DWORD(data.size()),found=0;
        if (RegQueryValueExW(from,name,nullptr,&found,reinterpret_cast<BYTE *>(data.data()),&size)!=ERROR_SUCCESS || found!=type) return QByteArray();
        data.truncate(size);
        return data;
    };
    const auto number=[&](const wchar_t *name,int low,int otherwise,int high) {
        const auto data=value(key,name,REG_DWORD);
        DWORD n=0;
        if (data.size()!=sizeof(n)) return otherwise;
        memcpy(&n,data.constData(),sizeof(n));
        return int(qBound(DWORD(low),n,DWORD(high)));
    };
    Store result;
    result.local=unseal(value(key,L"Local",REG_BINARY),"the local network host key");
    result.internet=unseal(value(key,L"Internet",REG_BINARY),"the internet host key");
    result.settings={Mode(number(L"Mode",0,3,3)),number(L"Fps",1,60,120),number(L"Mbps",5,80,500),number(L"Resolution",0,0,2160),
                     RelayAccess(number(L"Relays",0,2,2))};
    const auto url=value(key,L"RelayUrl",REG_SZ);
    if (url.size()>2) result.relayUrl=QString::fromWCharArray(reinterpret_cast<const wchar_t *>(url.constData()),url.size()/2-1);
    if (RegOpenKeyExW(key,L"Devices",0,KEY_READ,&list)!=ERROR_SUCCESS) return result;
    for (DWORD i=0;i<64;++i) {
        wchar_t name[80]{};
        DWORD size=80;
        if (RegEnumValueW(list,i,name,&size,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS) break;
        const auto id=QByteArray::fromHex(QByteArray::fromStdString(QString::fromWCharArray(name).toStdString()));
        const auto grant=unseal(value(list,name,REG_BINARY),"an allowed device's grant");
        if (const auto device=fromGrant(id,grant)) result.devices.append(*device);
        else if (!grant.isEmpty()) qCWarning(lcAccess).noquote()<<"Left out device"<<Log::fingerprint(id)<<"whose grant in the service's store is damaged.";
    }
    return result;
}
}
#else
namespace flux::Unattended {
Status status() {return {};}
Outcome setUp(const Settings &,const QList<Saved::Device> &) {return Outcome::Failed;}
Outcome turnOff() {return Outcome::Failed;}
bool revoke(const QByteArray &) {return false;}
bool restrict(const Saved::Device &) {return false;}
void apply(const Settings &) {}
std::optional<Store> store() {return {};}
QByteArray request(const QString &) {return {};}
}
#endif
