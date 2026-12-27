// "FluxDesk Camera" for the programs of a Mac: a camera extension, which macOS
// runs in a sandboxed process of its own. It has one camera with two streams.
// Programs take pictures from the first. FluxDesk, and nobody else, puts them
// into the second, and each one is passed on as it is. While nothing comes in,
// programs see a dark picture.
#import <CoreMediaIO/CMIOExtension.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#include "extension.h"
#include <os/log.h>

static NSString *const useProperty=@FLUX_CAMERA_USE,*const versionProperty=@FLUX_CAMERA_VERSION;
static const CMTime frameTime=CMTimeMake(1,FLUX_CAMERA_RATE);

@class FluxCameraDevice;
@interface FluxCameraStream : NSObject <CMIOExtensionStreamSource>
@property(nonatomic,weak) FluxCameraDevice *owner;
@property(nonatomic,strong) CMIOExtensionStream *stream;
@property(nonatomic,strong) CMIOExtensionStreamFormat *format;
@property(nonatomic) BOOL sink;
@property(atomic,strong) CMIOExtensionClient *client;   // Of the second stream: FluxDesk.
@end
@interface FluxCameraDevice : NSObject <CMIOExtensionDeviceSource>
@property(nonatomic,strong) CMIOExtensionDevice *device;
@property(nonatomic,strong) FluxCameraStream *output,*input;
- (BOOL)prepare:(NSError **)error;
- (BOOL)used;
- (void)outputStarted:(BOOL)on;
- (void)inputStarted:(CMIOExtensionClient *)client;
- (void)inputStopped;
@end
@interface FluxCameraProvider : NSObject <CMIOExtensionProviderSource>
@property(nonatomic,strong) CMIOExtensionProvider *provider;
@property(nonatomic,strong) FluxCameraDevice *camera;
- (instancetype)initWithQueue:(dispatch_queue_t)queue;
@end

@implementation FluxCameraStream
- (NSArray<CMIOExtensionStreamFormat *> *)formats {return @[self.format];}
- (NSSet<CMIOExtensionProperty> *)availableProperties {
    if (self.sink) return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex,CMIOExtensionPropertyStreamFrameDuration,
        CMIOExtensionPropertyStreamSinkBufferQueueSize,CMIOExtensionPropertyStreamSinkBuffersRequiredForStartup,nil];
    return [NSSet setWithObjects:CMIOExtensionPropertyStreamActiveFormatIndex,CMIOExtensionPropertyStreamFrameDuration,useProperty,versionProperty,nil];
}
- (CMIOExtensionStreamProperties *)streamPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)wanted error:(NSError **)error {
    auto *values=[CMIOExtensionStreamProperties streamPropertiesWithDictionary:@{}];
    if ([wanted containsObject:CMIOExtensionPropertyStreamActiveFormatIndex]) values.activeFormatIndex=@0;
    if ([wanted containsObject:CMIOExtensionPropertyStreamFrameDuration])
        values.frameDuration=CFBridgingRelease(CMTimeCopyAsDictionary(frameTime,kCFAllocatorDefault));
    if ([wanted containsObject:CMIOExtensionPropertyStreamSinkBufferQueueSize]) values.sinkBufferQueueSize=@4;
    if ([wanted containsObject:CMIOExtensionPropertyStreamSinkBuffersRequiredForStartup]) values.sinkBuffersRequiredForStartup=@1;
    // Text, because numbers of one's own reach other processes only since macOS 14.
    if ([wanted containsObject:useProperty])
        [values setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:self.owner.used?@"1":@"0"] forProperty:useProperty];
    if ([wanted containsObject:versionProperty])
        [values setPropertyState:[CMIOExtensionPropertyState propertyStateWithValue:@FLUX_CAMERA_PROTOCOL] forProperty:versionProperty];
    return values;
}
- (BOOL)setStreamProperties:(CMIOExtensionStreamProperties *)properties error:(NSError **)error {return YES;}
- (BOOL)authorizedToStartStreamForClient:(CMIOExtensionClient *)client {
    if (!self.sink) return YES;   // macOS asked the person whether that program may use cameras.
    if (![client.signingID isEqualToString:@FLUX_CAMERA_FEEDER]) return NO;
    self.client=client;
    return YES;
}
- (BOOL)startStreamAndReturnError:(NSError **)error {
    if (self.sink) [self.owner inputStarted:self.client];
    else [self.owner outputStarted:YES];
    return YES;
}
- (BOOL)stopStreamAndReturnError:(NSError **)error {
    if (self.sink) [self.owner inputStopped];
    else [self.owner outputStarted:NO];
    return YES;
}
@end

@implementation FluxCameraDevice {
    dispatch_queue_t _queue;
    dispatch_source_t _timer;
    CMVideoFormatDescriptionRef _format;
    CVPixelBufferRef _dark;
    int _users;             // Programs that take pictures.
    NSUInteger _feeding;    // Which turn of FluxDesk's stream, 0 without one.
    NSUInteger _turns;
    uint64_t _lastPicture;
}
- (instancetype)init {
    if (!(self=[super init])) return nil;
    _queue=dispatch_queue_create("camera",dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,QOS_CLASS_USER_INTERACTIVE,0));
    CMVideoFormatDescriptionCreate(kCFAllocatorDefault,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,FLUX_CAMERA_WIDTH,FLUX_CAMERA_HEIGHT,nullptr,&_format);
    NSDictionary *surface=@{(id)kCVPixelBufferIOSurfacePropertiesKey:@{}};
    CVPixelBufferCreate(kCFAllocatorDefault,FLUX_CAMERA_WIDTH,FLUX_CAMERA_HEIGHT,kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                        (__bridge CFDictionaryRef)surface,&_dark);
    if (_dark && !CVPixelBufferLockBaseAddress(_dark,0)) {
        const int values[]{30,128};
        for (size_t plane=0;plane<2;++plane)
            memset(CVPixelBufferGetBaseAddressOfPlane(_dark,plane),values[plane],CVPixelBufferGetBytesPerRowOfPlane(_dark,plane)*CVPixelBufferGetHeightOfPlane(_dark,plane));
        CVPixelBufferUnlockBaseAddress(_dark,0);
    }
    self.device=[CMIOExtensionDevice deviceWithLocalizedName:@FLUX_CAMERA_NAME deviceID:[[NSUUID alloc] initWithUUIDString:@FLUX_CAMERA_DEVICE]
                                              legacyDeviceID:nil source:self];
    return self;
}
- (void)dealloc {
    if (_timer) dispatch_source_cancel(_timer);
    if (_dark) CVPixelBufferRelease(_dark);
    if (_format) CFRelease(_format);
}
- (BOOL)prepare:(NSError **)error {
    if (!_format || !_dark) return NO;
    auto make=[&](NSString *name,NSString *uuid,CMIOExtensionStreamDirection direction) {
        auto *source=[FluxCameraStream new];
        source.owner=self;
        source.sink=direction==CMIOExtensionStreamDirectionSink;
        source.format=[CMIOExtensionStreamFormat streamFormatWithFormatDescription:self->_format maxFrameDuration:frameTime minFrameDuration:frameTime
                                                              validFrameDurations:nil];
        source.stream=[CMIOExtensionStream streamWithLocalizedName:name streamID:[[NSUUID alloc] initWithUUIDString:uuid] direction:direction
                                                         clockType:CMIOExtensionStreamClockTypeHostTime source:source];
        return source;
    };
    // Programs use the first stream of a camera and ignore the others.
    self.output=make(@FLUX_CAMERA_NAME,@FLUX_CAMERA_OUTPUT,CMIOExtensionStreamDirectionSource);
    self.input=make(@FLUX_CAMERA_NAME " feed",@FLUX_CAMERA_INPUT,CMIOExtensionStreamDirectionSink);
    return [self.device addStream:self.output.stream error:error] && [self.device addStream:self.input.stream error:error];
}
- (NSSet<CMIOExtensionProperty> *)availableProperties {
    return [NSSet setWithObjects:CMIOExtensionPropertyDeviceTransportType,CMIOExtensionPropertyDeviceModel,nil];
}
- (CMIOExtensionDeviceProperties *)devicePropertiesForProperties:(NSSet<CMIOExtensionProperty> *)wanted error:(NSError **)error {
    auto *values=[CMIOExtensionDeviceProperties devicePropertiesWithDictionary:@{}];
    if ([wanted containsObject:CMIOExtensionPropertyDeviceTransportType]) values.transportType=@('virt');
    if ([wanted containsObject:CMIOExtensionPropertyDeviceModel]) values.model=@FLUX_CAMERA_NAME;
    return values;
}
- (BOOL)setDeviceProperties:(CMIOExtensionDeviceProperties *)properties error:(NSError **)error {return YES;}
- (BOOL)used {
    __block BOOL result=NO;
    dispatch_sync(_queue,^{result=self->_users>0;});
    return result;
}
- (void)outputStarted:(BOOL)on {
    dispatch_sync(_queue,^{
        const int before=self->_users;
        self->_users=MAX(0,before+(on?1:-1));
        if ((before>0)==(self->_users>0)) return;
        if (self->_users) [self keepDark];
        else if (self->_timer) {dispatch_source_cancel(self->_timer);self->_timer=nil;}
        auto *state=[CMIOExtensionPropertyState propertyStateWithValue:self->_users?@"1":@"0"];
        [self.output.stream notifyPropertiesChanged:@{useProperty:state}];
    });
}
// On the queue. A dark picture now and then, unless FluxDesk sends some.
- (void)keepDark {
    _lastPicture=0;
    _timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,_queue);
    dispatch_source_set_timer(_timer,DISPATCH_TIME_NOW,NSEC_PER_SEC/10,NSEC_PER_MSEC*10);
    __weak auto weak=self;
    dispatch_source_set_event_handler(_timer,^{
        FluxCameraDevice *me=weak;
        const auto now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (!me || now-me->_lastPicture<NSEC_PER_SEC) return;
        CMSampleTimingInfo timing{frameTime,CMTimeMake(int64_t(now),NSEC_PER_SEC),kCMTimeInvalid};
        CMSampleBufferRef sample=nullptr;
        if (CMSampleBufferCreateForImageBuffer(kCFAllocatorDefault,me->_dark,true,nullptr,nullptr,me->_format,&timing,&sample)) return;
        [me.output.stream sendSampleBuffer:sample discontinuity:CMIOExtensionStreamDiscontinuityFlagNone hostTimeInNanoseconds:now];
        CFRelease(sample);
    });
    dispatch_resume(_timer);
}
- (void)inputStarted:(CMIOExtensionClient *)client {
    if (!client) return;
    __block NSUInteger turn=0;
    dispatch_sync(_queue,^{turn=self->_feeding=++self->_turns;});
    [self take:client turn:turn];
}
- (void)inputStopped {
    dispatch_sync(_queue,^{self->_feeding=0;self->_lastPicture=0;});
}
- (void)take:(CMIOExtensionClient *)client turn:(NSUInteger)turn {
    __weak auto weak=self;
    [self.input.stream consumeSampleBufferFromClient:client completionHandler:^(CMSampleBufferRef sample,uint64_t number,
            CMIOExtensionStreamDiscontinuityFlags discontinuity,BOOL,NSError *error){
        FluxCameraDevice *me=weak;
        if (!me) return;
        __block BOOL again=NO;
        const auto now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (sample) CFRetain(sample);
        dispatch_sync(me->_queue,^{
            again=me->_feeding==turn;
            if (!sample || !again) return;
            if (me->_users) {
                me->_lastPicture=now;
                [me.output.stream sendSampleBuffer:sample discontinuity:discontinuity hostTimeInNanoseconds:now];
            }
            [me.input.stream notifyScheduledOutputChanged:[CMIOExtensionScheduledOutput scheduledOutputWithSequenceNumber:number hostTimeInNanoseconds:now]];
        });
        if (sample) CFRelease(sample);
        if (!again) return;
        if (sample) return [me take:client turn:turn];
        // Nothing there, or an error that may pass. Never spin.
        if (error) os_log_debug(OS_LOG_DEFAULT,"No picture from the app: %{public}@",error.localizedDescription);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_MSEC*10),me->_queue,^{
            // Outside of the queue, which the answer waits for.
            dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE,0),^{[me take:client turn:turn];});
        });
    }];
}
@end

@implementation FluxCameraProvider
- (instancetype)initWithQueue:(dispatch_queue_t)queue {
    if (!(self=[super init])) return nil;
    self.provider=[CMIOExtensionProvider providerWithSource:self clientQueue:queue];
    self.camera=[FluxCameraDevice new];
    NSError *error=nil;
    if (![self.camera prepare:&error] || ![self.provider addDevice:self.camera.device error:&error]) {
        os_log_error(OS_LOG_DEFAULT,"The camera cannot be made: %{public}@",error.localizedDescription);
        return nil;
    }
    return self;
}
- (BOOL)connectClient:(CMIOExtensionClient *)client error:(NSError **)error {return YES;}
- (void)disconnectClient:(CMIOExtensionClient *)client {}
- (NSSet<CMIOExtensionProperty> *)availableProperties {return [NSSet setWithObject:CMIOExtensionPropertyProviderManufacturer];}
- (CMIOExtensionProviderProperties *)providerPropertiesForProperties:(NSSet<CMIOExtensionProperty> *)wanted error:(NSError **)error {
    auto *values=[CMIOExtensionProviderProperties providerPropertiesWithDictionary:@{}];
    if ([wanted containsObject:CMIOExtensionPropertyProviderManufacturer]) values.manufacturer=@FLUX_CAMERA_MAKER;
    return values;
}
- (BOOL)setProviderProperties:(CMIOExtensionProviderProperties *)properties error:(NSError **)error {return YES;}
@end

#ifndef FLUX_CAMERA_TEST
int main() {
    @autoreleasepool {
        auto *source=[[FluxCameraProvider alloc] initWithQueue:nil];
        if (!source) return 1;
        [CMIOExtensionProvider startServiceWithProvider:source.provider];
        CFRunLoopRun();
    }
    return 0;
}
#endif
