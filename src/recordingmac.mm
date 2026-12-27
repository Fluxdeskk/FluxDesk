// MP4 through AVFoundation, for the Lite edition on a Mac.
#include "recording.h"
#import <AVFoundation/AVFoundation.h>
#include <cmath>
#include <unistd.h>

namespace flux {
namespace {
constexpr int32_t second=90000;
class SystemFile final : public MovieFile {
    AVAssetWriter *writer=nil;
    AVAssetWriterInput *video=nil,*audio=nil;
    AVAssetWriterInputPixelBufferAdaptor *pictures=nil;
    CMAudioFormatDescriptionRef pcm=nullptr;
    CVPixelBufferRef last=nullptr;
    Plan plan;
    qint64 heard=0,lastUs=-1;
    bool failed(NSString *what) {
        problem=QString::fromNSString(what)+(writer.error?": "+QString::fromNSString(writer.error.localizedDescription):QString());
        again=writer.error && writer.error.domain==AVFoundationErrorDomain && writer.error.code!=AVErrorDiskFull;
        return false;
    }
    NSDictionary *settings(bool quality) const {
        NSMutableDictionary *how=[@{AVVideoExpectedSourceFrameRateKey:@60,AVVideoAllowFrameReorderingKey:@NO,
            AVVideoMaxKeyFrameIntervalDurationKey:@10,AVVideoProfileLevelKey:AVVideoProfileLevelH264HighAutoLevel} mutableCopy];
        // Only Apple silicon keeps a quality. Others get a rate for the size.
        if (quality) how[AVVideoQualityKey]=@0.68;
        else how[AVVideoAverageBitRateKey]=@(std::llround(10e6*std::pow(double(plan.size.width())*plan.size.height()/(1920.*1080),0.75)));
        return @{AVVideoCodecKey:AVVideoCodecTypeH264,AVVideoWidthKey:@(plan.size.width()),AVVideoHeightKey:@(plan.size.height()),
            AVVideoCompressionPropertiesKey:how,AVVideoColorPropertiesKey:@{AVVideoColorPrimariesKey:AVVideoColorPrimaries_ITU_R_709_2,
                AVVideoTransferFunctionKey:AVVideoTransferFunction_ITU_R_709_2,AVVideoYCbCrMatrixKey:AVVideoYCbCrMatrix_ITU_R_709_2}};
    }
    // Waits for room, but never for long: a writer that is stuck would hold up the end of the recording.
    bool ready(AVAssetWriterInput *input) const {
        for (int i=0;i<4000;++i) {
            if (input.readyForMoreMediaData) return true;
            if (writer.status!=AVAssetWriterStatusWriting) return false;
            usleep(1000);
        }
        return false;
    }
    bool open(bool quality) {
        NSError *error=nil;
        NSURL *file=[NSURL fileURLWithPath:plan.path.toNSString()];
        writer=[[AVAssetWriter alloc] initWithURL:file fileType:AVFileTypeMPEG4 error:&error];
        if (!writer) {problem=QString::fromNSString(error.localizedDescription);return false;}
        // In pieces while it grows. The system turns them into an ordinary file at the end.
        writer.movieFragmentInterval=CMTimeMake(2,1);
        NSDictionary *how=settings(quality);
        // Settings that this Mac does not know end in an exception and not in an error.
        @try {
            if (![writer canApplyOutputSettings:how forMediaType:AVMediaTypeVideo]) {problem="This Mac makes no such video.";return false;}
            video=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:how];
        } @catch (NSException *e) {problem=QString::fromNSString(e.reason);return false;}
        video.expectsMediaDataInRealTime=YES;
        pictures=[AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:video
            sourcePixelBufferAttributes:@{(id)kCVPixelBufferPixelFormatTypeKey:@(kCVPixelFormatType_32BGRA),(id)kCVPixelBufferWidthKey:@(plan.size.width()),
                (id)kCVPixelBufferHeightKey:@(plan.size.height()),(id)kCVPixelBufferIOSurfacePropertiesKey:@{}}];
        if (![writer canAddInput:video]) return failed(@"The video track was refused");
        [writer addInput:video];
        if (plan.sound) {
            audio=[AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:@{AVFormatIDKey:@(kAudioFormatMPEG4AAC),
                AVSampleRateKey:@48000,AVNumberOfChannelsKey:@2,AVEncoderBitRateKey:@192000}];
            audio.expectsMediaDataInRealTime=YES;
            if (![writer canAddInput:audio]) return failed(@"The sound track was refused");
            [writer addInput:audio];
        }
        if (![writer startWriting]) return failed(@"The file could not be started");
        [writer startSessionAtSourceTime:kCMTimeZero];
        return true;
    }
    bool show(CVPixelBufferRef picture,qint64 us) {
        us=qMax(us,lastUs+1000);
        if (!ready(video)) {if (writer.status==AVAssetWriterStatusWriting) return true;return failed(@"The video stopped");}
        if (![pictures appendPixelBuffer:picture withPresentationTime:CMTimeMake(us*9/100,second)]) return failed(@"A picture was refused");
        lastUs=us;empty=false;
        return true;
    }
    void close() {
        CVPixelBufferRelease(last);last=nullptr;
        if (pcm) CFRelease(pcm);
        pcm=nullptr;writer=nil;video=audio=nil;pictures=nil;
    }
public:
    ~SystemFile() override {@autoreleasepool {
        if (writer.status==AVAssetWriterStatusWriting) {[writer cancelWriting];}
        close();
    }}
    bool start(const Plan &wanted) override {@autoreleasepool {
        plan=wanted;coding=plan.sound?"H.264 and AAC":"H.264";maker="AVFoundation";
        const AudioStreamBasicDescription format{48000,kAudioFormatLinearPCM,kAudioFormatFlagIsSignedInteger|kAudioFormatFlagIsPacked,4,1,4,2,16,0};
        for (const bool quality:{true,false}) {
            // The writer makes the file itself and accepts none that is there.
            [NSFileManager.defaultManager removeItemAtPath:plan.path.toNSString() error:nil];
            if (open(quality)) return !plan.sound || CMAudioFormatDescriptionCreate(nullptr,&format,0,nullptr,0,nullptr,nullptr,&pcm)==noErr;
            close();
        }
        return false;
    }}
    bool picture(const QImage &image,qint64 us) override {@autoreleasepool {
        if (image.isNull()) return !last || show(last,us);
        CVPixelBufferRef next=nullptr;
        if (CVPixelBufferPoolCreatePixelBuffer(nullptr,pictures.pixelBufferPool,&next)!=kCVReturnSuccess || !next) return failed(@"There is no memory for a picture");
        CVPixelBufferLockBaseAddress(next,0);
        auto *to=static_cast<uint8_t *>(CVPixelBufferGetBaseAddress(next));
        const auto line=CVPixelBufferGetBytesPerRow(next);
        const int rows=qMin(image.height(),plan.size.height());
        const auto width=size_t(qMin(image.width(),plan.size.width()))*4;
        for (int y=0;y<rows;++y) memcpy(to+size_t(y)*line,image.constScanLine(y),width);
        CVPixelBufferUnlockBaseAddress(next,0);
        CVPixelBufferRelease(last);last=next;
        return show(last,us);
    }}
    bool sound(const QByteArray &samples) override {@autoreleasepool {
        const auto count=samples.size()/4;
        if (!audio || !count) return true;
        CMBlockBufferRef block=nullptr;CMSampleBufferRef buffer=nullptr;
        const bool made=CMBlockBufferCreateWithMemoryBlock(nullptr,nullptr,size_t(samples.size()),nullptr,nullptr,0,size_t(samples.size()),kCMBlockBufferAssureMemoryNowFlag,&block)==noErr &&
            CMBlockBufferReplaceDataBytes(samples.constData(),block,0,size_t(samples.size()))==noErr &&
            CMAudioSampleBufferCreateReadyWithPacketDescriptions(nullptr,block,pcm,count,CMTimeMake(heard,48000),nullptr,&buffer)==noErr;
        const bool heardIt=made && ready(audio) && [audio appendSampleBuffer:buffer];
        if (buffer) CFRelease(buffer);
        if (block) CFRelease(block);
        heard+=count;
        return heardIt || failed(@"Sound was refused");
    }}
    bool finish(qint64 us) override {@autoreleasepool {
        if (lastUs<0) {problem="It has no picture.";return false;}
        // The last picture once more, so that the video is as long as the recording.
        if (us-1000000/60>lastUs && !show(last,us-1000000/60)) return false;
        [video markAsFinished];[audio markAsFinished];
        [writer endSessionAtSourceTime:CMTimeMake(us*9/100,second)];
        dispatch_semaphore_t done=dispatch_semaphore_create(0);
        [writer finishWritingWithCompletionHandler:^{dispatch_semaphore_signal(done);}];
        dispatch_semaphore_wait(done,DISPATCH_TIME_FOREVER);
        return writer.status==AVAssetWriterStatusCompleted || failed(@"The file could not be completed");
    }}
};
}
std::unique_ptr<MovieFile> systemFile() {return std::make_unique<SystemFile>();}
}
