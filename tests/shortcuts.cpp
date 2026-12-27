// The shortcuts of a session and how the mouse feels: which keys stay here and
// which go to the other computer, also after someone chose others.
#include "inputpage.h"
#include "shortcuts.h"
#include "systemkeys.h"
#include "viewer.h"
#include <QApplication>
#include <QDialog>
#include <QPushButton>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMouseEvent>
#include <QSettings>
#include <QStandardPaths>
#include <QWheelEvent>
#include <stdexcept>
using namespace flux;
namespace {
using S=Shortcuts;
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
constexpr auto both=Qt::ControlModifier|Qt::AltModifier;
std::optional<S::Action> press(int key,Qt::KeyboardModifiers held,int *digit=nullptr) {
    const QKeyEvent e(QEvent::KeyPress,key,held);
    return S::match(&e,digit);
}
void choices() {
    S::reset();
    int digit=0;
    check(press(Qt::Key_M,both)==S::Menu && press(Qt::Key_F11,{})==S::FullScreen && press(Qt::Key_0,both)==S::Tile &&
          press(Qt::Key_7,both,&digit)==S::Display && digit==7,"the usual keys are wrong");
    // What programs there use stays theirs.
    check(!press(Qt::Key_M,Qt::ControlModifier) && !press(Qt::Key_M,both|Qt::ShiftModifier) && !press(Qt::Key_F11,Qt::ShiftModifier) &&
          !press(Qt::Key_7,both|Qt::KeypadModifier) && !press(Qt::Key_Escape,{}) && !press(Qt::Key_A,{}),"other keys stay here");
    check(S::keys(S::Disconnect).isEmpty() && S::text(S::Disconnect).isEmpty(),"disconnecting has keys that nobody chose");
    // AltGr is Ctrl and the right Alt on Windows, and writes letters in many languages.
    const auto written=[](int key,quint32 native,const QString &text) {
        const QKeyEvent e(QEvent::KeyPress,key,both,18,'E',native,text);
        return SystemKeys::written(&e,true);
    };
    check(written(0x20ac,0x42,"€") && written(0x118,0x42,"ę") && written(0x39c,0x42,"µ"),"what AltGr writes is taken for a shortcut");
    check(!written(0x20ac,0x06,"€") && !written(Qt::Key_E,0x42,"E") && !written(0x423,0x42,"E"),"a shortcut is taken for what AltGr writes");
    int told=0;
    QObject guard;
    QObject::connect(&S::here(),&S::changed,&guard,[&]{++told;});
    S::choose(S::Menu,QKeySequence("Ctrl+Shift+J"));
    check(told==1 && press(Qt::Key_J,Qt::ControlModifier|Qt::ShiftModifier)==S::Menu && !press(Qt::Key_M,both),"a chosen shortcut does not count");
    S::choose(S::Files,{});
    check(!press(Qt::Key_F,both) && S::keys(S::Files).isEmpty(),"one that was taken away still counts");
    S::choose(S::Display,QKeySequence("Alt+3"));
    check(press(Qt::Key_5,Qt::AltModifier,&digit)==S::Display && digit==5 && !press(Qt::Key_5,both) && S::text(S::Display,2).contains('2'),"other keys for the screens do not count");
    // What cannot be, with a reason.
    check(!S::problem(S::Menu,{}).isEmpty() && S::problem(S::Tile,{}).isEmpty(),"the menu can lose its keys, or another one cannot");
    check(!S::problem(S::Tile,QKeySequence("A")).isEmpty() && !S::problem(S::Tile,QKeySequence("Shift+A")).isEmpty() && S::problem(S::Tile,QKeySequence("F9")).isEmpty(),"a key for typing is taken");
    check(!S::problem(S::Tile,QKeySequence("Ctrl+Shift+J")).isEmpty() && !S::problem(S::Tile,QKeySequence("Alt+9")).isEmpty() && !S::problem(S::Display,QKeySequence("Alt+K")).isEmpty(),"keys are taken twice");
    check(!S::problem(S::Tile,QKeySequence("Ctrl+Alt+Del")).isEmpty() && !S::problem(S::Tile,QKeySequence("Alt+Tab")).isEmpty(),"keys that the other computer needs are taken");
    check(S::problem(S::Menu,QKeySequence("Ctrl+Shift+J")).isEmpty(),"its own keys are taken");
    S::reset();
    check(press(Qt::Key_M,both)==S::Menu && press(Qt::Key_F,both)==S::Files && !QSettings().contains("shortcuts/menu"),"the usual ones do not come back");
}
void wheel() {
    double rest=0;
    MouseFeel feel;
    check(feel.turn(120,rest,false)==120 && feel.turn(-7,rest,true)==-7 && feel.button(1)==1,"an ordinary mouse was changed");
    feel.reversed=true;
    check(feel.turn(120,rest,false)==-120 && feel.turn(-3,rest,false)==3,"the wheel does not turn around");
    feel={50,false,true};rest=0;
    check(feel.turn(120,rest,false)==60 && feel.button(1)==2 && feel.button(2)==1 && feel.button(3)==3 && feel.button(4)==4,"half the speed, or swapped buttons");
    // Nothing is lost: a hundred small turns are as far as one big one.
    int sum=0;rest=0;
    for (int i=0;i<100;++i) sum+=feel.turn(3,rest,false);
    check(qAbs(sum-150)<=1,"small turns get lost");
    // Hosts that only know whole notches.
    rest=0;
    check(!feel.turn(120,rest,true) && feel.turn(120,rest,true)==120 && !feel.turn(120,rest,true) && !feel.turn(-120,rest,true) && feel.turn(-120,rest,true)==-120,"half a notch is wrong");
    feel.speed=300;rest=0;
    check(feel.turn(-120,rest,true)==-360,"three times the speed");
    feel={75,true,true};feel.save();
    check(MouseFeel::saved()==feel,"the mouse is not remembered");
    QSettings().setValue("mouse/speed",-5);
    check(MouseFeel::saved().speed==MouseFeel::slowest,"a damaged speed was taken");
    MouseFeel{}.save();
}
// A real window: what it keeps and what it sends.
void window() {
    S::reset();MouseFeel{}.save();
    Config cfg;cfg.control=true;cfg.mode=Mode::Weave;cfg.keyboardHost=KeyboardHost::Windows;
    for (int i=0;i<3;++i) cfg.screens.append({QString::number(i),"Screen",{640*i,0,640,360},{640,360}});
    auto *v=new Viewer(0,cfg,1);
    QList<Input> sent;
    QList<int> steps;
    int focus=-1,ended=0;
    bool several=false;
    QObject::connect(v,&Viewer::input,v,[&](Input e){sent.append(e);});
    QObject::connect(v,&Viewer::layoutRequested,v,[&](Viewer::Layout l,int to){if (l==Viewer::Focus) focus=to;});
    QObject::connect(v,&Viewer::ended,v,[&]{++ended;});
    QObject::connect(v,&Viewer::computerStep,v,[&](int step,bool *any){if (any) *any=several;if (step) steps.append(step);});
    QImage image(640,360,QImage::Format_RGB32);image.fill(Qt::darkGray);
    v->resize(800,500);v->show();
    {Picture p(image);p.sequence=1;v->receive(std::move(p));}
    QElapsedTimer clock;clock.start();
    while (clock.elapsed()<400) QApplication::processEvents(QEventLoop::AllEvents,20);
    const auto type=[&](int key,Qt::KeyboardModifiers held){
        sent.clear();
        QKeyEvent down(QEvent::KeyPress,key,held),up(QEvent::KeyRelease,key,held);
        QApplication::sendEvent(v,&down);QApplication::sendEvent(v,&up);
        return std::count_if(sent.begin(),sent.end(),[key](const Input &e){return e.action==Action::KeyDown && e.code==key;});
    };
    // Whatever was held is let go there, and nothing goes down.
    const auto nothing=[&]{return std::none_of(sent.begin(),sent.end(),[](const Input &e){return e.action==Action::KeyDown || e.action==Action::Text;});};
    type(Qt::Key_2,both);
    check(focus==1 && nothing(),"a shortcut went to the other computer or did nothing");
    check(type(Qt::Key_9,both)==1,"a screen that is not there took the keys");
    check(type(Qt::Key_PageDown,both)==1 && steps.isEmpty(),"with one computer open, the keys for the next one are lost");
    several=true;
    check(!type(Qt::Key_PageDown,both) && !type(Qt::Key_PageUp,both) && steps==QList<int>({1,-1}),"stepping between computers");
    S::choose(S::Display,QKeySequence("Alt+1"));S::choose(S::Disconnect,QKeySequence("Ctrl+F4"));
    focus=-1;
    check(type(Qt::Key_2,both)==1 && focus==-1,"the old keys still count");
    type(Qt::Key_3,Qt::AltModifier);
    check(focus==2,"the new keys do not count");
    type(Qt::Key_F4,Qt::ControlModifier);
    check(ended==1 && nothing(),"disconnecting by keys");
    // The mouse, as it feels there.
    auto *canvas=v->findChild<QWidget *>("desktop");
    check(canvas,"no picture");
    const QPointF at=canvas->rect().center();
    const auto click=[&](Qt::MouseButton b){
        sent.clear();
        QMouseEvent down(QEvent::MouseButtonPress,at,canvas->mapToGlobal(at),b,b,{}),up(QEvent::MouseButtonRelease,at,canvas->mapToGlobal(at),b,{},{});
        QApplication::sendEvent(canvas,&down);QApplication::sendEvent(canvas,&up);
        QList<int> codes;
        for (const auto &e:sent) if (e.action==Action::Down || e.action==Action::Up) codes.append(e.code);
        return codes;
    };
    const auto turn=[&](int by){
        sent.clear();
        QWheelEvent e(at,canvas->mapToGlobal(at),{},{0,by},{},{},Qt::NoScrollPhase,false);
        QApplication::sendEvent(canvas,&e);
        int sum=0;
        for (const auto &one:sent) if (one.action==Action::Scroll) sum+=one.code;
        return sum;
    };
    check(click(Qt::LeftButton)==QList<int>({1,1}) && turn(120)==120,"clicks and the wheel do not arrive");
    MouseFeel{200,true,true}.save();
    check(click(Qt::LeftButton)==QList<int>({2,2}) && click(Qt::RightButton)==QList<int>({1,1}) && turn(120)==-240,"the mouse does not feel as chosen");
    // Only the other computer. Dragging the picture stays on the left button.
    MouseFeel{}.save();S::reset();
    delete v;
}
void dialog() {
    QWidget parent;
    showShortcuts(&parent);
    auto *d=parent.findChild<QDialog *>("shortcutsDialog");
    check(d,"no dialog");
    auto *menu=d->findChild<QKeySequenceEdit *>("keys0"),*tile=d->findChild<QKeySequenceEdit *>("keys6");
    menu->setKeySequence(QKeySequence("Ctrl+Shift+L"));
    check(S::keys(S::Menu)==QKeySequence("Ctrl+Shift+L"),"the dialog changes nothing");
    tile->setKeySequence(QKeySequence("Ctrl+Shift+L"));
    QApplication::processEvents();
    check(S::keys(S::Tile)==S::usual(S::Tile) && tile->keySequence()==S::usual(S::Tile) && !d->findChild<QLabel *>("error")->text().isEmpty(),"keys that are taken were given twice");
    menu->clear();QApplication::processEvents();
    check(menu->keySequence()==QKeySequence("Ctrl+Shift+L"),"the menu lost its keys");
    d->findChild<QPushButton *>("usualShortcuts")->click();
    check(S::keys(S::Menu)==S::usual(S::Menu) && menu->keySequence()==S::usual(S::Menu),"the usual ones do not come back in the dialog");
    d->close();
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    if (app.platformName()!="offscreen") return 2;
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("FluxDeskTest");app.setApplicationName(QString("Shortcuts-%1").arg(app.applicationPid()));
    app.setQuitOnLastWindowClosed(false);
    int result=0;
    try {choices();wheel();window();dialog();qInfo()<<"Shortcuts and the mouse feel as chosen";}
    catch (const std::exception &e) {qCritical()<<e.what();result=1;}
    QSettings().clear();
    return result;
}
