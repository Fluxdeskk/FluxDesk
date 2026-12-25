#include "pointerlock.h"
#include "pointershape.h"
#include <QCoreApplication>
#include <QCursor>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QWidget>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace flux {
PointerLock::PointerLock(QWidget *widget):QObject(widget),area(widget) {}
PointerLock::~PointerLock() {release();}
QPoint PointerLock::middle() const {return area->mapToGlobal(area->rect().center());}
void PointerLock::engage() {
    if (on) return;
    on=true;placed=false;
#ifdef Q_OS_WIN
    // The mouse itself, before the desktop speeds it up or stops it at an edge.
    if (QGuiApplication::platformName()=="windows") {
        RAWINPUTDEVICE mouse{1,2,0,reinterpret_cast<HWND>(area->window()->winId())};
        raw=RegisterRawInputDevices(&mouse,1,sizeof(mouse));
    }
#endif
    if (raw) QCoreApplication::instance()->installNativeEventFilter(this);
    else area->installEventFilter(this);
    follow();
}
void PointerLock::release(QPoint at) {
    if (!on) return;
    on=false;
#ifdef Q_OS_WIN
    if (raw) {
        ClipCursor(nullptr);
        RAWINPUTDEVICE mouse{1,2,RIDEV_REMOVE,nullptr};
        RegisterRawInputDevices(&mouse,1,sizeof(mouse));
    }
#endif
    if (raw) QCoreApplication::instance()->removeNativeEventFilter(this);
    else area->removeEventFilter(this);
    raw=false;
    if (at.x()>=0) movePointerHere(area->mapToGlobal(at));
}
void PointerLock::follow() {
    if (!on) return;
#ifdef Q_OS_WIN
    if (raw) {
        // One pixel in the middle, where a click still belongs to the window.
        RECT r{};
        const auto window=reinterpret_cast<HWND>(area->window()->winId());
        const auto center=area->mapTo(area->window(),area->rect().center())*area->devicePixelRatioF();
        POINT p{center.x(),center.y()};
        if (ClientToScreen(window,&p)) {r={p.x,p.y,p.x+1,p.y+1};ClipCursor(&r);}
        return;
    }
#endif
    movePointerHere(middle());
}
// Elsewhere, put the pointer back after every motion and measure how far it got.
bool PointerLock::eventFilter(QObject *,QEvent *event) {
    if (event->type()!=QEvent::MouseMove) return false;
    const auto distance=static_cast<QMouseEvent *>(event)->globalPosition().toPoint()-middle();
    if (!distance.isNull()) {
        emit moved(distance*area->devicePixelRatioF());
        if (on) movePointerHere(middle());
    }
    return true;
}
bool PointerLock::nativeEventFilter(const QByteArray &,void *message,qintptr *) {
#ifdef Q_OS_WIN
    const auto *msg=static_cast<MSG *>(message);
    if (msg->message!=WM_INPUT || msg->hwnd!=reinterpret_cast<HWND>(area->window()->winId())) return false;
    RAWINPUT input;
    UINT size=sizeof(input);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam),RID_INPUT,&input,&size,sizeof(RAWINPUTHEADER))==UINT(-1) ||
        input.header.dwType!=RIM_TYPEMOUSE) return false;
    const auto &mouse=input.data.mouse;
    QPoint distance(mouse.lLastX,mouse.lLastY);
    if (mouse.usFlags&MOUSE_MOVE_ABSOLUTE) {
        // A virtual machine or another remote session knows only positions.
        const bool wide=mouse.usFlags&MOUSE_VIRTUAL_DESKTOP;
        const QPoint now(int(qint64(mouse.lLastX)*GetSystemMetrics(wide?SM_CXVIRTUALSCREEN:SM_CXSCREEN)/65535),
                         int(qint64(mouse.lLastY)*GetSystemMetrics(wide?SM_CYVIRTUALSCREEN:SM_CYSCREEN)/65535));
        distance=placed?now-last:QPoint();
        last=now;placed=true;
    }
    if (!distance.isNull()) emit moved(distance);
#else
    Q_UNUSED(message);
#endif
    return false;
}
}
