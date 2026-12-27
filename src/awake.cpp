#include "awake.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTimer>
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
#include <QDBusUnixFileDescriptor>
#include "linuxscreen.h"
#endif
#endif

namespace flux::Awake {
namespace {
bool asked=false,held=false;
#ifdef Q_OS_MACOS
IOPMAssertionID assertion=0;
bool hold(bool on) {
    if (!on) {IOPMAssertionRelease(assertion);assertion=0;return true;}
    const auto why=tr("%1 keeps this Mac awake for computers that may connect").arg(QString::fromUtf8(brand::name)).toCFString();
    const bool done=IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleSystemSleep,kIOPMAssertionLevelOn,why,&assertion)==kIOReturnSuccess;
    CFRelease(why);
    return done;
}
#elif defined(Q_OS_WIN)
HANDLE request=INVALID_HANDLE_VALUE;
bool hold(bool on) {
    if (!on) {PowerClearRequest(request,PowerRequestSystemRequired);CloseHandle(request);request=INVALID_HANDLE_VALUE;return true;}
    auto why=(tr("%1 keeps this PC awake for computers that may connect").arg(QString::fromUtf8(brand::name))).toStdWString();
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
    auto bus=QDBusConnection::sessionBus();
    if (!on) {
        bus.asyncCall(QDBusMessage::createMethodCall(service,ticket,"org.freedesktop.portal.Request","Close"));
        ticket.clear();return true;
    }
    auto ask=QDBusMessage::createMethodCall(service,"/org/freedesktop/portal/desktop","org.freedesktop.portal.Inhibit","Inhibit");
    constexpr uint suspend=4;
    ask<<QString()<<suspend<<QVariantMap{{"reason",tr("Other computers may connect to this one")}};
    const auto answer=bus.call(ask,QDBus::Block,1500);
    if (answer.type()!=QDBusMessage::ReplyMessage || answer.arguments().isEmpty()) return false;
    ticket=answer.arguments().first().value<QDBusObjectPath>().path();
    return !ticket.isEmpty();
}
#else
bool hold(bool) {return false;}
#endif
void settle() {
    const bool on=asked && pluggedIn();
    if (on==held) return;
    if (!hold(on)) {
        static bool told=false;
        if (!std::exchange(told,true)) qCInfo(lcApp)<<"This system did not agree to stay awake for computers that may connect.";
        return;
    }
    held=on;
    qCInfo(lcApp)<<(on?"Keeps this computer awake for computers that may connect.":"Lets this computer sleep again.");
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
}
