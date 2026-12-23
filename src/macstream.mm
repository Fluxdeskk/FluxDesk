// Screen capture through CGDisplayStream, for the login window. There the
// process runs as root in a session without a signed-in person, where
// ScreenCaptureKit may refuse to list displays. The functions are obsolete in
// the macOS 15 SDK but still in CoreGraphics, so they are bound at runtime
// and the capture fails closed when they are missing.
#import <CoreGraphics/CoreGraphics.h>
#import <IOSurface/IOSurface.h>
#include "model.h"
#include "virtualscreen.h"
#include "log.h"
#include <QDebug>
#include <condition_variable>
#include <dlfcn.h>
#include <mutex>
#include <stdexcept>

namespace flux {
namespace {
using Create=CGDisplayStreamRef (*)(CGDirectDisplayID,size_t,size_t,int32_t,CFDictionaryRef,dispatch_queue_t,
                                    CGDisplayStreamFrameAvailableHandler);
using Toggle=CGError (*)(CGDisplayStreamRef);
struct Api {
    Create create=nullptr;
    Toggle start=nullptr,stop=nullptr;
    CFStringRef showCursor=nullptr,minimumFrameTime=nullptr,queueDepth=nullptr;
    bool ready() const {return create && start && stop && showCursor && minimumFrameTime && queueDepth;}
};
const Api &api() {
    static const Api bound=[]{
        Api a;
        a.create=reinterpret_cast<Create>(dlsym(RTLD_DEFAULT,"CGDisplayStreamCreateWithDispatchQueue"));
        a.start=reinterpret_cast<Toggle>(dlsym(RTLD_DEFAULT,"CGDisplayStreamStart"));
        a.stop=reinterpret_cast<Toggle>(dlsym(RTLD_DEFAULT,"CGDisplayStreamStop"));
        const auto key=[](const char *name)->CFStringRef {
            auto *p=static_cast<const CFStringRef *>(dlsym(RTLD_DEFAULT,name));
            return p?*p:nullptr;
        };
        a.showCursor=key("kCGDisplayStreamShowCursor");
        a.minimumFrameTime=key("kCGDisplayStreamMinimumFrameTime");
        a.queueDepth=key("kCGDisplayStreamQueueDepth");
        return a;
    }();
    return bound;
}
struct Box {
    std::mutex lock;
    std::condition_variable ready;
    IOSurfaceRef latest=nullptr;
    bool stopped=false;
    ~Box() {if (latest) CFRelease(latest);}
};
class DisplayStream final : public Capture {
    std::shared_ptr<Box> box=std::make_shared<Box>();
    CGDisplayStreamRef stream=nullptr;
    dispatch_queue_t queue=nullptr;
    IOSurfaceRef current=nullptr;
public:
    DisplayStream(const Display &d,int fps) {
        const auto &a=api();
        const CGDirectDisplayID id=macDisplay(d.id);
        const bool ok=id!=kCGNullDirectDisplay;
        if (!a.ready() || !ok) throw std::runtime_error("CGDisplayStream is not available.");
        const double interval=1.0/std::max(1,fps);
        CFNumberRef frameTime=CFNumberCreate(nullptr,kCFNumberDoubleType,&interval);
        const int depth=3;
        CFNumberRef queued=CFNumberCreate(nullptr,kCFNumberIntType,&depth);
        const void *keys[]={a.showCursor,a.minimumFrameTime,a.queueDepth};
        const void *values[]={kCFBooleanTrue,frameTime,queued};
        CFDictionaryRef options=CFDictionaryCreate(nullptr,keys,values,3,&kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
        CFRelease(frameTime);CFRelease(queued);
        queue=dispatch_queue_create("fluxdesk.displaystream",DISPATCH_QUEUE_SERIAL);
        std::weak_ptr<Box> weak=box;
        stream=a.create(id,size_t(d.pixels.width()),size_t(d.pixels.height()),'BGRA',options,queue,
            ^(CGDisplayStreamFrameStatus status,uint64_t,IOSurfaceRef surface,CGDisplayStreamUpdateRef) {
                auto target=weak.lock();
                if (!target) return;
                std::lock_guard guard(target->lock);
                if (status==kCGDisplayStreamFrameStatusStopped) {
                    if (!target->stopped) qCWarning(lcCapture)<<"macOS stopped the CGDisplayStream of display"<<id;
                    target->stopped=true;
                }
                else if (status==kCGDisplayStreamFrameStatusFrameComplete && surface) {
                    CFRetain(surface);
                    if (target->latest) CFRelease(target->latest);
                    target->latest=surface;
                }
                target->ready.notify_one();
            });
        CFRelease(options);
        const CGError started=stream ? a.start(stream) : kCGErrorFailure;
        if (!stream || started!=kCGErrorSuccess) {
            if (stream) CFRelease(stream);
            stream=nullptr;
            // Only the log sees this text.
            throw std::runtime_error(QString("Could not start CGDisplayStream (%1). Check Screen Recording permission.")
                .arg(started==kCGErrorFailure ? QString("no stream") : QString("CGError %1").arg(int(started))).toStdString());
        }
        qCInfo(lcCapture).noquote()<<QString("Capturing display %1 (%2x%3) with CGDisplayStream at up to %4 fps.").arg(id)
            .arg(d.pixels.width()).arg(d.pixels.height()).arg(fps);
    }
    ~DisplayStream() override {
        release();
        if (stream) {api().stop(stream);CFRelease(stream);}
    }
    bool acquire(int timeout) override {
        release();
        std::unique_lock guard(box->lock);
        box->ready.wait_for(guard,std::chrono::milliseconds(timeout),[&]{return box->latest || box->stopped;});
        if (box->stopped) throw std::runtime_error("macOS ended screen capture.");
        if (!box->latest) return false;
        current=std::exchange(box->latest,nullptr);
        guard.unlock();
        if (IOSurfaceLock(current,kIOSurfaceLockReadOnly,nullptr)!=kIOReturnSuccess) {CFRelease(current);current=nullptr;return false;}
        return true;
    }
    QImage pixels() override {
        return QImage(static_cast<const uchar *>(IOSurfaceGetBaseAddress(current)),int(IOSurfaceGetWidth(current)),
                      int(IOSurfaceGetHeight(current)),qsizetype(IOSurfaceGetBytesPerRow(current)),QImage::Format_RGB32);
    }
    void release() override {
        if (!current) return;
        IOSurfaceUnlock(current,kIOSurfaceLockReadOnly,nullptr);
        CFRelease(current);current=nullptr;
    }
};
}
std::unique_ptr<Capture> displayStream(const Display &d,int fps) {
    try {return std::make_unique<DisplayStream>(d,fps);}
    catch (const std::exception &e) {
        qCWarning(lcCapture).noquote()<<"CGDisplayStream cannot capture display"<<d.id+":"<<e.what();
        return nullptr;
    }
}
}
