#pragma once
#include "model.h"
#include "phonehost.h"
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <limits>
#include <optional>

// What viewers do with a mouse and a keyboard, in the terms of a phone: a
// finger on its screen, keys and text for the field with the focus, and its
// own buttons. These are only sums. What carries them out is a HostPhone.
namespace flux::hosting {
// The size in which a phone sends its display. It keeps the shape as closely
// as multiples of 16 allow, which encoders want, and stays small enough that
// the phone does not get hot.
QSize pictureSize(QSize display,int mostPixels=1300000);
// Where the display is in such a picture. Android centers it.
QRectF placeIn(QSize picture,QSize display);
// The pixel of the display that a position in the picture means.
QPointF spotIn(quint16 x,quint16 y,QSize picture,QSize display);
// The shape of the display, which changes when the phone is turned or folded.
// A finger needs the one it has right now. Everyone who looks gets a new one
// once it stays for a moment, all of them the same, and keeps it for long
// enough to begin again before the next one comes. Times are in microseconds.
class Shape {
public:
    static constexpr qint64 stays=150000,lasts=1000000;
    // False if it is the one of before.
    bool set(QSize size,int dpi,qint64 now);
    QSize held() const {return own;}
    QSize seen(qint64 now);
    double density() const {return dots/160.;}
private:
    QSize own,given;
    int dots=160;
    qint64 since=0,givenAt=0;
};

// A part of what a finger does. Android plays one after the other.
struct Piece {
    QList<QPointF> path;    // One point is a finger that stays where it is.
    QList<QPointF> other;   // A second finger at the same time, for a pinch.
    int ms=1;
    bool begins=false;      // It comes down at the first point. Otherwise it is there already.
    bool goesOn=false;      // It stays down after this.
};
// The finger. It follows the pointer while the left button is down. The wheel
// makes it drag the content along, and lift once that rests, so that nothing
// keeps sliding. Times are in milliseconds.
class Finger {
public:
    // `density`: how many pixels make 1/160 of an inch.
    void setScreen(QSize size,double density);
    void press(QPointF at,qint64 now);
    void move(QPointF at,qint64 now);
    void lift(QPointF at,qint64 now);
    // Turns of the wheel, 120 for a notch, as a viewer sends them.
    void wheel(QPointF at,int turn,bool sideways,qint64 now);
    void pinch(QPointF at,int turn);
    void letGo(); // Nobody uses it any more.
    // What comes next, once done() was called for the piece before. If
    // nothing does yet, `wait` says when to ask again, or -1. Without
    // `mayBegin`, the finger only ends what it is doing.
    std::optional<Piece> next(qint64 now,int &wait,bool mayBegin=true);
    // It was carried out, or something stopped it, such as another finger on the real screen.
    void done(bool well,qint64 now);
    bool resting() const {return strokes.isEmpty() && !running;}
    // Strokes count up. Whoever types keeps the number of the last one, and
    // waits until the first one that is left has a higher number.
    int first() const {return !strokes.isEmpty()?strokes.first().number:running?0:std::numeric_limits<int>::max();}
    int latest() const {return strokes.isEmpty()?0:strokes.last().number;}
private:
    enum class Kind { Drag, Wheel, Pinch };
    struct Stroke {
        Kind kind=Kind::Drag;
        QList<QPointF> points;  // Not sent yet.
        QPointF here;           // Where the finger is.
        QPointF from;           // Wheel: where the pointer is.
        QPointF left;           // And how far the content still has to go.
        double factor=1;        // Pinch.
        bool begun=false,ended=false;
        qint64 movedAt=0;
        int number=0;
    };
    std::optional<Piece> drag(Stroke &s,qint64 now);
    std::optional<Piece> roll(Stroke &s,qint64 now,int &wait);
    Piece squeeze(const Stroke &s) const;
    double dp(double value) const {return value*density;}
    QPointF inside(QPointF at) const;
    QList<Stroke> strokes;  // The first one is what the finger does now.
    QSize size;
    double density=2.6;
    bool running=false,last=false;
    int made=0;             // Strokes so far.
    qint64 sentAt=0,liftedAt=-1000;
};

// One thing to do for a key.
struct KeyAct {
    enum class What : quint8 { Text, Key, Button } what=What::Text;
    QString text;
    int key=0,meta=0;       // As android.view.KeyEvent counts them.
    PhoneAct button=PhoneAct::Back;
    bool operator==(const KeyAct &) const=default;
    static KeyAct write(QString text) {return {What::Text,std::move(text)};}
    static KeyAct press(int key,int meta=0) {return {What::Key,{},key,meta};}
    static KeyAct act(PhoneAct button) {return {What::Button,{},0,0,button};}
};
namespace Key { // The ones that mean more than a letter.
enum : int { Digit0=7, Up=19, Down, Left, Right, A=29, Tab=61, Space, Enter=66, Backspace, PageUp=92, PageDown, Delete=112, Home=122, End, Insert, F1=131 };
enum : int { Shift=0x41, Alt=0x12, Control=0x3000 }; // With the left one of each.
}
// The number of a Qt key there, or -1.
int androidKey(int code);
// The keyboard. Characters go as text, whatever keyboard they come from.
// Escape and the system key are Back and Home, as with a keyboard at a phone.
class Keyboard {
public:
    QList<KeyAct> take(const Input &event);
    bool controlHeld() const {return control;}
    void letGo() {shift=control=alt=system=alone=false;}
private:
    bool shift=false,control=false,alt=false,system=false,caps=false,alone=false;
};

// Text with a cursor or a selection. Before Android 13 an app can only
// replace all of the text in a field, so this works out what it should be.
struct Field {
    QString text;
    int from=0,to=0;
    bool lines=false;       // It takes more than one line.
    bool operator==(const Field &) const=default;
};
// False if this key does not change text, such as Enter where there is one line.
bool edit(Field &field,const KeyAct &act);
}
