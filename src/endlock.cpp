#include "endlock.h"
#include "log.h"
#include <QGuiApplication>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <mutex>
#if defined(Q_OS_WIN)
#include <windows.h>
#include <wtsapi32.h>
#elif defined(Q_OS_LINUX) && !defined(FLUX_MOBILE)
#ifndef FLUX_X11_ONLY
#include <QDBusConnection>
#include <QDBusMessage>
#endif
#include <QProcess>
#include <unistd.h>
#endif

namespace flux::EndLock {
namespace {
std::mutex mutex;
QSet<const void *> &here() {static QSet<const void *> visits;return visits;}
bool due=false,lately=false; // One that left wanted it, and may come back.
quint64 round=0;
void finish(quint64 mine) {
    {
        std::lock_guard guard(mutex);
        // Someone is here again, or it is done already.
        if (mine!=round || !due || !here().isEmpty()) return;
        due=false;
    }
    qCInfo(lcAccess)<<"The last visit has ended, so this computer locks.";
    lock();
}
// Never the computer that runs a test.
void really() {
    if (!QStandardPaths::isTestModeEnabled() && QGuiApplication::platformName()!="offscreen") lockScreen();
}
}
std::function<void()> lock=&really;
void began(const void *visit) {
    std::lock_guard guard(mutex);
    here().insert(visit);++round;
}
void ended(const void *visit,bool locks,bool lost) {
    std::lock_guard guard(mutex);
    if (!here().remove(visit)) return;
    due|=locks;
    if (lost) lately=true;
    if (!here().isEmpty() || !due || !qApp) return;
    const int wait=std::exchange(lately,false) && lost?patience:0;
    QMetaObject::invokeMethod(qApp,[mine=++round,wait]{QTimer::singleShot(wait,qApp,[mine]{finish(mine);});},Qt::QueuedConnection);
}
bool waiting() {
    std::lock_guard guard(mutex);
    return due && here().isEmpty();
}
#if defined(Q_OS_WIN)
void lockScreen() {
    // At the sign-in screen it is locked already.
    wchar_t name[32]{};
    DWORD size=0;
    auto *desk=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    const bool ordinary=desk && GetUserObjectInformationW(desk,UOI_NAME,name,sizeof(name)-sizeof(wchar_t),&size) && !_wcsicmp(name,L"Default");
    if (desk) CloseDesktop(desk);
    if (!ordinary) return;
    if (!LockWorkStation()) WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE,WTS_CURRENT_SESSION,FALSE);
}
#elif defined(Q_OS_LINUX) && !defined(FLUX_MOBILE)
void lockScreen() {
    const auto login=[](const QString &session){
        QStringList what{"lock-session"};
        if (!session.isEmpty()) what<<session;
        QProcess::startDetached("loginctl",what);
    };
    if (!::getuid()) { // The service from before sign-in: whoever is at the screen.
        QProcess ask;
        ask.start("loginctl",{"show-seat","seat0","-p","ActiveSession","--value"});
        if (ask.waitForFinished(3000)) if (const auto id=QString::fromLatin1(ask.readAllStandardOutput().trimmed());!id.isEmpty()) login(id);
        return;
    }
#ifndef FLUX_X11_ONLY // Without D-Bus in the build.
    // The desktops answer one of these. Without an answer, the login manager asks the desktop.
    for (const auto &[name,path]:{std::pair{"org.freedesktop.ScreenSaver","/org/freedesktop/ScreenSaver"},std::pair{"org.gnome.ScreenSaver","/org/gnome/ScreenSaver"}}) {
        const auto call=QDBusMessage::createMethodCall(QString::fromLatin1(name),QString::fromLatin1(path),QString::fromLatin1(name),"Lock");
        if (QDBusConnection::sessionBus().call(call,QDBus::Block,1500).type()==QDBusMessage::ReplyMessage) return;
    }
#endif
    login({});
}
#elif !defined(Q_OS_MACOS) || defined(FLUX_MOBILE)
void lockScreen() {}
#endif
}
