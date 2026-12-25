// The capture of an X server: whether it reads what changed, all of it and
// nothing twice, and what it costs while nothing does. Needs an X server, for
// example from xvfb-run.
#include "x11.h"
#include "x11watch.h"
#include "pointershape.h"
#include <QGuiApplication>
#include <QImage>
#include <cstdio>
#include <ctime>
#include <random>
#include <stdexcept>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
using namespace flux;
namespace {
void check(bool ok,const char *what) {if (!ok) throw std::runtime_error(what);}
double worked() {timespec t{};clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&t);return double(t.tv_sec)*1000+double(t.tv_nsec)/1e6;}
struct Screen {
    ::Display *x=openX11();
    int number=DefaultScreen(x);
    Window root=DefaultRootWindow(x),window=0;
    GC gc=nullptr;
    QRect all{0,0,DisplayWidth(x,number),DisplayHeight(x,number)};
    Screen() {
        XSetWindowAttributes how{};
        how.override_redirect=True;how.background_pixel=0x204060;
        window=XCreateWindow(x,root,0,0,unsigned(all.width()),unsigned(all.height()),0,CopyFromParent,InputOutput,CopyFromParent,CWOverrideRedirect|CWBackPixel,&how);
        XMapRaised(x,window);gc=XCreateGC(x,window,0,nullptr);XSync(x,False);
    }
    ~Screen() {XFreeGC(x,gc);XDestroyWindow(x,window);XCloseDisplay(x);}
    void fill(QRect r,unsigned long color) {
        XSetForeground(x,gc,color);
        XFillRectangle(x,window,gc,r.x(),r.y(),unsigned(r.width()),unsigned(r.height()));XSync(x,False);
    }
    // What is really there, read the slow way.
    QImage truth(QRect r) {
        auto *raw=XGetImage(x,root,r.x(),r.y(),unsigned(r.width()),unsigned(r.height()),AllPlanes,ZPixmap);
        const auto copy=QImage(reinterpret_cast<uchar *>(raw->data),raw->width,raw->height,raw->bytes_per_line,QImage::Format_RGB32).copy();
        XDestroyImage(raw);
        return copy;
    }
};
bool same(const QImage &a,const QImage &b) {
    if (a.size()!=b.size()) return false;
    for (int y=0;y<a.height();++y) for (int x=0;x<a.width();++x) if ((a.pixel(x,y)^b.pixel(x,y))&0xffffff) return false;
    return true;
}
void reads(bool listen) {
    Screen screen;
    auto *x=openX11();
    {
        X11Screen reader(x,listen);
        const QRect part(200,100,640,480);
        check(reader.read(part,0) && same(reader.picture(),screen.truth(part)),"the first picture is wrong");
        while (reader.read(part,50)) {}
        printf("%s, %s\n",reader.shared()?"shared memory":"no shared memory",reader.told()?"told what changes":"compares");
        check(reader.told()==listen,"the server does not say what changes");
        // Nothing happens.
        const auto begun=micros();const double before=worked();
        check(!reader.read(part,400) && micros()-begun>380000,"a change out of nowhere");
        const double idle=worked()-before;
        printf("400 ms without a change take %.1f ms of work\n",idle);
        check(!listen || idle<15,"waiting is not idle");
        // One small thing.
        screen.fill({300,200,40,10},0xff8800);
        const auto drawn=micros();
        check(reader.read(part,1000) && micros()-drawn<200000,"a change was missed");
        QRect box;for (const auto &b:reader.changes()) box|=QRect(b.x,b.y,b.width,b.height);
        check(box.contains(QRect(100,100,40,10)) && box.height()<=16 && (!listen || box.width()<=64),"too much counts as changed");
        check(same(reader.picture(),screen.truth(part)),"the change was read wrong");
        // Beside the part there is nothing to report.
        while (reader.read(part,30)) {}
        screen.fill({10,10,50,50},0x00ff00);
        check(!reader.read(part,120),"a change on another monitor counts");
        // Whatever happens, the picture is right once it rests. What a change
        // covers is all that may differ from the picture before.
        std::mt19937 rng(4);
        QImage last=reader.picture().copy();
        for (int round=0;round<250;++round) {
            for (int k=int(rng()%6);k>=0;--k)
                screen.fill({int(rng()%900),int(rng()%600),1+int(rng()%(round%9?60:500)),1+int(rng()%(round%7?30:400))},rng()&0xffffff);
            if (!reader.read(part,300)) continue;
            const auto now=reader.picture().copy();
            QRegion told;for (const auto &b:reader.changes()) told+=QRect(b.x,b.y,b.width,b.height);
            for (int y=0;y<now.height();y+=3) for (int px=0;px<now.width();px+=3)
                check(now.pixel(px,y)==last.pixel(px,y) || told.contains(QPoint(px,y)),"something changed without a word");
            last=now;
        }
        while (reader.read(part,60)) {}
        check(same(reader.picture(),screen.truth(part)),"the picture is not that of the display");
        // The monitor was moved.
        const QRect other(40,30,640,480);
        check(reader.read(other,0) && same(reader.picture(),screen.truth(other)),"another place was read wrong");
    }
    XCloseDisplay(x);
}
void pointer() {
    Screen screen;
    auto *x=openX11();
    const auto wear=[&](unsigned shape){
        const auto cursor=XCreateFontCursor(screen.x,shape);
        XDefineCursor(screen.x,screen.window,cursor);
        XWarpPointer(screen.x,None,screen.root,0,0,0,0,300,300);XSync(screen.x,False);
    };
    wear(XC_xterm);
    const auto text=x11Pointer(x,0);
    check(text.key && text.system<0 && visibleShape(text.image) && text.image.rect().contains(text.hot),"no shape of the pointer");
    check(x11Pointer(x,text.key).key==text.key && x11Pointer(x,text.key).image.isNull(),"an unchanged shape was sent again");
    wear(XC_gumby);
    const auto other=x11Pointer(x,text.key);
    check(other.key!=text.key && visibleShape(other.image) && other.image!=text.image,"another shape was missed");
    // Hidden, as while someone types.
    const char none[1]{};XColor black{};
    const auto pixmap=XCreateBitmapFromData(screen.x,screen.root,none,1,1);
    const auto empty=XCreatePixmapCursor(screen.x,pixmap,pixmap,&black,&black,0,0);
    XDefineCursor(screen.x,screen.window,empty);XSync(screen.x,False);
    check(x11Pointer(x,other.key).system==Qt::BlankCursor,"a hidden pointer counts as shown");
    XFreePixmap(screen.x,pixmap);XCloseDisplay(x);
}
}
int main(int argc,char **argv) {
    if (qEnvironmentVariableIsEmpty("DISPLAY")) {printf("No X server\n");return 77;}
    qputenv("QT_QPA_PLATFORM","xcb");
    QGuiApplication app(argc,argv);
    try {reads(true);reads(false);pointer();}
    catch (const std::exception &e) {fprintf(stderr,"%s\n",e.what());return 1;}
    printf("Reading an X server passed\n");
    return 0;
}
