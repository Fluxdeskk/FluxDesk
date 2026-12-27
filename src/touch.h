#pragma once
#include "model.h"
#include <QElapsedTimer>
#include <QFrame>
#include <QTimer>
#include <optional>
class QAbstractButton;
class QInputMethodEvent;
class QTouchEvent;

namespace flux {
// What touch gestures need from a view of a remote display. Points are in the
// coordinates of the widget that receives the touches.
class TouchView {
public:
    // Input for the other computer, ink on its display, or only this window's picture.
    enum class Use { Control, Mark, Look };
    virtual ~TouchView()=default;
    virtual Use touchUse() const=0;
    // Whether the other computer ignores less than a whole notch of the wheel.
    virtual bool wholeNotches() const {return false;}
    // Where the remote display is drawn. Zoomed in, it reaches past the widget.
    virtual QRectF picture() const=0;
    // Where the pointer of the other computer is, if this side knows.
    virtual std::optional<QPointF> remotePointer() const=0;
    virtual void showPointer(QPointF at)=0;
    // A mouse event for the other computer at a point of the picture.
    virtual void input(Action action,QPointF at,int button)=0;
    // Scale this window's picture by `factor` around `from` and move that
    // point to `to`. The other computer sees nothing of it.
    virtual void zoomView(QPointF from,QPointF to,double factor)=0;
};

// Touches on a remote display become a mouse. A tap clicks, a tap with two
// fingers clicks the right button, and a finger held still clicks the right
// button when lifted or starts a drag when it moves. One finger moves the
// pointer like a trackpad, or acts where it touches. Two fingers scroll, or
// pinch to zoom and move the picture in this window.
class TouchControl final : public QObject {
    Q_OBJECT
public:
    enum Mode { Trackpad, Direct };
    TouchControl(QWidget *surface,TouchView *view);
    // A touch screen is attached. Touch pads stay a mouse.
    static bool available();
    Mode mode() const {return current;}
    void setMode(Mode mode);
    // The other side is a touch screen itself. A finger there does what it does
    // here, whatever the mode is, and one held still is a long touch.
    void setPlain(bool on);
    // Takes touch events from a touch screen.
    bool handle(QEvent *event);
    static constexpr int holdMs=500;
signals:
    void modeChanged(int mode);
private:
    enum class Phase { Idle, Pending, Moving, Holding, Dragging, Two, Scrolling, Pinching, Done };
    void touch(const QTouchEvent *e);
    void pair();
    void expired();
    void commit(QPointF at);
    void follow(QPointF at);
    void tap(QPointF at);
    void click(QPointF at,int button);
    void abandon();
    void ring(std::optional<QPointF> at);
    void moveSpot(QPointF by);
    QPointF spotPoint() const;
    bool trackpad() const;
    double slop() const;
    QWidget *surface;
    TouchView *view;
    QWidget *mark;
    Mode current;
    Phase phase=Phase::Idle;
    QTimer timer;
    QElapsedTimer clock;
    QMap<int,QPointF> active;   // Fingers that are down, by id.
    int finger=-1,other=-1;
    qint64 began=0,pairedAt=0,tappedAt=-1000000;
    QPointF start,last,tapped;
    QPointF spot{-1,-1};    // The trackpad pointer, as a fraction of the picture.
    bool plain=false;
    bool beyond=false;      // Moved before a second finger could still come.
    bool down=false;        // The left button is held over there.
    bool moved=false;
    QPointF centroid,origin;
    double spread=0,startSpread=0,wheel=0;
};

// The keys a touch screen lacks, the on-screen keyboard and the touch mode.
// Ctrl, Alt, the system key and Shift stay down until the next key or until
// they are tapped again.
class TouchBar final : public QFrame {
    Q_OBJECT
public:
    TouchBar(QWidget *viewer,KeyboardHost host,bool securityKeys,bool textInput);
    // Text from the on-screen keyboard.
    void type(const QString &text);
    void edit(const QInputMethodEvent *event);
    // Everything the viewer passed on, including this bar's keys.
    void sent(const flux::Input &event);
    void setMode(int mode);
    void dropModes(); // The other side is a touch screen, so only one makes sense.
    bool keyboard() const;
    void setKeyboard(bool shown);
    void place();
signals:
    void input(flux::Input event);
    void keyboardToggled(bool shown);
    void modeToggled(int mode);
    void securityRequested();
    void placed(); // It moved, for example with the on-screen keyboard.
protected:
    bool eventFilter(QObject *object,QEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void showEvent(QShowEvent *) override {emit placed();}
    void hideEvent(QHideEvent *) override {emit placed();}
private:
    QAbstractButton *addKey(const QString &name,const QString &text,const QString &accessible);
    void press(int key);
    void stroke(char32_t c);
    void latch(int key,bool on);
    void releaseLatched();
    QList<QAbstractButton *> keys;
    QHash<int,QAbstractButton *> modifiers;
    QList<int> latched;
    QAbstractButton *board,*modeKey,*moreKey;
    QList<QAbstractButton *> usual,rare; // Either of them shows, with `keys` that belong to neither.
    bool unicode;
};
}
