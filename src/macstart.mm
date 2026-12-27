#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>
#import <ServiceManagement/ServiceManagement.h>
#include "startup.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

// Opening at sign-in. A LaunchAgent of the signed-in user starts this copy
// with --background when they sign in, and again if it crashes. launchd reads
// it at the next sign-in, so nothing is loaded or started here. Since macOS 13
// System Settings lists it under Login Items, where the person can turn it off.
// Earlier versions registered an app bundle as a login item instead, which
// could not pass an argument. That item goes when the agent takes its place.
namespace flux::Startup {
bool atScreen() {
    const auto session=CGSessionCopyCurrentDictionary();
    if (!session) return true;
    const auto on=static_cast<CFBooleanRef>(CFDictionaryGetValue(session,kCGSessionOnConsoleKey));
    const bool here=!on || CFBooleanGetValue(on);
    CFRelease(session);
    return here;
}
namespace {
bool bundled() {
    NSBundle *main=[NSBundle mainBundle];
    return main.bundleIdentifier.length && [main.bundlePath.pathExtension isEqualToString:@"app"];
}
QString label() {
#ifdef FLUX_LITE
    return QString::fromUtf8(brand::id)+"Lite";
#else
    return QString::fromUtf8(brand::id);
#endif
}
QString agentPath() {return QDir::homePath()+"/Library/LaunchAgents/"+label()+".plist";}
// The file is ours when it has one of these exact shapes, whichever program it names.
QByteArray head() {
    return ("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\">\n<dict>\n  <key>Label</key><string>"+label()+"</string>\n"
            "  <key>ProgramArguments</key><array><string>").toUtf8();
}
// Crashed restarts the app after a crash only. Quitting it, or signing out, ends it.
const QByteArray tail=QByteArray("</string><string>")+background+"</string></array>\n  <key>RunAtLoad</key><true/>\n"
                      "  <key>KeepAlive</key><dict><key>Crashed</key><true/></dict>\n"
                      "  <key>LimitLoadToSessionType</key><string>Aqua</string>\n"
                      "  <key>ProcessType</key><string>Interactive</string>\n</dict>\n</plist>\n";
// What earlier versions wrote, which opened the window at sign-in.
const QByteArray earlier="</string></array>\n  <key>RunAtLoad</key><true/>\n"
                         "  <key>LimitLoadToSessionType</key><string>Aqua</string>\n"
                         "  <key>ProcessType</key><string>Interactive</string>\n</dict>\n</plist>\n";
QByteArray agent() {
    const auto program=QCoreApplication::applicationFilePath();
    // XML 1.0 cannot carry control characters, so such a path is refused.
    for (const auto c:program) if (c.category()==QChar::Other_Control) return {};
    if (program.isEmpty() || !QFileInfo(program).isAbsolute()) return {};
    return head()+program.toHtmlEscaped().toUtf8()+tail;
}
QByteArray existing() {
    QFile file(agentPath());
    if (!file.open(QIODevice::ReadOnly) || file.size()>8192) return {};
    const auto data=file.readAll();
    return data.startsWith(head()) && (data.endsWith(tail) || data.endsWith(earlier))?data:QByteArray();
}
// Removes the login item of an earlier version.
void retire() {
    if (!bundled()) return;
    if (@available(macOS 13.0,*)) {
        SMAppService *app=[SMAppService mainAppService];
        if (app.status!=SMAppServiceStatusEnabled && app.status!=SMAppServiceStatusRequiresApproval) return;
        NSError *error=nil;
        if ([app unregisterAndReturnError:&error]) qCInfo(lcAccess)<<"The login item of an earlier version gave way to the LaunchAgent.";
        else qCWarning(lcAccess).noquote()<<"Could not remove the login item of an earlier version:"
                                         <<(error?QString::fromNSString(error.localizedDescription):QString("no error given"));
    }
}
}
bool turnedOffInSystem() {
    if (@available(macOS 13.0,*)) {
        NSURL *url=[NSURL fileURLWithPath:agentPath().toNSString()];
        if ([SMAppService statusForLegacyURL:url]==SMAppServiceStatusRequiresApproval) return true;
        // The person turned off the login item of an earlier version.
        return bundled() && [SMAppService mainAppService].status==SMAppServiceStatusRequiresApproval;
    }
    return false;
}
bool enabled() {
    const auto data=agent();
    return !data.isEmpty() && existing()==data && !turnedOffInSystem();
}
bool setEnabled(bool on) {
    retire();
    const auto path=agentPath();
    const bool ours=!existing().isEmpty();
    const bool foreign=!ours && (QFileInfo::exists(path) || QFileInfo(path).isSymLink());
    if (foreign) qCWarning(lcAccess).noquote()<<"A LaunchAgent that"<<QString::fromUtf8(brand::name)<<"did not write is at"<<path+","
                                              <<"so it stays as it is.";
    if (!on) {
        if (!ours) return !QFileInfo::exists(path) && !QFileInfo(path).isSymLink();
        QFile old(path);
        if (old.remove()) return true;
        qCWarning(lcAccess).noquote()<<"Could not remove the LaunchAgent"<<path+":"<<old.errorString();
        return false;
    }
    const auto data=agent();
    // Never replace a file that someone else put there.
    if (data.isEmpty() || foreign) return false;
    if (existing()!=data) {
        if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
            qCWarning(lcAccess).noquote()<<"Could not create the folder"<<QFileInfo(path).absolutePath();
            return false;
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data)!=data.size() || !file.commit()) {
            qCWarning(lcAccess).noquote()<<"Could not write the LaunchAgent"<<path+":"<<file.errorString();
            return false;
        }
    }
    // System Settings asks the person when they turned it off there.
    if (turnedOffInSystem()) {
        qCInfo(lcAccess).noquote()<<"Login Items in System Settings has"<<QString::fromUtf8(brand::name)<<"turned off.";
        if (@available(macOS 13.0,*)) [SMAppService openSystemSettingsLoginItems];
        return false;
    }
    return enabled();
}
bool systemQuits() {
    // Only while the request to quit is being answered.
    NSAppleEventDescriptor *event=[[NSAppleEventManager sharedAppleEventManager] currentAppleEvent];
    if (!event || event.eventID!=kAEQuitApplication) return false;
    const OSType why=[event attributeDescriptorForKeyword:kAEQuitReason].typeCodeValue;
    return why==kAEShutDown || why==kAERestart || why==kAEReallyLogOut;
}
}
