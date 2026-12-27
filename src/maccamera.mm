// What only AVFoundation knows about a camera. See camerafeed.h.
#include "camerafeed.h"
#include <AVFoundation/AVFoundation.h>

namespace flux {
bool holdCameraRate(const QByteArray &device,double rate,bool hold) {
    @autoreleasepool {
        // Qt sets the format when it starts. A little later is after that.
        if (hold) [NSThread sleepForTimeInterval:1.5];
        auto *camera=[AVCaptureDevice deviceWithUniqueID:[NSString stringWithUTF8String:device.constData()]];
        if (!camera) return false;
        bool possible=false;
        const auto longest=CMTimeMake(1,int32_t(rate+.5));
        for (AVFrameRateRange *range in camera.activeFormat.videoSupportedFrameRateRanges)
            possible|=CMTimeCompare(range.minFrameDuration,longest)<=0 && CMTimeCompare(range.maxFrameDuration,longest)>=0;
        if ((hold && !possible) || ![camera lockForConfiguration:nil]) return false;
        camera.activeVideoMaxFrameDuration=hold?longest:kCMTimeInvalid;
        [camera unlockForConfiguration];
        return true;
    }
}
}

// While somebody steers with a hand, macOS must not slow this app down because
// its windows are out of sight. The computer may still go to sleep.
namespace flux {
void keepHandsQuick(bool on) {
    static id<NSObject> activity;
    if (on==bool(activity)) return;
    if (on) activity=[NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep|NSActivityLatencyCritical reason:@"Moving the pointer with a hand"];
    else {[NSProcessInfo.processInfo endActivity:activity];activity=nil;}
}
}
