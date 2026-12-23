#import <ApplicationServices/ApplicationServices.h>
#include "hostcontrol.h"
#include "virtualscreen.h"
#include "log.h"
#include <QCoreApplication>
#include <cmath>

// Display modes through CoreGraphics, and restart or shutdown through the
// system's own login window, which lets programs save their work first.
namespace flux {
namespace {
CGDirectDisplayID displayOf(const Display &d) {
    const auto id=macDisplay(d.id);
    return id && !d.virtualScreen && !d.portal ? CGDirectDisplayID(id) : kCGNullDirectDisplay;
}
DisplayMode modeOf(CGDisplayModeRef m) {
    const QSize pixels(int(CGDisplayModeGetPixelWidth(m)),int(CGDisplayModeGetPixelHeight(m)));
    return {pixels,int(std::lround(CGDisplayModeGetRefreshRate(m)*100)),pixels.width()>int(CGDisplayModeGetWidth(m))};
}
// With the HiDPI variants, which macOS otherwise leaves out.
CFArrayRef allModes(CGDirectDisplayID id) {
    const void *keys[]={kCGDisplayShowDuplicateLowResolutionModes};
    const void *values[]={kCFBooleanTrue};
    auto options=CFDictionaryCreate(nullptr,keys,values,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    auto list=CGDisplayCopyAllDisplayModes(id,options);
    if (options) CFRelease(options);
    return list;
}
class MacModes final : public Resolutions {
public:
    QVector<DisplayMode> modes(const Display &d,int &current) override {
        current=-1;
        const auto id=displayOf(d);
        if (id==kCGNullDirectDisplay) return {};
        QVector<DisplayMode> result;
        if (auto list=allModes(id)) {
            for (CFIndex i=0;i<CFArrayGetCount(list);++i) {
                auto m=static_cast<CGDisplayModeRef>(const_cast<void *>(CFArrayGetValueAtIndex(list,i)));
                if (!CGDisplayModeIsUsableForDesktopGUI(m)) continue;
                const auto mode=modeOf(m);
                if (!result.contains(mode)) result.append(mode);
            }
            CFRelease(list);
        }
        if (auto now=CGDisplayCopyDisplayMode(id)) {
            current=int(result.indexOf(modeOf(now)));
            CGDisplayModeRelease(now);
        }
        return result;
    }
    bool set(const Display &d,const DisplayMode &mode) override {
        const auto id=displayOf(d);
        auto list=id==kCGNullDirectDisplay?nullptr:allModes(id);
        const auto wanted=QString("display %1 to %2").arg(d.id,describe(mode));
        if (!list) {qCWarning(lcCapture).noquote()<<"Could not change"<<wanted+": macOS lists no modes for it.";return false;}
        CGDisplayModeRef chosen=nullptr;
        for (CFIndex i=0;i<CFArrayGetCount(list) && !chosen;++i) {
            auto m=static_cast<CGDisplayModeRef>(const_cast<void *>(CFArrayGetValueAtIndex(list,i)));
            if (CGDisplayModeIsUsableForDesktopGUI(m) && modeOf(m)==mode) chosen=m;
        }
        bool ok=false;
        CGDisplayConfigRef config=nullptr;
        // For this login session only. Signing out puts the saved mode back,
        // and nothing is written to the display preferences.
        CGError error=kCGErrorSuccess;
        if (chosen && (error=CGBeginDisplayConfiguration(&config))==kCGErrorSuccess) {
            if ((error=CGConfigureDisplayWithDisplayMode(config,id,chosen,nullptr))==kCGErrorSuccess)
                ok=(error=CGCompleteDisplayConfiguration(config,kCGConfigureForSession))==kCGErrorSuccess;
            else CGCancelDisplayConfiguration(config);
        }
        CFRelease(list);
        if (ok) qCInfo(lcCapture).noquote()<<"Changed"<<wanted+".";
        else if (!chosen) qCWarning(lcCapture).noquote()<<"Could not change"<<wanted+": macOS no longer offers that mode.";
        else qCWarning(lcCapture).noquote()<<"macOS did not change"<<wanted+": CGError"<<int(error);
        return ok;
    }
    QVector<Display> displays() override {return flux::displays();}
};
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
// Apple Technical Q&A QA1134: the system process takes these from any app.
OSStatus tellSystem(AEEventID event) {
    static const ProcessSerialNumber system={0,kSystemProcess};
    AEAddressDesc target{typeNull,nullptr};
    OSStatus error=AECreateDesc(typeProcessSerialNumber,&system,sizeof(system),&target);
    if (error!=noErr) return error;
    AppleEvent request{typeNull,nullptr},reply{typeNull,nullptr};
    error=AECreateAppleEvent(kCoreEventClass,event,&target,kAutoGenerateReturnID,kAnyTransactionID,&request);
    AEDisposeDesc(&target);
    if (error!=noErr) return error;
    error=AESendMessage(&request,&reply,kAENoReply,kAEDefaultTimeout);
    AEDisposeDesc(&request);
    AEDisposeDesc(&reply);
    return error;
}
#pragma clang diagnostic pop
class MacPower final : public Power {
public:
    int actions() override {return Restart|ShutDown;}
    void act(PowerAction action,std::function<void(QString)> done) override {
        if (action!=Restart && action!=ShutDown) return done("Safe mode is only available on Windows.");
        if (!qApp) return done("FluxDesk is not ready.");
        QMetaObject::invokeMethod(qApp,[action,done]{
            const auto error=tellSystem(action==Restart?AEEventID(kAERestart):AEEventID(kAEShutDown));
            // The login window asks this app to quit next, on this thread.
            if (error==noErr) {
                qCInfo(lcAccess).noquote()<<"macOS accepted the request to"<<powerName(action)<<"this Mac.";
                setPowerStarting();return done({});
            }
            qCWarning(lcAccess).noquote()<<"macOS did not accept the request to"<<powerName(action)<<"this Mac: AppleEvent error"<<error;
            done(error==errAEEventNotPermitted ?
                 "macOS did not let FluxDesk "+powerName(action)+" this Mac. Allow it under Privacy & Security, Automation." :
                 QString("macOS did not %1 this Mac (error %2).").arg(powerName(action)).arg(error));
        },Qt::QueuedConnection);
    }
};
// What someone does under Displays in System Settings.
class MacArranger final : public Arranger {
public:
    QVector<Display> displays() override {return flux::displays();}
    bool place(const QVector<Display> &wanted) override {
        CGDisplayConfigRef config=nullptr;
        CGError error=CGBeginDisplayConfiguration(&config);
        // An arrangement of real monitors stays, as it does there. One with a
        // virtual screen lasts no longer than that. See Arrange::remember().
        bool lasting=true;
        for (const auto &d:wanted) {
            const auto id=macDisplay(d.id);
            lasting&=id && CGDisplayVendorNumber(id)!=0x4644;
            if (error==kCGErrorSuccess) error=id ? CGConfigureDisplayOrigin(config,id,d.bounds.x(),d.bounds.y()) : kCGErrorIllegalArgument;
        }
        if (error==kCGErrorSuccess) error=CGCompleteDisplayConfiguration(config,lasting?kCGConfigurePermanently:kCGConfigureForSession);
        else if (config) CGCancelDisplayConfiguration(config);
        if (error!=kCGErrorSuccess) qCWarning(lcCapture).noquote()<<"macOS did not arrange the displays: CGError"<<int(error);
        return error==kCGErrorSuccess;
    }
};
}
std::shared_ptr<Arranger> arranger() {return std::make_shared<MacArranger>();}
std::shared_ptr<Resolutions> resolutions() {return std::make_shared<MacModes>();}
std::shared_ptr<Power> powerControl() {return std::make_shared<MacPower>();}
}
