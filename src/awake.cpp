#include "awake.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTimer>
#include <utility>
#ifdef Q_OS_MACOS
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#elif defined(Q_OS_WIN)
#include <windows.h>
#elif defined(Q_OS_LINUX)
#include <QDir>
#include <QFile>
#ifndef FLUX_X11_ONLY
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusUnixFileDescriptor>
#include "linuxscreen.h"
#endif
#endif

namespace flux::Awake {
namespace {
bool asked=false,held=false,forRecording=false;
int vigils=0;
const char *why() {return vigils?"for a recording.":"for computers that may connect.";}
void refused() {
    static bool told=false;
    if (!std::exchange(told,true)) qCInfo(lcApp)<<"This system did not agree to stay awake"<<why();
}
#ifdef Q_OS_MACOS
IOPMAssertionID assertion=0;
bool hold(bool on) {
    if (!on) {IOPMAssertionRelease(assertion);assertion=0;return true;}
    const auto why=(vigils?tr("%1 keeps this Mac awake while it records"):tr("%1 keeps this Mac awake for computers that may connect"))
        .arg(QString::fromUtf8(brand::name)).toCFString();
    const bool done=IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleSystemSleep,kIOPMAssertionLevelOn,why,&assertion)==kIOReturnSuccess;
    CFRelease(why);
    return done;
}
#elif defined(Q_OS_WIN)
HANDLE request=INVALID_HANDLE_VALUE;
bool hold(bool on) {
    if (!on) {PowerClearRequest(request,PowerRequestSystemRequired);CloseHandle(request);request=INVALID_HANDLE_VALUE;return true;}
    auto why=(vigils?tr("%1 keeps this PC awake while it records"):tr("%1 keeps this PC awake for computers that may connect"))
        .arg(QString::fromUtf8(brand::name)).toStdWString();
    REASON_CONTEXT reason{};
    reason.Version=POWER_REQUEST_CONTEXT_VERSION;reason.Flags=POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    reason.Reason.SimpleReasonString=why.data();
    request=PowerCreateRequest(&reason);
    if (request==INVALID_HANDLE_VALUE || !request) {request=INVALID_HANDLE_VALUE;return false;}
    if (PowerSetRequest(request,PowerRequestSystemRequired)) return true;
    CloseHandle(request);request=INVALID_HANDLE_VALUE;
    return false;
}
#elif defined(Q_OS_LINUX) && !defined(FLUX_X11_ONLY)
QString ticket;
// The service before sign-in has no desktop to ask. It holds a lock of the
// login manager, which ends when this is closed.
QDBusUnixFileDescriptor lock;
bool holdForAll(bool on) {
    if (!on) {lock=QDBusUnixFileDescriptor();return true;}
    auto ask=QDBusMessage::createMethodCall("org.freedesktop.login1","/org/freedesktop/login1","org.freedesktop.login1.Manager","Inhibit");
    ask<<QStringLiteral("sleep:idle")<<QString::fromUtf8(brand::name)<<QStringLiteral("Other computers may connect before anyone signs in")<<QStringLiteral("block");
    const auto answer=QDBusConnection::systemBus().call(ask,QDBus::Block,3000);
    if (answer.type()!=QDBusMessage::ReplyMessage || answer.arguments().isEmpty()) {
        static bool told=false;
        if (!std::exchange(told,true)) qCInfo(lcApp).noquote()<<"The login manager gave no lock against sleep:"<<answer.errorMessage();
        return false;
    }
    lock=answer.arguments().first().value<QDBusUnixFileDescriptor>();
    return lock.isValid();
}
// GNOME, KDE and others ask the same portal. It ends with this program.
bool hold(bool on) {
    if (Kernel::serving()) return holdForAll(on);
    const QString service="org.freedesktop.portal.Desktop";
    const auto close=[service](const QString &path) {
        if (!path.isEmpty()) QDBusConnection::sessionBus().asyncCall(QDBusMessage::createMethodCall(service,path,"org.freedesktop.portal.Request","Close"));
    };
    // Its answer can take a while, above all right after sign-in, and the window
    // does not wait for it. What an older request gets by then goes back.
    static quint64 latest=0;
    const auto mine=++latest;
    if (!on) {close(std::exchange(ticket,{}));return true;}
    auto ask=QDBusMessage::createMethodCall(service,"/org/freedesktop/portal/desktop","org.freedesktop.portal.Inhibit","Inhibit");
    constexpr uint suspend=4;
    ask<<QString()<<suspend<<QVariantMap{{"reason",vigils?tr("A session is being recorded"):tr("Other computers may connect to this one")}};
    auto *answer=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(ask,10000),qApp);
    QObject::connect(answer,&QDBusPendingCallWatcher::finished,qApp,[mine,close](QDBusPendingCallWatcher *done) {
        done->deleteLater();
        const QDBusPendingReply<QDBusObjectPath> reply=*done;
        const auto path=reply.isError()?QString():reply.value().path();
        if (mine!=latest) return close(path);
        ticket=path;
        if (!path.isEmpty()) return;
        // The next look in a minute asks again.
        held=forRecording=false;
        refused();
    });
    return true;
}
#else
bool hold(bool) {return false;}
#endif
void settle() {
    const bool on=vigils || (asked && pluggedIn());
    if (on==held) return;
    if (!hold(on)) return refused();
    held=on;forRecording=on && vigils;
    if (on) qCInfo(lcApp)<<"Keeps this computer awake"<<why();
    else qCInfo(lcApp)<<"Lets this computer sleep again.";
}
}
bool wanted() {return QSettings().value("keepAwake",true).toBool();}
void setWanted(bool on) {QSettings().setValue("keepAwake",on);}
bool active() {return held;}
bool pluggedIn() {
#ifdef Q_OS_MACOS
    const auto info=IOPSCopyPowerSourcesInfo();
    if (!info) return true;
    const auto source=IOPSGetProvidingPowerSourceType(info);
    const bool wall=!source || CFStringCompare(source,CFSTR(kIOPMACPowerKey),0)==kCFCompareEqualTo;
    CFRelease(info);
    return wall;
#elif defined(Q_OS_WIN)
    SYSTEM_POWER_STATUS status{};
    return !GetSystemPowerStatus(&status) || status.ACLineStatus!=0;
#elif defined(Q_OS_LINUX)
    bool battery=false;
    const QDir folder("/sys/class/power_supply");
    for (const auto &name:folder.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        const auto read=[&](const char *file){QFile f(folder.filePath(name)+"/"+file);return f.open(QIODevice::ReadOnly)?f.readAll().trimmed():QByteArray();};
        const auto type=read("type");
        if (type=="Mains" && read("online")=="1") return true;
        // Mice and headsets have batteries too.
        battery=battery || (type=="Battery" && read("scope")!="Device");
    }
    return !battery;
#else
    return true;
#endif
}
void keep(bool on) {
    asked=on;
    settle();
    static QTimer *watch=nullptr;
    if (!on) {delete std::exchange(watch,nullptr);return;}
    if (watch) return;
    watch=new QTimer(qApp);
    QObject::connect(watch,&QTimer::timeout,qApp,&settle);
    watch->start(60000);
}
Vigil::Vigil() {++vigils;settle();}
Vigil::~Vigil() {
    --vigils;
    // It may go on for another reason, which is the one that the system shows then.
    if (!vigils && forRecording && asked && pluggedIn() && hold(false)) held=false;
    settle();
}
}
