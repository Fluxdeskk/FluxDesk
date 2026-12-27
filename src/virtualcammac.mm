#include "virtualcam.h"
#include "log.h"
#include "../packaging/camera/extension.h"
#import <CoreMedia/CoreMedia.h>
#import <CoreMediaIO/CMIOHardware.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <SystemExtensions/SystemExtensions.h>
#include <QCoreApplication>
#include <QDir>
#include <vector>

// Feeds the camera extension that this app carries (packaging/camera). macOS
// starts the extension once the person at this Mac allowed it.
@interface FluxExtensionRequest : NSObject <OSSystemExtensionRequestDelegate>
@property(nonatomic,strong) dispatch_semaphore_t over;
@property(nonatomic) BOOL done;
@property(nonatomic,copy) NSString *why;
@end
@implementation FluxExtensionRequest
- (OSSystemExtensionReplacementAction)request:(OSSystemExtensionRequest *)request actionForReplacingExtension:(OSSystemExtensionProperties *)existing
                                withExtension:(OSSystemExtensionProperties *)ext {return OSSystemExtensionReplacementActionReplace;}
- (void)requestNeedsUserApproval:(OSSystemExtensionRequest *)request {
    qCInfo(flux::lcVideo)<<"macOS asks for approval of the camera, in System Settings, General, Login Items & Extensions.";
}
- (void)request:(OSSystemExtensionRequest *)request didFinishWithResult:(OSSystemExtensionRequestResult)result {
    self.done=result==OSSystemExtensionRequestCompleted;
    if (!self.done) self.why=@"it starts after this Mac restarts";
    dispatch_semaphore_signal(self.over);
}
- (void)request:(OSSystemExtensionRequest *)request didFailWithError:(NSError *)error {
    switch (error.code) {
    case OSSystemExtensionErrorMissingEntitlement:
    case OSSystemExtensionErrorCodeSignatureInvalid:
    case OSSystemExtensionErrorValidationFailed: self.why=@"this copy of the app is not signed for camera extensions";break;
    case OSSystemExtensionErrorUnsupportedParentBundleLocation: self.why=@"the app has to be in the Applications folder";break;
    case OSSystemExtensionErrorExtensionNotFound: self.why=@"this copy of the app has no camera extension";break;
    case OSSystemExtensionErrorAuthorizationRequired:
    case OSSystemExtensionErrorRequestCanceled: self.why=@"it was not allowed";break;
    default: self.why=[NSString stringWithFormat:@"%@ (%ld)",error.localizedDescription,long(error.code)];
    }
    dispatch_semaphore_signal(self.over);
}
@end

namespace flux {
namespace {
constexpr CMIOObjectPropertyAddress address(FourCharCode what) {
    return {CMIOObjectPropertySelector(what),CMIOObjectPropertyScope(kCMIOObjectPropertyScopeGlobal),CMIOObjectPropertyElement(kCMIOObjectPropertyElementMain)};
}
std::vector<CMIOObjectID> list(CMIOObjectID of,FourCharCode what) {
    const auto at=address(what);
    UInt32 size=0,used=0;
    if (CMIOObjectGetPropertyDataSize(of,&at,0,nullptr,&size) || !size) return {};
    std::vector<CMIOObjectID> ids(size/sizeof(CMIOObjectID));
    if (CMIOObjectGetPropertyData(of,&at,0,nullptr,size,&used,ids.data())) return {};
    ids.resize(used/sizeof(CMIOObjectID));
    return ids;
}
QString text(CMIOObjectID of,FourCharCode what) {
    const auto at=address(what);
    if (!CMIOObjectHasProperty(of,&at)) return {};
    CFStringRef value=nullptr;
    UInt32 used=0;
    if (CMIOObjectGetPropertyData(of,&at,0,nullptr,sizeof(value),&used,&value) || !value) return {};
    const auto result=QString::fromCFString(value);
    CFRelease(value);
    return result;
}
// Our camera with its two streams, if the extension runs.
struct Place {CMIODeviceID device=0;CMIOStreamID output=0,input=0;};
Place find() {
    for (const auto device:list(kCMIOObjectSystemObject,kCMIOHardwarePropertyDevices)) {
        if (text(device,kCMIODevicePropertyDeviceUID).compare(QString::fromLatin1(FLUX_CAMERA_DEVICE),Qt::CaseInsensitive)) continue;
        const auto streams=list(device,kCMIODevicePropertyStreams);
        // In the order in which the extension adds them.
        if (streams.size()>=2) return {device,streams[0],streams[1]};
    }
    return {};
}
bool carried() {
    return QDir(QCoreApplication::applicationDirPath()+"/../Library/SystemExtensions/" FLUX_CAMERA_ID ".systemextension").exists();
}
class MacCamera final : public VirtualCamera {
public:
    ~MacCamera() override {
        feed(false);
        if (queue) CFRelease(queue);
        if (pool) CVPixelBufferPoolRelease(pool);
        if (format) CFRelease(format);
    }
    bool begin(QString *why) {
        place=find();
        if (!place.device) {*why="the camera extension does not run";return false;}
        NSDictionary *pixels=@{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
            (id)kCVPixelBufferWidthKey:@(width),(id)kCVPixelBufferHeightKey:@(height),(id)kCVPixelBufferIOSurfacePropertiesKey:@{}};
        if (CVPixelBufferPoolCreate(kCFAllocatorDefault,nullptr,(__bridge CFDictionaryRef)pixels,&pool) ||
            CMVideoFormatDescriptionCreate(kCFAllocatorDefault,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,width,height,nullptr,&format)) {
            *why="no memory for pictures";return false;
        }
        flat.resize(std::size_t(width)*height*3/2);
        return true;
    }
    bool inUse() override {
        const auto now=text(place.output,'fxus');
        if (now.isEmpty() && !find().device) lost=true;
        const bool used=now=="1";
        feed(used);
        return used;
    }
    bool broken() const override {return lost;}
    void show(const QImage &picture) override {
        if (!feeding || !queue || picture.size()!=QSize(width,height)) return;
        if (CMSimpleQueueGetCount(queue)>=CMSimpleQueueGetCapacity(queue)) return;
        CVPixelBufferRef buffer=nullptr;
        if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault,pool,&buffer)) return;
        if (!CVPixelBufferLockBaseAddress(buffer,0)) {
            camerapixels::nv12(picture,flat.data());
            for (int plane=0;plane<2;++plane) {
                auto *to=static_cast<uchar *>(CVPixelBufferGetBaseAddressOfPlane(buffer,plane));
                const auto pitch=CVPixelBufferGetBytesPerRowOfPlane(buffer,plane);
                const auto *from=flat.data()+(plane?std::size_t(width)*height:0);
                for (int y=0;y<(plane?height/2:height);++y) memcpy(to+pitch*std::size_t(y),from+std::size_t(width)*y,width);
            }
            CVPixelBufferUnlockBaseAddress(buffer,0);
            CMSampleTimingInfo timing{CMTimeMake(1,rate),CMClockGetTime(CMClockGetHostTimeClock()),kCMTimeInvalid};
            CMSampleBufferRef sample=nullptr;
            if (!CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault,buffer,true,nullptr,nullptr,format,&timing,&sample) &&
                CMSimpleQueueEnqueue(queue,sample)) CFRelease(sample);   // Taken over by the queue otherwise.
        }
        CVPixelBufferRelease(buffer);
    }
private:
    void feed(bool on) {
        if (on==feeding) return;
        if (!on) {CMIODeviceStopStream(place.device,place.input);feeding=false;return;}
        if (!queue && CMIOStreamCopyBufferQueue(place.input,[](CMIOStreamID,void *,void *){},nullptr,&queue)) {
            if (!std::exchange(told,true)) qCWarning(lcVideo)<<"The camera extension takes no pictures.";
            return;
        }
        const auto result=CMIODeviceStartStream(place.device,place.input);
        feeding=!result;
        if (result && !std::exchange(told,true)) qCWarning(lcVideo).noquote()<<"The camera extension did not start its feed:"<<int(result);
    }
    Place place;
    CMSimpleQueueRef queue=nullptr;
    CVPixelBufferPoolRef pool=nullptr;
    CMVideoFormatDescriptionRef format=nullptr;
    std::vector<uchar> flat;
    bool feeding=false,lost=false,told=false;
};
bool request(bool on,QString *why) {
    @autoreleasepool {
        auto *delegate=[FluxExtensionRequest new];
        delegate.over=dispatch_semaphore_create(0);
        const auto lane=dispatch_queue_create("camera extension",DISPATCH_QUEUE_SERIAL);
        auto *ask=on?[OSSystemExtensionRequest activationRequestForExtension:@FLUX_CAMERA_ID queue:lane]:
                     [OSSystemExtensionRequest deactivationRequestForExtension:@FLUX_CAMERA_ID queue:lane];
        ask.delegate=delegate;
        [OSSystemExtensionManager.sharedManager submitRequest:ask];
        // As long as the person takes to find the switch in System Settings.
        if (dispatch_semaphore_wait(delegate.over,dispatch_time(DISPATCH_TIME_NOW,600*NSEC_PER_SEC))) {
            if (why) *why="nobody allowed it in System Settings";
            return false;
        }
        if (!delegate.done && why) *why=QString::fromNSString(delegate.why);
        return delegate.done;
    }
}
}
namespace systemcamera {
bool possible() {return carried() || find().device;}
bool complete() {
    const auto place=find();
    // An extension from an earlier version may lack what this one needs.
    return place.device && text(place.output,'fxvr').toInt()>=QByteArray(FLUX_CAMERA_PROTOCOL).toInt();
}
VirtualCamera::Setup setup(QString *why) {
    if (complete()) return VirtualCamera::Setup::Done;
    if (carried()) return VirtualCamera::Setup::Needed;
    if (why) *why="this copy of the app has no camera extension";
    return VirtualCamera::Setup::Impossible;
}
bool setUp(QString *why) {
    if (!request(true,why)) return false;
    // The camera appears a moment later.
    for (int i=0;i<50;++i) {
        if (complete()) {
            qCInfo(lcVideo)<<"The camera for programs on this Mac is set up.";
            return true;
        }
        [NSThread sleepForTimeInterval:.2];
    }
    if (why) *why="macOS started the camera extension, but its camera did not appear";
    return false;
}
bool tearDown(QString *why) {return request(false,why);}
std::unique_ptr<VirtualCamera> open(QString *why) {
    QString reason;
    auto camera=std::make_unique<MacCamera>();
    if (camera->begin(&reason)) return camera;
    if (why) *why=reason;
    return {};
}
}
}
