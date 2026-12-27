#pragma once
#include "code.h"
#include "halls.h"
#include "hostingphone.h"
#include "saveddevices.h"
#include "sharedinput.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <memory>

namespace flux {
class Collaboration;
// The input of all viewers on its way to the phone. It has a thread of its
// own, so that the finger never waits for a window. Android gets one thing at
// a time and says when it is done, so nothing piles up there.
class PhoneInput final : public QObject {
    Q_OBJECT
public:
    explicit PhoneInput(HostPhone *phone,int patienceMs=10000);
    ~PhoneInput() override;
    // From any thread.
    void take(const Display &screen,Input event);
    void press(PhoneAct act);
    // The owner is about to be asked something, and nobody else may answer it.
    // rests() follows once nothing of what came before can touch the phone.
    // Afterwards everything starts anew, with nothing of that left.
    void pause(bool on);
    void drop();                  // The same for what came until now, and it goes on at once.
signals:
    void rests(bool well);        // Not well: Android does not say so.
private:
    void act(const Display &screen,const Input &event);
    void add(hosting::KeyAct act);
    void pump();
    void type();
    void halt();                  // Takes back all that has not happened yet, and what is down.
    void halted(bool well);
    HostPhone *const phone;
    const int patienceMs;         // For Android to say that nothing moves any more.
    QThread thread;
    hosting::Finger finger;
    hosting::Keyboard keyboard;
    struct Typed {hosting::KeyAct act;int after;}; // The stroke before it, which has to end first.
    QList<Typed> waiting;
    QElapsedTimer clock;
    QTimer *later,*silence,*typing,*patience;
    std::atomic<bool> paused{false};
    bool busy=false;              // Android works on a key.
    int down=0;                   // The key that was pressed last, until it is let go.
    int halting=0;                // It still has to say that nothing moves any more.
};

// This phone as a host. Its owner starts it, gives a code to one person at a
// time, compares the digits and lets them in, and sees who is there. Devices
// that were allowed for good come in by themselves for as long as it is on.
// The page for it is mobile/hostingpage.h.
class Hosting final : public QObject {
    Q_OBJECT
public:
    // Nothing is on before its owner turns it on here.
    struct Terms {
        bool control=false,sound=false,files=false,clipboard=false;
        static Terms chosen();
        void keep() const;
    };
    enum class Stage { Off, Starting, Open, Inviting, Asking };
    struct Guest {
        Link *link=nullptr;
        Collaboration *tools=nullptr;
        QString name;
        Saved::Device device;     // With a key if it said which one it is.
        bool saved=false;         // It came in by itself.
        bool live=false,returning=false;
        bool control=false,sound=false;
        bool taken=false;         // Mouse and keyboard, for the rest of this visit.
        qint64 since=0;
    };
    explicit Hosting(std::unique_ptr<HostPhone> phone,QObject *parent=nullptr);
    ~Hosting() override;
    void start(RelayAccess relays);
    void stop(const QString &why={});
    // Another code, while the phone is shared.
    void invite();
    void withdraw();              // The code, or the one who asks.
    void allow(bool always);
    void takeBack(Link *guest);   // Mouse and keyboard, for the rest of its visit.
    void part(Link *guest);
    void forget(const Saved::Device &device);
    // This app shows a code, or something else that is not for those who watch.
    void shade(bool on);
    bool on() const {return now!=Stage::Off;}
    Stage stage() const {return now;}
    QList<Guest> guests() const;  // Those who are in, or may come back in a moment.
    QString code() const {return desk?desk->code():QString();}
    QString link() const {return invitation;}
    QString digits() const {return compare;}
    QString asker() const;        // Who wants to come in, as it calls itself.
    const Terms &offered() const {return terms;} // What the one with the code gets.
    bool rememberable() const {return !pending.device.key.isEmpty();}
    int secondsLeft() const;      // Of the code, or to answer.
    QString note() const {return said;} // Why it ended, or what just happened.
    HostPhone *phone() const {return device.get();}
    static constexpr int fps=30,mbps=20;
    static constexpr int mostGuests=4; // More of them would make the phone hot.
    static constexpr int comeBackSeconds=120;
    static constexpr int arriveMs=300; // So long what someone did last can take to reach a window.
    static constexpr int fadeMs=500;   // So long what a window showed last can take to leave the screen.
signals:
    void changed();
    void asked();                 // Someone is at the door.
    void silent();                // Android shows no notification of this app, so it stays off.
private:
    Link *connection(const QString &name);
    Config offer(const Terms &terms) const;
    PhoneState state() const;
    void watch(Link *link);
    void prepare(Link *link);
    void arrived(int way,quint64 visitor,const QByteArray &peer);
    void admit(Link *link,const QByteArray &peer,bool local);
    void entered(Link *link,const Config &cfg);
    void left(Link *link,const QString &why);
    bool expect(Guest &guest);
    void listen();
    void settle();                // The notification, the screen and whether anyone still needs this.
    void drop(Guest &guest);
    void revoke(Guest &guest);    // Mouse and keyboard, and nothing of what is allowed for later.
    void question(bool open);     // Before it shows, and once it is gone.
    void ask();                   // It shows.
    void say(const QString &text);
    Guest *find(Link *link);
    std::unique_ptr<HostPhone> device;
    std::shared_ptr<PhoneInput> hand; // Also held by connections that are about to end.
    std::shared_ptr<SharedInput> input;
    Halls *halls;
    std::unique_ptr<CodeDesk> desk;
    Stage now=Stage::Off;
    RelayAccess relays=RelayAccess::Disabled;
    Terms terms;
    Guest pending;                // The one with the code.
    QList<QHostAddress> addresses;
    QList<Guest> inside;
    QString invitation,compare,said;
    QTimer soon;
    qint64 until=0,knocked=0;
    bool always=false,asking=false,busy=false;
};
}
