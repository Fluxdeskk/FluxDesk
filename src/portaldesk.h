#pragma once
// A screen that a Wayland desktop lets others see, and use where the desktop
// can allow that. The desktop asks the person here through its portal, see
// portaldesk.cpp. Everyone who visits at the same time shares one of these, so
// there is one question for all of them. The pictures come through PipeWire,
// see portal.cpp. Tests bring a portal and pictures of their own.
#include "linuxhands.h"
#include "linuxkeys.h"
#include "model.h"
#include <QSet>
#include <QThread>
#include <QVariantMap>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>

namespace flux {
// What the portal of this desktop can do.
struct PortalOffer {
    enum Device : uint { Keyboard=1, Pointer=2, Touch=4 };
    enum Source : uint { Monitor=1, Window=2, Virtual=4 };
    enum Cursor : uint { Hidden=1, Drawn=2, Apart=4 };
    bool known=false; // It answered.
    uint sources=0,cursors=0,castVersion=0,devices=0,remoteVersion=0;
    bool uses() const {return (devices&(Keyboard|Pointer))==(Keyboard|Pointer);}
};
// Where a picture lies on the canvas that viewers see: in the middle, as large as it fits.
QRect portalArea(QSize picture,QSize canvas);
// The place on the screen that a position of the viewer means, in the units of
// the desktop, which may scale what it shows. Beside the picture is its edge.
QPointF portalSpot(quint16 x,quint16 y,QSize canvas,QSize picture,QSizeF screen);

// The keyboard of the desktop, as far as it tells: every layout that someone
// can switch to, but not which one is in use now.
struct PortalBoard {
    QList<Keyboard::Keys> layouts;
    int locks=0,known=0; // LockKeys that are on, and those that can be seen at all.
    bool placed=false;   // This is the one in use, and keys go in by their place.
};
// Devices that the desktop itself offers for this, see eihands.h.
class PortalDevices : public Hands {
public:
    virtual bool ready() const=0;
    virtual int descriptor() const=0; // Something can be read there when the desktop has news.
    virtual bool heed()=0;            // Takes the news. False once the devices are gone.
    virtual void aim(const QString &mapping,const QRectF &screen)=0; // Which screen places are on.
    virtual PortalBoard board() const=0;
    virtual bool turning() const {return false;} // A smooth turn of the wheel goes on until settle().
    virtual void settle() {}
};
// How to press a key there: by its place, or by the character that it makes in
// whichever layout is in use.
struct PortalKey {bool symbol=false;int code=0;};
std::optional<PortalKey> portalKey(const PortalBoard &board,int code);
// What that makes, with everything that is held counted in. 0 if it depends on the layout in use.
std::optional<char32_t> portalMakes(const PortalBoard &board,int code,bool shift);
// The evdev number of one of our mouse buttons, or 0.
int portalButton(int code);

// How the pointer gets somewhere: straight there, or by a step from where it is.
struct PortalStep {bool by=false;QPointF at;};
// The portal takes a place in units of the desktop. GNOME counts it in pixels
// of the picture instead, and the portal refuses what is beyond the size in
// units, so half of a screen at twice the size would be out of reach. This
// finds out how a desktop counts from where the pointer went, and gets it to
// the rest of the screen by steps.
class PortalAim {
public:
    enum class Counts { Units, Pixels };
    void begin(QSizeF screen,QSize picture,Counts likely); // Again when the picture changes.
    QList<PortalStep> go(QPointF to,qint64 now);
    void moved(QPointF by); // By something else than go().
    void told(QPoint at,qint64 now); // The desktop says where the pointer is, in pixels of the picture.
    bool fresh(qint64 now) const {return sent && now-sent<=echo;} // Moved a moment ago.
    Counts counts() const {return way;}
private:
    static constexpr qint64 echo=250000; // What it tells may be from before our last step, in microseconds.
    double scale() const {return screen.width()>0?picture.width()/screen.width():1;}
    QSizeF screen;
    QSize picture;
    Counts way=Counts::Units;
    std::optional<QPointF> here,asked; // In units. The second is a place that waits for its proof.
    qint64 sent=0;
};

// What a viewer does, in the words of the portal. Knows what is held.
class PortalHands {
public:
    using Say=std::function<void(const QString &method,const QVariantMap &options,const QVariantList &arguments)>;
    explicit PortalHands(Say say):say(std::move(say)) {}
    uint devices=0; // What the person here allowed.
    int pixels=0;   // Not zero: this desktop takes each step of the wheel for a pixel, and so many make a notch.
    // `way` leads to the place of the pointer on the stream `node`. Empty if nobody knows it yet.
    void act(const Input &e,const PortalBoard &board,uint node,const QList<PortalStep> &way);
    void lift();
    bool turning() const {return turned;}
    void settle(); // The wheel has come to rest.
    bool idle() const {return pressed.isEmpty() && buttons.isEmpty();}
private:
    void key(const PortalKey &k,bool down);
    void type(char32_t letter,const PortalBoard &board);
    Say say;
    QHash<int,PortalKey> pressed; // Qt's code, and how it went down.
    QSet<int> buttons;
    bool turned=false;
    int rest[2]{};
};

// The pictures of a shared screen. They come and go on the thread of the desk.
class PortalPictures {
public:
    struct Pointer {bool shown=false;QPoint at;PointerShape shape;}; // On the picture. No key: as before.
    struct Events {
        std::function<void()> arrived;
        std::function<void(const Pointer &)> pointer;
        std::function<void(const QString &why)> ended;
    };
    virtual ~PortalPictures()=default;
    virtual QSize size() const=0;           // Of the newest one.
    virtual QImage take(QSize canvas)=0;    // The newest one on that canvas. Any thread.
};
class PortalDesk final : public QThread {
    Q_OBJECT
public:
    // Who or what ended it.
    enum class End { None, Unanswered, TurnedDown, Stopped, Broken };
    enum class Stage { Asking, Shared, Over };
    struct Wish {
        QString id;              // The display that stands for it in a session.
        QPoint corner;           // Where that is, for the pointer.
        QSize canvas{1920,1080};
        bool use=false;          // Someone may work here, not only look.
        bool added=false;        // A virtual monitor instead of one that is there.
    };
    struct Granted {uint node=0;quint64 serial=0;int remote=-1;uint cursor=0;QSize wanted;};
    // What tests replace.
    struct Parts {
        QString bus;                                             // Empty for that of the session.
        std::function<std::unique_ptr<PortalPictures>(const Granted &,PortalPictures::Events)> pictures;
        std::function<PortalBoard()> board;                      // As last seen. Asked for each key.
        std::function<void()> look;                              // Looks at it again, on the thread of the desk.
        std::function<QByteArray(const QString &name)> kept;     // The desktop's promise not to ask again.
        std::function<bool(const QString &name,const QByteArray &data)> keep;
        // A desktop whose portal cannot let anyone use it: someone else moves
        // the pointer, to this share of the whole desktop.
        std::function<void(const Input &e,const PortalBoard &board,const QRectF &screen,const QPointF &at)> hands;
        std::function<bool()> handsPossible;
        // What a desktop offers beside the calls of its portal. The number is a file.
        std::function<std::unique_ptr<PortalDevices>(int remote)> devices;
        PortalAim::Counts counts=PortalAim::Counts::Units;       // What to expect of this desktop.
        int pixels=0;                                            // See PortalHands.
        std::function<void()> handsLift;
        int patience=90000;
    };
    static Parts &parts();
    static PortalOffer offer(int timeoutMs=1500); // Asked once, until it answers.
    static std::optional<bool> canUseIfTold();    // canUse() without waiting. Nothing while it has not answered yet.
    static bool canUse(int timeoutMs=1500);       // Someone may be let work here, one way or the other.
    // The one that is there already or a new one. A capture holds it.
    static std::shared_ptr<PortalDesk> enter(const Wish &wish);
    static std::shared_ptr<PortalDesk> find(const QString &id,bool use);
    // Where the desktop's own promises are kept, and forgetting them.
    static QString promise(bool use,bool added);
    static bool promised(bool use);
    static void forget();
    struct Seen {QPoint at{-1,-1};PointerShape shape;};
    static Seen pointer(); // On whichever of them it is.
    static void inject(const Display &d,const Input &e);
    static void release();
    static int keyId(int code); // For counting who holds a key. -1 if there is none.
    static PortalBoard board(); // The keyboard that someone who works here presses keys on.

    explicit PortalDesk(Wish wish);
    ~PortalDesk() override;
    // Waits for a picture that is newer than the one seen last. Throws once it is over.
    bool wait(quint64 &seen,int ms);
    QImage picture(QSize canvas);
    QSize size() const;
    Stage stage() const;
    End end() const;
    bool over() const {return stage()==Stage::Over;}
    uint devices() const; // What the person here allowed. 0 until then.
    qint64 askingSince() const; // When the desktop asked the person here, or 0 if it does not.
    static QString reason(End how); // For people at this computer.
    const Wish wish;
private:
    friend class PortalTalk;
    void run() override;
    void act(const Input &e,QSize canvas);
    void lift();
    void letGo();
    void finish(End how);
    std::mutex acting,taking; // Input, and pictures. Each goes before the next one where both are held.
    mutable std::mutex mutex;
    std::condition_variable changed;
    Stage state=Stage::Asking;
    End ended=End::None;
    quint64 count=0;       // Of the pictures so far.
    qint64 asking=0,turnedAt=0;
    std::unique_ptr<PortalPictures> pictures;
    Seen seen;             // The pointer, on the picture.
    QSize canvas,natural;  // What viewers see it on, and the size of the pictures.
    uint node=0,given=0;
    QRectF screen;         // Of the stream, in the units of the desktop.
    PortalAim aim;
    std::unique_ptr<PortalHands> hands;
    std::unique_ptr<PortalDevices> direct; // Instead of those, where the desktop has it.
    bool byDevice=false;   // Through /dev/uinput instead of the portal.
    bool apart=false;      // The pointer comes beside the pictures, not in them.
};
}
