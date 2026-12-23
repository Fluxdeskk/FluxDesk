// Touch gestures on a remote display and the touch keys. No host is needed:
// the viewer's input signal shows what the other computer would get.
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
        QObject::connect(window.get(),&Viewer::input,window.get(),[this](Input e){if (e.action!=Action::Release) sent.append(e);});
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
    check(s.wheel()==240 && !s.actions().contains(Action::Down),"two fingers did not scroll two notches");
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
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("TouchTest");
    app.setQuitOnLastWindowClosed(false);
    try {
        check(!TouchControl::available(),"a touch screen without one");
        finger=QTest::createTouchDevice();
        check(TouchControl::available(),"the touch screen was not found");
        direct();trackpad();viewOnly();keys();otherHosts();menu();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
