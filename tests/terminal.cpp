// The terminal paints only the rows that changed. After every change the window
// has to look as if all of it was painted, and a letter must not cost a screen.
//
//   FluxTerminalCheck --bench   how long it takes, also with other alphabets
#include "design.h"
#include "terminal.h"
#include <QApplication>
#include <QBackingStore>
#include <QElapsedTimer>
#include <QPaintEvent>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <cstdio>
#include <stdexcept>
using namespace flux;
namespace {
void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
enum Flag : quint32 { Inverse=1, Bold=2, Italic=4, Underline=8, Wide=32, Spacer=64, Curl=4096, Selected=1<<16 };
// A screen as the network library hands it over.
struct Page {
    TermPicture p;
    Page(int columns,int lines) {
        p.info.columns=quint32(columns);p.info.lines=quint32(lines);p.info.cursorColumn=p.info.cursorLine=0;p.info.mode=1;
        p.cells.fill({' ',256,257,0},qsizetype(columns)*lines);
    }
    TermPicture::Cell &at(int x,int y) {return p.cells[qsizetype(y)*p.info.columns+x];}
    void write(int x,int y,const QString &text,quint32 ink=256,quint32 paper=257,quint32 flags=0) {
        for (const auto c:text.toUcs4()) if (x<int(p.info.columns)) at(x++,y)={c,ink,paper,flags};
    }
    void wide(int x,int y,char32_t c) {at(x,y)={c,256,257,Wide};at(x+1,y)={' ',256,257,Spacer};}
    void scroll() {
        const auto w=qsizetype(p.info.columns);
        p.cells.remove(0,w);p.cells.resize(w*p.info.lines,{' ',256,257,0});
    }
    void cursor(int x,int y) {p.info.cursorColumn=x;p.info.cursorLine=y;}
};
struct Paints final : QObject {
    qint64 pixels=0;int times=0;
    bool eventFilter(QObject *,QEvent *e) override {
        if (e->type()==QEvent::Paint) {++times;for (const auto &r:static_cast<QPaintEvent *>(e)->region()) pixels+=qint64(r.width())*r.height();}
        return false;
    }
};
void settle() {for (int i=0;i<3;++i) QCoreApplication::processEvents();}
// What the window holds, and what painting everything gives.
void same(TerminalView &t,const QString &after) {
    settle();
    // Straight from where the window keeps it, as taking a picture of a scaled window offscreen cuts it off.
    const auto *kept=dynamic_cast<QImage *>(t.backingStore()?t.backingStore()->paintDevice():nullptr);
    check(kept && !kept->isNull(),"nothing holds the window's picture");
    const auto held=kept->copy().convertToFormat(QImage::Format_RGB32);
    const auto ratio=kept->devicePixelRatio();
    const auto whole=t.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32);
    check(!held.isNull() && held.height()>=whole.height(),QString("the window's picture is missing: %1 x %2 at %3 for %4 x %5 at %6").arg(held.width()).arg(held.height()).arg(ratio)
          .arg(whole.width()).arg(whole.height()).arg(whole.devicePixelRatio()));
    const QPoint from=(QPointF(t.viewport()->mapTo(&t,QPoint()))*ratio).toPoint();
    int wrong=0;QPoint first;
    for (int y=0;y<whole.height();++y) {
        const auto *a=reinterpret_cast<const QRgb *>(held.constScanLine(y+from.y()))+from.x();
        const auto *b=reinterpret_cast<const QRgb *>(whole.constScanLine(y));
        for (int x=0;x<whole.width();++x) if (a[x]!=b[x] && !wrong++) first={x,y};
    }
    check(!wrong,QString("%1 pixels are old after %2, first at %3,%4").arg(wrong).arg(after).arg(first.x()).arg(first.y()));
}
void paints() {
    SshSession session;
    TerminalView t(&session);
    t.resize(760,470);t.setRunning(true);t.show();t.activateWindow();t.setFocus();
    check(QTest::qWaitForWindowExposed(&t),"the window");settle();
    const auto cells=t.cells();const int w=cells.width(),h=cells.height();
    Page s(w,h);
    Paints paints;t.viewport()->installEventFilter(&paints);
    for (int y=0;y<h;++y) s.write(0,y,QString("%1 The quick brown fox jumps over the lazy dog").arg(y,3),y%3?256:2,y%5?257:4);
    s.cursor(5,h/2);t.present(s.p);same(t,"the first picture");
    const qint64 screen=qint64(t.viewport()->width())*t.viewport()->height(),row=qint64(t.viewport()->width())*t.cellSize().height();
    // Nothing new, nothing painted.
    paints.pixels=0;t.present(s.p);settle();
    check(!paints.pixels,"a picture without a change was painted");
    // Typing.
    for (const auto c:QString("make -j8 && git push")) {
        paints.pixels=0;
        s.write(s.p.info.cursorColumn,h/2,QString(c));s.cursor(s.p.info.cursorColumn+1,h/2);
        t.present(s.p);same(t,QString("typing ")+c);
        // One time for the window, and one for the comparison, which paints all.
        check(paints.pixels-screen<=3*row+screen/50,QString("a letter painted %1 of %2 pixels").arg(paints.pixels-screen).arg(screen));
    }
    // Letters that are wide, tall or lean over, beside empty rows and colored ones.
    s.write(3,4,QString::fromUtf8("ÅÉÇgjpqy_|"),1,257,Bold|Italic);t.present(s.p);same(t,"tall letters");
    for (int i=0;i<4;++i) s.wide(20+2*i,5,U"漢字絵文"[i]);
    t.present(s.p);same(t,"wide letters");
    s.wide(30,6,U'😀');t.present(s.p);same(t,"an emoji");
    s.write(3,7,"e");s.p.marks.push_back({quint32(7*w+3),0x301});t.present(s.p);same(t,"an accent of its own");
    s.write(0,8,QString(QChar(0x2588)).repeated(8)+QString::fromUtf8("▄▀▌▐░▒▓─│┌┐└┘"),3);t.present(s.p);same(t,"blocks and frames");
    s.write(10,9,"under",256,257,Underline);s.write(18,9,"wave",256,257,Curl);s.write(26,9,"swapped",256,257,Inverse);
    t.present(s.p);same(t,"lines below text");
    for (int y=2;y<9;++y) for (int x=0;x<w;++x) s.at(x,y).flags|=Selected;
    t.present(s.p);same(t,"a selection");
    s.write(0,4,QString(w,' '));s.write(0,5,QString(w,' '));t.present(s.p);same(t,"letters that went");
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) s.at(x,y).flags&=~quint32(Selected);
    t.present(s.p);same(t,"no selection");
    // A clock at the top while someone types at the bottom leaves the rest alone.
    s.write(w-8,0,"12:34:56");s.write(0,h-1,"$ ls");s.cursor(4,h-1);
    t.present(s.p);settle();
    s.write(w-8,0,"12:34:57");s.write(4,h-1,"x");s.cursor(5,h-1);
    paints.pixels=0;t.present(s.p);same(t,"a clock and a letter");
    check(paints.pixels-screen<=6*row+screen/50,"the rows between two changes were painted too");
    for (int i=0;i<2*h;++i) {s.scroll();s.write(0,h-1,QString("line %1").arg(i));s.cursor(0,h-1);t.present(s.p);if (i%5==0) same(t,"scrolling");}
    // The cursor in each shape, blinking, and hidden.
    for (const quint32 shape:{0u,1u,2u}) {
        s.p.info.cursorShape=shape;s.cursor(3+int(shape),h-3);s.write(3+int(shape),h-3,QString::fromUtf8("Å"));
        t.present(s.p);same(t,QString("cursor %1").arg(shape));
    }
    s.p.info.cursorBlinks=1;s.p.info.cursorShape=0;t.present(s.p);settle();
    paints.pixels=0;paints.times=0;
    QElapsedTimer passed;passed.start();
    while (passed.elapsed()<1300) {QTest::qWait(20);}
    if (t.hasFocus()) {
        check(paints.times>=1,"the cursor does not blink");
        check(paints.pixels<=paints.times*9*qint64(t.cellSize().width()+1)*(t.cellSize().height()+1),QString("blinking painted %1 pixels in %2 times, more than the cursor").arg(paints.pixels).arg(paints.times));
    }
    same(t,"blinking");
    s.p.info.cursorBlinks=0;s.cursor(-1,-1);t.present(s.p);same(t,"no cursor");
    // Another size and theme paint everything.
    t.resize(600,380);settle();
    Page small(t.cells().width(),t.cells().height());small.write(2,2,"smaller");t.present(small.p);same(t,"another size");
    t.setZoom(t.zoom()+4);settle();
    Page large(t.cells().width(),t.cells().height());large.write(1,1,"larger");t.present(large.p);same(t,"larger letters");
    t.setRunning(false);same(t,"the end of its shell");
}
void bench() {
    SshSession session;
    TerminalView t(&session);
    t.resize(1500,900);t.setRunning(true);t.show();
    if (!QTest::qWaitForWindowExposed(&t)) return;
    const auto cells=t.cells();const int w=cells.width(),h=cells.height();
    const auto best=[&](auto &&change) {
        double least=1e9;
        for (int i=0;i<25;++i) {
            change(i);QElapsedTimer clock;clock.start();
            QCoreApplication::processEvents();
            least=qMin(least,clock.nsecsElapsed()/1e6);
        }
        return least;
    };
    printf("%d x %d cells at %d pixels\n",w,h,t.zoom());
    const std::pair<const char *,QString> kinds[]{{"Latin","The quick brown fox jumps over the lazy dog. "},{"Cyrillic",QString::fromUtf8("Съешь же ещё этих мягких французских булок. ")},
        {"Greek",QString::fromUtf8("Ξεσκεπάζω την ψυχοφθόρα βδελυγμία. ")},{"frames",QString::fromUtf8("│ ├──┤ ┌─┐ └─┘ ║ ═ ")},{"short lines",{}}};
    for (const auto &[name,text]:kinds) {
        Page s(w,h);
        for (int y=0;y<h;++y) s.write(0,y,text.isEmpty()?QString("$ ls"):text.repeated(w/text.size()+1).mid(y%7,w));
        t.present(s.p);settle();
        printf("%-12s whole screen %6.2f ms",name,best([&](int){t.viewport()->update();}));
        printf("   one letter %6.2f ms\n",best([&](int i){s.at(3+i,h-2).ch='a'+i;s.cursor(4+i,h-2);t.present(s.p);}));
    }
    Page s(w,h);
    for (int y=0;y<h;++y) for (int x=0;x+1<w;x+=2) s.wide(x,y,char32_t(0x4e00+(x*31+y*17)%2000));
    t.present(s.p);settle();
    printf("%-12s whole screen %6.2f ms\n","Chinese",best([&](int){t.viewport()->update();}));
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxDesk terminal test");
    QSettings().clear();
    styleApp();
    try {
        if (app.arguments().contains("--bench")) bench();
        else paints();
    } catch (const std::exception &e) {fprintf(stderr,"%s\n",e.what());return 1;}
    return 0;
}
