// Text, pens and privacy mode at a host, without touching this computer's own
// displays or input. Keyboard maps, taps, windows and captures are fakes, and
// events are made but never posted. `--real-cover` with FLUX_REAL_COVER=1
// darkens this Mac for a few seconds. ctest never runs it.
#include "linuxinput.h"
#ifdef __APPLE__
#include "macpen.h"
#include "macclicks.h"
#include "macprivacy.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QThread>
#endif
#include <QCoreApplication>
#include <QDebug>
#include <cmath>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool near(double a,double b,double within) {return std::abs(a-b)<=within;}

void keysyms() {
    check(keysymFor(U'a')==0x61 && keysymFor(U'~')==0x7e && keysymFor(0xa0)==0xa0 && keysymFor(0xe9)==0xe9,"Latin-1 keeps its keysyms");
    check(keysymFor(0x20ac)==0x10020ac && keysymFor(0x436)==0x1000436 && keysymFor(0x1f600)==0x101f600,"other characters use Unicode keysyms");
    // What the network may carry. Control characters and halves of pairs never reach the keyboard.
    for (const qint32 bad:{-1,0,0x1f,0x7f,0x9f,0xd800,0xdfff,0x110000,0x7fffffff}) check(!textScalar(bad),"a malformed character");
    for (const qint32 good:{0x20,0xa0,0xe9,0x20ac,0x10ffff}) check(textScalar(good),"a character was refused");
    // Three keysyms for each code from 8 to 13, as XGetKeyboardMapping lists them.
    const unsigned long map[]{0,0,0, 0x61,0x41,0, 0,0,0, 0,0x62,0, 0,0,0, 0x63,0,0};
    check((spareKeycodes(map,8,6,3,10)==std::vector<int>{12,10,8}),"spare keys");
    check((spareKeycodes(map,8,6,3,2)==std::vector<int>{12,10}),"more spare keys than asked for");
    check(spareKeycodes(map,8,6,0,10).empty() && spareKeycodes(map,8,0,3,10).empty(),"an empty map");
    const auto plain=[&](unsigned long sym,int per=3){return plainKey(map,8,per?6:0,per,sym);};
    check(plain(0x61).key==9 && !plain(0x61).shift,"a key that makes the character by itself");
    check(plain(0x41).key==9 && plain(0x41).shift && plain(0x62).key==11 && plain(0x62).shift,"a key that makes it with Shift");
    check(!plain(0x64).key && !plain(0).key && !plain(0x61,0).key,"a character that no key makes");
}
void scratchKeys() {
    ScratchKeys keys;
    check(keys.empty() && !keys.pick(0x61,0).key,"a key without any spare ones");
    keys.reset({250,251});
    const qint64 t=1000000,settle=ScratchKeys::settle;
    const auto a=keys.pick(0x61,t);
    check(a.key==250 && a.remap && !a.wait,"a free key");
    keys.used(a.key,0x61,t);
    const auto again=keys.pick(0x61,t+10);
    check(again.key==a.key && !again.remap && !again.wait,"the same character again needs no new mapping");
    const auto b=keys.pick(0xe9,t+10);
    check(b.key==251 && b.remap,"the other free key");
    keys.used(b.key,0xe9,t+10);
    const auto c=keys.pick(0x1000436,t+20);
    check(c.key==a.key && c.remap && c.wait==settle-20,"a busy key waits until programs have read its last press");
    check(keys.unsettled(t+20)==settle-10 && !keys.idle(),"how long until every key may change");
    check(keys.has(0x61) && keys.has(0xe9) && !keys.has(0x62),"which characters are on spare keys");
    check(keys.expired(t+50,false).empty() && keys.expired(t+50,true).empty(),"keys keep their character for a while");
    check((keys.expired(t+settle+10,true)==std::vector<int>{a.key,b.key}) && keys.idle(),"everything settled goes back");
    keys.used(a.key,0x61,t);
    check(keys.expired(t+ScratchKeys::keep-1,false).empty() &&
          (keys.expired(t+ScratchKeys::keep,false)==std::vector<int>{a.key}),"an unused key goes back");
    TextBudget budget;
    int typed=0;
    for (int i=0;i<100;++i) typed+=budget.take(t);
    check(typed==int(TextBudget::burst),"a burst of characters");
    check(!budget.take(t+10000) && budget.take(t+40000),"characters after a burst");
    typed=0;
    for (int i=0;i<100;++i) typed+=budget.take(t+1040000);
    check(typed==int(TextBudget::rate),"characters each second");
    check(!budget.take(t) && !budget.take(t-1000000),"a clock that goes back gives nothing");
}
void linuxTablet() {
    const QSize screen(1920,1080);
    const PenState hover{PenState::Near,0,0,10,-20};
    const auto above=tabletReport(hover,{1919,0},screen);
    check(above.pen && !above.rubber && !above.touch && above.x==tabletRange && !above.y && !above.pressure &&
          above.tiltX==10 && above.tiltY==-20,"a pen above the tablet");
    check(tabletReport({PenState::Near|PenState::Touching,10},{0,0},screen).pressure==lightestTouch,"a light touch did not count");
    const auto rubbing=tabletReport({PenState::Near|PenState::Touching|PenState::Eraser|PenState::Barrel,40000},{960,540},screen);
    check(rubbing.rubber && !rubbing.pen && rubbing.touch && rubbing.stylus && rubbing.pressure==40000 &&
          rubbing.x==16392 && rubbing.y==16399,"eraser and barrel button");
    // Values no pen sends.
    check(tabletReport({PenState::Touching|PenState::Eraser,65535},{5,5},screen)==TabletReport{},"a pen that is not near");
    const auto outside=tabletReport(hover,{-50,5000},screen);
    check(!outside.x && outside.y==tabletRange,"a point beside the screen");
    const auto bent=tabletReport({PenState::Near,0,0,-128,127},{0,0},screen);
    check(bent.tiltX==-90 && bent.tiltY==90,"tilt beyond the pen");
    check(!tabletReport(hover,{5,5},{1,0}).x && !tabletReport(hover,{5,5},{0,0}).y,"a screen without a size");
    const TabletReport none;
    const auto touch=tabletReport({PenState::Near|PenState::Touching,30000},{100,100},screen);
    auto steps=tabletSteps(none,touch);
    check(steps.size()==2 && steps[0].pen && !steps[0].touch && !steps[0].pressure && steps[1]==touch,"a tip arrived touching");
    const auto eraser=tabletReport({PenState::Near|PenState::Eraser},{100,100},screen);
    steps=tabletSteps(touch,eraser);
    check(steps.size()==2 && !steps[0].near_() && !steps[0].touch && !steps[0].pressure && steps[1]==eraser,"both ends at once");
    steps=tabletSteps(eraser,none);
    check(steps.size()==1 && !steps[0].near_(),"the pen did not leave");
    check(tabletSteps(none,none).empty() && tabletSteps(touch,touch).size()==1,"frames that are not needed");
    qInfo()<<"Unicode keysyms, spare keys, typing limits and the Linux tablet passed";
}
#ifdef __APPLE__
void macPen() {
    TabletPen pen;
    const PenState hover{PenState::Near,0,90,30,-12};
    auto steps=pen.move({100,200},hover);
    check(steps.size()==2 && steps[0].kind==TabletStep::Enter && !steps[0].eraser && steps[1].kind==TabletStep::Hover,"the pen arrives");
    check(steps[1].tiltX==0.5 && steps[1].tiltY==0.2 && steps[1].rotation==270 && !steps[1].pressure && !steps[1].buttons &&
          steps[1].at.x==100,"tilt and rotation as macOS keeps them");
    const PenState down{PenState::Near|PenState::Touching,32768};
    steps=pen.move({101,201},down);
    check(steps.size()==1 && steps[0].kind==TabletStep::Down && !steps[0].right && steps[0].buttons==1 &&
          near(steps[0].pressure,.5,.001),"the tip touches");
    steps=pen.move({102,202},down);
    check(steps.size()==1 && steps[0].kind==TabletStep::Drag,"a stroke");
    steps=pen.move({103,203},hover);
    check(steps.size()==1 && steps[0].kind==TabletStep::Up && !steps[0].pressure && !steps[0].buttons,"the tip lifts");
    steps=pen.move({104,204},{PenState::Near|PenState::Touching|PenState::Barrel,1000});
    check(steps.size()==1 && steps[0].kind==TabletStep::Down && steps[0].right && steps[0].buttons==3,"a touch with the barrel button");
    steps=pen.move({104,204},{PenState::Near|PenState::Touching,1000});
    check(steps.size()==1 && steps[0].kind==TabletStep::Drag && steps[0].right && steps[0].buttons==1,"a right click changed on the way");
    steps=pen.move({105,205},{PenState::Near|PenState::Touching|PenState::Eraser,65535});
    check(steps.size()==4 && steps[0].kind==TabletStep::Up && steps[0].right && steps[1].kind==TabletStep::Leave && !steps[1].eraser &&
          steps[2].kind==TabletStep::Enter && steps[2].eraser && steps[3].kind==TabletStep::Down && !steps[3].right &&
          steps[3].pressure==1,"the other end of the pen");
    steps=pen.lift();
    check(steps.size()==2 && steps[0].kind==TabletStep::Up && steps[1].kind==TabletStep::Leave && steps[1].eraser,"the pen stayed down");
    check(pen.lift().empty() && pen.move({1,1},{}).empty(),"a pen that is gone");
    steps=pen.move({1,1},down);
    check(steps.size()==2 && steps[0].kind==TabletStep::Enter && steps[1].kind==TabletStep::Down,"a tip that arrives touching");
    steps=pen.move({1,1},{});
    check(steps.size()==2 && steps[0].kind==TabletStep::Up && steps[1].kind==TabletStep::Leave,"the pen left while touching");
    // Values the network check would refuse, all the same.
    steps=pen.move({1,1},{PenState::Near,0,720,-128,127});
    check(steps.size()==2 && !steps[1].rotation && steps[1].tiltX==-1 && steps[1].tiltY==-1,"values beyond a pen");
    pen.lift();

    TabletStep enter{TabletStep::Enter,true};
    enter.at={10,20};
    auto event=tabletEvent(enter);
    check(event && CGEventGetType(event)==kCGEventTabletProximity &&
          CGEventGetIntegerValueField(event,kCGTabletProximityEventEnterProximity)==1 &&
          CGEventGetIntegerValueField(event,kCGTabletProximityEventPointerType)==3,"the eraser arrives");
    const auto device=CGEventGetIntegerValueField(event,kCGTabletProximityEventDeviceID);
    const auto abilities=CGEventGetIntegerValueField(event,kCGTabletProximityEventCapabilityMask);
    CFRelease(event);
    check(device && (abilities&0x2400)==0x2400,"programs cannot tell what this pen can do");
    TabletStep drag{TabletStep::Drag,false,true,{10.5,20.25},.75,-.5,.25,90,3};
    event=tabletEvent(drag);
    const auto at=CGEventGetLocation(event);
    check(CGEventGetType(event)==kCGEventRightMouseDragged &&
          CGEventGetIntegerValueField(event,kCGMouseEventSubtype)==kCGEventMouseSubtypeTabletPoint &&
          at.x==10.5 && at.y==20.25,"a stroke with the right button");
    check(near(CGEventGetDoubleValueField(event,kCGTabletEventPointPressure),.75,.001) &&
          near(CGEventGetDoubleValueField(event,kCGMouseEventPressure),.75,.01) &&
          near(CGEventGetDoubleValueField(event,kCGTabletEventTiltX),-.5,.001) &&
          near(CGEventGetDoubleValueField(event,kCGTabletEventTiltY),.25,.001) &&
          near(CGEventGetDoubleValueField(event,kCGTabletEventRotation),90,.05) &&
          CGEventGetIntegerValueField(event,kCGTabletEventPointButtons)==3 &&
          CGEventGetIntegerValueField(event,kCGTabletEventDeviceID)==device,"a program reads another pen");
    CFRelease(event);
    for (const auto [kind,type]:{std::pair{TabletStep::Hover,kCGEventMouseMoved},{TabletStep::Down,kCGEventLeftMouseDown},
                                 {TabletStep::Up,kCGEventLeftMouseUp},{TabletStep::Leave,kCGEventTabletProximity}}) {
        event=tabletEvent({kind});
        check(event && CGEventGetType(event)==type,"another kind of event");
        if (kind==TabletStep::Leave) check(!CGEventGetIntegerValueField(event,kCGTabletProximityEventEnterProximity),"the pen stays");
        CFRelease(event);
    }
    qInfo()<<"Pen steps, pressure, tilt, rotation, barrel button and eraser on macOS passed";
}
// Finder opens a folder only for a press that says it is the second one.
void macClicks() {
    ClickCounter clicks;
    const auto press=[&](int button,double x,double y,int64_t now){return clicks.press(button,{x,y},now,650,8);};
    check(clicks.count()==1 && press(1,100,100,1000)==1,"a first click");
    check(press(1,103,98,1400)==2 && clicks.count()==2,"a double click that moves a little");
    check(press(1,103,98,1800)==3,"a triple click");
    check(press(1,103,98,2451)==1,"a click that comes too late");
    check(press(1,115,98,2500)==1 && press(1,115,98,2600)==2,"a click beside the one before");
    check(press(2,115,98,2700)==1 && press(1,115,98,2800)==1 && clicks.count()==1,"another button in between");
    for (const auto [button,down,type]:{std::tuple{1,true,kCGEventLeftMouseDown},{1,false,kCGEventLeftMouseUp},{2,true,kCGEventRightMouseDown},
                                        {2,false,kCGEventRightMouseUp},{3,true,kCGEventOtherMouseDown},{5,false,kCGEventOtherMouseUp}}) {
        auto event=clickEvent(button,down,{7,9},2);
        check(event && CGEventGetType(event)==type && CGEventGetLocation(event).x==7 &&
              CGEventGetIntegerValueField(event,kCGMouseEventButtonNumber)==button-1 &&
              CGEventGetIntegerValueField(event,kCGMouseEventClickState)==2,"the second click of a mouse");
        CFRelease(event);
    }
    auto event=tabletEvent({TabletStep::Down},2);
    check(event && CGEventGetIntegerValueField(event,kCGMouseEventClickState)==2,"the second tap of a pen");
    CFRelease(event);
    qInfo()<<"Double and triple clicks on macOS passed";
}
qint64 clock=0;
CGEventRef ours(CGEventRef event) {CGEventSetIntegerValueField(event,kCGEventSourceUserData,qint64(injectionTag()));return event;}
bool passes(Gate &gate,CGEventRef event) {
    const bool passed=gate.pass(CGEventGetType(event),event,clock);
    CFRelease(event);
    return passed;
}
CGEventRef key(int code,bool down,bool repeat=false) {
    auto event=CGEventCreateKeyboardEvent(nullptr,CGKeyCode(code),down);
    if (repeat) CGEventSetIntegerValueField(event,kCGKeyboardEventAutorepeat,1);
    return event;
}
CGEventRef modifiers(CGEventFlags flags) {
    auto event=CGEventCreate(nullptr);
    CGEventSetType(event,kCGEventFlagsChanged);CGEventSetFlags(event,flags);
    return event;
}
CGEventRef mouse(CGEventType type,CGPoint at={1,1},CGMouseButton button=kCGMouseButtonLeft) {
    return CGEventCreateMouseEvent(nullptr,type,at,button);
}
void gate() {
    Gate gate;
    gate.begin({12},1u<<kCGMouseButtonRight,kCGEventFlagMaskShift|kCGEventFlagMaskAlphaShift,{50,60});
    check(!passes(gate,key(0,true)) && !passes(gate,key(0,false)),"a key here got through");
    check(passes(gate,key(12,false)) && !passes(gate,key(12,false)),"a key held as the cover went up stays down");
    check(passes(gate,ours(key(0,true))) && passes(gate,ours(key(0,false))),"FluxDesk's keys were held back");
    auto other=key(0,true);
    CGEventSetIntegerValueField(other,kCGEventSourceUserData,qint64(injectionTag()^2));
    check(!passes(gate,other),"another program's events passed");
    clock=1000;
    check(!passes(gate,key(53,true)) && gate.escape==1000,"Escape is not timed");
    clock=500000;
    check(!passes(gate,key(53,true,true)) && gate.escape==1000,"a repeating key starts again");
    check(!passes(gate,key(53,false)) && !gate.escape,"letting go of Escape");
    check(passes(gate,ours(key(53,true))) && !gate.escape,"the viewer can end it with Escape");
    passes(gate,ours(key(53,false)));
    clock=0;
    check(!passes(gate,key(53,true)) && gate.escape==1,"Escape at the very start");
    passes(gate,key(53,false));
    check(!passes(gate,modifiers(kCGEventFlagMaskShift|kCGEventFlagMaskCommand)),"a new modifier got through");
    check(!passes(gate,modifiers(kCGEventFlagMaskShift)),"nothing changed");
    check(passes(gate,modifiers(0)) && !passes(gate,modifiers(0)),"Shift stays down");
    check(!passes(gate,modifiers(kCGEventFlagMaskShift)),"Shift pressed again got through");
    check(passes(gate,ours(modifiers(kCGEventFlagMaskCommand))),"FluxDesk's modifiers were held back");
    check(!passes(gate,mouse(kCGEventMouseMoved,{3,4})) && gate.anchor.x==50 && gate.anchor.y==60,"the mouse here moved the pointer");
    check(passes(gate,ours(mouse(kCGEventMouseMoved,{7,8}))) && gate.anchor.x==7 && gate.anchor.y==8,"FluxDesk lost the pointer");
    check(!passes(gate,mouse(kCGEventLeftMouseDown)) && !passes(gate,mouse(kCGEventLeftMouseUp)),"a click here got through");
    check(passes(gate,mouse(kCGEventRightMouseUp,{1,1},kCGMouseButtonRight)) &&
          !passes(gate,mouse(kCGEventRightMouseUp,{1,1},kCGMouseButtonRight)),"a button held as the cover went up stays down");
    check(!passes(gate,CGEventCreateScrollWheelEvent(nullptr,kCGScrollEventUnitPixel,1,10)) &&
          passes(gate,ours(CGEventCreateScrollWheelEvent(nullptr,kCGScrollEventUnitPixel,1,10))),"scrolling");
    TabletStep point{TabletStep::Drag};
    check(!passes(gate,tabletEvent(point)) && passes(gate,ours(tabletEvent(point))),"a pen here, or FluxDesk's pen");
    qInfo()<<"Keys, Escape, modifiers, buttons, scrolling and pens at a covered Mac passed";
}
void hiddenWindows() {
    const int me=0,other=0;
    check(HiddenWindows::everywhere(HiddenWindows::now().version+5),"a window counts as hidden without any capture");
    auto capture=std::make_shared<HiddenWindows::Capture>();
    int refreshed=0;
    capture->refresh=[&]{++refreshed;};
    capture->applied=HiddenWindows::now().version;
    HiddenWindows::follow(capture);
    check(!refreshed,"a capture that is up to date");
    const auto version=HiddenWindows::publish(&me,{7,8});
    check(refreshed==1 && !HiddenWindows::everywhere(version),"a capture was not told");
    HiddenWindows::publish(&other,{9});
    auto list=HiddenWindows::now();
    check((list.windows==std::vector<uint32_t>{7,8,9} || list.windows==std::vector<uint32_t>{9,7,8}) && list.version==version+1,"two covers");
    capture->applied=version;
    check(HiddenWindows::everywhere(version) && !HiddenWindows::everywhere(version+1),"a capture that applied the list");
    auto late=std::make_shared<HiddenWindows::Capture>();
    int caught=0;
    late->refresh=[&]{++caught;};
    HiddenWindows::follow(late);
    check(caught==1,"a capture that starts with an old list");
    late.reset();
    capture->applied=HiddenWindows::now().version;
    check(HiddenWindows::everywhere(HiddenWindows::now().version),"a capture that is gone");
    HiddenWindows::publish(&me,{});HiddenWindows::publish(&other,{});
    check(HiddenWindows::now().windows.empty(),"windows stayed hidden");
    capture->applied=HiddenWindows::now().version;
}
struct Parts final : CurtainParts {
    struct Log {
        bool allowed=true,tap=true,holding=true,locked=false;
        int blocks=0,unblocks=0,shows=0,hides=0;
        std::vector<uint32_t> windows;
        QList<std::pair<std::vector<uint32_t>,int>> darks;
        QList<int> locks;
    };
    std::shared_ptr<Log> log=std::make_shared<Log>();
    bool allowed() override {return log->allowed;}
    bool block(Gate *) override {++log->blocks;return log->tap;}
    bool blocking() override {return log->holding;}
    void unblock() override {++log->unblocks;}
    void show() override {++log->shows;}
    std::vector<uint32_t> windows() override {return log->windows;}
    void dark(const std::vector<uint32_t> &w,int countdown) override {log->darks.append({w,countdown});}
    void hide() override {++log->hides;}
    void lock(int attempt) override {log->locks.append(attempt);}
    bool locked() override {return log->locked;}
};
struct Run {
    std::shared_ptr<Parts::Log> log;
    QList<Cover::Event> told;
    std::unique_ptr<Curtain> curtain;
    explicit Run(std::function<void(Parts::Log &)> setup={},Cover::Style style=Cover::Dark) {
        auto parts=std::make_unique<Parts>();
        log=parts->log;
        if (setup) setup(*log);
        curtain=std::make_unique<Curtain>(std::move(parts),[this](Cover::Event e){told.append(e);},style);
    }
    // Windows appear, every capture leaves them out, and the cover is up.
    void up(const std::shared_ptr<HiddenWindows::Capture> &capture,qint64 &t) {
        check(curtain->step(t) && log->shows==1 && log->blocks==1 && told.isEmpty(),"the cover did not start");
        log->windows={21,22};
        check(curtain->step(t+=40000) && told.isEmpty() && log->darks.isEmpty(),"dark before the capture left it out");
        capture->applied=HiddenWindows::now().version;
        check(curtain->step(t+=40000) && told==QList{Cover::Up} && log->darks.size()==1 &&
              log->darks.last().first==log->windows && !log->darks.last().second,"the cover did not come up");
        check(HiddenWindows::now().windows==log->windows,"capture shows the cover");
    }
};
void curtain() {
    auto capture=std::make_shared<HiddenWindows::Capture>();
    capture->refresh=[]{};
    capture->applied=HiddenWindows::now().version;
    HiddenWindows::follow(capture);
    qint64 t=1000000;
    for (const int missing:{0,1}) {
        Run run([&](Parts::Log &log){(missing?log.tap:log.allowed)=false;});
        check(!run.curtain->step(t) && run.told==QList{Cover::Failed} && !run.log->shows && run.log->unblocks==1,
              "a cover without permission");
    }
    {
        Run run;
        check(run.curtain->step(t) && !run.curtain->step(t+5000001) && run.told==QList{Cover::Failed},"no windows came");
    }
    {
        Run run;
        run.curtain->step(t);
        run.log->windows={5};
        run.curtain->step(t+1000);
        check(!run.curtain->step(t+5002000) && run.told==QList{Cover::Failed} && run.log->darks.isEmpty() &&
              HiddenWindows::now().windows.empty(),"a capture that cannot leave the cover out");
        capture->applied=HiddenWindows::now().version;
    }
    {
        // Only the input: Escape gives it back at once, and nothing gets locked.
        Run run({},Cover::Clear);
        run.up(capture,t);
        auto down=CGEventCreateKeyboardEvent(nullptr,53,true);
        run.curtain->gate.pass(kCGEventKeyDown,down,t);
        CFRelease(down);
        check(run.curtain->step(t+=2000000) && run.log->darks.last().second==1,"no countdown in the notice");
        check(!run.curtain->step(t+=1000000) && run.told==(QList{Cover::Up,Cover::EndedHere}) && run.log->locks.isEmpty() && run.log->unblocks==1 && run.log->hides==1,
              "Escape did not give the keyboard and mouse back");
    }
    {
        // Someone here holds Escape.
        Run run;
        run.up(capture,t);
        auto down=CGEventCreateKeyboardEvent(nullptr,53,true);
        run.curtain->gate.pass(kCGEventKeyDown,down,t);
        CFRelease(down);
        check(run.curtain->step(t+=1000000) && run.log->darks.last().second==2,"no countdown");
        check(run.curtain->step(t+=1999999) && run.log->darks.last().second==1 && run.log->locks.isEmpty(),"ended too early");
        check(run.curtain->step(t+=1) && run.told==(QList{Cover::Up,Cover::EndedHere}) && run.log->locks==QList{0},"Escape did not end it");
        check(run.curtain->step(t+=40000) && !run.log->hides && !run.log->unblocks,"lifted before this Mac was locked");
        check(run.curtain->step(t+=1000000) && run.log->locks==(QList{0,1}),"no second way to lock");
        run.log->locked=true;
        check(!run.curtain->step(t+=40000) && run.log->hides==1 && run.log->unblocks==1 && HiddenWindows::now().windows.empty(),
              "still covered after the lock");
        check(!run.curtain->step(t+=40000) && run.log->hides==1,"lifted twice");
    }
    {
        // The session ends while it is dark, and locking does not work.
        Run run;
        run.up(capture,t);
        run.curtain->lock();
        run.curtain->lift();
        check(run.log->locks==QList{0},"not locked at once");
        check(run.curtain->step(t+=40000) && run.curtain->step(t+=2900000) && !run.log->hides,"lifted before the lock");
        check(!run.curtain->step(t+=200000) && run.log->hides==1 && run.told==QList{Cover::Up},"dark for good");
    }
    {
        // Turned off from the viewer.
        Run run;
        run.up(capture,t);
        run.curtain->lift();
        check(!run.curtain->step(t+=40000) && run.log->hides==1 && run.log->unblocks==1 && run.log->locks.isEmpty() &&
              run.told==QList{Cover::Up},"turning it off locked or waited");
    }
    {
        // A display arrives, then the permission goes away.
        Run run;
        run.up(capture,t);
        run.log->windows={21,22,23};
        const int darks=int(run.log->darks.size());
        check(run.curtain->step(t+=40000) && run.log->darks.size()==darks,"a new window went dark too early");
        capture->applied=HiddenWindows::now().version;
        check(run.curtain->step(t+=40000) && run.log->darks.last().first==run.log->windows,"a new display stayed clear");
        run.log->holding=false;
        check(!run.curtain->step(t+=1000000) && run.told==(QList{Cover::Up,Cover::Lost}) && run.log->unblocks==1 &&
              run.log->hides==1 && run.log->locks.isEmpty(),"the cover outlived its permission");
    }
    {
        // Escape works while a new display waits for the capture, which stays clear meanwhile.
        Run run;
        run.up(capture,t);
        run.log->windows={21,22,25};
        check(run.curtain->step(t+=40000),"a new display ended the cover");
        auto down=CGEventCreateKeyboardEvent(nullptr,53,true);
        run.curtain->gate.pass(kCGEventKeyDown,down,t);
        CFRelease(down);
        const auto darks=run.log->darks.size();
        check(run.curtain->step(t+=Gate::holdToEnd) && run.told==(QList{Cover::Up,Cover::EndedHere}) &&
              run.log->darks.size()==darks,"Escape waited for a new display");
        run.log->locked=true;
        check(!run.curtain->step(t+=40000) && run.log->hides==1,"still covered after the lock");
        capture->applied=HiddenWindows::now().version;
    }
    {
        // A new display that the capture cannot leave out.
        Run run;
        run.up(capture,t);
        run.log->windows={21,24};
        check(run.curtain->step(t+=40000) && !run.curtain->step(t+=5000001) && run.told==(QList{Cover::Up,Cover::Lost}),
              "half covered");
        capture->applied=HiddenWindows::now().version;
    }
    {
        // Nothing is told after the cover object is gone.
        Run run;
        run.up(capture,t);
        run.curtain->lift();
        run.log->holding=false;
        run.curtain->step(t+=1000000);
        check(run.told==QList{Cover::Up},"told after it was gone");
    }
    check(coverName("Laptop")=="Laptop" && coverName(QString::fromUtf16(u"Lap\u202etop\n\u2028X"))=="LaptopX" &&
          coverName(QString(200,'a')).size()==60 && coverName(QString::fromUtf16(u"\U0001F600 ok"))==QString::fromUtf16(u"\U0001F600 ok"),
          "a viewer's name with control characters");
    qInfo()<<"Cover permissions, capture, Escape, locking, displays, lost permission and names passed";
}
// Opt-in. Darkens this Mac and holds back its input for five seconds, or
// until someone holds Escape, while a capture of the main display runs. That
// capture must keep showing the desktop. Needs both permissions for this program.
int realCover() {
    if (qgetenv("FLUX_REAL_COVER")!="1") {qWarning()<<"Set FLUX_REAL_COVER=1 to darken this Mac for five seconds.";return 2;}
    auto shot=capture(displays().first(),30,{});
    while (shot->acquire(300)) shot->release();
    std::mutex lock;
    QList<Cover::Event> told;
    auto cover=coverDisplays("Real test",Cover::Dark,[&](Cover::Event e){std::lock_guard guard(lock);told.append(e);});
    const auto seen=[&](Cover::Event e){std::lock_guard guard(lock);return told.contains(e);};
    QElapsedTimer clock;clock.start();
    double darkest=0;
    while (clock.elapsed()<5000 && !seen(Cover::Failed) && !seen(Cover::EndedHere) && !seen(Cover::Lost)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        if (!seen(Cover::Up) || !shot->acquire(20)) continue;
        const auto image=shot->pixels();
        qint64 black=0;
        for (int y=0;y<image.height();y+=8) for (int x=0;x<image.width();x+=8) black+=!(image.pixel(x,y)&0xffffff);
        darkest=qMax(darkest,black*64.0/(qint64(image.width())*image.height()));
        shot->release();
    }
    cover.reset();
    for (int i=0;i<50;++i) {QCoreApplication::processEvents(QEventLoop::AllEvents,20);QThread::msleep(10);}
    qInfo()<<"Cover events"<<told<<"largest black share of the viewer's picture"<<darkest;
    return seen(Cover::Up) && darkest<.9?0:1;
}
#endif
}
int main(int argc,char **argv) {
#ifdef __APPLE__
    if (argc>1 && !qstrcmp(argv[1],"--real-cover")) {
        QApplication app(argc,argv);
        try {return realCover();} catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    }
#endif
    QCoreApplication app(argc,argv);
    try {
        keysyms();scratchKeys();linuxTablet();
#ifdef __APPLE__
        macPen();macClicks();gate();hiddenWindows();curtain();
#endif
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
