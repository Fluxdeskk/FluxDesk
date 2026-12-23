// What a Mac viewer sends for its gamepads. A controller made in software
// stands in for one in the hand, so this needs no hardware.
#include "macpad.h"
#include <QCoreApplication>
#include <QDebug>
#include <stdexcept>
#import <GameController/GameController.h>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        @autoreleasepool {
            GCExtendedGamepad *pad=[GCController controllerWithExtendedGamepad].extendedGamepad;
            check(pad,"no controller in software");
            check(readPad(pad)==PadState{},"a pad at rest is not at rest");
            // Cross, R1, Options, the left stick up and left, half the left
            // trigger and the direction pad down: the hands of the PlayStation test.
            [pad.buttonA setValue:1];[pad.rightShoulder setValue:1];[pad.buttonMenu setValue:1];
            [pad.leftThumbstick setValueForXAxis:-1 yAxis:1];[pad.rightThumbstick setValueForXAxis:1 yAxis:-1];
            [pad.leftTrigger setValue:0.5];[pad.dpad setValueForXAxis:0 yAxis:-1];
            const auto s=readPad(pad);
            check(s.buttons==(PadState::Down|PadState::A|PadState::RightShoulder|PadState::Start),"buttons came out wrong");
            check(s.left==128 && !s.right,"triggers came out wrong");
            check(s.leftX==-32767 && s.leftY==32767 && s.rightX==32767 && s.rightY==-32767,"sticks came out wrong");
            [pad.buttonA setValue:0];[pad.buttonY setValue:1];[pad.buttonX setValue:1];[pad.buttonB setValue:1];
            [pad.leftShoulder setValue:1];[pad.dpad setValueForXAxis:1 yAxis:1];[pad.rightTrigger setValue:1];
            if (pad.leftThumbstickButton) [pad.leftThumbstickButton setValue:1];
            if (pad.buttonOptions) [pad.buttonOptions setValue:1];
            const auto t=readPad(pad);
            quint16 expected=PadState::Up|PadState::Right|PadState::B|PadState::X|PadState::Y|PadState::LeftShoulder|
                             PadState::RightShoulder|PadState::Start;
            if (pad.leftThumbstickButton) expected|=PadState::LeftStick;
            if (pad.buttonOptions) expected|=PadState::Back;
            check(t.buttons==expected && t.right==255,"more buttons came out wrong");
        }
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    qInfo()<<"Buttons, triggers and sticks of a Mac gamepad come out as on an Xbox pad";
    return 0;
}
