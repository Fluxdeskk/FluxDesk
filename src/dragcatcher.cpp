#include "dragcatcher.h"
#include "dropfolder.h"
#include <QCursor>
#include <QGuiApplication>
#include <QDragEnterEvent>
#include <QPainter>
#include <QScreen>
#include <utility>
#ifdef Q_OS_MACOS
#include <ApplicationServices/ApplicationServices.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace flux {
namespace {
// On X11 without a compositor nothing is transparent, so there it is a dot.
#ifdef Q_OS_LINUX
constexpr int side=5;
#else
constexpr int side=32;
#endif
constexpr int beat=10;      // ms between looks at the pointer.
constexpr int patience=280; // A drag with files shows within a few of them.
}
// Qt takes drops in tips on X11 only, where the window manager would place any
// other window itself. On a Mac they would also lie above what is dragged.
#ifdef Q_OS_LINUX
constexpr auto type=Qt::ToolTip;
#else
constexpr auto type=Qt::Tool;
#endif
namespace {
// Above the Dock and the menu bar, which would take the files otherwise, and
// below what is being dragged, as no target is looked for above that.
void overDock(QWidget *w) {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName()!="cocoa") return;
    const auto window=reinterpret_cast<id (*)(id,SEL)>(objc_msgSend)(reinterpret_cast<id>(w->winId()),sel_registerName("window"));
    if (window) reinterpret_cast<void (*)(id,SEL,long)>(objc_msgSend)(window,sel_registerName("setLevel:"),101);
#else
    Q_UNUSED(w);
#endif
}
// A program that drags looks around when the pointer moves. Inwards, since the
// pointer often waits at the edge of the desktop, where it cannot go further.
void nudge(QPoint at) {
    const auto *screen=QGuiApplication::screenAt(at);
    const int by=screen && at.x()<=screen->geometry().left()?1:-1;
#ifdef Q_OS_MACOS
    // There a drag follows only moves with the button held.
    if (QGuiApplication::platformName()=="cocoa" && CGEventSourceButtonState(kCGEventSourceStateCombinedSessionState,kCGMouseButtonLeft)) {
        for (const int x:{at.x()+by,at.x()}) if (const auto e=CGEventCreateMouseEvent(nullptr,kCGEventLeftMouseDragged,CGPointMake(x,at.y()),kCGMouseButtonLeft)) {
            CGEventPost(kCGHIDEventTap,e);CFRelease(e);
        }
        return;
    }
#endif
    QCursor::setPos(at+QPoint(by,0));QCursor::setPos(at);
}
}
DragCatcher::DragCatcher():QWidget(nullptr,type|Qt::FramelessWindowHint|Qt::WindowStaysOnTopHint|
                                   Qt::WindowDoesNotAcceptFocus|Qt::NoDropShadowWindowHint) {
    setObjectName("dragCatcher");
    setAttribute(Qt::WA_ShowWithoutActivating);setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_MacAlwaysShowToolWindow);
    setAcceptDrops(true);
    timer.setTimerType(Qt::PreciseTimer);timer.setInterval(beat);
    connect(&timer,&QTimer::timeout,this,&DragCatcher::follow);
}
void DragCatcher::look() {
    files.clear();
    over=answered=steady=false;rested=0;
    since.start();hunt.start();away.invalidate();
    last=QCursor::pos();
    setGeometry(QRect(last-QPoint(side/2,side/2),QSize(side,side)));
    show();overDock(this);
#ifndef Q_OS_MACOS
    raise(); // On a Mac this would also take the keyboard from the program in use.
#endif
    timer.start();
}
void DragCatcher::leave() {
    timer.stop();hide();
    over=false;
}
void DragCatcher::follow() {
    const auto at=QCursor::pos();
    rested=at==last?rested+1:0;
    last=at;
    const QRect area(at-QPoint(side/2,side/2),QSize(side,side));
    if (geometry()!=area) setGeometry(area);
    // It may not have noticed this window, or have left it again with the last
    // moves on their way here.
    if (!over && hunt.elapsed()>25) {hunt.restart();nudge(at);}
    if (!over && !answered) {
        if (since.elapsed()>patience) tell({});
        return;
    }
    if (over && !steady && rested>1) {steady=true;emit ready();}
    if (!over && away.isValid() && away.elapsed()>300) {leave();emit lost();}
}
void DragCatcher::tell(const QStringList &paths) {
    answered=true;files=paths;
    // Whatever else is dragged goes on without this window in its way.
    if (files.isEmpty()) QTimer::singleShot(0,this,[this]{if (files.isEmpty()) leave();});
    emit found();
}
// Only files, and only as copies, so that the originals stay. Whoever drags
// something else, or would move it, is refused and keeps it.
bool DragCatcher::takes(const QDropEvent *e) const {
    return (e->possibleActions()&Qt::CopyAction) && !files.isEmpty();
}
void DragCatcher::dragEnterEvent(QDragEnterEvent *e) {
    over=true;away.invalidate();
    if (!answered) tell(e->possibleActions()&Qt::CopyAction?localPaths(e->mimeData()):QStringList());
    if (!takes(e)) return e->ignore();
    e->setDropAction(Qt::CopyAction);e->accept();
}
void DragCatcher::dragMoveEvent(QDragMoveEvent *e) {
    if (!takes(e)) return e->ignore();
    e->setDropAction(Qt::CopyAction);e->accept();
}
void DragCatcher::dragLeaveEvent(QDragLeaveEvent *) {
    over=false;away.start();hunt.start();
    if (std::exchange(steady,false)) emit unready();
}
void DragCatcher::dropEvent(QDropEvent *e) {
    if (takes(e)) {e->setDropAction(Qt::CopyAction);e->accept();}
    else e->ignore();
    leave();
}
void DragCatcher::paintEvent(QPaintEvent *) {
    // Barely there. What is fully transparent takes no drops.
    QPainter p(this);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.fillRect(rect(),QColor(128,128,128,4));
}
}
