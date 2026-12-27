#pragma once
#include <QKeySequence>
#include <QObject>
#include <optional>
class QKeyEvent;

// The shortcuts of a session. Everything else that someone types goes to the
// other computer, so each of them can be another one or none.
namespace flux {
class Shortcuts final : public QObject {
    Q_OBJECT
public:
    enum Action {Menu,FullScreen,Files,Statistics,HoldMouse,Display,Tile,NextComputer,PreviousComputer,NextTab,PreviousTab,Code,Disconnect};
    static constexpr int count=Disconnect+1;
    // Tells when one changed, or how the mouse feels.
    static Shortcuts &here();
    static QString name(Action action);        // For people.
    // Display stands for the digits 1 to 9 with the same other keys.
    static QKeySequence keys(Action action);
    static QKeySequence usual(Action action);
    // For people, or nothing if there is none. `digit` is for Display.
    static QString text(Action action,int digit=1);
    // Which one these keys are. `digit` tells the display, counted from 1.
    static std::optional<Action> match(const QKeyEvent *event,int *digit=nullptr);
    // Why it cannot be these keys, or nothing.
    static QString problem(Action action,const QKeySequence &wanted);
    static void choose(Action action,const QKeySequence &wanted); // Empty: none.
    static void reset();
signals:
    void changed();
private:
    static const char *key(Action action);
};
// How the mouse here feels on other computers.
struct MouseFeel {
    static constexpr int slowest=10,fastest=1000;
    int speed=100;         // Of the wheel, in percent.
    bool reversed=false;   // The wheel turns the other way.
    bool swapped=false;    // Left and right button trade places.
    static MouseFeel saved();
    void save() const;
    // What to send for a turn of the wheel. `rest` keeps what is too little to
    // send, and `whole`: that host only knows whole notches of 120.
    int turn(int delta,double &rest,bool whole) const;
    int button(int code) const {return swapped && (code==1 || code==2)?3-code:code;}
    bool operator==(const MouseFeel &) const=default;
};
}
