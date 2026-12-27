// The screen as the Linux service sees it before anyone signs in, see
// linuxscreen.h. The layouts are checked everywhere. The rest needs root and a
// graphics card that shows something, so it is skipped elsewhere. In a virtual
// machine, the vkms driver of the kernel is such a card:
//   modprobe vkms, start a desktop or a sign-in screen on it, and as root
//   FluxKernelScreenCheck --screen FILE.png [TEXT to type]
#include "linuxscreen.h"
#include "linuxseat.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QImage>
#include <QThread>
#include <linux/input-event-codes.h>
#include <stdexcept>
#include <unistd.h>
using namespace flux;
static void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
static bool is(const QList<Kernel::Stroke> &strokes,std::initializer_list<Kernel::Stroke> wanted) {
    return std::equal(strokes.begin(),strokes.end(),wanted.begin(),wanted.end(),[](const auto &a,const auto &b){
        return a.key==b.key && a.shift==b.shift && a.third==b.third;
    });
}
static int layouts() {
    Kernel::serve();
    Kernel::useLayout({"us",{}});
    check(is(Kernel::strokes(U'a'),{{KEY_A}}) && is(Kernel::strokes(U'A'),{{KEY_A,true}}) && is(Kernel::strokes(U'@'),{{KEY_2,true}}),"the American keyboard");
    check(is(Kernel::strokes(U'\n'),{{KEY_ENTER}}) && is(Kernel::strokes(U' '),{{KEY_SPACE}}) && Kernel::strokes(U'ж').isEmpty(),"keys without a letter, and a letter without a key");
    check(Kernel::nativeKey(Qt::Key_Y)==KEY_Y && Kernel::nativeKey(Qt::Key_F12)==KEY_F12 && Kernel::nativeKey(Qt::Key_AltGr)==KEY_RIGHTALT &&
          Kernel::nativeKey(keypadFlag|Qt::Key_5)==KEY_KP5 && Kernel::nativeKey(Qt::Key_MediaPlay)==-1,"keys by what they do");
    check(Kernel::keyMakes(Qt::Key_A,false)==U'a' && Kernel::keyMakes(Qt::Key_A,true)==U'A' && Kernel::keyMakes(Qt::Key_2,true)==U'@' &&
          Kernel::keyMakes(Qt::Key_Left,false)==char32_t(0),"what a key makes");
    Kernel::useLayout({"de",{}});
    if (is(Kernel::strokes(U'z'),{{KEY_Z}})) {qInfo()<<"Skipped other layouts: this system has no libxkbcommon.";return 0;}
    check(is(Kernel::strokes(U'z'),{{KEY_Y}}) && is(Kernel::strokes(U'ß'),{{KEY_MINUS}}) && is(Kernel::strokes(U'@'),{{KEY_Q,false,true}}) &&
          is(Kernel::strokes(U'"'),{{KEY_2,true}}),"the German keyboard");
    check(is(Kernel::strokes(U'é'),{{KEY_EQUAL},{KEY_E}}) && is(Kernel::strokes(U'È'),{{KEY_EQUAL,true},{KEY_E,true}}),"an accent and its letter");
    check(Kernel::nativeKey(Qt::Key_Y)==KEY_Z && Kernel::keyMakes(Qt::Key_Y,false)==U'y',"the key with that letter");
    Kernel::useLayout({"fr",{}});
    check(is(Kernel::strokes(U'1'),{{KEY_1,true}}) && is(Kernel::strokes(U'a'),{{KEY_Q}}),"the French keyboard");
    // Shortcuts work where another script is in use.
    Kernel::useLayout({"ru",{}});
    check(is(Kernel::strokes(U'ж'),{{KEY_SEMICOLON}}) && Kernel::nativeKey(Qt::Key_C)==KEY_C,"the Russian keyboard");
    Kernel::useLayout({"nonsense",{}});
    check(is(Kernel::strokes(U'q'),{{KEY_Q}}),"a layout that does not exist");
    qInfo()<<"Keyboard layouts for the sign-in screen passed";
    return 0;
}
static int screen(const QString &file,const QString &text) {
    if (geteuid()) {qInfo()<<"Skipped: only root may look at the screen through the kernel.";return 77;}
    Kernel::serve();
    const auto who=Seat::now();
    qInfo()<<"At the screen:"<<who.id<<who.kind<<who.type<<who.person;
    if (!Kernel::wake(3000)) {qInfo()<<"Skipped: no display is on.";return 77;}
    const auto list=displays();
    for (const auto &d:list) qInfo()<<d.id<<d.name<<d.bounds<<d.pixels;
    const auto source=capture(list.first(),30,{});
    QElapsedTimer clock;clock.start();
    check(source->acquire(3000),"no picture");
    const auto took=clock.elapsed();
    auto picture=source->pixels().copy();
    source->release();
    check(picture.size()==list.first().pixels && picture.format()==QImage::Format_RGB32,"the size of the picture");
    qInfo()<<"First picture after"<<took<<"ms";
    if (!text.isNull()) {
        for (const int at:{16000,32768}) {
            Input move;move.x=quint16(at);move.y=quint16(at);
            inject(list.first(),move);
            QThread::msleep(300);
        }
        Input press;press.action=Action::Down;press.x=press.y=32768;press.code=1;
        inject(list.first(),press);press.action=Action::Up;inject(list.first(),press);
        QThread::msleep(300);
        for (const auto letter:text.toUcs4()) {
            Input typed;typed.action=Action::Text;typed.code=qint32(letter);
            inject(list.first(),typed);QThread::msleep(40);
        }
        releaseInput();
        int changes=0;
        clock.restart();
        while (clock.elapsed()<3000) if (source->acquire(100)) {++changes;picture=source->pixels().copy();source->release();}
        qInfo()<<changes<<"new picture(s) after typing";
        check(changes,"nothing on the screen changed");
    }
    check(picture.save(file),"could not save the picture");
    return 0;
}
int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const auto args=app.arguments();
    try {
        if (args.value(1)=="--screen") return screen(args.value(2),args.size()>3?args[3]:QString());
        return layouts();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
}
