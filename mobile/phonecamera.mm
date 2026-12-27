#include "webcamshare.h"
#include "language.h"
#include "log.h"
#include <QCoreApplication>
#include <QPermissions>
#include <QTimer>
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

// The camera of an iPhone or iPad. See phonecamera.cpp.
@interface FluxPhonePictures : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@property(nonatomic) std::function<void(flux::WebcamSender::Frame)> frames;
@end
@implementation FluxPhonePictures
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection {
    const auto buffer=CMSampleBufferGetImageBuffer(sample);
    if (!buffer || !self.frames) return;
    std::shared_ptr<__CVBuffer> held(CVPixelBufferRetain(buffer),CVPixelBufferRelease);
    self.frames([held]{
        QImage image;
        if (!CVPixelBufferLockBaseAddress(held.get(),kCVPixelBufferLock_ReadOnly)) {
            image=QImage(static_cast<const uchar *>(CVPixelBufferGetBaseAddress(held.get())),int(CVPixelBufferGetWidth(held.get())),
                         int(CVPixelBufferGetHeight(held.get())),qsizetype(CVPixelBufferGetBytesPerRow(held.get())),QImage::Format_RGB32).copy();
            CVPixelBufferUnlockBaseAddress(held.get(),kCVPixelBufferLock_ReadOnly);
        }
        return image;
    });
}
@end
namespace flux {
namespace {
NSArray<AVCaptureDevice *> *lenses() {
    auto *all=[NSMutableArray<AVCaptureDevice *> new];
    for (auto side:{AVCaptureDevicePositionFront,AVCaptureDevicePositionBack})
        if (auto *d=[AVCaptureDevice defaultDeviceWithDeviceType:AVCaptureDeviceTypeBuiltInWideAngleCamera mediaType:AVMediaTypeVideo position:side])
            [all addObject:d];
    return all;
}
class PhoneSource final : public QObject,public WebcamSource {
public:
    PhoneSource(QByteArray device,std::function<void(WebcamSender::Frame)> to,std::function<void(QString)> why)
        : wanted(std::move(device)),trouble(std::move(why)) {
        pictures=[FluxPhonePictures new];
        pictures.frames=std::move(to);
        lane=dispatch_queue_create("camera",DISPATCH_QUEUE_SERIAL);
        connect(&turning,&QTimer::timeout,this,[this]{turn();});
        turning.start(500);
        qApp->requestPermission(QCameraPermission{},this,[this](const QPermission &answer){
            if (answer.status()==Qt::PermissionStatus::Granted) begin();
            else trouble(tr("Allow camera access for this app in the system settings"));
        });
    }
    ~PhoneSource() override {
        [output setSampleBufferDelegate:nil queue:nil];
        [session stopRunning];
        dispatch_sync(lane,^{});   // Nothing is being handed over after this.
        pictures.frames=nullptr;
    }
private:
    void begin() {
        AVCaptureDevice *device=nil;
        for (AVCaptureDevice *d in lenses()) if (!device || QByteArray(d.uniqueID.UTF8String)==wanted) device=d;
        auto *input=device?[AVCaptureDeviceInput deviceInputWithDevice:device error:nil]:nil;
        if (!input) return trouble(tr("No camera found here"));
        session=[AVCaptureSession new];
        if ([session canSetSessionPreset:AVCaptureSessionPreset1280x720]) session.sessionPreset=AVCaptureSessionPreset1280x720;
        output=[AVCaptureVideoDataOutput new];
        output.videoSettings=@{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA)};
        output.alwaysDiscardsLateVideoFrames=YES;
        [output setSampleBufferDelegate:pictures queue:lane];
        if (![session canAddInput:input] || ![session canAddOutput:output]) return trouble(tr("Another program here uses the camera"));
        [session addInput:input];[session addOutput:output];
        turn();
        auto *run=session;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{[run startRunning];});
        trouble({});
    }
    // Upright for how the phone is held.
    void turn() {
        auto *line=[output connectionWithMediaType:AVMediaTypeVideo];
        if (!line) return;
        auto held=UIInterfaceOrientationPortrait;
        for (UIScene *scene in UIApplication.sharedApplication.connectedScenes)
            if ([scene isKindOfClass:UIWindowScene.class]) held=static_cast<UIWindowScene *>(scene).interfaceOrientation;
        if (@available(iOS 17.0,*)) {
            const CGFloat angle=held==UIInterfaceOrientationLandscapeRight?0:held==UIInterfaceOrientationLandscapeLeft?180:
                                held==UIInterfaceOrientationPortraitUpsideDown?270:90;
            if ([line isVideoRotationAngleSupported:angle] && line.videoRotationAngle!=angle) line.videoRotationAngle=angle;
        } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
            const auto way=AVCaptureVideoOrientation(held);
            if (line.supportsVideoOrientation && line.videoOrientation!=way) line.videoOrientation=way;
#pragma clang diagnostic pop
        }
    }
    const QByteArray wanted;
    std::function<void(QString)> trouble;
    QTimer turning;
    FluxPhonePictures *pictures;
    dispatch_queue_t lane;
    AVCaptureSession *session=nil;
    AVCaptureVideoDataOutput *output=nil;
};
}
namespace phonecamera {
QList<WebcamSource::Camera> list() {
    QList<WebcamSource::Camera> result;
    for (AVCaptureDevice *d in lenses())
        result.append({QByteArray(d.uniqueID.UTF8String),d.position==AVCaptureDevicePositionFront?tr("Front camera"):tr("Back camera")});
    return result;
}
std::unique_ptr<WebcamSource> open(const QByteArray &device,QObject *,std::function<void(WebcamSender::Frame)> frames,std::function<void(QString)> trouble) {
    return std::make_unique<PhoneSource>(device,std::move(frames),std::move(trouble));
}
}
}
