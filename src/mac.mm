#import <IOKit/pwr_mgt/IOPMLib.h>
#import <Cocoa/Cocoa.h>
#import <AVFoundation/AVFoundation.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <CoreMedia/CoreMedia.h>
#import <ApplicationServices/ApplicationServices.h>
#import <ServiceManagement/ServiceManagement.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDParameter.h>
#include <IOKit/hidsystem/IOHIDShared.h>
#include "rescue.h"
#include "startup.h"
#include "model.h"
#include "arrange.h"
#include "virtualscreen.h"
#include "macprivacy.h"
#include "macpen.h"
#include "macclicks.h"
#include "machdr.h"
#include "stillness.h"
#include "log.h"
#include <QGuiApplication>
#include <QThread>
#include <QSet>
#include <QPointer>
#include <QScopeGuard>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <cmath>
#include <dlfcn.h>
#include <utility>

// CoreGraphics exposes these classes at runtime on some macOS releases,
// without a public SDK contract. Bind dynamically and fail closed.
@interface FluxDisplayDescriptor : NSObject
@property(nonatomic,strong) id queue;
@property(nonatomic,copy) NSString *name;
@property(nonatomic) unsigned int maxPixelsWide,maxPixelsHigh,vendorID,productID,serialNum,serialNumber;
@property(nonatomic) CGSize sizeInMillimeters;
@end
@interface FluxDisplaySettings : NSObject
@property(nonatomic,strong) NSArray *modes;
@property(nonatomic) unsigned int hiDPI;
@end
@interface FluxDisplayMode : NSObject
-(instancetype)initWithWidth:(unsigned int)width height:(unsigned int)height refreshRate:(double)hz;
@end
@interface FluxVirtualDisplay : NSObject
-(instancetype)initWithDescriptor:(FluxDisplayDescriptor *)descriptor;
-(BOOL)applySettings:(FluxDisplaySettings *)settings;
@property(nonatomic,readonly) CGDirectDisplayID displayID;
@end

// Opening at sign-in is in macstart.mm.
namespace flux::Startup {
bool openWindows(const QString &target) {
    // Only validated host[:port] values from Computers are passed here.
    NSString *url=[@"rdp://full%20address=s:" stringByAppendingString:target.toNSString()];
    NSURL *address=[NSURL URLWithString:url];
    return address && [[NSWorkspace sharedWorkspace] openURL:address];
}
}

namespace {
struct Mailbox {
    std::mutex lock;
    std::condition_variable ready;
    CVPixelBufferRef latest = nullptr;
    bool failed = false;
    std::atomic<qint64> heard = flux::micros(); // When macOS last reported, with a picture or without.
    CGDirectDisplayID display = 0; // For the log.
    flux::Sound sound;
    ~Mailbox() { if (latest) CVPixelBufferRelease(latest); }
};
// An NSError for the log.
QString nsError(NSError *error) {
    if (!error) return "no reason given";
    return QString("%1 (%2 %3)").arg(QString::fromNSString(error.localizedDescription),QString::fromNSString(error.domain)).arg(qint64(error.code));
}
void audioSample(CMSampleBufferRef sample,const flux::Sound &send) {
    auto fmt=CMSampleBufferGetFormatDescription(sample);
    auto asbd=fmt ? CMAudioFormatDescriptionGetStreamBasicDescription(fmt) : nullptr;
    if (!asbd || asbd->mChannelsPerFrame!=2 || asbd->mSampleRate!=48000 ||
        !(asbd->mFormatFlags & kAudioFormatFlagIsFloat) || asbd->mBitsPerChannel!=32) return;
    struct { AudioBufferList list; AudioBuffer second; } storage{};
    CMBlockBufferRef retained=nullptr;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample,nullptr,&storage.list,sizeof(storage),
            nullptr,nullptr,0,&retained)!=noErr) return;
    auto frames=CMSampleBufferGetNumSamples(sample);
    auto &list=storage.list;
    bool split=list.mNumberBuffers==2;
    if (frames>0 && frames<=16384 && list.mNumberBuffers>=1 &&
        list.mBuffers[0].mDataByteSize>=frames*(split?4:8) && (!split || list.mBuffers[1].mDataByteSize>=frames*4)) {
        QByteArray pcm(frames*4,Qt::Uninitialized);
        auto out=reinterpret_cast<int16_t *>(pcm.data());
        for (int i=0;i<frames*2;++i) {
            auto f=static_cast<const float *>(list.mBuffers[split ? (i&1) : 0].mData)[split ? i/2 : i];
            out[i]=int16_t(std::clamp(f,-1.f,1.f)*32767.f);
        }
        send(std::move(pcm));
    }
    if (retained) CFRelease(retained);
}
}
@interface FluxOutput : NSObject<SCStreamOutput,SCStreamDelegate> {
@public
    std::shared_ptr<Mailbox> box;
}
@end
@implementation FluxOutput
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    qCWarning(flux::lcCapture).noquote()<<QString("macOS stopped the capture of display %1: %2.").arg(box->display).arg(nsError(error));
    std::lock_guard guard(box->lock);
    box->failed=true; box->ready.notify_one();
}
- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sample ofType:(SCStreamOutputType)type {
    if (!CMSampleBufferIsValid(sample)) return;
    if (type==SCStreamOutputTypeScreen) box->heard=flux::micros();
    if (type==SCStreamOutputTypeAudio) {
        std::lock_guard guard(box->lock);
        if (box->sound) audioSample(sample,box->sound);
        return;
    }
    auto pixel=CMSampleBufferGetImageBuffer(sample);
    if (!pixel) return;
    std::lock_guard guard(box->lock);
    if (box->latest) CVPixelBufferRelease(box->latest);
    box->latest=CVPixelBufferRetain(pixel);
    box->ready.notify_one();
}
@end

namespace flux {
int layoutKey(int code,bool idle); // macfocus.mm
namespace {
// A Mac without a monitor shows a placeholder display, whose vendor and model
// spell "unkn" and "virt". macOS removes it as soon as any other display
// arrives, a virtual one too, and brings it back under a new number when the
// last one goes. FluxDesk puts a display of the same size in its place before
// it adds a virtual screen, so that what is shared stays where it was.
bool placeholder(CGDirectDisplayID id) {
    return CGDisplayVendorNumber(id)==0x756E6B6Eu && CGDisplayModelNumber(id)==0x76697274u;
}
// CGDisplayIsActive() goes on with yes for a display that macOS removed.
bool listed(CGDirectDisplayID id) {
    CGDirectDisplayID ids[32];uint32_t count=0;
    CGGetActiveDisplayList(32,ids,&count);
    return id!=kCGNullDirectDisplay && std::find(ids,ids+count,id)!=ids+count;
}
// While layouts change, a capture that loses its display waits for it.
std::atomic<int> changes{0},recovering{0};
std::atomic<int> leavingScreens{0}; // Virtual screens whose windows still go home.
std::atomic<qint64> calmAfter{0};
void calm(int ms) {
    const auto until=micros()+ms*1000LL;
    auto now=calmAfter.load();
    while (now<until && !calmAfter.compare_exchange_weak(now,until)) {}
}
struct StandIn {
    FluxVirtualDisplay *__strong monitor=nil;
    CGDirectDisplayID id=kCGNullDirectDisplay;
    ~StandIn() {
        if (!id) return;
        @autoreleasepool {monitor=nil;}
        // macOS brings its placeholder back.
        calm(5000);
        qCInfo(lcCapture).noquote()<<QString("Removed display %1, which stood in for the placeholder display of macOS.").arg(id);
    }
};
struct Headless {
    std::mutex lock;
    QString id,hardwareId; // The placeholder as FluxDesk first saw it.
    std::weak_ptr<StandIn> standIn;
};
Headless &headless() {static Headless state;return state;}
// Shared displays and virtual screens keep the stand-in. It stays a few
// seconds after the last of them, for a capture that starts again.
std::shared_ptr<void> holdStandIn(std::shared_ptr<StandIn> standIn) {
    auto *raw=standIn.get();
    return {raw,[standIn=std::move(standIn)](void *) mutable {
        const std::shared_ptr<StandIn> keep=std::move(standIn);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,int64_t(3*NSEC_PER_SEC)),
                       dispatch_get_global_queue(QOS_CLASS_UTILITY,0),^{(void)keep;});
    }};
}
NSArray<SCWindow *> *among(NSArray<SCWindow *> *windows,const std::vector<uint32_t> &hidden) {
    NSMutableArray<SCWindow *> *found=[NSMutableArray array];
    for (SCWindow *window in windows)
        if (std::find(hidden.begin(),hidden.end(),window.windowID)!=hidden.end()) [found addObject:window];
    return found;
}
class Desktop final : public Capture, public DeepSwitch {
    std::shared_ptr<Mailbox> box=std::make_shared<Mailbox>();
    SCStream *__strong stream=nil;
    FluxOutput *__strong output=nil;
    dispatch_queue_t queue;
    CVPixelBufferRef current=nullptr;
    std::unique_ptr<MacDeep> hdr;
    std::shared_ptr<HiddenWindows::Capture> hiding=std::make_shared<HiddenWindows::Capture>();
    // The privacy cover stays out of the picture, also windows of it that
    // come later. It goes dark only once every capture has them out.
    void follow(CGDirectDisplayID identifier,quint64 version) {
        hiding->applied=version;
        auto filters=dispatch_queue_create("fluxdesk.hidden",DISPATCH_QUEUE_SERIAL);
        std::weak_ptr<HiddenWindows::Capture> weak=hiding;
        SCStream *target=stream;
        hiding->refresh=[filters,weak,target,identifier]{
            dispatch_async(filters,^{
                // A new window can take a moment to be listed.
                for (int attempt=0;attempt<20;++attempt) {
                    if (attempt) [NSThread sleepForTimeInterval:.1];
                    const auto list=HiddenWindows::now();
                    if (auto mine=weak.lock();!mine || mine->applied>=list.version) return;
                    auto done=dispatch_semaphore_create(0);
                    __block SCContentFilter *next=nil;
                    [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:NO
                        completionHandler:^(SCShareableContent *content,NSError *) {
                            // A window that cannot be found cannot be left out either.
                            NSArray<SCWindow *> *skip=among(content.windows,list.windows);
                            for (SCDisplay *display in content.displays) if (display.displayID==identifier && skip.count==list.windows.size())
                                next=[[SCContentFilter alloc] initWithDisplay:display excludingWindows:skip];
                            dispatch_semaphore_signal(done);
                        }];
                    if (dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,5*NSEC_PER_SEC))) return;
                    if (!next) continue;
                    __block bool ok=false;
                    [target updateContentFilter:next completionHandler:^(NSError *error){
                        if (error) qCWarning(lcCapture).noquote()<<QString("Could not keep the privacy cover out of the capture of display %1: %2.")
                            .arg(identifier).arg(nsError(error));
                        ok=!error;dispatch_semaphore_signal(done);
                    }];
                    if (dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,5*NSEC_PER_SEC)) || !ok) return;
                    if (auto mine=weak.lock()) mine->applied=std::max<quint64>(mine->applied,list.version);
                    return;
                }
            });
        };
        HiddenWindows::follow(hiding);
    }
    // What was asked for. The display of macOS behind it may change, see
    // macDisplay(), and then the capture moves over.
    const QString logical;
    const QRect area;
    const QSize size;
    const int rate;
    Sound sound;
    std::shared_ptr<void> standIn;
    qint64 lostAt=0,changedAt=0,nextTry=0,nextLook=0;
    SCStreamConfiguration *config=nil;
    bool pointer=true;
    void open(CGDirectDisplayID identifier,bool again) {
        @autoreleasepool {
            // Waiting for a display that is coming back is no reason for a warning.
            auto trouble=[again](const QString &text){
                if (again) qCDebug(lcCapture).noquote()<<text;
                else qCWarning(lcCapture).noquote()<<text;
            };
            box=std::make_shared<Mailbox>();
            box->sound=sound;
            hiding=std::make_shared<HiddenWindows::Capture>();
            const auto hidden=HiddenWindows::now();
            auto found=dispatch_semaphore_create(0);
            __block SCDisplay *selected=nil;
            __block NSArray<SCWindow *> *skipped=@[];
            __block NSError *listing=nil;
            box->display=identifier;
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:hidden.windows.empty()
                completionHandler:^(SCShareableContent *content,NSError *error) {
                    listing=error;
                    for (SCDisplay *display in content.displays)
                        if (display.displayID==identifier) selected=display;
                    skipped=among(content.windows,hidden.windows);
                    dispatch_semaphore_signal(found);
                }];
            const bool late=dispatch_semaphore_wait(found,dispatch_time(DISPATCH_TIME_NOW,8*NSEC_PER_SEC))!=0;
            if (late || !selected) {
                trouble(QString("ScreenCaptureKit did not offer display %1: %2.").arg(identifier)
                    .arg(late?QString("no answer within 8 s"):listing?nsError(listing):QString("it is not among the displays it lists")));
                throw std::runtime_error("Screen unavailable. Check Screen Recording permission.");
            }
            SCContentFilter *filter=[[SCContentFilter alloc] initWithDisplay:selected excludingWindows:skipped];
            view=filter;
            config=[SCStreamConfiguration new];
            config.width=size.width(); config.height=size.height();
            config.pixelFormat=kCVPixelFormatType_32BGRA;
            config.minimumFrameInterval=CMTimeMake(1,rate);
            config.showsCursor=pointer; config.queueDepth=3;
            config.capturesAudio=bool(box->sound); config.sampleRate=48000; config.channelCount=2;
            config.excludesCurrentProcessAudio=YES;
            output=[FluxOutput new]; output->box=box;
            stream=[[SCStream alloc] initWithFilter:filter configuration:config delegate:output];
            queue=dispatch_queue_create("fluxdesk.frame",DISPATCH_QUEUE_SERIAL);
            SCStream *running=stream;
            hdr=std::make_unique<MacDeep>(config,[running,identifier](SCStreamConfiguration *next,std::function<void(bool)> done){
                [running updateConfiguration:next completionHandler:^(NSError *error){
                    if (error) qCWarning(lcCapture).noquote()<<QString("ScreenCaptureKit did not switch the colors of display %1 between HDR "
                                                                         "and ordinary: %2.").arg(identifier).arg(nsError(error));
                    done(!error);
                }];
            },edrHeadroom(identifier));
            NSError *error=nil;
            if (![stream addStreamOutput:output type:SCStreamOutputTypeScreen sampleHandlerQueue:queue error:&error] ||
                (box->sound && ![stream addStreamOutput:output type:SCStreamOutputTypeAudio sampleHandlerQueue:queue error:&error])) {
                trouble(QString("ScreenCaptureKit gave no output for display %1: %2.").arg(identifier).arg(nsError(error)));
                throw std::runtime_error("ScreenCaptureKit output is unavailable.");
            }
            auto started=dispatch_semaphore_create(0);
            __block bool ok=false;
            __block NSError *refusal=nil;
            [stream startCaptureWithCompletionHandler:^(NSError *err){ ok=!err; refusal=err; dispatch_semaphore_signal(started); }];
            const bool slow=dispatch_semaphore_wait(started,dispatch_time(DISPATCH_TIME_NOW,8*NSEC_PER_SEC))!=0;
            if (slow || !ok) {
                trouble(QString("ScreenCaptureKit did not start capturing display %1: %2.").arg(identifier)
                    .arg(slow?QString("no answer within 8 s"):nsError(refusal)));
                close(); // It may still start, and has nobody to give its sound to.
                throw std::runtime_error("Could not start ScreenCaptureKit.");
            }
            qCInfo(lcCapture).noquote()<<QString("Capturing display %1 (%2x%3) with ScreenCaptureKit at up to %4 fps%5%6.").arg(identifier)
                .arg(size.width()).arg(size.height()).arg(rate).arg(box->sound?", with its sound":"")
                .arg(QString::number(identifier)==logical?QString():QString(", in place of display %1").arg(logical));
            follow(identifier,skipped.count==hidden.windows.size()?hidden.version:0);
        }
    }
    void close() {
        release();
        { std::lock_guard guard(box->lock); box->sound={}; }
        [stream stopCaptureWithCompletionHandler:^(NSError *){}];
    }
    // macOS ends the capture when its display goes, also for the moment in
    // which a Mac without a monitor swaps its placeholder for a stand-in. A
    // display that comes back under the same id at the same size goes on.
    // Virtual screens may move over when one before them goes, and clicks
    // follow them, see Link::followScreens().
    bool recover(int timeout) {
        const auto now=micros();
        if (!lostAt) {lostAt=now;++recovering;}
        if (changingVirtualScreen()) changedAt=now;
        if (!changedAt || now-qMax(lostAt,changedAt)>8000000) {
            if (changedAt) qCWarning(lcCapture).noquote()<<QString("Display %1 did not come back within 8 s after the displays of this Mac "
                                                                   "changed.").arg(logical);
            throw std::runtime_error("macOS ended screen capture.");
        }
        if (now>=nextTry) {
            nextTry=now+250000;
            std::shared_ptr<void> hold;
            const auto id=macDisplay(logical,&hold);
            const auto r=CGDisplayBounds(id);
            if (listed(id) && CGDisplayMirrorsDisplay(id)==kCGNullDirectDisplay &&
                QSize(int(r.size.width),int(r.size.height))==area.size()) {
                close();
                try {
                    open(id,true);
                    standIn=std::move(hold);
                    qCInfo(lcCapture).noquote()<<QString("Display %1 is back after %2.").arg(logical).arg(Log::duration((now-lostAt)/1000));
                    --recovering;
                    lostAt=changedAt=nextTry=0;
                    return false;
                } catch (const std::exception &) {}
            }
        }
        QThread::msleep(qBound(5,timeout,45));
        return false;
    }
    // A capture can go silent without an error, and the picture would stand
    // still for good. See Stillness for how that is told from a quiet display.
    void revive() {
        const auto now=micros();
        const qint64 heard=box->heard;
        const auto step=stillness.next(now,heard);
        if (step==Stillness::Step::Nothing) return;
        const auto id=box->display;
        if (CGDisplayIsAsleep(id) || !listed(id)) return;
        if (step==Stillness::Step::Look) {look();return;}
        qCWarning(lcCapture).noquote()<<QString("macOS sent nothing of display %1 for %2, not even when asked. Its capture starts again.")
            .arg(id).arg(Log::duration((now-heard)/1000));
        close();
        try {open(id,true);}
        catch (const std::exception &e) {qCWarning(lcCapture).noquote()<<"It did not start:"<<e.what();}
        box->heard=micros();
    }
    // A small picture of the display, which nobody looks at. Before macOS 14
    // there is no way to ask for one, so the capture starts again there.
    void look() {
        if (@available(macOS 14.0,*)) {
            auto small=[SCStreamConfiguration new];
            small.width=64;small.height=36;small.showsCursor=NO;
            [SCScreenshotManager captureSampleBufferWithFilter:view configuration:small completionHandler:^(CMSampleBufferRef,NSError *error) {
                if (error) qCDebug(lcCapture).noquote()<<"No picture of the quiet display:"<<nsError(error);
            }];
        }
    }
    SCContentFilter *view=nil;
    Stillness stillness;
public:
    Desktop(const Display &d,int fps,Sound s):logical(d.id),area(d.bounds),size(d.pixels),rate(fps),sound(std::move(s)) {
        const auto identifier=macDisplay(d.id,&standIn);
        if (!identifier) {
            qCWarning(lcCapture).noquote()<<"There is no display"<<d.id<<"on this Mac.";
            throw std::runtime_error("Screen unavailable. The displays of this Mac changed.");
        }
        open(identifier,false);
    }
    ~Desktop() override {
        close();
        if (lostAt) --recovering;
    }
    bool acquire(int timeout) override {
        release();
        if (lostAt) return recover(timeout);
        if (changingVirtualScreen() && micros()>=nextLook) {
            // In case macOS goes on with the placeholder's stream unseen.
            nextLook=micros()+250000;
            if (const auto now=macDisplay(logical);now && now!=box->display) {
                qCInfo(lcCapture).noquote()<<QString("Display %1 is display %2 of macOS now, not %3.").arg(logical).arg(now).arg(box->display);
                return recover(timeout);
            }
        }
        std::unique_lock guard(box->lock);
        box->ready.wait_for(guard,std::chrono::milliseconds(timeout),[&]{return box->latest || box->failed;});
        if (box->failed) {guard.unlock();return recover(timeout);}
        if (!box->latest) {guard.unlock();revive();return false;}
        current=std::exchange(box->latest,nullptr);
        stillness.picture(micros());
        if (CVPixelBufferLockBaseAddress(current,kCVPixelBufferLock_ReadOnly)!=kCVReturnSuccess) {
            CVPixelBufferRelease(current);current=nullptr;return false;
        }
        if (hdr->stale(current)) {release();return false;}
        return true;
    }
    bool wantDeep(bool on) override {return hdr->want(on,current);}
    void showPointer(bool on) override {
        if (on==pointer) return;
        pointer=on;config.showsCursor=on;
        [stream updateConfiguration:config completionHandler:^(NSError *error){
            if (error) qCWarning(lcCapture).noquote()<<"ScreenCaptureKit did not"<<(on?"add":"leave out")<<"the pointer:"<<nsError(error)+".";
        }];
    }
    void *deepTexture() override {return MacDeep::deep(current) ? current : nullptr;}
    float white() const override {return hdr->white();}
    QImage pixels() override {
        if (MacDeep::deep(current)) return MacDeep::ordinary(current);
        return QImage(static_cast<uchar *>(CVPixelBufferGetBaseAddress(current)),int(CVPixelBufferGetWidth(current)),
                      int(CVPixelBufferGetHeight(current)),CVPixelBufferGetBytesPerRow(current),QImage::Format_RGB32);
    }
    void release() override {
        if (current) {
            CVPixelBufferUnlockBaseAddress(current,kCVPixelBufferLock_ReadOnly);
            CVPixelBufferRelease(current);current=nullptr;
        }
    }
};
QSet<int> keys,buttons;
int code(int k) {
    // The layout here decides where a character is. The table is for an ANSI
    // keyboard, and for layouts without Latin letters.
    if (!(k&keypadFlag) && k>0x20 && k<0x10000) if (const int own=layoutKey(k,keys.isEmpty());own>=0) return own;
    static constexpr int letters[]={0,11,8,2,14,3,5,4,34,38,40,37,46,45,31,35,12,15,1,17,32,9,13,7,16,6};
    static constexpr int digits[]={29,18,19,20,21,23,22,26,28,25};
    static constexpr int fn[]={122,120,99,118,96,97,98,100,101,109,103,111,105,107,113,106,64,79,80,90};
    if (k&keypadFlag) {
        static constexpr int pad[]={82,83,84,85,86,87,88,89,91,92};
        k&=~keypadFlag;
        if (k>=Qt::Key_0 && k<=Qt::Key_9) return pad[k-Qt::Key_0];
        switch (k) {
        case '.':case ',':return 65; case '*':return 67; case '+':return 69;
        case '/':return 75; case '-':return 78; case '=':return 81;
        case Qt::Key_Enter:case Qt::Key_Return:return 76;
        }
    }
    if (k>=Qt::Key_A && k<=Qt::Key_Z) return letters[k-Qt::Key_A];
    if (k>=Qt::Key_0 && k<=Qt::Key_9) return digits[k-Qt::Key_0];
    if (k>=Qt::Key_F1 && k<=Qt::Key_F20) return fn[k-Qt::Key_F1];
    switch(k) {
    case Qt::Key_Control:return 55; case Qt::Key_Meta:return 59; case Qt::Key_Alt:return 58; case Qt::Key_Shift:return 56;
    case Qt::Key_AltGr:return 61;case Qt::Key_CapsLock:return 57;
    case Qt::Key_NumLock:case Qt::Key_Clear:return 71;case Qt::Key_Insert:return 114;
    case Qt::Key_VolumeMute:return 74;case Qt::Key_VolumeUp:return 72;case Qt::Key_VolumeDown:return 73;
    case Qt::Key_Escape:return 53;case Qt::Key_Enter:return 76;case Qt::Key_Return:return 36;
    case Qt::Key_Backspace:return 51;case Qt::Key_Delete:return 117;case Qt::Key_Space:return 49;
    case Qt::Key_Tab:case Qt::Key_Backtab:return 48; case Qt::Key_Up:return 126;case Qt::Key_Down:return 125;
    case Qt::Key_Left:return 123;case Qt::Key_Right:return 124;case Qt::Key_Home:return 115;
    case Qt::Key_End:return 119;case Qt::Key_PageUp:return 116;case Qt::Key_PageDown:return 121;
    case '=':case '+':return 24;case '-':case '_':return 27;case '[':case '{':return 33;case ']':case '}':return 30;
    case ';':case ':':return 41;case '\'':case '"':return 39;case ',':case '<':return 43;case '.':case '>':return 47;
    case '/':case '?':return 44;case '\\':case '|':return 42;case '`':case '~':return 50;
    case '!':return 18;case '@':return 19;case '#':return 20;case '$':return 21;case '%':return 23;
    case '^':return 22;case '&':return 26;case '*':return 28;case '(':return 25;case ')':return 29;
    default:return -1;
    }
}
CGPoint lastPoint{};
// Caps Lock on a Mac is a state, not a held key. A posted Caps Lock key
// changes nothing, and each posted key takes its case from its own flags.
// A Mac with a keyboard keeps the state and lights the key. One without a
// keyboard keeps nothing, so the keys posted here carry it themselves.
constexpr int capsLockKey=57;
io_connect_t hidSystem() {
    static const io_connect_t connection=[]{
        io_connect_t opened=IO_OBJECT_NULL;
        if (const io_service_t service=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching(kIOHIDSystemClass))) {
            if (IOServiceOpen(service,mach_task_self(),kIOHIDParamConnectType,&opened)!=KERN_SUCCESS) opened=IO_OBJECT_NULL;
            IOObjectRelease(service);
        }
        return opened;
    }();
    return connection;
}
bool keyboardCapsLock() {
    bool on=false;
    return hidSystem() && IOHIDGetModifierLockState(hidSystem(),kIOHIDCapsLockState,&on)==KERN_SUCCESS && on;
}
// The state posted keys carry. A change on a keyboard of this Mac is newer
// than any press from a viewer before it, so it wins.
bool capsLock=false,capsHeld=false,capsKnown=false,keyboardWas=false;
void readCapsLock() {
    const bool now=keyboardCapsLock();
    if (!capsKnown || now!=keyboardWas) {capsLock=now;keyboardWas=now;capsKnown=true;}
}
void toggleCapsLock() {
    readCapsLock();
    capsLock=!capsLock;
    // A keyboard here takes the same state, perhaps a moment later, and its
    // light shows it. Without one this changes nothing.
    if (hidSystem()) IOHIDSetModifierLockState(hidSystem(),kIOHIDCapsLockState,capsLock);
}
void post(CGEventRef e) {
    if (!e) return;
    CGEventFlags flags=0;
    if (keys.contains(55)) flags|=kCGEventFlagMaskCommand;
    if (keys.contains(59)) flags|=kCGEventFlagMaskControl;
    if (keys.contains(56)) flags|=kCGEventFlagMaskShift;
    if (keys.contains(58) || keys.contains(61)) flags|=kCGEventFlagMaskAlternate;
    readCapsLock();
    if (capsLock) flags|=kCGEventFlagMaskAlphaShift;
    CGEventSetFlags(e,flags);
    // The privacy cover lets these through and holds back everything else.
    CGEventSetIntegerValueField(e,kCGEventSourceUserData,qint64(injectionTag()));
    CGEventPost(kCGHIDEventTap,e);CFRelease(e);
}
TabletPen &tablet() {static TabletPen pen;return pen;}
ClickCounter clicks;
void press(int button,CGPoint at,double reach) {
    // As fast as this Mac's settings ask for. The network can hold the second one back a little.
    clicks.press(button,at,micros()/1000,int64_t(NSEvent.doubleClickInterval*1000)+150,reach);
}
void post(const std::vector<TabletStep> &steps) {
    for (const auto &step:steps) {
        // A pen lands less exactly than a mouse stays.
        if (step.kind==TabletStep::Down) press(step.right?2:1,step.at,16);
        post(tabletEvent(step,clicks.count()));
    }
}
void mouse(int button,bool down) {
    if (down) press(button,lastPoint,8);
    post(clickEvent(button,down,lastPoint,clicks.count()));
}
}
QVector<Display> displays() {
    CGDirectDisplayID ids[32];uint32_t count=0;QVector<Display> result;
    CGGetActiveDisplayList(32,ids,&count);
    auto &h=headless();
    std::lock_guard guard(h.lock);
    const auto standIn=h.standIn.lock();
    bool named=false;
    for (uint32_t i=0;i<count;++i) {
        auto id=ids[i];auto r=CGDisplayBounds(id);
        QRect rect(int(r.origin.x),int(r.origin.y),int(r.size.width),int(r.size.height));
        auto mode=CGDisplayCopyDisplayMode(id);
        QSize pixels=mode ? QSize(int(CGDisplayModeGetPixelWidth(mode)),int(CGDisplayModeGetPixelHeight(mode))) : rect.size();
        if (mode) CGDisplayModeRelease(mode);
        Display d{QString::number(id),CGDisplayIsBuiltin(id)?"Built-in display":"Display",rect,pixels};
        d.hardwareId=QString("%1-%2-%3").arg(CGDisplayVendorNumber(id)).arg(CGDisplayModelNumber(id)).arg(CGDisplaySerialNumber(id));
        // The placeholder, and what stands in for it, keep the id it had first.
        if (!named && ((standIn && id==standIn->id) || placeholder(id))) {
            named=true;
            if (h.id.isEmpty()) {h.id=d.id;h.hardwareId=d.hardwareId;}
            d.id=h.id;d.hardwareId=h.hardwareId;
        }
        if (CGDisplayIsMain(id)) result.prepend(d); else result.append(d);
    }
    return result;
}
quint32 macDisplay(const QString &id,std::shared_ptr<void> *hold) {
    bool number=false;
    const quint32 given=id.toUInt(&number);
    auto &h=headless();
    std::lock_guard guard(h.lock);
    if (h.id.isEmpty() || id!=h.id) return number ? given : 0;
    if (auto standIn=h.standIn.lock();standIn && listed(standIn->id)) {
        const auto found=standIn->id;
        if (hold) *hold=holdStandIn(std::move(standIn));
        return found;
    }
    CGDirectDisplayID ids[32];uint32_t count=0;
    CGGetActiveDisplayList(32,ids,&count);
    for (uint32_t i=0;i<count;++i) if (placeholder(ids[i])) return ids[i];
    return number ? given : 0;
}
bool changingVirtualScreen() {return changes.load()>0 || micros()<calmAfter.load();}
namespace {
// macOS may mirror a new display, leave it offline until someone answers a
// prompt on the Mac, or put it next to the main display and push the virtual
// screens there aside. Place it beside the existing displays, and those back
// where they were, for this session.
CGError extendOnto(CGDirectDisplayID screen,const QVector<Display> &before) {
    CGDisplayConfigRef config=nullptr;
    if (const CGError error=CGBeginDisplayConfiguration(&config);error!=kCGErrorSuccess) return error;
    const auto place=Arrange::beside(before);
    for (const auto &d:before) {
        const auto old=CGDirectDisplayID(macDisplay(d.id));
        if (CGDisplayMirrorsDisplay(old)==screen) CGConfigureDisplayMirrorOfDisplay(config,old,kCGNullDirectDisplay);
        const auto now=CGDisplayBounds(old);
        if (listed(old) && (int(now.origin.x)!=d.bounds.x() || int(now.origin.y)!=d.bounds.y()))
            CGConfigureDisplayOrigin(config,old,d.bounds.x(),d.bounds.y());
    }
    CGConfigureDisplayMirrorOfDisplay(config,screen,kCGNullDirectDisplay);
    CGConfigureDisplayOrigin(config,screen,place.x(),place.y());
    return CGCompleteDisplayConfiguration(config,kCGConfigureForSession);
}
// As fast as a session goes. What changes then waits 8 ms at most until it
// shows and can be sent. At 60 Hz that is 17.
constexpr double virtualHz=120;
// A display of macOS with one mode, or nil and why not.
FluxVirtualDisplay *virtualDisplay(NSString *name,QSize pixels,CGSize millimeters,unsigned product,unsigned serial,
                                   double hz,QString &error) {
    Class descriptorClass=NSClassFromString(@"CGVirtualDisplayDescriptor");
    Class displayClass=NSClassFromString(@"CGVirtualDisplay");
    Class modeClass=NSClassFromString(@"CGVirtualDisplayMode");
    Class settingsClass=NSClassFromString(@"CGVirtualDisplaySettings");
    if (!descriptorClass || !displayClass || !modeClass || !settingsClass) {
        error="This version of macOS does not support virtual displays.";
        return nil;
    }
    FluxDisplayDescriptor *desc=[[descriptorClass alloc] init];
    desc.queue=dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0);
    desc.name=name;
    desc.maxPixelsWide=unsigned(pixels.width());desc.maxPixelsHigh=unsigned(pixels.height());
    desc.sizeInMillimeters=millimeters;
    desc.vendorID=0x4644;desc.productID=product;
    desc.serialNum=serial;
    if ([desc respondsToSelector:@selector(setSerialNumber:)]) desc.serialNumber=serial;
    FluxVirtualDisplay *monitor=[(FluxVirtualDisplay *)[displayClass alloc] initWithDescriptor:desc];
    const auto modeAt=[&](double rate){
        return [(FluxDisplayMode *)[modeClass alloc] initWithWidth:unsigned(pixels.width()) height:unsigned(pixels.height()) refreshRate:rate];
    };
    FluxDisplayMode *mode=modeAt(hz);
    FluxDisplaySettings *settings=[[settingsClass alloc] init];
    if (!mode || !monitor || !settings) {
        qCWarning(lcCapture).noquote()<<"macOS made no virtual"<<(!monitor?"display.":!mode?"display mode.":"display settings.");
        error="macOS could not create a virtual display.";
        return nil;
    }
    settings.hiDPI=0;settings.modes=@[mode];
    bool taken=[monitor applySettings:settings];
    if (!taken && hz>60) {
        qCInfo(lcCapture).noquote()<<QString("macOS declined %1 Hz for a virtual display. Trying 60.").arg(hz);
        settings.modes=@[modeAt(60)];
        taken=[monitor applySettings:settings];
    }
    if (!taken) {
        qCWarning(lcCapture).noquote()<<QString("macOS declined %1x%2 at %3 Hz for a virtual display.").arg(pixels.width())
            .arg(pixels.height()).arg(hz);
        error="macOS declined the virtual display mode.";
        return nil;
    }
    if (monitor.displayID==kCGNullDirectDisplay) {
        qCWarning(lcCapture)<<"macOS gave the virtual display no display number.";
        error="macOS could not create a virtual display.";
        return nil;
    }
    return monitor;
}
// The lowest serial number that no virtual screen has now. macOS keeps a color
// profile in /Library/ColorSync/Profiles/Displays for every display it has
// seen, so a few numbers used again keep that to a few files.
unsigned freeSerial() {
    CGDirectDisplayID ids[32];uint32_t count=0;
    CGGetOnlineDisplayList(32,ids,&count);
    for (unsigned serial=1;;++serial)
        if (std::none_of(ids,ids+count,[serial](CGDirectDisplayID id){
                return CGDisplayVendorNumber(id)==0x4644 && CGDisplayModelNumber(id)==1 && CGDisplaySerialNumber(id)==serial;}))
            return serial;
}
// The display that has the same unit number as this one, once macOS lists it.
// macOS counts unit numbers from the displays that are there. After one in the
// middle went, a new display may get the number of one that stayed, and then
// ScreenCaptureKit may show that one in its place.
CGDirectDisplayID sameUnit(CGDirectDisplayID id,const CancelScreen &cancelled) {
    for (int wait=0;wait<40 && !listed(id) && !cancelled->load();++wait) QThread::msleep(50);
    CGDirectDisplayID ids[32];uint32_t count=0;
    CGGetOnlineDisplayList(32,ids,&count);
    const auto unit=CGDisplayUnitNumber(id);
    const auto other=std::find_if(ids,ids+count,[&](CGDirectDisplayID d){return d!=id && CGDisplayUnitNumber(d)==unit;});
    return other==ids+count ? kCGNullDirectDisplay : *other;
}
// Every display macOS knows, for the log.
QString layout() {
    CGDirectDisplayID ids[32];uint32_t count=0;
    CGGetOnlineDisplayList(32,ids,&count);
    QStringList found;
    for (uint32_t i=0;i<count;++i) {
        const auto id=ids[i];
        const auto r=CGDisplayBounds(id);
        QStringList traits;
        if (placeholder(id)) traits<<"placeholder";
        else if (CGDisplayVendorNumber(id)==0x4644) traits<<"FluxDesk";
        if (!CGDisplayIsActive(id)) traits<<"inactive";
        if (CGDisplayIsAsleep(id)) traits<<"asleep";
        if (CGDisplayIsMain(id)) traits<<"main";
        if (const auto of=CGDisplayMirrorsDisplay(id);of!=kCGNullDirectDisplay) traits<<QString("mirrors %1").arg(of);
        else if (CGDisplayIsInMirrorSet(id)) traits<<"mirrored";
        found<<QString("%1 %2x%3 at %4,%5%6").arg(id).arg(r.size.width).arg(r.size.height).arg(r.origin.x).arg(r.origin.y)
                   .arg(traits.isEmpty()?QString():" ("+traits.join(", ")+")");
    }
    return found.isEmpty()?QString("none"):found.join("; ");
}
// On a Mac without a monitor, a display of the same size first takes the
// place of the placeholder, see placeholder(). Nothing, and no error, when the
// Mac has a monitor. The stand-in stays while anything holds it.
std::shared_ptr<void> takePlaceholder(const CancelScreen &cancelled,QString &error) {
    auto &h=headless();
    {
        std::lock_guard guard(h.lock);
        if (auto standIn=h.standIn.lock()) return holdStandIn(std::move(standIn));
    }
    CGDirectDisplayID ids[32];uint32_t count=0;
    CGGetActiveDisplayList(32,ids,&count);
    if (count!=1 || !placeholder(ids[0])) return {};
    const CGDirectDisplayID old=ids[0];
    const auto shown=displays().value(0); // Also gives the placeholder its lasting id.
    if (shown.pixels!=shown.bounds.size() || !shown.bounds.isValid()) {
        qCWarning(lcCapture).noquote()<<QString("The placeholder display %1 of this Mac is %2x%3 pixels for %4x%5 points. "
            "FluxDesk can stand in only for one with a pixel per point.").arg(old).arg(shown.pixels.width()).arg(shown.pixels.height())
            .arg(shown.bounds.width()).arg(shown.bounds.height());
        error="Connect a monitor or a display adapter to this Mac to add virtual screens.";
        return {};
    }
    double hz=60;
    if (auto mode=CGDisplayCopyDisplayMode(old)) {
        if (CGDisplayModeGetRefreshRate(mode)>=24) hz=CGDisplayModeGetRefreshRate(mode);
        CGDisplayModeRelease(mode);
    }
    hz=qMax(hz,virtualHz); // The placeholder itself has 60.
    // An ordinary monitor of 96 dots per inch, as the virtual screens are.
    // macOS may take a display of other proportions for a TV and mirror it.
    const auto millimeters=CGSizeMake(shown.pixels.width()*25.4/96,shown.pixels.height()*25.4/96);
    qCInfo(lcCapture).noquote()<<QString("This Mac has no monitor. macOS removes its placeholder display %1 when another display comes, "
        "so a display of %2x%3 at %4 Hz takes its place first.").arg(old).arg(shown.pixels.width()).arg(shown.pixels.height()).arg(hz);
    auto standIn=std::make_shared<StandIn>();
    standIn->monitor=virtualDisplay(@"FluxDesk Display",shown.pixels,millimeters,2,0x464C5853,hz,error);
    if (!standIn->monitor) return {};
    standIn->id=standIn->monitor.displayID;
    const auto id=standIn->id;
    {
        std::lock_guard guard(h.lock);
        h.standIn=standIn;
    }
    auto hold=holdStandIn(std::move(standIn));
    auto giveUp=[&](const QString &why){
        qCWarning(lcCapture).noquote()<<QString("Display %1 did not take the place of the placeholder display %2: %3. Displays: %4.")
            .arg(id).arg(old).arg(why,layout());
        {
            std::lock_guard guard(h.lock);
            h.standIn.reset();
        }
        error="macOS could not extend the desktop without changing other displays.";
        return std::shared_ptr<void>();
    };
    int together=0;
    QString seen;
    for (int attempt=0;attempt<100;++attempt) {
        if (cancelled->load()) return {};
        QThread::msleep(100);
        if (const auto now=layout();now!=seen) qCDebug(lcCapture).noquote()<<"Displays:"<<(seen=now);
        if (!listed(id) || CGDisplayIsInMirrorSet(id)) continue;
        // macOS usually drops the placeholder at once. If it keeps it, this
        // display is one more, not one instead.
        if (listed(old)) {
            if (++together>=30) return giveUp("macOS kept the placeholder");
            continue;
        }
        const auto r=CGDisplayBounds(id);
        if (QRect(int(r.origin.x),int(r.origin.y),int(r.size.width),int(r.size.height))!=shown.bounds) continue;
        qCInfo(lcCapture).noquote()<<QString("Display %1 stands in for the placeholder display %2 as display %3.").arg(id).arg(old).arg(shown.id);
        // A capture of the placeholder moves over before another virtual
        // display comes. A stream that ScreenCaptureKit starts after that
        // may show the newest virtual display instead.
        QThread::msleep(500);
        for (int wait=0;wait<50 && recovering.load()>0 && !cancelled->load();++wait) QThread::msleep(100);
        if (recovering.load()>0) qCWarning(lcCapture)<<"A capture of the placeholder display did not move over within 5 s.";
        return hold;
    }
    const auto r=CGDisplayBounds(id);
    return giveUp(QString("active %1, mirrored %2, at %3,%4 with %5x%6").arg(listed(id)?"yes":"no")
        .arg(CGDisplayIsInMirrorSet(id)?"yes":"no").arg(r.origin.x).arg(r.origin.y).arg(r.size.width).arg(r.size.height));
}
}
VirtualScreen createVirtualScreen(const CancelScreen &cancelled) {
    // Captures and the share page wait for displays that come back.
    ++changes;
    const auto settled=qScopeGuard([]{calm(2000);--changes;});
    @autoreleasepool {
        @try {
            if (!NSClassFromString(@"CGVirtualDisplayDescriptor") || !NSClassFromString(@"CGVirtualDisplay") ||
                !NSClassFromString(@"CGVirtualDisplayMode") || !NSClassFromString(@"CGVirtualDisplaySettings"))
                return VirtualScreen::failed("This version of macOS does not support virtual displays.");
            if (cancelled->load()) return {};
            // One that is on its way out still counts as a display, and its
            // number is what its windows find their way back with.
            for (int i=0;i<150 && leavingScreens && !cancelled->load();++i) QThread::msleep(100);
            if (cancelled->load()) return {};
            QString error;
            auto standIn=takePlaceholder(cancelled,error);
            if (!error.isEmpty()) return VirtualScreen::failed(error);
            if (cancelled->load()) return {};
            const auto before=displays();
            const auto serial=freeSerial();
            struct Lease {
                FluxVirtualDisplay * __strong monitor=nil;
                std::shared_ptr<void> standIn; // Goes after this one.
                unsigned serial=0;
                ~Lease() {
                    if (!monitor) return;
                    // macOS brings most windows to another display, but one in
                    // full screen keeps a space of its own that few find.
                    const auto b=CGDisplayBounds(monitor.displayID);
                    const QRect area(int(b.origin.x),int(b.origin.y),int(b.size.width),int(b.size.height));
                    auto held=std::make_shared<std::pair<FluxVirtualDisplay * __strong,std::shared_ptr<void>>>(monitor,std::move(standIn));
                    const auto id=monitor.displayID;
                    monitor=nil;
                    ++leavingScreens;
                    Rescue::later([held,area,id,key=QString::number(serial)]() mutable {
                        @autoreleasepool {
                            if (!area.isEmpty()) Rescue::bringHome(key,area);
                            held->first=nil;
                        }
                        // macOS lists it for a moment longer.
                        for (int i=0;i<60 && listed(id);++i) QThread::msleep(50);
                        calm(4000);
                        held.reset();
                        --leavingScreens;
                    });
                }
            };
            auto lease=std::make_shared<Lease>();
            lease->standIn=std::move(standIn);
            // At 96 dots per inch, so that macOS takes it for an ordinary monitor.
            QSize wanted;
            CGSize millimeters{};
            for (const QSize size:virtualSizes()) {
                wanted=size;millimeters=CGSizeMake(wanted.width()*25.4/96,wanted.height()*25.4/96);
                lease->monitor=virtualDisplay(@"FluxDesk Virtual Screen",wanted,millimeters,1,serial,virtualHz,error);
                if (lease->monitor) break;
            }
            if (!lease->monitor) return VirtualScreen::failed(error);
            {
                // One with a number of its own comes while the first one is
                // still there. Then the first one goes.
                std::vector<FluxVirtualDisplay *> taken;
                for (int attempt=0;attempt<=maxVirtualScreens && !cancelled->load();++attempt) {
                    const auto made=lease->monitor.displayID;
                    const auto other=sameUnit(made,cancelled);
                    if (!other) break;
                    qCInfo(lcCapture).noquote()<<QString("Virtual display %1 got unit number %2, as display %3 has. "
                        "ScreenCaptureKit could show that one instead, so another display takes its place.")
                        .arg(made).arg(CGDisplayUnitNumber(made)).arg(other);
                    if (attempt==maxVirtualScreens) {
                        qCWarning(lcCapture)<<"macOS gave every new virtual display the unit number of another display.";
                        return VirtualScreen::failed("macOS could not add a virtual screen of its own. Remove the virtual screens and try again.");
                    }
                    taken.push_back(lease->monitor);
                    lease->monitor=virtualDisplay(@"FluxDesk Virtual Screen",wanted,millimeters,1,freeSerial(),virtualHz,error);
                    if (!lease->monitor) return VirtualScreen::failed(error);
                }
                if (cancelled->load()) return {};
                @autoreleasepool {taken.clear();}
            }
            const auto id=lease->monitor.displayID;
            CGError arranged=kCGErrorSuccess;
            int arrangements=0;
            QString described;
            for (int attempt=0;attempt<150 && !cancelled->load();++attempt) {
                QThread::msleep(100);
                const auto current=displays();
                const auto added=std::find_if(current.begin(),current.end(),[&](const Display &d){return d.id==QString::number(id);});
                const bool placed=!CGDisplayIsInMirrorSet(id) && current.size()==before.size()+1 && added!=current.end() &&
                    (before.isEmpty() || displaysIntact(before,current)) && std::none_of(before.begin(),before.end(),
                        [&](const Display &old){return old.bounds.intersects(added->bounds);});
                if (placed && added->pixels==wanted) {
                    auto d=*added;
                    d.name="Virtual screen";
                    qCInfo(lcCapture).noquote()<<QString("Added virtual display %1, %2x%3 at %4,%5%6.").arg(id).arg(d.pixels.width())
                        .arg(d.pixels.height()).arg(d.bounds.x()).arg(d.bounds.y())
                        .arg(arrangements?QString(" after %1 arrangement(s)").arg(arrangements):QString());
                    // What was on this screen when it went away returns to it.
                    lease->serial=CGDisplaySerialNumber(id);
                    Rescue::welcome(QString::number(lease->serial),[id=d.id]{
                        for (const auto &now:displays()) if (now.id==id) return now.bounds;
                        return QRect();
                    });
                    return {d,lease,{}};
                }
                // Let macOS apply its own choice first, then correct it.
                if (attempt%10==4 && !placed && listed(id)) {
                    if (const auto now=layout();now!=described)
                        qCInfo(lcCapture).noquote()<<"Arranging virtual display"<<id<<"beside the others. Displays:"<<(described=now);
                    arranged=extendOnto(id,before);++arrangements;
                }
            }
            if (cancelled->load()) qCInfo(lcCapture)<<"Adding a virtual display was cancelled.";
            else {
                QStringList found;
                for (const auto &d:displays()) found<<QString("%1 %2x%3 at %4,%5").arg(d.id).arg(d.pixels.width()).arg(d.pixels.height())
                    .arg(d.bounds.x()).arg(d.bounds.y());
                qCWarning(lcCapture).noquote()<<QString("Virtual display %1 did not settle beside the others within 15 s: mirrored %2, active %3, "
                    "last arrangement CGError %4. Displays before: %5, now: %6.").arg(id).arg(CGDisplayIsInMirrorSet(id)?"yes":"no")
                    .arg(CGDisplayIsActive(id)?"yes":"no").arg(int(arranged)).arg(before.size()).arg(found.join("; "));
            }
        } @catch (NSException *exception) {
            qCWarning(lcCapture).noquote()<<"Virtual displays failed in macOS:"<<QString::fromNSString(exception.name)
                                          <<QString::fromNSString(exception.reason);
            return VirtualScreen::failed("Virtual display setup is unavailable on this version of macOS.");
        }
    }
    return VirtualScreen::failed("macOS could not extend the desktop without changing other displays.");
}
std::unique_ptr<Capture> capture(const Display &d,int fps,Sound s) { return std::make_unique<Desktop>(d,fps,std::move(s)); }
// The first capture of a program takes up to a tenth of a second more than the
// ones after it, for what the system loads then. This does it while nobody waits.
// Nothing is captured here, and nobody is asked for a permission.
void readyCapture() {
    static dispatch_once_t once;
    dispatch_once(&once,^{
        if (QGuiApplication::platformName()!="cocoa") return;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW,4*NSEC_PER_SEC),dispatch_get_global_queue(QOS_CLASS_UTILITY,0),^{
            if (!CGPreflightScreenCaptureAccess()) return;
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:YES completionHandler:^(SCShareableContent *content,NSError *) {
                if (!content.displays.count) return;
                SCContentFilter *filter=[[SCContentFilter alloc] initWithDisplay:content.displays.firstObject excludingWindows:@[]];
                (void)[[SCStream alloc] initWithFilter:filter configuration:[SCStreamConfiguration new] delegate:nil];
            }];
        });
    });
}
void wakeDisplays() {
    static IOPMAssertionID held=kIOPMNullAssertionID;
    IOPMAssertionDeclareUserActivity(CFSTR("Someone connects to this Mac"),kIOPMUserActiveLocal,&held);
}
bool requestPermissions(bool control,QString &why) {
    // Each once: people are asked again for every share.
    static std::atomic<bool> noRecording{false},noAccessibility{false};
    if (!CGPreflightScreenCaptureAccess() && !CGRequestScreenCaptureAccess()) {
        if (!noRecording.exchange(true)) qCWarning(lcCapture)<<"Screen Recording permission is missing, so this Mac cannot be shared.";
        why="Allow FluxDesk in Privacy & Security → Screen Recording, then reopen the app.";return false;
    }
    if (control && !AXIsProcessTrusted()) {
        if (!noAccessibility.exchange(true)) qCWarning(lcInput)<<"Accessibility permission is missing, so remote input is off.";
        NSDictionary *opts=@{(__bridge NSString *)kAXTrustedCheckOptionPrompt:@YES};
        AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
        why="Allow Accessibility in System Settings to use remote input, or share in view-only mode.";return false;
    }
    return true;
}
// Programs hide the pointer while someone types, in games and over films.
static bool pointerShown() {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    return CGCursorIsVisible();
#pragma clang diagnostic pop
}
// Pixels for each point of the display at a place.
static double fineness(QPoint at) {
    thread_local struct {CGDirectDisplayID display=kCGNullDirectDisplay;double scale=1;qint64 until=0;} last;
    CGDirectDisplayID display=kCGNullDirectDisplay;uint32_t count=0;
    if (CGGetDisplaysWithPoint(CGPointMake(at.x(),at.y()),1,&display,&count)!=kCGErrorSuccess || !count) return last.scale;
    if (display==last.display && micros()<last.until) return last.scale;
    last={display,1,micros()+1000000};
    if (auto mode=CGDisplayCopyDisplayMode(display)) {
        if (CGDisplayModeGetWidth(mode)) last.scale=double(CGDisplayModeGetPixelWidth(mode))/double(CGDisplayModeGetWidth(mode));
        CGDisplayModeRelease(mode);
    }
    return last.scale;
}
QRect activeWindow() {
    @autoreleasepool {
        const pid_t front=NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
        QRect found;
        // From front to back. The first ordinary window of the program in front is the one in use.
        CFArrayRef list=CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly|kCGWindowListExcludeDesktopElements,kCGNullWindowID);
        for (NSDictionary *one in (__bridge NSArray *)list) {
            if ([one[(__bridge NSString *)kCGWindowOwnerPID] intValue]!=front || [one[(__bridge NSString *)kCGWindowLayer] intValue]!=0) continue;
            CGRect r{};
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)one[(__bridge NSString *)kCGWindowBounds],&r)) continue;
            found=QRect(int(r.origin.x),int(r.origin.y),int(r.size.width),int(r.size.height));
            break;
        }
        if (list) CFRelease(list);
        return found;
    }
}
QPoint cursorPosition() {
    // Nowhere while it is hidden, as on Windows. A display can include -1, -1.
    constexpr QPoint nowhere(-100000,-100000);
    if (!pointerShown()) return nowhere;
    auto event=CGEventCreate(nullptr);
    if (!event) return nowhere;
    const auto at=CGEventGetLocation(event);CFRelease(event);
    return {int(std::floor(at.x)),int(std::floor(at.y))};
}
PointerShape pointerShape(quint64 known) {
    // The window server shares these with every program, so asking often costs
    // little. The picture takes a moment, but only a new shape needs it.
    PointerShape shape;
    // Goes up whenever the shape changes. Apple's headers don't have it.
    static const auto seed=reinterpret_cast<int (*)()>(dlsym(RTLD_DEFAULT,"CGSCurrentCursorSeed"));
    if (!seed || ![NSCursor respondsToSelector:@selector(currentSystemCursor)]) return shape;
    const bool shown=pointerShown();
    // A display with other pixels needs the same shape in another size.
    double scale=shown ? fineness(cursorPosition()) : 1;
    const auto key=quint64(1)<<60|quint64(qRound(scale*8))<<40|quint64(quint32(seed()))<<1|quint64(shown);
    if (key==known) {shape.key=key;return shape;}
    if (!shown) {shape.key=key;shape.system=Qt::BlankCursor;return shape;}
    @autoreleasepool {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        NSCursor *cursor=[NSCursor currentSystemCursor];
#pragma clang diagnostic pop
        const auto size=cursor.image.size;
        if (size.width<1 || size.height<1) return shape;
        // As large as in the picture. Messages carry up to 128 pixels, and
        // Accessibility can make the pointer larger.
        scale=qMin(scale,128/qMax(size.width,size.height));
        const QSize pixels(qBound(1,int(std::lround(size.width*scale)),128),qBound(1,int(std::lround(size.height*scale)),128));
        QImage image(pixels,QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        auto space=CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        auto context=CGBitmapContextCreate(image.bits(),size_t(pixels.width()),size_t(pixels.height()),8,size_t(image.bytesPerLine()),space,
                                           uint32_t(kCGImageAlphaPremultipliedFirst)|uint32_t(kCGBitmapByteOrder32Host));
        CGColorSpaceRelease(space);
        if (!context) return shape;
        auto place=NSMakeRect(0,0,pixels.width(),pixels.height());
        if (auto picture=[cursor.image CGImageForProposedRect:&place context:nil hints:nil]) {
            CGContextSetInterpolationQuality(context,kCGInterpolationHigh);
            CGContextDrawImage(context,CGRectMake(0,0,pixels.width(),pixels.height()),picture);
            shape.key=key;
        }
        CGContextRelease(context);
        shape.image=image;
        shape.hot={qBound(0,int(cursor.hotSpot.x*scale),pixels.width()-1),qBound(0,int(cursor.hotSpot.y*scale),pixels.height()-1)};
    }
    return shape;
}
PointerState pointerState() {return PointerState::Shown;}
void requestMicrophonePermission(QObject *context,std::function<void(bool)> done) {
    QPointer<QObject> guard(context);
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted){
        dispatch_async(dispatch_get_main_queue(), ^{
            if (guard) done(granted);
        });
    }];
}
int nativeKey(int value) {return code(value);}
bool capsLockOn() {readCapsLock();return capsLock;}
bool penSupported() {return true;}
void keepPen() {}
void releaseInput() {
    post(tablet().lift());
    capsHeld=false;
    auto old=keys;keys.clear();
    for (int k:std::as_const(old)) post(CGEventCreateKeyboardEvent(nullptr,k,false));
    for (int b:std::as_const(buttons)) mouse(b,false);
    buttons.clear();
}
void inject(const Display &d,Input e) {
    if (e.action==Action::WindowsSecurity) return;
    if (e.action==Action::Release) {releaseInput();return;}
    if (e.action==Action::Locks) {
        // A Mac has only Caps Lock.
        readCapsLock();
        if ((e.code>>8&CapsLock) && capsLock!=bool(e.code&CapsLock)) toggleCapsLock();
        return;
    }
    if (e.action==Action::Text) {
        if (!textScalar(e.code)) return;
        const char32_t scalar=e.code;
        const auto units=QString::fromUcs4(&scalar,1);
        for (bool down:{true,false}) {
            auto event=CGEventCreateKeyboardEvent(nullptr,0,down);
            if (!event) return;
            CGEventKeyboardSetUnicodeString(event,units.size(),units.utf16());
            post(event);
        }
        return;
    }
    if (e.action==Action::KeyDown || e.action==Action::KeyUp) {
        int k=code(e.code); if (k<0) return;
        bool down=e.action==Action::KeyDown;
        if (k==capsLockKey) {
            // One press turns it, however long the key is held.
            if (!down) {capsHeld=false;return;}
            if (std::exchange(capsHeld,true)) return;
            toggleCapsLock();
            post(CGEventCreateKeyboardEvent(nullptr,k,true));return;
        }
        if (down) keys.insert(k);else if (!keys.remove(k)) return;
        post(CGEventCreateKeyboardEvent(nullptr,k,down));return;
    }
    if (e.action==Action::Pen)
        return post(tablet().move(CGPointMake(d.bounds.x()+(d.bounds.width()-1)*e.x/65535.,d.bounds.y()+(d.bounds.height()-1)*e.y/65535.),e.pen));
    const auto distance=e.free && e.action==Action::Move ? e.distance() : QPoint();
    // On a pixel of that display, of which a finer one has several in a point.
    if (!e.free) {
        const double fine=fineness(d.bounds.center());
        const auto on=[&](int from,int size,quint16 at){return from+std::floor(((size*fine-1)*at/65535.)+.5)/fine;};
        lastPoint=CGPointMake(on(d.bounds.x(),d.bounds.width(),e.x),on(d.bounds.y(),d.bounds.height(),e.y));
    }
    else if (auto here=CGEventCreate(nullptr)) {
        // A program that holds the pointer reads only the distance.
        lastPoint=CGEventGetLocation(here);CFRelease(here);
        lastPoint.x+=distance.x();lastPoint.y+=distance.y();
    }
    if (e.action==Action::Pan) post(CGEventCreateScrollWheelEvent(nullptr,kCGScrollEventUnitPixel,2,0,qBound(-1200,e.code,1200)/3));
    else if (e.action==Action::Scroll) post(CGEventCreateScrollWheelEvent(nullptr,kCGScrollEventUnitPixel,1,qBound(-1200,e.code,1200)/3));
    else if (e.action==Action::Move) {
        int b=buttons.isEmpty() ? 0 : *buttons.cbegin();
        CGEventType t[]={kCGEventMouseMoved,kCGEventLeftMouseDragged,kCGEventRightMouseDragged,kCGEventOtherMouseDragged};
        auto moved=CGEventCreateMouseEvent(nullptr,t[qMin(b,3)],lastPoint,CGMouseButton(qMax(b-1,0)));
        if (moved && b) CGEventSetIntegerValueField(moved,kCGMouseEventClickState,clicks.count());
        if (moved && e.free) {
            CGEventSetIntegerValueField(moved,kCGMouseEventDeltaX,distance.x());
            CGEventSetIntegerValueField(moved,kCGMouseEventDeltaY,distance.y());
        }
        post(moved);
    } else if (e.code>=1 && e.code<=mouseButtons) {
        bool down=e.action==Action::Down;
        if (down) buttons.insert(e.code);else if (!buttons.remove(e.code)) return;
        mouse(e.code,down);
    }
}
}
