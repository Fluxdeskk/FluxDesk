#include "macpad.h"
#include <algorithm>
#include <mutex>
#include <vector>
#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>

// Controllers through Apple's GameController framework, which knows Xbox,
// PlayStation, Nintendo and MFi pads. macOS hands their input to the app in
// front, which this one is while a viewer window is. The Home button stays
// with macOS.
namespace flux {
namespace {
// Controllers come and go on the main thread. The reader takes a copy.
struct Known {
    std::mutex mutex;
    std::vector<GCController *> list;
    id arrived=nil,left=nil;
};
Known &known() {
    static Known *k=[]{
        auto *k=new Known;
        dispatch_async(dispatch_get_main_queue(),^{
            void (^look)(NSNotification *)=^(NSNotification *){
                std::lock_guard lock(k->mutex);
                k->list.clear();
                for (GCController *c in GCController.controllers) if (c.extendedGamepad) k->list.push_back(c);
            };
            auto *center=NSNotificationCenter.defaultCenter;
            k->arrived=[center addObserverForName:GCControllerDidConnectNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:look];
            k->left=[center addObserverForName:GCControllerDidDisconnectNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:look];
            look(nil);
        });
        return k;
    }();
    return *k;
}
qint16 axis(float v) {return qint16(qBound(-32768L,lroundf(v*32767),32767L));}
quint8 pull(float v) {return quint8(qBound(0L,lroundf(v*255),255L));}
}
PadState readPad(GCExtendedGamepad *g) {
    PadState s;
    const auto press=[&](GCControllerButtonInput *b,quint16 bit){if (b.pressed) s.buttons|=bit;};
    press(g.dpad.up,PadState::Up);press(g.dpad.down,PadState::Down);press(g.dpad.left,PadState::Left);press(g.dpad.right,PadState::Right);
    press(g.buttonMenu,PadState::Start);press(g.buttonOptions,PadState::Back);press(g.buttonHome,PadState::Guide);
    press(g.leftThumbstickButton,PadState::LeftStick);press(g.rightThumbstickButton,PadState::RightStick);
    press(g.leftShoulder,PadState::LeftShoulder);press(g.rightShoulder,PadState::RightShoulder);
    // By position, as on an Xbox pad: Cross is A and Triangle is Y.
    press(g.buttonA,PadState::A);press(g.buttonB,PadState::B);press(g.buttonX,PadState::X);press(g.buttonY,PadState::Y);
    s.left=pull(g.leftTrigger.value);s.right=pull(g.rightTrigger.value);
    s.leftX=axis(g.leftThumbstick.xAxis.value);s.leftY=axis(g.leftThumbstick.yAxis.value);
    s.rightX=axis(g.rightThumbstick.xAxis.value);s.rightY=axis(g.rightThumbstick.yAxis.value);
    return s;
}
namespace {
// One actuator. The heavy motor is in the left handle, the light one in the right.
struct Motor {
    CHHapticEngine *engine=nil;
    id<CHHapticAdvancedPatternPlayer> player=nil;
    quint8 level=0;
    void set(GCController *pad,GCHapticsLocality where,quint8 now) {
        if (now==level) return;
        level=now;
        NSError *error=nil;
        if (player) {[player stopAtTime:CHHapticTimeImmediate error:&error];player=nil;}
        if (!now) return;
        if (!engine) {
            engine=[pad.haptics createEngineWithLocality:where];
            if (!engine || ![engine startAndReturnError:&error]) {engine=nil;return;}
        }
        // As long as on Linux. Games repeat what should last longer.
        auto *strength=[[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:now/255.f];
        auto *event=[[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:@[strength] relativeTime:0 duration:5];
        auto *pattern=[[CHHapticPattern alloc] initWithEvents:@[event] parameters:@[] error:&error];
        player=pattern ? [engine createAdvancedPlayerWithPattern:pattern error:&error] : nil;
        // The engine stops when the controller sleeps. Start a new one next time.
        if (!player || ![player startAtTime:CHHapticTimeImmediate error:&error]) {player=nil;engine=nil;level=0;}
    }
};
class GameControllerSource final : public PadSource {
    struct Place {
        GCController *pad=nil;
        Motor strong,weak;
    };
    std::array<Place,maxPads> places;
public:
    GameControllerSource() {known();}
    ~GameControllerSource() override {for (int i=0;i<maxPads;++i) rumble(i,0,0);}
    void poll(std::array<Pad,maxPads> &pads) override {
        @autoreleasepool {
            std::vector<GCController *> now;
            {
                std::lock_guard lock(known().mutex);
                now=known().list;
            }
            for (auto &p:places) if (p.pad && std::find(now.begin(),now.end(),p.pad)==now.end()) p={};
            // Each controller keeps its place for as long as it stays.
            for (GCController *c:now) {
                auto mine=std::find_if(places.begin(),places.end(),[&](const Place &p){return p.pad==c;});
                if (mine==places.end()) mine=std::find_if(places.begin(),places.end(),[](const Place &p){return !p.pad;});
                if (mine==places.end()) continue;
                mine->pad=c;
                if (auto *g=c.extendedGamepad) pads[size_t(mine-places.begin())]={true,readPad(g)};
            }
        }
    }
    void rumble(int index,quint8 strong,quint8 weak) override {
        if (index<0 || index>=maxPads) return;
        auto &p=places[size_t(index)];
        if (!p.pad) return;
        @autoreleasepool {
            NSSet<GCHapticsLocality> *where=p.pad.haptics.supportedLocalities;
            if ([where containsObject:GCHapticsLocalityLeftHandle] && [where containsObject:GCHapticsLocalityRightHandle]) {
                p.strong.set(p.pad,GCHapticsLocalityLeftHandle,strong);
                p.weak.set(p.pad,GCHapticsLocalityRightHandle,weak);
            } else if (p.pad.haptics) p.strong.set(p.pad,GCHapticsLocalityDefault,qMax(strong,weak));
        }
    }
};
}
std::vector<std::unique_ptr<PadSource>> padSources() {
    std::vector<std::unique_ptr<PadSource>> list;
    list.push_back(std::make_unique<GameControllerSource>());
    return list;
}
}
