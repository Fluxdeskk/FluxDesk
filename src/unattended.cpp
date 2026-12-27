#include "unattended.h"
#if defined(Q_OS_LINUX) && defined(FLUX_LOGIN_AGENT)
#include "loginwindow.h"
#endif
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QSettings>
#ifdef Q_OS_WIN
#include "log.h"
#include "relays.h"
#include "shelldoor.h"
#include "teamunattended.h"
#include "winhelper.h"
#include "screenhash.h"
#include "../packaging/servicelink.h"
#include <QDateTime>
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
constexpr char computers[]="computer:";
QString owner() {
    const auto key=Saved::seed(Saved::Identity::GrantIntegrity);
    // The system's own account is nobody in particular.
    static const bool system=[]{
        BYTE data[256],sid[SECURITY_MAX_SID_SIZE];
        DWORD size=0,length=sizeof(sid);
        HANDLE token=nullptr;
        if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
        const bool yes=GetTokenInformation(token,TokenUser,data,sizeof(data),&size) && CreateWellKnownSid(WinLocalSystemSid,nullptr,sid,&length) &&
            EqualSid(reinterpret_cast<TOKEN_USER *>(data)->User.Sid,sid);
        CloseHandle(token);
        return yes;
    }();
    return key.isEmpty() ? QString() : QLatin1String(system?computers:"")+
        hex(QMessageAuthenticationCode::hash("FluxDesk unattended access",key,QCryptographicHash::Sha256));
}
quint16 flags(const Saved::Device &d) {
    return quint16((d.control?fluxservice::Control:0)|(d.files?fluxservice::Files:0)|(d.gamepads?fluxservice::Gamepads:0)|
                  (d.privacy && d.control?fluxservice::Privacy:0)|(d.local?fluxservice::Local:0)|
                  (d.displayChanges?fluxservice::DisplayChanges:0)|(d.powerControls?fluxservice::PowerControls:0)|
                  (d.clipboard?fluxservice::Clipboard:0)|(d.everyDisplay?fluxservice::EveryDisplay:0)|(d.byItself?fluxservice::ByItself:0)|
                  (d.terminal?fluxservice::Terminal:0)|(d.recording?fluxservice::Recording:0)|(d.lockAfter?fluxservice::LockAfter:0)|
                  (d.everySession?fluxservice::EverySession:0));
}
QByteArray grant(const Saved::Device &d) {
    const auto name=d.name.left(64),mark=d.watermark.left(256);
    const fluxservice::Grant head{fluxservice::grantVersion,flags(d),DWORD(d.duration),DWORD(d.idle),d.until,WORD(name.size()),WORD(mark.size())};
    return QByteArray(reinterpret_cast<const char *>(&head),sizeof(head))+
        QByteArray(reinterpret_cast<const char *>(name.utf16()),name.size()*2)+
        QByteArray(reinterpret_cast<const char *>(mark.utf16()),mark.size()*2);
}
std::optional<Saved::Device> fromGrant(const QByteArray &key,const QByteArray &data) {
    fluxservice::Grant head;
    if (key.size()!=32 || data.size()<qsizetype(sizeof(head))) return {};
    memcpy(&head,data.constData(),sizeof(head));
    if (head.version!=fluxservice::grantVersion || data.size()!=qsizetype(sizeof(head))+2*(head.name+head.watermark)) return {};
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
    d.clipboard=head.flags&fluxservice::Clipboard;d.everyDisplay=head.flags&fluxservice::EveryDisplay;d.byItself=head.flags&fluxservice::ByItself;
    d.terminal=head.flags&fluxservice::Terminal;d.recording=head.flags&fluxservice::Recording;d.lockAfter=head.flags&fluxservice::LockAfter;
    d.everySession=head.flags&fluxservice::EverySession;
    d.until=head.until;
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
constexpr int mostGuests=32; // Who came in by themselves and may come again.
QByteArray registry(HKEY from,const wchar_t *name,DWORD type) {
    QByteArray data(8192,Qt::Uninitialized);
    DWORD size=DWORD(data.size()),found=0;
    if (RegQueryValueExW(from,name,nullptr,&found,reinterpret_cast<BYTE *>(data.data()),&size)!=ERROR_SUCCESS || found!=type) return {};
    data.truncate(size);
    return data;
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
    // While it does not answer, the window that asks must not stand still for long each time.
    static std::atomic_bool deaf{false};
    const auto answer=fluxservice::ask(text.toStdWString(),deaf?1000:3000);
    deaf=answer.empty() && GetLastError()!=ERROR_SERVICE_NOT_ACTIVE;
    return QString::fromStdWString(answer).toUtf8();
}
Status status() {
    const auto lines=QString::fromUtf8(request("status")).split('\n');
    Status now;
    static std::atomic<int> before{-1};
    const auto noted=[](int how){return before.exchange(how)==how;};
    if (lines.size()<2) {
        const auto there=fluxservice::known();
        now.silent=there.installed && there.process;now.asleep=there.installed && !there.process;
        if (!there.installed) return now;
        // Whose it is, it said before. If it never did, it counts as this person's.
        const QSettings settings;
        now.ours=settings.value("serviceOurs",true).toBool();now.entrance=settings.value("serviceEntrance").toByteArray();
        if (!noted(now.silent?1:2)) qCWarning(lcAccess).noquote()<<"The service for access before sign-in is installed and"<<(now.silent?"does not answer.":"does not run.");
        return now;
    }
    noted(0);
    now.running=true;
    now.ours=!lines[1].isEmpty() && lines[1]==owner();
    now.computer=lines[1].startsWith(QLatin1String(computers));
    now.current=lines[0]==QLatin1String(FLUX_VERSION) && lines.contains("store:"+QString::number(fluxservice::grantVersion));
    // Asked often, so only a change in how the service differs is noted.
    static std::atomic<int> differs{0};
    if (const int kind=!now.ours?2:!now.current?1:0;differs.exchange(kind)!=kind && kind)
        qCInfo(lcAccess).noquote()<<(kind==2?QString("The service for access before sign-in belongs to another account or edition."):
            QString("The service for access before sign-in runs version %1, not %2.").arg(lines[0].left(32),QString::fromLatin1(FLUX_VERSION)));
    for (const auto &line:lines.mid(2)) {
        if (line.startsWith("entrance:")) now.entrance=line.mid(9).toLatin1();
        else if (line.startsWith("edition:")) now.edition=line.mid(8);
        else if (line.startsWith("team:")) now.team=line.mid(5).toLatin1();
        else if (line=="lessened") now.lessened=true;
        else if (line.startsWith("visitors:")) now.visitors=QByteArray::fromHex(line.mid(9).toLatin1());
        else if (const auto key=QByteArray::fromHex(line.section('=',0,0).toLatin1());key.size()==32) {
            now.devices.append(key);
            if (line.contains('=')) now.grants.insert(key,line.section('=',1).toInt());
        }
    }
    if (QSettings settings;!settings.contains("serviceOurs") || settings.value("serviceOurs").toBool()!=now.ours || settings.value("serviceEntrance").toByteArray()!=now.entrance) {
        settings.setValue("serviceOurs",now.ours);settings.setValue("serviceEntrance",now.entrance);
    }
    return now;
}
bool ofComputer() {
    wchar_t text[512]{};
    DWORD size=sizeof(text);
    return RegGetValueW(HKEY_LOCAL_MACHINE,fluxservice::store,L"Owner",RRF_RT_REG_SZ|RRF_SUBKEY_WOW6464KEY,nullptr,text,&size)==ERROR_SUCCESS &&
           QString::fromWCharArray(text).startsWith(QLatin1String(computers));
}
bool Status::knows(const Saved::Device &device) const {
    if (!devices.contains(device.key)) return false;
    const auto it=grants.constFind(device.key);
    return it==grants.constEnd() || !(flags(device)&~*it&~fluxservice::ByItself);
}
bool Status::exceeds(const Saved::Device &device) const {
    // A lock at the end takes something away, and how someone came in is no permission.
    // Whoever came in with the password there may do what goes with that, whatever this device may do by itself.
    const auto it=grants.constFind(device.key);
    if (it!=grants.constEnd() && (*it&fluxservice::ByItself) && !device.byItself) return false;
    return ours && it!=grants.constEnd() && (*it&~int(flags(device))&~int(fluxservice::ByItself|fluxservice::Local|fluxservice::LockAfter|fluxservice::EveryDisplay));
}
Outcome setUp(const Settings &settings,const QList<Saved::Device> &allowed,bool others) {
    QByteArray records;
    if (Saved::seed(Saved::Identity::GrantIntegrity,true).isEmpty()) return Outcome::Failed;
    const auto entrance=others?Entrance::settings():Entrance::Settings();
    const auto local=Saved::seed(Saved::Identity::LocalHost,entrance.open()),internet=Saved::seed(Saved::Identity::InternetHost);
    if (!local.isEmpty()) add(records,"Local",local);
    if (!internet.isEmpty()) add(records,"Internet",internet);
    add(records,"Owner",QByteArray(reinterpret_cast<const char *>(owner().utf16()),owner().size()*2));
    const auto edition=QCoreApplication::applicationName();
    add(records,"Edition",QByteArray(reinterpret_cast<const char *>(edition.utf16()),edition.size()*2));
    add(records,"Mode",int(settings.mode));add(records,"Fps",settings.fps);add(records,"Mbps",settings.mbps);
    add(records,"Resolution",settings.resolution);add(records,"Relays",int(settings.relays));
    add(records,"Awake",int(settings.awake));
    add(records,"Lend",int(settings.lend));
    add(records,"Picture",int(settings.picture));
    if (const auto ways=Relays::carried().pack();!ways.isEmpty()) add(records,QString::fromWCharArray(fluxservice::ways),ways);
    if (const auto doors=ShellDoor::keys();!doors.isEmpty()) add(records,QString::fromWCharArray(fluxservice::doors),doors);
    if (const auto rules=Guard::kept().text();!rules.isEmpty()) add(records,QString::fromWCharArray(fluxservice::guard),rules);
    for (const auto &device:allowed) add(records,"Device."+hex(device.key),grant(device));
    if (entrance.open()) {
        const auto which=QString::fromLatin1(mark(entrance));
        add(records,QString::fromWCharArray(fluxservice::entrance),entrance.pack());
        add(records,QString::fromWCharArray(fluxservice::entranceMark),QByteArray(reinterpret_cast<const char *>(which.utf16()),which.size()*2));
    }
    if (const auto computer=others?TeamUnattended::enrollment():std::nullopt) {
        add(records,QString::fromWCharArray(fluxservice::teamKey),computer->key);
        add(records,QString::fromWCharArray(fluxservice::teamInfo),computer->pack());
        const auto which=QString::fromLatin1(computer->mark());
        add(records,QString::fromWCharArray(fluxservice::teamMark),QByteArray(reinterpret_cast<const char *>(which.utf16()),which.size()*2));
    }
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
static bool leaveOnly(const QByteArray &key,int flags) {
    const auto answer=request("restrict "+hex(key)+" "+QString::number(flags));
    if (answer!="ok") qCWarning(lcAccess).noquote()<<"Could not narrow access before sign-in for device"<<Log::fingerprint(key)+":"<<unexpected(answer);
    return answer=="ok";
}
bool restrict(const Saved::Device &device) {return leaveOnly(device.key,flags(device));}
bool endRecording(const QByteArray &key) {return leaveOnly(key,0xffff&~int(fluxservice::Recording));}
bool leaveTeam() {return request("leave")=="ok";}
bool shut() {
    const auto answer=request("shut");
    if (answer!="ok") qCWarning(lcAccess).noquote()<<"Could not end access before sign-in by address:"<<unexpected(answer);
    return answer=="ok";
}
QList<Saved::Device> guests() {
    QList<Saved::Device> result;
    for (const auto &line:request("guests").split('\n')) {
        const auto parts=line.split(' ');
        if (parts.size()!=2) continue;
        const auto device=fromGrant(QByteArray::fromHex(parts[0]),QByteArray::fromHex(parts[1]));
        if (device && device->byItself && (!device->until || device->until>QDateTime::currentSecsSinceEpoch())) result.append(*device);
    }
    return result;
}
// A copy of the registry on another computer must not hold usable keys.
static bool seal(HKEY key,const wchar_t *name,QByteArray data) {
    DATA_BLOB plain{DWORD(data.size()),reinterpret_cast<BYTE *>(data.data())},sealed{};
    if (!CryptProtectData(&plain,L"FluxDesk unattended access",nullptr,nullptr,nullptr,CRYPTPROTECT_LOCAL_MACHINE|CRYPTPROTECT_UI_FORBIDDEN,&sealed)) return false;
    const bool ok=RegSetValueExW(key,name,0,REG_BINARY,sealed.pbData,sealed.cbData)==ERROR_SUCCESS;
    LocalFree(sealed.pbData);
    return ok;
}
bool keepTeam(const QByteArray &info,const QByteArray &mark) {
    HKEY key=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,KEY_SET_VALUE|KEY_WOW64_64KEY,&key)!=ERROR_SUCCESS) return false;
    const auto text=QString::fromLatin1(mark).toStdWString();
    const bool ok=seal(key,fluxservice::teamInfo,info) &&
        RegSetValueExW(key,fluxservice::teamMark,0,REG_SZ,reinterpret_cast<const BYTE *>(text.c_str()),DWORD((text.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}
bool welcome(const Saved::Device &device) {
    HKEY list=nullptr;
    const auto path=std::wstring(fluxservice::store)+L"\\Devices";
    if (const auto opened=RegOpenKeyExW(HKEY_LOCAL_MACHINE,path.c_str(),0,KEY_QUERY_VALUE|KEY_SET_VALUE|KEY_WOW64_64KEY,&list);opened!=ERROR_SUCCESS) {
        qCWarning(lcAccess).noquote()<<"Could not open the service's store to let someone in:"<<Log::systemError(opened);
        return false;
    }
    // Everyone with the password can come with one key after another. Those whose time is over go, and the rest are few.
    int guests=0;
    std::vector<std::wstring> over;
    const auto now=QDateTime::currentSecsSinceEpoch();
    for (DWORD i=0;i<4096;++i) {
        wchar_t name[80]{};
        DWORD size=80;
        if (RegEnumValueW(list,i,name,&size,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS) break;
        const auto id=QByteArray::fromHex(QByteArray::fromStdString(QString::fromWCharArray(name).toStdString()));
        const auto known=fromGrant(id,unseal(registry(list,name,REG_BINARY),"an allowed device's grant"));
        if (!known || !known->byItself || id==device.key) continue;
        if (known->until && known->until<=now) over.emplace_back(name);
        else ++guests;
    }
    for (const auto &name:over) RegDeleteValueW(list,name.c_str());
    if (guests>=mostGuests && device.byItself) {
        qCWarning(lcAccess)<<guests<<"devices came in by address already, so no other one can before someone removes some.";
        RegCloseKey(list);
        return false;
    }
    const bool ok=seal(list,hex(device.key).toStdWString().c_str(),grant(device));
    RegCloseKey(list);
    return ok;
}
void showVisitors(const QByteArray &visitors) {
    HKEY key=nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,KEY_SET_VALUE|KEY_WOW64_64KEY,&key)!=ERROR_SUCCESS) return;
    const auto text=hex(visitors).toStdWString();
    if (visitors.isEmpty()) RegDeleteValueW(key,fluxservice::visitors);
    else RegSetValueExW(key,fluxservice::visitors,0,REG_SZ,reinterpret_cast<const BYTE *>(text.c_str()),DWORD((text.size()+1)*sizeof(wchar_t)));
    RegCloseKey(key);
}
void apply(const Settings &s) {
    const auto answer=request(QString("settings %1 %2 %3 %4 %5 %6 %7 %8").arg(int(s.mode)).arg(s.fps).arg(s.mbps).arg(s.resolution).arg(int(s.relays)).arg(int(s.awake)).arg(int(s.lend)).arg(int(s.picture)));
    if (answer!="ok") qCWarning(lcAccess).noquote()<<"Access before sign-in keeps its earlier stream settings:"<<unexpected(answer);
}
bool guard(const Guard::Rules &rules) {
    const auto answer=request("guard "+QString::fromUtf8(rules.text()));
    if (answer=="ok") QSettings().remove("serviceGuardOwed");
    else {
        qCWarning(lcAccess).noquote()<<"Access before sign-in keeps its earlier list of addresses:"<<unexpected(answer);
        QSettings().setValue("serviceGuardOwed",true); // Again as soon as it answers.
    }
    return answer=="ok";
}
std::optional<Store> store() {
    HKEY key=nullptr,list=nullptr;
    if (const auto opened=RegOpenKeyExW(HKEY_LOCAL_MACHINE,fluxservice::store,0,KEY_READ|KEY_WOW64_64KEY,&key);opened!=ERROR_SUCCESS) {
        // Missing means access before sign-in was turned off.
        if (opened!=ERROR_FILE_NOT_FOUND) qCWarning(lcAccess).noquote()<<"Could not read the service's store:"<<Log::systemError(opened);
        return {};
    }
    const auto close=qScopeGuard([&]{if (list) RegCloseKey(list);RegCloseKey(key);});
    const auto &value=registry;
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
                     RelayAccess(number(L"Relays",0,2,2)),number(L"Awake",0,1,1)!=0,number(L"Lend",0,1,1)!=0,number(L"Picture",0,1,1)!=0};
    if (const auto entrance=value(key,fluxservice::entrance,REG_BINARY);!entrance.isEmpty())
        result.entrance=Entrance::Settings::unpack(unseal(entrance,"the way in by address"));
    if (const auto sealed=value(key,fluxservice::teamKey,REG_BINARY);!sealed.isEmpty()) {
        result.teamKey=unseal(sealed,"the workspace key");
        result.teamInfo=unseal(value(key,fluxservice::teamInfo,REG_BINARY),"the workspace");
    }
    if (const auto ways=value(key,fluxservice::ways,REG_BINARY);!ways.isEmpty()) result.ways=unseal(ways,"the relays and the proxy");
    if (const auto doors=value(key,fluxservice::doors,REG_BINARY);!doors.isEmpty()) result.doors=unseal(doors,"the way to the terminal");
    for (const auto *name:{fluxservice::guard,fluxservice::guardNow}) if (const auto rules=value(key,name,REG_BINARY);!rules.isEmpty()) result.guards.append(rules);
    if (RegOpenKeyExW(key,L"Devices",0,KEY_READ,&list)!=ERROR_SUCCESS) return result;
    for (DWORD i=0;i<4096 && result.devices.size()<64+mostGuests;++i) {
        wchar_t name[80]{};
        DWORD size=80;
        if (RegEnumValueW(list,i,name,&size,nullptr,nullptr,nullptr,nullptr)!=ERROR_SUCCESS) break;
        const auto id=QByteArray::fromHex(QByteArray::fromStdString(QString::fromWCharArray(name).toStdString()));
        const auto grant=unseal(value(list,name,REG_BINARY),"an allowed device's grant");
        const auto device=fromGrant(id,grant);
        if (device && device->until && device->until<=QDateTime::currentSecsSinceEpoch()) continue; // A visit that ended.
        if (device) result.devices.append(*device);
        else if (!grant.isEmpty()) qCWarning(lcAccess).noquote()<<"Left out device"<<Log::fingerprint(id)<<"whose grant in the service's store is damaged.";
    }
    return result;
}
}
#else
namespace flux::Unattended {
#if defined(Q_OS_LINUX) && defined(FLUX_LOGIN_AGENT)
// The system service keeps its store where only root can look, and the list
// in the person's own folder has the last word, see loginwindow.h. While they
// are signed in, it goes on with Wayland only. With X11 this app answers.
namespace {
bool goesOn() {
    static const bool wayland=qgetenv("XDG_SESSION_TYPE")=="wayland" || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
    return wayland;
}
bool told() {return LoginWindow::publish(Saved::devices(true));}
}
Status status() {
    Status now;
    if (!goesOn()) return now;
    const auto there=LoginWindow::status();
    if (!there.runs) return now; // Then this app answers, as without it.
    now.running=there.installed;now.ours=there.ours;now.current=there.current;
    now.devices=there.devices;now.grants=there.grants;now.entrance=there.entrance;now.team=there.team;now.visitors=there.visitors;
    return now;
}
bool Status::knows(const Saved::Device &device) const {
    const auto it=grants.constFind(device.key);
    return devices.contains(device.key) && (it==grants.constEnd() || !(LoginWindow::flags(device)&~*it));
}
bool Status::exceeds(const Saved::Device &) const {return false;} // The list of this person has the last word there.
Outcome setUp(const Settings &settings,const QList<Saved::Device> &allowed,bool others) {return LoginWindow::setUp(settings,allowed,others);}
Outcome turnOff() {return LoginWindow::turnOff();}
bool revoke(const QByteArray &) {return told();}
bool restrict(const Saved::Device &) {return told();}
bool endRecording(const QByteArray &) {return told();}
bool shut() {return told();}
bool leaveTeam() {return told();}
QList<Saved::Device> guests() {return LoginWindow::arrivals();}
bool welcome(const Saved::Device &) {return false;}
void showVisitors(const QByteArray &) {}
bool keepTeam(const QByteArray &,const QByteArray &) {return false;}
void apply(const Settings &) {} // They change with the next update of access before sign-in.
bool guard(const Guard::Rules &) {return told();}
std::optional<Store> store() {return {};}
QByteArray request(const QString &) {return {};}
}
#else
Status status() {return {};}
bool Status::knows(const Saved::Device &device) const {return devices.contains(device.key);}
bool Status::exceeds(const Saved::Device &) const {return false;}
Outcome setUp(const Settings &,const QList<Saved::Device> &,bool) {return Outcome::Failed;}
Outcome turnOff() {return Outcome::Failed;}
bool revoke(const QByteArray &) {return false;}
bool restrict(const Saved::Device &) {return false;}
bool endRecording(const QByteArray &) {return false;}
bool shut() {return false;}
bool leaveTeam() {return false;}
QList<Saved::Device> guests() {return {};}
bool welcome(const Saved::Device &) {return false;}
void showVisitors(const QByteArray &) {}
bool keepTeam(const QByteArray &,const QByteArray &) {return false;}
void apply(const Settings &) {}
bool guard(const Guard::Rules &) {return false;}
std::optional<Store> store() {return {};}
QByteArray request(const QString &) {return {};}
}
#endif
#endif
namespace flux::Unattended {
bool takeOut(const QList<QByteArray> &gone) {
    QSettings settings;
    auto left=settings.value("serviceOwed").toStringList();
    const auto before=left;
    bool all=true;
    for (const auto &key:gone) {
        const auto id=QString::fromLatin1(key.toHex());
        left.removeAll(id);
        if (!revoke(key)) {left.append(id);all=false;}
    }
    if (left.isEmpty()) settings.remove("serviceOwed");
    else if (left!=before) settings.setValue("serviceOwed",left);
    return all;
}
QList<QByteArray> owed(const QList<Saved::Device> &allowed) {
    QSettings settings;
    auto left=settings.value("serviceOwed").toStringList();
    if (left.isEmpty()) return {};
    for (const auto &device:allowed) left.removeAll(QString::fromLatin1(device.key.toHex()));
    if (left.isEmpty()) settings.remove("serviceOwed");
    else settings.setValue("serviceOwed",left);
    QList<QByteArray> result;
    for (const auto &id:left) result.append(QByteArray::fromHex(id.toLatin1()));
    return result;
}
QByteArray mark(const Entrance::Settings &settings) {
    return settings.open()?QCryptographicHash::hash("FluxDesk entrance v1\n"+settings.pack(),QCryptographicHash::Sha256).toHex():QByteArray();
}
QByteArray Store::digest() const {
    QCryptographicHash all(QCryptographicHash::Sha256);
    for (const auto &d:devices) {
        all.addData(d.key);all.addData(d.name.toUtf8());
        all.addData(QByteArray::number(d.until)+(d.local?"l":"")+(d.control?"c":"")+(d.files?"f":"")+(d.clipboard?"b":"")+(d.gamepads?"g":"")+
                    (d.privacy?"p":"")+(d.displayChanges?"d":"")+(d.powerControls?"w":"")+(d.recording?"r":"")+(d.lockAfter?"o":"")+(d.everySession?"s":"")+QByteArray::number(d.duration)+","+QByteArray::number(d.idle)+"\n");
        all.addData(d.watermark.toUtf8());
    }
    all.addData(entrance.pack());all.addData(teamKey);all.addData(teamInfo);all.addData(ways);all.addData(doors);
    for (const auto &rules:guards) {all.addData(rules);all.addData("\n");}
    for (const int n:{int(settings.mode),settings.fps,settings.mbps,settings.resolution,int(settings.relays),int(settings.awake),int(settings.lend),int(settings.picture)}) all.addData(QByteArray::number(n)+" ");
    return all.result();
}
}
