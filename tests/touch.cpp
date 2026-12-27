// Touch gestures on a remote display and the touch keys. No host is needed:
// the viewer's input signal shows what the other computer would get. On Linux
// FLUXDESK_TOUCH_REAL=1 does the same with fingers on a touch screen of the
// kernel, on an X server of its own. CTest never sets it.
#include "viewer.h"
#include "touch.h"
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <memory>
#include <stdexcept>
#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
QPointingDevice *finger=nullptr;
// The picture fills the 640 × 360 window, so a point there is a place over there.
bool at(const Input &e,double x,double y) {
    return qAbs(int(e.x)-qRound(x*65535/639))<=110 && qAbs(int(e.y)-qRound(y*65535/359))<=190;
}
void settle() {QTest::qWait(30);}
struct Session {
    std::unique_ptr<Viewer> window;
    QWidget *canvas=nullptr;
    QList<Input> sent;
    explicit Session(Config cfg) {
        cfg.screens.append({"test","test",{},{1280,720}});
        window=std::make_unique<Viewer>(0,cfg);
        window->setAttribute(Qt::WA_DeleteOnClose,false);
        window->resize(640,360);window->show();window->activateWindow();
        QObject::connect(window.get(),&Viewer::input,window.get(),[this](Input e){if (e.action!=Action::Release && e.action!=Action::Locks) sent.append(e);}); // Windows also tells which lock keys are on.
        check(QTest::qWaitForWindowExposed(window.get()),"the window did not show");
        canvas=window->findChild<QWidget *>("desktop");
        check(canvas && canvas->size()==QSize(640,360),"the picture does not fill the window");
    }
    TouchControl *touch() const {return canvas->findChild<TouchControl *>();}
    TouchBar *bar() const {return window->findChild<TouchBar *>();}
    QTest::QTouchEventWidgetSequence fingers() {return QTest::touchEvent(canvas,finger,false);}
    void tap(QPoint p) {auto f=fingers();f.press(0,p).commit();f.release(0,p).commit();}
    QList<Action> actions() const {
        QList<Action> list;
        for (const auto &e:sent) list.append(e.action);
        return list;
    }
    int wheel() const {
        int sum=0;
        for (const auto &e:sent) if (e.action==Action::Scroll) sum+=e.code;
        return sum;
    }
    QPoint corner() const {
        quint16 x=0,y=0;
        check(window->locate({0,0},x,y),"the corner shows no picture");
        return {x,y};
    }
};
const QList<Action> click{Action::Move,Action::Down,Action::Up};
void pinch(Session &s,int from,int to) {
    auto f=s.fingers();
    f.press(0,{320-from,180}).press(1,{320+from,180}).commit();
    const int step=to>from?10:-10;
    for (int d=from+step;d!=to+step;d+=step) f.move(0,{320-d,180}).move(1,{320+d,180}).commit();
    f.release(0,{320-to,180}).release(1,{320+to,180}).commit();
}
void direct() {
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;
    Session s(cfg);
    auto *touch=s.touch();
    check(touch && !s.bar()->isVisible(),"a touch screen gets no touch control, or keys a desktop did not ask for");
    touch->setMode(TouchControl::Direct);
    s.tap({320,180});
    check(s.actions()==click && s.sent[1].code==1 && at(s.sent[1],320,180),"a tap did not click where it landed");
    // A second tap a few points away is a double click in one place.
    s.sent.clear();s.tap({400,120});s.tap({406,125});
    check(s.sent.size()==6 && s.sent[4].x==s.sent[1].x && s.sent[4].y==s.sent[1].y,"a double tap clicked in two places");
    QTest::qWait(500);
    // A finger held still clicks the right button when it is lifted.
    s.sent.clear();
    {
        auto f=s.fingers();f.press(0,{200,120}).commit();
        QTest::qWait(TouchControl::holdMs+200);
        check(s.sent.isEmpty() && s.canvas->findChild<QWidget *>("touchRing")->isVisible(),"holding sent input or showed nothing");
        f.release(0,{200,120}).commit();
    }
    check(s.actions()==click && s.sent[1].code==2 && at(s.sent[1],200,120),"a held finger did not click the right button");
    check(!s.canvas->findChild<QWidget *>("touchRing")->isVisible(),"the ring stayed");
    // Held and then moved, it drags with the left button.
    s.sent.clear();
    {
        auto f=s.fingers();f.press(0,{60,80}).commit();
        QTest::qWait(TouchControl::holdMs+200);
        f.move(0,{160,90}).commit();f.move(0,{260,100}).commit();f.release(0,{260,100}).commit();
    }
    check(s.sent.size()==5 && s.sent[1].action==Action::Down && s.sent[1].code==1 && at(s.sent[1],60,80) &&
          s.sent[3].action==Action::Move && at(s.sent[3],260,100) && s.sent[4].action==Action::Up && at(s.sent[4],260,100),
          "a held finger did not drag");
    // Moved at once, one finger drags too, once a second finger can no longer come.
    s.sent.clear();
    {
        auto f=s.fingers();
        QElapsedTimer clock;clock.start();
        f.press(0,{400,200}).commit();f.move(0,{450,220}).commit();
        if (clock.elapsed()<60) check(s.sent.isEmpty(),"a button went down before a pinch could start");
        QTest::qWait(200);
        f.move(0,{500,240}).commit();f.release(0,{500,240}).commit();
    }
    check(s.actions()==QList<Action>{Action::Move,Action::Down,Action::Move,Action::Move,Action::Up} &&
          at(s.sent[1],400,200) && at(s.sent[2],450,220) && at(s.sent[4],500,240),"one finger did not drag where it moved");
    // Two fingers tapped together click the right button between them.
    s.sent.clear();
    {
        auto f=s.fingers();
        f.press(0,{300,150}).press(1,{340,150}).commit();f.release(0,{300,150}).release(1,{340,150}).commit();
    }
    check(s.actions()==click && s.sent[1].code==2 && at(s.sent[1],320,150),"two fingers did not click the right button");
    // Two fingers that move together scroll, with the content following them.
    s.sent.clear();
    {
        auto f=s.fingers();
        f.press(0,{300,100}).press(1,{340,100}).commit();
        for (int y=110;y<=200;y+=10) f.move(0,{300,y}).move(1,{340,y}).commit();
        f.release(0,{300,200}).release(1,{340,200}).commit();
    }
    // In small turns, so that it moves as smoothly as the fingers. 40 points are a notch.
    check(s.wheel()==300 && !s.actions().contains(Action::Down) && s.actions().count(Action::Scroll)>=8,"two fingers did not scroll with the content");
    s.sent.clear();
    {
        auto f=s.fingers();
        f.press(0,{300,250}).press(1,{340,250}).commit();
        for (int y=240;y>=130;y-=10) f.move(0,{300,y}).move(1,{340,y}).commit();
        f.release(0,{300,130}).release(1,{340,130}).commit();
    }
    check(s.wheel()==-360,"two fingers did not scroll down");
    // A pinch zooms this window only.
    s.sent.clear();
    pinch(s,40,80);
    const auto corner=s.corner();
    check(s.sent.isEmpty() && qAbs(corner.x()-16384)<300 && qAbs(corner.y()-16384)<300,"a pinch did not zoom around its middle");
    quint16 x=0,y=0,x0=0,y0=0;
    check(s.window->locate({320,180},x0,y0) && qAbs(x0-32768)<300 && qAbs(y0-32768)<300,"the middle moved while zooming");
    // Spread and then moved together, the fingers keep what is between them.
    {
        auto f=s.fingers();
        f.press(0,{280,180}).press(1,{360,180}).commit();
        f.move(0,{270,180}).move(1,{370,180}).commit();f.move(0,{260,180}).move(1,{380,180}).commit();
        for (int dx=10;dx<=60;dx+=10) f.move(0,{260+dx,180}).move(1,{380+dx,180}).commit();
        f.release(0,{320,180}).release(1,{440,180}).commit();
    }
    check(s.sent.isEmpty() && s.window->locate({380,180},x,y) && qAbs(x-x0)<300 && qAbs(y-y0)<300,
          "a pinch did not move the picture with the fingers");
    // Scales from the menu start over.
    s.window->findChild<QAction *>("scale0")->trigger();
    check(s.corner()==QPoint(0,0),"Fit did not undo the zoom");
    // One finger may rest while the other spreads. Some systems leave the
    // resting one out of updates.
    check(s.window->locate({320,180},x0,y0),"no middle");
    {
        auto f=s.fingers();
        f.press(0,{280,180}).press(1,{360,180}).commit();
        for (int x=270;x>=200;x-=10) f.move(0,{x,180}).commit();
        f.release(0,{200,180}).release(1,{360,180}).commit();
    }
    check(s.sent.isEmpty() && s.window->locate({280,180},x,y) && qAbs(x-x0)<300 && qAbs(y-y0)<300 && s.corner().x()>0,
          "a pinch with a resting finger did not zoom");
    // Pinched in, the picture still fills the window at least.
    pinch(s,80,40);
    check(s.corner()==QPoint(0,0),"the picture shrank below the window");
}
void trackpad() {
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;
    Session s(cfg);
    s.touch()->setMode(TouchControl::Trackpad);
    // Without a report from over there, the pointer starts in the middle.
    {
        auto f=s.fingers();f.press(0,{100,100}).commit();
        f.move(0,{130,100}).commit();f.move(0,{164,110}).commit();f.release(0,{164,110}).commit();
    }
    check(!s.sent.isEmpty() && s.actions().count(Action::Move)==s.sent.size() && at(s.sent.last(),384,190),
          "the finger did not move the pointer like a trackpad");
    // A tap anywhere clicks where the pointer is.
    s.sent.clear();s.tap({20,40});
    check(s.actions()==click && s.sent[1].code==1 && at(s.sent[1],384,190),"a tap did not click at the pointer");
    // Someone over there moved the pointer. The next touch starts from there.
    s.window->cursorAt(QPoint(240,100));
    s.sent.clear();
    {auto f=s.fingers();f.press(0,{300,200}).commit();f.move(0,{320,200}).commit();f.release(0,{320,200}).commit();}
    check(!s.sent.isEmpty() && at(s.sent.last(),140,50),"the pointer did not start where the other computer has it");
    s.sent.clear();
    {
        auto f=s.fingers();
        f.press(0,{500,250}).press(1,{540,250}).commit();f.release(0,{500,250}).release(1,{540,250}).commit();
    }
    check(s.actions()==click && s.sent[1].code==2 && at(s.sent[1],140,50),"two fingers did not click right at the pointer");
    // Held, a finger drags with the pointer.
    s.sent.clear();
    {
        auto f=s.fingers();f.press(0,{300,200}).commit();
        QTest::qWait(TouchControl::holdMs+200);
        f.move(0,{340,210}).commit();f.release(0,{340,210}).commit();
    }
    check(s.sent.size()==3 && s.sent[0].action==Action::Down && s.sent[0].code==1 && at(s.sent[0],140,50) &&
          s.sent[2].action==Action::Up && at(s.sent[2],180,60),"a held finger did not drag the pointer");
    // Zoomed in, the picture follows the pointer so that it stays in sight.
    pinch(s,40,80);
    const auto corner=s.corner();
    s.sent.clear();
    {auto f=s.fingers();f.press(0,{300,200}).commit();f.move(0,{290,195}).commit();f.release(0,{290,195}).commit();}
    // The pointer was above the window. It moves as far as on the picture.
    check(!s.sent.isEmpty() && at(s.sent.last(),175.25,57.75) && s.corner().x()==corner.x() && s.corner().y()<corner.y(),
          "the zoomed picture did not follow the pointer");
}
void viewOnly() {
    Config cfg;cfg.liveControls=true;
    Session s(cfg);
    check(s.touch() && !s.bar(),"view only shows touch keys");
    s.tap({100,100});
    pinch(s,40,80);
    const auto corner=s.corner();
    {auto f=s.fingers();f.press(0,{300,200}).commit();f.move(0,{200,150}).commit();f.release(0,{200,150}).commit();}
    check(s.sent.isEmpty() && s.corner().x()>corner.x() && s.corner().y()>corner.y(),"one finger did not move the picture");
    // A touch pad stays a mouse. Its touches are left to the system.
    auto *pad=QTest::createTouchDevice(QInputDevice::DeviceType::TouchPad);
    QEventPoint point(1,QEventPoint::State::Pressed,{100,100},s.canvas->mapToGlobal(QPointF(100,100)));
    QTouchEvent begin(QEvent::TouchBegin,pad,Qt::NoModifier,{point});
    QApplication::sendEvent(s.canvas,&begin);
    check(!begin.isAccepted() && s.sent.isEmpty(),"a touch pad was taken for a touch screen");
}
void keys() {
    QSettings().setValue("touchKeys",true);
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;
    cfg.keyboardHost=KeyboardHost::Windows;cfg.securityKeys=true;
    Session s(cfg);
    auto *bar=s.bar();
    check(bar && bar->isVisible() && bar->geometry().bottom()<360 && s.window->rect().contains(bar->geometry()),"no touch keys");
    auto key=[&](const char *name){
        auto *k=bar->findChild<QAbstractButton *>(name);
        check(k && k->isVisible(),name);
        return k;
    };
    QTest::mouseClick(key("touchEscape"),Qt::LeftButton);settle();
    check(s.sent.size()==2 && s.sent[0].action==Action::KeyDown && s.sent[0].code==Qt::Key_Escape &&
          s.sent[1].action==Action::KeyUp,"Esc was not pressed");
    s.sent.clear();QTest::mouseClick(key("touchLeft"),Qt::LeftButton);settle();
    check(s.sent.size()==2 && s.sent[0].code==Qt::Key_Left,"an arrow was not pressed");
    // Ctrl stays down until the next key.
    s.sent.clear();
    QTest::mouseClick(key("touchCtrl"),Qt::LeftButton);settle();
    check(s.sent.size()==1 && s.sent[0].action==Action::KeyDown && s.sent[0].code==Qt::Key_Control &&
          key("touchCtrl")->isChecked(),"Ctrl did not stay down");
    QTest::mouseClick(key("touchTab"),Qt::LeftButton);settle();
    check(s.sent.size()==4 && s.sent[1].code==Qt::Key_Tab && s.sent[3].action==Action::KeyUp &&
          s.sent[3].code==Qt::Key_Control && !key("touchCtrl")->isChecked(),"Ctrl did not let go after Tab");
    // Tapped again, a modifier lets go without a key.
    s.sent.clear();
    QTest::mouseClick(key("touchAlt"),Qt::LeftButton);QTest::mouseClick(key("touchAlt"),Qt::LeftButton);settle();
    check(s.actions()==QList<Action>{Action::KeyDown,Action::KeyUp} && !key("touchAlt")->isChecked(),"Alt did not let go");
    // When everything over there is let go, the keys here show it.
    QTest::mouseClick(key("touchShift"),Qt::LeftButton);settle();
    emit s.window->input({Action::Release});settle();
    check(!key("touchShift")->isChecked(),"Shift still looks held");
    // The on-screen keyboard types text. A held modifier sends the key instead.
    QTest::mouseClick(key("touchKeyboard"),Qt::LeftButton);
    check(bar->keyboard() && s.window->testAttribute(Qt::WA_InputMethodEnabled),"the keyboard did not open");
    s.sent.clear();
    QInputMethodEvent typed;typed.setCommitString(QString::fromUtf8("hé\n"));
    QApplication::sendEvent(s.window.get(),&typed);settle();
    check(s.sent.size()==4 && s.sent[0].action==Action::Text && s.sent[0].code=='h' && s.sent[1].code==0xe9 &&
          s.sent[2].action==Action::KeyDown && s.sent[2].code==Qt::Key_Return,"typed text did not arrive");
    s.sent.clear();
    QTest::mouseClick(key("touchCtrl"),Qt::LeftButton);settle();
    QInputMethodEvent shortcut;shortcut.setCommitString("c");
    QApplication::sendEvent(s.window.get(),&shortcut);settle();
    check(s.sent.size()==4 && s.sent[1].action==Action::KeyDown && s.sent[1].code==Qt::Key_C &&
          s.sent[3].action==Action::KeyUp && s.sent[3].code==Qt::Key_Control,"Ctrl+C was typed as text");
    // Keyboards that delete the text before the cursor press Backspace here.
    s.sent.clear();
    QInputMethodEvent erase;erase.setCommitString({},-2,2);
    QApplication::sendEvent(s.window.get(),&erase);settle();
    check(s.sent.size()==4 && s.sent[0].code==Qt::Key_Backspace && s.sent[2].code==Qt::Key_Backspace,"Backspace was not pressed");
    QTest::mouseClick(key("touchKeyboard"),Qt::LeftButton);
    check(!bar->keyboard() && !s.window->testAttribute(Qt::WA_InputMethodEnabled),"the keyboard did not close");
    // The mode key switches between trackpad and direct touch.
    const auto before=s.touch()->mode();
    QTest::mouseClick(key("touchMode"),Qt::LeftButton);
    check(s.touch()->mode()!=before && key("touchMode")->text()==(before==TouchControl::Trackpad?"Direct":"Trackpad"),
          "the mode key did not switch");
    QMenu menu;s.window->inputMenu(&menu);
    auto *pad=menu.findChild<QAction *>("touchTrackpad");
    check(pad && pad->isChecked()==(s.touch()->mode()==TouchControl::Trackpad),"the menu shows another mode");
    pad->trigger();
    check(s.touch()->mode()==before,"the menu did not switch the mode");
    // Ctrl+Alt+Del asks first, as in the menu.
    s.sent.clear();
    QTest::mouseClick(key("touchSecurity"),Qt::LeftButton);
    QMessageBox *asked=nullptr;
    check(QTest::qWaitFor([&]{
        for (auto *w:QApplication::topLevelWidgets()) if (auto *box=qobject_cast<QMessageBox *>(w); box && box->isVisible()) asked=box;
        return asked!=nullptr;
    },3000) && s.sent.isEmpty(),"Ctrl+Alt+Del did not ask first");
    asked->button(QMessageBox::Yes)->click();
    QTest::qWaitFor([&]{return !s.sent.isEmpty();},3000);
    check(s.sent.size()==1 && s.sent[0].action==Action::WindowsSecurity,"Ctrl+Alt+Del was not sent");
    // The keys can be hidden from the menu.
    auto *shown=menu.findChild<QAction *>("touchKeys");
    check(shown && shown->isChecked(),"the menu does not show the keys");
    shown->trigger();
    check(!bar->isVisible() && !QSettings().value("touchKeys").toBool(),"the keys did not hide");
    // Without control, the keys go away.
    s.window->revokeControl();
    check(!bar->isVisible(),"the keys stayed in view only");
}
void otherHosts() {
    QSettings().setValue("touchKeys",true);
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;cfg.keyboardHost=KeyboardHost::Apple;
    {
        Session s(cfg);
        auto *system=s.bar()->findChild<QAbstractButton *>("touchSystem");
        check(!s.bar()->findChild<QAbstractButton *>("touchSecurity") && system && system->text()=="Cmd","the keys of a Mac");
        QTest::mouseClick(system,Qt::LeftButton);
        QTest::mouseClick(s.bar()->findChild<QAbstractButton *>("touchCtrl"),Qt::LeftButton);
        check(s.sent.size()==2 && s.sent[0].code==Qt::Key_Control && s.sent[1].code==Qt::Key_Meta,
              "Command and Control of a Mac are swapped");
    }
    // Without text input over there, letters and symbols are keys of a US layout.
    cfg.keyboardHost=KeyboardHost::X11;cfg.unicodeInput=false;
    Session s(cfg);
    check(s.bar()->findChild<QAbstractButton *>("touchSystem")->text()=="Super","the keys of Linux");
    QTest::mouseClick(s.bar()->findChild<QAbstractButton *>("touchKeyboard"),Qt::LeftButton);
    QInputMethodEvent typed;typed.setCommitString("a!");
    QApplication::sendEvent(s.window.get(),&typed);settle();
    QList<int> codes;
    for (const auto &e:s.sent) codes.append(e.code);
    check(codes==QList<int>{Qt::Key_A,Qt::Key_A,Qt::Key_Shift,'1','1',Qt::Key_Shift} &&
          s.actions()==QList<Action>{Action::KeyDown,Action::KeyUp,Action::KeyDown,Action::KeyDown,Action::KeyUp,Action::KeyUp},
          "text became the wrong keys");
}
// An older Linux host only counts whole notches of the wheel, a newer one takes any turn.
void notches() {
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;cfg.keyboardHost=KeyboardHost::X11;
    Session s(cfg);
    for (const bool newer:{false,true}) {
        s.window->setAbilities(newer?Abilities(Introduces):Abilities(0));s.sent.clear();
        auto f=s.fingers();
        f.press(0,{300,100}).press(1,{340,100}).commit();
        for (int y=110;y<=200;y+=10) f.move(0,{300,y}).move(1,{340,y}).commit();
        f.release(0,{300,200}).release(1,{340,200}).commit();
        const bool whole=std::all_of(s.sent.begin(),s.sent.end(),[](const Input &e){return e.action!=Action::Scroll || e.code%120==0;});
        check(newer?s.wheel()==300 && !whole:s.wheel()==240 && whole,"the wheel turned by what this host does not count");
    }
}
// Another touch screen: a finger here is a finger there, whatever is chosen for computers.
void phoneHost() {
    QSettings().setValue("touchKeys",true);
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;cfg.keyboardHost=KeyboardHost::X11;
    Session s(cfg);
    s.touch()->setMode(TouchControl::Trackpad);
    s.window->setAbilities(PhoneHost|SmartKeys);s.window->setPhone({127,false});
    check(!s.bar()->findChild<QAbstractButton *>("touchMode")->isVisible(),"there is a choice that changes nothing");
    s.tap({320,120});
    check(s.actions()==click && s.sent[1].code==1 && at(s.sent[1],320,120),"a tap did not land where it was");
    // A long touch is one over there too, and never the right button.
    QTest::qWait(500);s.sent.clear();
    {
        auto f=s.fingers();f.press(0,{200,120}).commit();
        QTest::qWait(400);
        check(s.sent.size()==2 && s.sent[1].action==Action::Down && s.sent[1].code==1 && at(s.sent[1],200,120),"a finger that rests is not down over there");
        QTest::qWait(TouchControl::holdMs);
        f.release(0,{200,120}).commit();
    }
    check(s.sent.size()==3 && s.sent[2].action==Action::Up && s.sent[2].code==1,"a long touch did not end with the finger");
    // One finger drags from where it is.
    s.sent.clear();
    {
        auto f=s.fingers();f.press(0,{100,60}).commit();f.move(0,{140,90}).commit();
        QTest::qWait(200);
        f.move(0,{260,130}).commit();f.release(0,{260,130}).commit();
    }
    check(s.sent.size()>=4 && s.sent[1].action==Action::Down && at(s.sent[1],100,60) && s.sent.last().action==Action::Up && at(s.sent.last(),260,130),"a finger did not drag");
    check(QSettings().value("touchMode").toString()=="trackpad","the choice for computers changed");
    QSettings().remove("touchKeys");
}
void menu() {
    Config cfg;cfg.control=cfg.liveControls=true;
    Session s(cfg);
    s.touch()->setMode(TouchControl::Direct);
    QKeyEvent open(QEvent::KeyPress,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);
    QApplication::sendEvent(s.window.get(),&open);
    check(s.window->menuOpen(),"no session menu");
    s.sent.clear();s.tap({500,150});
    check(!s.window->menuOpen() && s.sent.isEmpty(),"a touch went through the open menu");
    s.tap({500,150});
    check(s.actions()==click,"the next tap did not click");
}
#ifdef Q_OS_LINUX
// A touch screen that the kernel knows, with several fingers as protocol B
// tells them. What they do goes through the X server, its driver and Qt.
class Glass {
public:
    explicit Glass(QSize screen):size(screen) {
        fd=::open("/dev/uinput",O_WRONLY|O_NONBLOCK);
        check(fd>=0,"/dev/uinput cannot be opened");
        bool ok=true;
        for (int type:{EV_KEY,EV_ABS}) ok&=!ioctl(fd,UI_SET_EVBIT,type);
        ok&=!ioctl(fd,UI_SET_KEYBIT,BTN_TOUCH) && !ioctl(fd,UI_SET_PROPBIT,INPUT_PROP_DIRECT);
        for (const auto &[code,most]:{std::pair{ABS_X,grid},{ABS_Y,grid},{ABS_MT_SLOT,9},{ABS_MT_TRACKING_ID,65535},{ABS_MT_POSITION_X,grid},{ABS_MT_POSITION_Y,grid}}) {
            uinput_abs_setup axis{};axis.code=quint16(code);axis.absinfo.maximum=most;
            if (most==grid) axis.absinfo.resolution=14; // About 30 cm.
            ok&=!ioctl(fd,UI_ABS_SETUP,&axis);
        }
        uinput_setup about{};about.id={BUS_VIRTUAL,0x1209,0x0001,1};
        qstrncpy(about.name,name,sizeof about.name);
        check(ok && !ioctl(fd,UI_DEV_SETUP,&about) && !ioctl(fd,UI_DEV_CREATE),"the kernel takes no touch screen");
    }
    ~Glass() {ioctl(fd,UI_DEV_DESTROY);::close(fd);}
    static constexpr const char *name="FluxDesk test touch screen";
    // Fingers go down or move in one report, then the window hears of it.
    void put(const QMap<int,QPointF> &fingers,int ms=9) {
        for (auto it=fingers.cbegin();it!=fingers.cend();++it) {
            const int x=qRound(it->x()*grid/(size.width()-1)),y=qRound(it->y()*grid/(size.height()-1));
            tell(EV_ABS,ABS_MT_SLOT,it.key());
            if (!down.contains(it.key())) {
                tell(EV_ABS,ABS_MT_TRACKING_ID,++touches);
                if (down.isEmpty()) tell(EV_KEY,BTN_TOUCH,1);
                down.insert(it.key());
            }
            tell(EV_ABS,ABS_MT_POSITION_X,x);tell(EV_ABS,ABS_MT_POSITION_Y,y);
            if (it.key()==*std::min_element(down.cbegin(),down.cend())) {tell(EV_ABS,ABS_X,x);tell(EV_ABS,ABS_Y,y);}
        }
        report(ms);
    }
    // After the last one there is time for all of it to arrive.
    void lift(const QList<int> &fingers) {
        for (int f:fingers) {tell(EV_ABS,ABS_MT_SLOT,f);tell(EV_ABS,ABS_MT_TRACKING_ID,-1);down.remove(f);}
        if (down.isEmpty()) tell(EV_KEY,BTN_TOUCH,0);
        report(down.isEmpty()?80:12);
    }
    void tap(QPointF at) {put({{0,at}},50);lift({0});}
    // Two fingers go from one pair of places to another, as a hand does it: not quite at the same time.
    void both(QPointF a,QPointF b,QPointF toA,QPointF toB,int steps=25) {
        put({{0,a}},12);put({{0,a},{1,b}},20);
        for (int i=1;i<=steps;++i) put({{0,a+(toA-a)*i/steps},{1,b+(toB-b)*i/steps}});
        lift({1});lift({0});
    }
private:
    static constexpr int grid=4095;
    void tell(int type,int code,int value) {
        input_event e{};e.type=quint16(type);e.code=quint16(code);e.value=value;
        check(::write(fd,&e,sizeof e)==sizeof e,"the touch screen is gone");
    }
    void report(int ms) {tell(EV_SYN,SYN_REPORT,0);QTest::qWait(ms);}
    QSize size;
    int fd=-1,touches=0;
    QSet<int> down;
};
void real() {
    const QSize size=QGuiApplication::primaryScreen()->size();
    Glass glass(size);
    check(QTest::qWaitFor([]{return TouchControl::available();},10000),"the X server found no touch screen");
    Config cfg;cfg.control=cfg.liveControls=cfg.unicodeInput=true;
    Session s(cfg);
    s.window->showFullScreen();
    check(QTest::qWaitFor([&]{return s.window->isFullScreen() && s.canvas->size()==size;},5000),"the picture does not fill the screen");
    QTest::qWait(500);
    auto *touch=s.touch();
    check(touch && !s.bar()->isVisible(),"the viewer takes no touches");
    const auto place=[&](const Input &e){return QPointF(e.x*double(size.width()-1)/65535,e.y*double(size.height()-1)/65535);};
    const auto near=[&](const Input &e,double x,double y){const auto d=place(e)-QPointF(x,y);return qAbs(d.x())<=3 && qAbs(d.y())<=3;};
    // What arrived, in words, when it is not what was expected.
    const auto expect=[&](bool ok,const char *what) {
        if (!ok) for (const auto &e:s.sent) qWarning()<<int(e.action)<<e.code<<place(e);
        check(ok,what);
        qInfo("%s: as it should be",what);
        s.sent.clear();QTest::qWait(600);
    };
    touch->setMode(TouchControl::Direct);
    glass.tap({640,360});
    expect(s.actions()==click && s.sent[1].code==1 && near(s.sent[1],640,360),"a tap clicks once, where it landed");
    glass.tap({800,240});glass.tap({808,246});
    expect(s.sent.size()==6 && s.sent[4].x==s.sent[1].x && s.sent[4].y==s.sent[1].y,"two quick taps click twice in one place");
    glass.put({{0,{400,240}}});QTest::qWait(TouchControl::holdMs+200);
    const bool ring=s.canvas->findChild<QWidget *>("touchRing")->isVisible() && s.sent.isEmpty();
    glass.lift({0});
    expect(ring && s.actions()==click && s.sent[1].code==2 && near(s.sent[1],400,240),"a finger held still clicks the right button");
    glass.put({{0,{120,160}}});QTest::qWait(TouchControl::holdMs+200);
    for (int i=1;i<=20;++i) glass.put({{0,QPointF(120+20*i,160+2*i)}});
    glass.lift({0});
    expect(s.sent.size()>5 && s.sent[1].action==Action::Down && s.sent[1].code==1 && near(s.sent[1],120,160) && s.actions().count(Action::Down)==1 &&
           s.sent.last().action==Action::Up && near(s.sent.last(),520,200),"held and moved, it drags");
    glass.put({{0,{800,400}}});
    for (int i=1;i<=30;++i) glass.put({{0,QPointF(800+10*i,400+4*i)}});
    glass.lift({0});
    expect(s.sent.size()>5 && s.sent[1].action==Action::Down && s.sent[1].code==1 && near(s.sent[1],800,400) && s.actions().count(Action::Down)==1 &&
           s.sent.last().action==Action::Up && near(s.sent.last(),1100,520),"one finger drags at once");
    glass.put({{0,{600,300}}},12);glass.put({{0,{600,300}},{1,{680,300}}},50);glass.lift({1});glass.lift({0});
    expect(s.actions()==click && s.sent[1].code==2 && near(s.sent[1],640,300),"two fingers tap for the right button");
    glass.both({600,200},{680,200},{600,400},{680,400});
    expect(qAbs(s.wheel()-600)<=15 && !s.actions().contains(Action::Down) && s.actions().count(Action::Scroll)>=20,"two fingers scroll up with the content");
    glass.both({600,500},{680,500},{600,260},{680,260});
    expect(qAbs(s.wheel()+720)<=15 && !s.actions().contains(Action::Down),"two fingers scroll down");
    glass.both({560,360},{720,360},{480,360},{800,360});
    const auto corner=s.corner();
    expect(s.sent.isEmpty() && qAbs(corner.x()-16384)<700 && qAbs(corner.y()-16384)<700,"a pinch zooms this window only");
    glass.both({480,360},{800,360},{580,360},{700,360});
    expect(s.sent.isEmpty() && s.corner()==QPoint(0,0),"pinched in, the picture fits again");
    // Three fingers mean nothing here. They must neither click nor get stuck.
    glass.put({{0,{500,300}}},12);glass.put({{0,{500,300}},{1,{600,300}}},12);glass.put({{0,{500,300}},{1,{600,300}},{2,{700,300}}},40);
    for (int i=1;i<=20;++i) glass.put({{0,QPointF(500,300+8*i)},{1,QPointF(600,300+8*i)},{2,QPointF(700,300+8*i)}});
    glass.lift({2});glass.lift({1,0});
    expect(s.sent.isEmpty(),"three fingers do nothing");
    glass.put({{0,{500,300}},{1,{600,300}},{2,{700,300}}},60);glass.lift({0,1,2});
    expect(s.sent.isEmpty(),"three fingers in one report do nothing either");
    glass.tap({300,500});
    expect(s.actions()==click && s.sent[1].code==1 && near(s.sent[1],300,500),"a tap after them clicks");
    // An open menu takes the first touch.
    QKeyEvent open(QEvent::KeyPress,Qt::Key_M,Qt::ControlModifier|Qt::AltModifier);
    QApplication::sendEvent(s.window.get(),&open);
    check(QTest::qWaitFor([&]{return s.window->menuOpen();}),"no session menu");
    QTest::qWait(300);glass.tap({1200,650});
    expect(!s.window->menuOpen() && s.sent.isEmpty(),"a tap beside the open menu only closes it");
    glass.tap({1200,650});
    expect(s.actions()==click && near(s.sent[1],1200,650),"the next tap clicks");
    // The touch keys are ordinary buttons. A finger presses them too.
    s.bar()->show();QTest::qWait(300);
    QAbstractButton *escape=nullptr;
    for (auto *b:s.bar()->findChildren<QAbstractButton *>()) if (b->isVisible() && b->text()=="Esc") escape=b;
    check(escape,"no Esc among the touch keys");
    glass.tap(escape->mapTo(s.window.get(),escape->rect().center()));
    expect(s.sent.size()==2 && s.sent[0].action==Action::KeyDown && s.sent[1].action==Action::KeyUp && s.sent[0].code==s.sent[1].code,"a touch key sends its key once");
    s.bar()->hide();
    touch->setMode(TouchControl::Trackpad);
    s.window->cursorAt(QPoint(640,360));
    glass.put({{0,{200,200}}});for (int i=1;i<=20;++i) glass.put({{0,QPointF(200+5*i,200+3*i)}});
    glass.lift({0});
    expect(!s.sent.isEmpty() && s.actions().count(Action::Move)==s.sent.size() && near(s.sent.last(),740,420),"as a trackpad, a finger moves the pointer");
    glass.tap({100,600});
    expect(s.actions()==click && s.sent[1].code==1 && near(s.sent[1],740,420),"and a tap clicks where the pointer is");
}
#endif
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    const bool onGlass=qEnvironmentVariable("FLUXDESK_TOUCH_REAL")=="1";
    if (app.platformName()!=(onGlass?"xcb":"offscreen")) return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("TouchTest");
    app.setQuitOnLastWindowClosed(false);
    try {
#ifdef Q_OS_LINUX
        if (onGlass) {real();return 0;}
#endif
        check(!TouchControl::available(),"a touch screen without one");
        finger=QTest::createTouchDevice();
        check(TouchControl::available(),"the touch screen was not found");
        direct();trackpad();viewOnly();keys();otherHosts();notches();phoneHost();menu();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
