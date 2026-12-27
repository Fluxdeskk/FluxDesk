// The camera extension of the Mac app, inside this process: its properties, who
// may feed it, and that it tells when a program uses the camera. macOS starts
// the real one only from a signed app that someone allowed, so pictures through
// the system are not part of this.
#define FLUX_CAMERA_TEST
#include "../packaging/camera/extension.mm"
#include <cstdio>

static int failed=0;
static void check(bool ok,const char *why) {if (!ok) {fprintf(stderr,"%s\n",why);++failed;}}
int main() {
    @autoreleasepool {
        auto *provider=[[FluxCameraProvider alloc] initWithQueue:nil];
        check(provider,"no provider");
        if (!provider) return 1;
        FluxCameraDevice *camera=provider.camera;
        check([camera.device.localizedName isEqualToString:@FLUX_CAMERA_NAME],"another name");
        check([camera.device.deviceID.UUIDString caseInsensitiveCompare:@FLUX_CAMERA_DEVICE]==NSOrderedSame,"another device");
        check(camera.device.streams.count==2 && camera.device.streams[0]==camera.output.stream && camera.device.streams[1]==camera.input.stream,
              "the streams are in another order than the app expects");
        check(camera.output.stream.direction==CMIOExtensionStreamDirectionSource && camera.input.stream.direction==CMIOExtensionStreamDirectionSink,"directions");
        const auto size=CMVideoFormatDescriptionGetDimensions(camera.output.formats.firstObject.formatDescription);
        check(camera.output.formats.count==1 && size.width==FLUX_CAMERA_WIDTH && size.height==FLUX_CAMERA_HEIGHT,"another size");
        NSError *error=nil;
        const auto text=[&](NSString *what)->NSString * {
            auto *values=[camera.output streamPropertiesForProperties:[NSSet setWithObject:what] error:&error];
            return (NSString *)values.propertiesDictionary[what].value;
        };
        for (NSString *what in @[@FLUX_CAMERA_USE,@FLUX_CAMERA_VERSION]) check([camera.output.availableProperties containsObject:what],"a property is not offered");
        check([text(@FLUX_CAMERA_VERSION) isEqualToString:@FLUX_CAMERA_PROTOCOL],"no version");
        check([text(@FLUX_CAMERA_USE) isEqualToString:@"0"],"in use at the start");
        check([camera.output startStreamAndReturnError:&error] && [camera.output startStreamAndReturnError:&error],"no start");
        check([text(@FLUX_CAMERA_USE) isEqualToString:@"1"],"use is not told");
        // Dark pictures flow by themselves for a moment.
        [NSThread sleepForTimeInterval:.4];
        check([camera.output stopStreamAndReturnError:&error] && [text(@FLUX_CAMERA_USE) isEqualToString:@"1"],"one of two programs ended the use");
        check([camera.output stopStreamAndReturnError:&error] && [text(@FLUX_CAMERA_USE) isEqualToString:@"0"],"the end of use is not told");
        check([camera.output stopStreamAndReturnError:&error] && [text(@FLUX_CAMERA_USE) isEqualToString:@"0"],"counted below nothing");
        auto *sink=[camera.input streamPropertiesForProperties:camera.input.availableProperties error:&error];
        check(sink.sinkBufferQueueSize.intValue==4 && sink.sinkBuffersRequiredForStartup.intValue==1,"queue of the feed");
        auto *device=[camera devicePropertiesForProperties:camera.availableProperties error:&error];
        check(device.model.length>0 && device.transportType!=nil,"device properties");
        auto *maker=[provider providerPropertiesForProperties:provider.availableProperties error:&error];
        check([maker.manufacturer isEqualToString:@FLUX_CAMERA_MAKER],"maker");
    }
    if (!failed) puts("The camera extension answers as the app expects.");
    return failed?1:0;
}
