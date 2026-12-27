#pragma once
// A keyboard and a pointer that take keys by their place, as those of a person
// do. The kernel makes such devices for whoever may open /dev/uinput: the
// service before sign-in, and a desktop with Wayland whose portal cannot let
// anyone use it. Newer desktops offer them through libei, see eihands.h.
#include "linuxkeys.h"
#include "model.h"
#include <QPointF>
#include <QSet>
#include <functional>

namespace flux {
class Hands {
public:
    virtual ~Hands()=default;
    // `place` says where the pointer goes, in the units of these devices.
    void act(const Input &e,const Keyboard::Keys &keys,const std::function<QPointF()> &place);
    void lift();
    bool pressing() const {return !buttons.isEmpty();}
    virtual int locks()=0; // LockKeys that are on, as the screen's owner tells every keyboard.
protected:
    virtual void key(int code,bool down)=0;
    virtual void button(int code,bool down,bool free)=0; // `free`: without a place of its own.
    virtual void go(const QPointF &place)=0;
    virtual void by(QPoint distance)=0;
    virtual void turn(bool side,int amount,bool free)=0; // 120 for a notch, up and to the right.
    void forget() {held.clear();buttons.clear();pressed.clear();}
private:
    void press(int code,bool down);
    void tap(const Keyboard::Stroke &s);
    QSet<int> held;
    QHash<int,bool> buttons; // Whether it went down without a place.
    QHash<int,int> pressed;  // Qt's code, and the key that went down for it.
    bool told=false;
};
class KernelHands final : public Hands {
public:
    ~KernelHands() override {close();}
    static bool possible(); // This process may make such devices.
    bool open();
    bool isOpen() const {return keyboard>=0;}
    void close();
    // Here a place is a share of the whole desktop.
    void go(const QPointF &share) override;
    void nudge(int pixels); // Moves the mouse, which wakes a screen.
    int locks() override;
    // What these devices say they are, so that nobody takes them for those of a person here.
    static constexpr int vendor=0x464c,product=0x5558;
private:
    void key(int code,bool down) override;
    void button(int code,bool down,bool free) override;
    void by(QPoint distance) override;
    void turn(bool side,int amount,bool free) override;
    int keyboard=-1,pointer=-1,mouse=-1;
    qint64 ready=0;
    int wheel[2]{},lit=0;
    bool failed=false;
};
}
