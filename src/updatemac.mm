#include "update.h"
#import <AppKit/AppKit.h>
#include <Security/Security.h>
#include <dlfcn.h>
namespace flux::MacUpdate {
QString original(const QString &bundle) {
    // macOS runs a downloaded app that was never moved from a random read-only
    // folder. Only the Security framework knows where it really is.
    using Create=CFURLRef (*)(CFURLRef,CFErrorRef *);
    static const auto create=reinterpret_cast<Create>(dlsym(RTLD_DEFAULT,"SecTranslocateCreateOriginalPathForURL"));
    if (!create || !bundle.contains("/AppTranslocation/")) return bundle;
    @autoreleasepool {
        const auto url=create((__bridge CFURLRef)[NSURL fileURLWithPath:bundle.toNSString()],nullptr);
        if (!url) return bundle;
        const auto path=QString::fromNSString(((__bridge NSURL *)url).path);
        CFRelease(url);
        return path.isEmpty()?bundle:path;
    }
}
bool sameIdentity(const QString &bundle,QString *why) {
    @autoreleasepool {
        const auto text=[](OSStatus status) {
            const auto message=SecCopyErrorMessageString(status,nullptr);
            const auto result=message?QString::fromCFString(message):QString("error %1").arg(status);
            if (message) CFRelease(message);
            return result;
        };
        SecStaticCodeRef fresh=nullptr;
        auto status=SecStaticCodeCreateWithPath((__bridge CFURLRef)[NSURL fileURLWithPath:bundle.toNSString()],kSecCSDefaultFlags,&fresh);
        if (status==errSecSuccess) status=SecStaticCodeCheckValidity(fresh,kSecCSCheckAllArchitectures|kSecCSCheckNestedCode|kSecCSStrictValidate,nullptr);
        bool ok=status==errSecSuccess;
        if (!ok) *why="The new app is damaged, so nothing was changed. "+text(status);
        // Permissions such as Screen Recording belong to whoever meets this
        // requirement. An app signed without a lasting identity names only
        // its own code there, which no other version can meet.
        SecCodeRef self=nullptr;
        SecStaticCodeRef here=nullptr;
        SecRequirementRef requirement=nullptr;
        CFStringRef words=nullptr;
        if (ok && SecCodeCopySelf(kSecCSDefaultFlags,&self)==errSecSuccess && SecCodeCopyStaticCode(self,kSecCSDefaultFlags,&here)==errSecSuccess &&
            SecCodeCopyDesignatedRequirement(here,kSecCSDefaultFlags,&requirement)==errSecSuccess &&
            SecRequirementCopyString(requirement,kSecCSDefaultFlags,&words)==errSecSuccess && !QString::fromCFString(words).startsWith("cdhash")) {
            status=SecStaticCodeCheckValidity(fresh,kSecCSDefaultFlags,requirement);
            ok=status==errSecSuccess;
            if (!ok) *why="The new app is signed as a different app. macOS would take away its permissions, so nothing was changed. "+text(status);
        }
        for (CFTypeRef item:{CFTypeRef(words),CFTypeRef(requirement),CFTypeRef(here),CFTypeRef(self),CFTypeRef(fresh)}) if (item) CFRelease(item);
        return ok;
    }
}
bool askToQuit(qint64 process) {
    @autoreleasepool {
        NSRunningApplication *app=[NSRunningApplication runningApplicationWithProcessIdentifier:pid_t(process)];
        return app && [app terminate];
    }
}
void leaveDock() {
    @autoreleasepool {[NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];}
}
}
