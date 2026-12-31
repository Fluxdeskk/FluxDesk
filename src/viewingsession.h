#pragma once
#include <QMap>
#include <QSet>
#include "link.h"
#include "viewer.h"
#include "webcamshare.h"
#include <QDeadlineTimer>
#include <QPointer>

namespace flux {
class ArrangeDialog;
class Collaboration;
// One outgoing connection owns one set of display windows. Frame, input and
// audio signals stay bound to its link while the launcher joins another.
class ViewingSession final : public QObject {
    Q_OBJECT
    friend struct SidesTest; // tests/sides.cpp switches sides.
    friend class McpTools; // AI agents see and use the session, see mcptools.h.
    friend struct GalleryTest; // tests/gallery.cpp looks at its dialogs.
    friend class ScreenMap; // Puts its displays beside those of other computers, see screenmap.h.
public:
    ViewingSession(Link *link,QString route,QObject *parent);
    ~ViewingSession() override;
    void start(const Config &cfg,int number,QScreen *destination=nullptr);
    QList<Viewer *> windows() const;
    void setMirrored(int peers);
    void deliver(int id,Input event);
    bool canControl() const {return control && !stopping;}
    // The other computer accepts typed Unicode text in this session.
    bool acceptsText() const {return canControl() && config.unicodeInput;}
    void focus();
    QString fileAction() const;
    void sendFile();
    void end();
    void tell(const QString &message); // A few words over the picture.
    // How often the other computer asked to switch sides, and until when it is not heard again.
    struct {int asked=0;QDeadlineTimer quiet;} sides;
    QString label() const;
    // Where the windows are, those of virtual screens too.
    QList<WindowPlace> places() const;
    // What someone recorded by hand when the connection ended, to go on after
    // it is back. See SessionRecorder::goOn().
    QMap<int,int> recordings() const {return recorded;}
    void record(const QMap<int,int> &what);
    // Asks for the virtual screens that there were, one after the other, and
    // puts their windows where they had been.
    void addScreens(const QList<WindowPlace> &screens);
    // The tabs that wait for those, see WindowPlace::kept.
    QList<int> awaited() const;
    void giveUp(int kept);
    void dropWaiting();
    // The name of the other computer, or the number of the session.
    QString name() const;
    QString title() const;      // The same, as the person here calls it. For tabs.
    Link *const transport;
    QByteArray computer; // Saved key of the other side, if there is one. Set before start().
    // A computer of the team that answers without anyone there, and what was asked for.
    int teamComputer=0;
    bool teamControl=false;
    QString teamName;
    qint64 begun=0;      // When the windows opened.
    bool placed=false;   // Its places are known and some are tabs, so start() opens nothing. See Home::restoreWindows().
    // Whether it can be opened again after a lost connection, given whether the
    // visit itself could go on. Without it, that alone counts.
    std::function<bool(bool)> returns;
    int hasty=0;         // Times in a row that the other side left right away.
    bool movingOn=false; // It leaves because this side chose another screen there.
    bool sessionsAsked=false; // Whose screen to see. Only at the start of a session that someone opened.
    // The displays of the other computer are dark. `wanted` survives a break.
    bool privacy=false,privacyWanted=false;
    bool blocked=false,blockWanted=false; // The keyboard and mouse there.
    bool following=false;
    void settleFollowing();
    void setPrivacy(bool on);
    void setInputBlock(bool on);
    // Show the host's colors the way they look there. Off unless chosen.
    void setColorMatching(bool on);
    bool ending() const {return stopping;}
    // The other computer said where its displays are, and moves them if asked.
    bool arrangeable() const {return !layout.isEmpty();}
signals:
    void sessionsRequested(QMenu *menu,Viewer *origin);
    void computerStep(int step,bool *any); // See Viewer::computerStep().
    void keyboardChanged(int profile);
    void input(int id,flux::Input event);
    void stopMirroring();
    void sidesRequested(); // To show this computer there instead.
private:
    Viewer *addView(int index);
    Config config;
    Abilities abilities=0;
    PictureOffer choices; // For the picture, within the host's limits.
    bool pictureRecalled=false;
    PhoneState phone;     // The other side, if it is one.
    QString remembers(const char *what) const; // The key for this computer, or nothing for one visit.
    // Reads the controllers of this computer while one of these windows is in
    // front, and passes them on without a detour through the interface.
    std::unique_ptr<PadReader> gamepads;
    void settleGamepads();
    int powerActions=0; // What the host lets this viewer ask for.
    void confirmPower(Viewer *origin,int action);
    // Administrator access on a Windows host, as the host said. See elevationmenu.cpp.
    int elevation=0;
    QString adminName; // As typed for it the last time in this session.
    void watchElevation();
    void elevationMenu(QMenu *menu);
    void askAdministrator();
    void requestAdministrator(); // Asks the host, or first for an account.
    void explainReach(int why);
    bool toldBarred=false;
    // Who is signed in to a Windows PC there, and whose screen this shows. See sessionsmenu.cpp.
    QVector<SignedIn> signedIn;
    SignedIn chosenPerson;
    void watchPeople();
    void askPeople();
    bool peopleWait=false;    // For someone to look at this session.
    void peopleMenu(QMenu *menu);
    void choosePerson(const SignedIn &one);
    // Where the displays are there, as the host said, and what follows from it:
    // arranging them, and drags from one to the next. See displaydrag.cpp.
    QVector<Arrange::Spot> layout;
    int layoutSerial=0;
    QPointer<ArrangeDialog> arranging;
    void watchLayout();
    void openArrange(Viewer *origin);
    void showLayout();
    // A drag from the window of one display. `on` is the display it is on now.
    struct Drag {
        int from=-1,on=-1;
        QPoint global,push;   // Against which edge of the monitor here.
        QPointF part;
        QPointF shift;        // How far pushing took it into the other display.
        int there=-1;         // Where the pointer of the host is.
        quint16 x=0,y=0;
    } drag;
    QTimer *pushing=nullptr;
    // Files were dragged out of the session, see filedrag.h. The button comes
    // up there once nothing on that computer takes them.
    QTimer *parting=nullptr;
    void part(Action action,int button);
    int mirrored=0;
    bool carry(int from,Action action,QPoint global,QPointF part,int button,bool held);
    bool carryTo(Action action,QPointF beyond,int button);
    QVector<int> unseen(const Viewer *from) const;
    bool muted=false,micsRevoked=false;
    bool eventFilter(QObject *object,QEvent *event) override;
    QList<QPointer<Viewer>> views; // By display number. Removed screens leave a gap.
    // The newest picture of each display, for screenshots. Decoders reuse
    // their buffers, so keeping these copies nothing.
    std::array<Picture,maxDisplays> pictures;
    // The host's pointer as last sent, for windows that open later.
    struct {bool known=false;int system=-1;QImage image;QPoint hot;} pointer;
    std::array<QPoint,maxDisplays> pointerAt;
    void recordPointer(int id);
    std::unique_ptr<Collaboration> tools;
    QMap<int,int> recorded;
    // A paste shortcut waits until the other computer has what was copied
    // here, and what is typed after it waits behind it.
    struct Late {int id;Input event;};
    QList<Late> late;
    QTimer *waiting=nullptr;
    QSet<int> shortcut;   // The keys held now that make a shortcut.
    int taken=0;          // A paste key whose files went as files. It never reaches the other computer.
    enum class Clip { No, Copy, Paste };
    Clip clip(const Input &event);
    void release();
    void send(int id,Input event);
    QPointer<Viewer> active;
    // Where words of this session belong: the display used last, if it is open.
    Viewer *voice() const;
    bool isFront() const; // Someone here works in it right now.
    // Where the next virtual screen of this computer opens, as asked from
    // `screenOrigin`. A choice is kept for as long as the host may take.
    QPointer<QScreen> screenTarget;
    QPointer<Viewer> screenOrigin;
    qint64 targetAt=0;
    void placeNew(Viewer *w);
    QList<WindowPlace> owed;    // Virtual screens still to come.
    bool owing=false,offered=false; // One was asked for. The host can add one now.
    int refusals=0;
    void askOwed();
    MicSelection microphones;
    WebcamShare *webcam=nullptr;
    void showWebcam(Viewer *w);
    bool control=false;
    bool hdrOffered=false; // Also while it is switched off here.
    bool matchColors=false,colorsUnknown=false;
    QHash<int,QByteArray> hostColors; // Profiles of the host's displays, checked.
    quint32 keysSent=0;
    struct Motion {
        std::mutex mutex;
        int display=0;
        Input event;       // The latest position, or the distance so far.
        bool queued=false;
    };
    std::shared_ptr<Motion> motion;
    QString route;
    int number=0;
    bool stopping=false;
};
}
