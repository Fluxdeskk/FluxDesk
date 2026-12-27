#pragma once
#include "hostinginput.h"
#include "stream.h"
#include <QObject>
#include <memory>

namespace flux {
// What this phone does so that others can see and use it: ask its owner, keep
// a notification up, give its picture and move a finger on it. For Android it
// is in mobile/hostingandroid.cpp, and tests have a made-up one. iOS has no
// way to do this, so there the app stays without mobile/hosting*.
class HostPhone : public QObject {
    Q_OBJECT
public:
    static std::unique_ptr<HostPhone> here(); // Nothing where the system has no way.
    enum class No { Refused, Silent, Failed };          // Silent: its notifications are off.
    enum class End { Stopped, System, Silent };         // From the notification, by Android itself, or as that notification was turned off.
    // Asks the owner in a window of the system, each time anew. began() or refused() follows.
    virtual void begin(bool sound)=0;
    virtual void end()=0;
    virtual void tell(const QString &text)=0;           // In the notification that stays.
    // Someone wants to come in, and only this app can answer. Nothing takes it back.
    virtual void call(const QString &title,const QString &text)=0;
    // From any thread.
    virtual QVector<Display> displays() const=0;        // A display that was turned has its new shape here a moment later.
    virtual QSize held() const=0;                       // The shape it has right now, which is what a finger touches.
    virtual double density() const=0;                   // Pixels for 1/160 of an inch.
    virtual bool controllable() const=0;                // Its owner turned that on in the settings.
    virtual CaptureFactory capture() const=0;
    virtual bool leaks() const=0;                       // Others see the window of this app although Android was told to hide it.
    virtual bool hearable() const=0;                    // Apps let others hear them.
    virtual std::unique_ptr<Audio> sound()=0;
    virtual int buttons() const=0;                      // As phoneBit().
    virtual void openSettings()=0;                      // Where control is turned on.
    virtual void openAppInfo()=0;                       // Where Android lets this app ask for it at all.
    virtual void openNotifications()=0;
    virtual void occupied(bool on)=0;                   // Someone looks, so the screen stays on.
    // From the thread of the input. played() answers each piece, and typed() each key.
    virtual void play(const hosting::Piece &piece)=0;
    virtual void type(const hosting::KeyAct &act)=0;
    // Whatever was asked for until now no longer happens, and a finger that is
    // down goes. still() answers with the same number once nothing moves.
    virtual void halt(int number)=0;
signals:
    void began();
    void refused(flux::HostPhone::No why);
    void ended(flux::HostPhone::End why);
    void controlChanged();
    void turned();                                      // The display has another shape.
    void played(bool well);
    void typed();
    void still(int number);
};
}
