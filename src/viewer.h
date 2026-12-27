#pragma once
#include <optional>
#include <functional>
#include "media.h"
#include "performance.h"
#include "micmenu.h"
#include "hostcontrol.h"
#include <QSet>
#include <QFrame>
#include <QLabel>
#include <QWidget>
#include <QElapsedTimer>
class QMenu;
class QPushButton;
class QTimer;
namespace flux {
class Canvas;
class SessionMenu;
class TouchBar;
// Where the window of a display is, to open it there again.
struct WindowPlace {
    QRect area;                 // When neither in full screen nor maximised.
    bool shown=true,full=false,maximized=false;
    bool extra=false;           // It shows a virtual screen, of this size.
    QSize pixels;
    // In the window with the tabs: the order there, and whether it is the one
    // in front. The rest is about that window then. See tabwindow.h.
    int tab=-1;
    bool front=false;
    int kept=0;                 // The tab that waits for it, for as long as the app runs.
};
class Viewer final : public QWidget {
    Q_OBJECT
    friend class McpTools; // AI agents use the session menu's features, see mcptools.h.
    friend class TabWindow;
    friend class ScreenMap;
    // The place it is to return to, and the one it got meanwhile. Whoever moves
    // it in between has decided otherwise.
    std::optional<WindowPlace> awaited;
    WindowPlace stand;
public:
    enum Layout { Focus, Tile, Spread, ToggleDisplay, Tabs };
    Viewer(int index,const Config &cfg,int sessionNumber=1);
    ~Viewer() override;
    // `quietly`: Focus takes neither the front nor the keyboard.
    static void arrange(const QList<Viewer *> &windows,Viewer *origin,Layout layout,int target=0,QScreen *screen=nullptr,bool quietly=false);
    static QString screenLabel(QScreen *screen,int number);
    // Viewer windows shown on a monitor here, leaving out `except`.
    static int windowsOn(QScreen *screen,const QList<Viewer *> &except={});
    // The monitors here, those with the fewest viewer windows first, apart
    // from `moving`. A new window goes to the first. `gone` is going away.
    static QList<QScreen *> freeMonitors(const QList<Viewer *> &moving={},QScreen *gone=nullptr);
    void moveToMonitor(QScreen *screen);
    WindowPlace place() const;
    WindowPlace home() const; // The place before its monitor went away, if it did.
    // Opens the window where it was. If that monitor is not there, it goes to
    // another one and moves over once the monitor is back.
    void restore(const WindowPlace &place);
    // Its monitor goes away, or one was connected.
    void leaveMonitor(QScreen *gone);
    void lookForMonitor();
    // A display has a window of its own or is a tab of the one that several
    // share. window() is that one then, also for full screen and minimizing.
    // Open means that there is a window or a tab, also behind others.
    bool isOpen() const;
    bool inFront() const {return isActiveWindow() && isVisible();} // The keyboard here goes to it.
    void comeForward();     // Opens it where it was, in front of everything else here.
    void putAway();         // Its window or its tab closes, and the session goes on.
    // The display whose picture is there now, or nothing.
    static Viewer *at(QPoint global);
    // Before and after it goes to another window, as what draws it belongs to one.
    void leaveWindow();
    void enterWindow();
    // Words over the picture, or at its tab if another one is in front.
    void say(const QString &text,int ms);
    void setComputer(const QString &name,const QByteArray &key={}) {computer=name;computerKey=key;updateMenu();emit described();}
    QString computerName() const {return computer;}
    QString displayName() const; // Empty if it is the only one of that computer.
    bool heard() const {return microphones.send;} // The microphone here is on for that computer.
    bool watched() const;                         // Its programs see the camera here.
    // Shows a new window on that monitor, or where the system puts it.
    void openOn(QScreen *screen,bool fullScreen=false);
    void setVisibleDisplays(const QList<int> &ids);
    // On a phone another app is in front, so the host need not send pictures.
    void setAway(bool on) {away=on;updateRate();}
    // Another window in full screen hides all of this one.
    void setCovered(bool on) {if (std::exchange(hidden,on)!=on) updateRate();}
    bool covered() const {return hidden;}
    // Someone looks at this display in another way for the next seconds, such as
    // an AI agent or a recording. True if it got no pictures until now.
    bool attend(int seconds);
    // No more pictures a second than this, while this computer is too slow for
    // all of them. Zero for no limit.
    void setCeiling(int fps) {if (std::exchange(ceiling,fps)!=fps) updateRate();}
#ifdef FLUX_MOBILE
    // What is on the display now. The rest of the work can be on another thread.
    std::function<QImage()> snapshot() const;
#endif
    void setDisplays(const Config &cfg);
    void setVirtualAction(const QString &text,bool enabled);
    // What the host offers now and this version understands.
    void setAbilities(Abilities allowed);
    void setPicture(const PictureOffer &offer); // What the host allows, or nothing.
    void fillPicture();                         // Its menu, before it opens.
    void setPhone(const PhoneState &state);     // The buttons of a host that is a phone.
    void setRate(int perSecond);                // As it was the last time with this computer.
    void setMirrored(int peers);
    void setFileAction(const QString &action);
    void setCode(bool offered,bool news); // `news`: someone shares code that nobody has looked at here.
    void setMicrophones(MicSelection state,bool revoked);
    // Whether the host lets programs there use the camera here, and whether one does now.
    void setWebcam(bool offered,bool on,bool live);
    int displayIndex() const {return index;}
    // A point in this window as a position on the remote display.
    bool locate(QPoint point,quint16 &x,quint16 &y) const;
    // The same, and the nearest position for a point beside the picture.
    void approach(QPoint point,quint16 &x,quint16 &y) const;
    // Takes a drag that may go on in another window or on another display.
    // `part` is where the pointer is in the picture, 0 to 1, or beyond it.
    // `held` is whether another button stays down. Also hears when a button
    // goes down, and Release when it came up unseen.
    // Says whether it passed the action on. See displaydrag.cpp.
    using Carry=std::function<bool(Action action,QPoint global,QPointF part,int button,bool held)>;
    void setCarry(Carry carry);
    // The host says where its displays are and lets this viewer move them.
    void setArrangeable(bool on);
    void receive(Picture p);
    void cursorAt(QPoint pos);
    void setPing(double value);
    // The host's own pointer, drawn at the local mouse position.
    void setPointer(int system,const QImage &image,QPoint hot);
    // A program there turns its view with the mouse, or stopped doing so.
    void setPointerHeld(bool held);
    // The mouse was taken back in another window of the session.
    void refusePointerHold();
    // The picture is not live: say so, offer a way out, and give keys and mouse back.
    // `returns` tells whether the session could be opened again.
    void setStalled(bool on,bool returns=false);
    bool isStalled() const {return stalled;}
    // Someone else uses this display now, or nobody else when empty.
    void setDisplayUser(const QString &name);
    Abilities allowed() const {return abilities;}
    // Earlier hosts with X11 make a whole notch of the wheel of every turn.
    bool wholeNotches() const {return keyboardHost==KeyboardHost::X11 && !(abilities&Introduces);}
    bool automaticHold() const {return holdMouse;}
    bool menuOpen() const;
    void tellHeld();
    // The key that was just passed on is number `count` of this session.
    void keySent(quint32 count);
    void setRoute(const QString &name);
    void setTiming(int medianUs,int p95Us,int mbps);
    void setMuted(bool enabled);
    void revokeControl();
    void setInk(int mode);
    int inkMode() const;
    void inputMenu(QMenu *);
    void setKeyboard(int profile);
    // What the colors of the host's display mean, and whether to show them
    // here the way they look there.
    void setHostColors(const QByteArray &icc);
    void setColorMatching(bool on);
    // The modes the host offers for this display, and the size it shows now.
    void setModes(const QVector<flux::DisplayMode> &modes,int current,bool changed);
    void resizeSource(QSize pixels);
signals:
    void pictureChosen(flux::PictureChoiceNow choice);
    void phonePressed(flux::PhoneAct act);
    void rateChosen(int perSecond);
    void fileRequested();
    void toolsRequested();
    void codeRequested();
    void controlLost();
    void keyboardChanged(int profile);
    void gamepadsChanged();
    void ink(int mode,quint16 x,quint16 y);
    void input(flux::Input event);
    void displayed(quint32 sequence);
    void ended();
    void described();       // Its name, its display or whether it answers. For its tab.
    void happened();        // Something that someone who looks elsewhere may want to know.
    // To the next computer that is open or the one before. 0 only asks whether there is one.
    void computerStep(int step,bool *any);
    void followChanged(); // The pointer, the active window or nothing, as the settings say.
    void reconnectWanted();
    void muted(bool enabled);
    void frameRate(int fps);
    void layoutRequested(Layout layout,int target);
    void sessionsRequested(QMenu *menu);
    void displaysRequested();
    void arrangeRequested();
    void pointerRefused();
    // Where its window should open. Nothing means wherever there is room.
    void virtualScreenRequested(QScreen *target);
    void virtualScreenRemoval(int id);
    void stopMirroring();
    void microphoneRequested(flux::MicSelection state);
    void webcamMenu(QMenu *menu); // Fill it.
    void webcamStopped();
    void modeRequested(flux::DisplayMode mode);
    void modeRestore();
protected:
    void closeEvent(QCloseEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    void changeEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void keyReleaseEvent(QKeyEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void focusInEvent(QFocusEvent *) override;
    bool event(QEvent *) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
private:
    void windowsSecurity();
    void touchKeyboard(bool shown);
    TouchBar *touchBar=nullptr;
    void toggle();
    void layoutParts();
    void key(QKeyEvent *,bool);
    bool shortcut(QKeyEvent *,bool);
    bool typeText(const QString &text);
    bool sendText(const QString &text);
    // Keys that the system here would take go to the other computer in full
    // screen, always or never, as chosen.
    void settleSystemKeys();
    void systemKey(int key,quint32 scan,bool down);
    void sendLocks();
    KeyboardKind keyboardKind() const;
    bool composing=false;   // Accents here wait for their letter.
    void refreshStats();
    void updateRate();
    void releaseKeys();
    void updateTitle();
    void updateMenu();
    void listMonitors();
    Canvas *canvas=nullptr;
    QString computer; // Its name. The menu of a phone says it, and tabs do.
    QByteArray computerKey; // If it is a saved one.
    bool tabbed=false;      // Its place is among the tabs, also while it is closed.
    int lastTab=-1;         // Which one it was then.
    SessionMenu *controls=nullptr; // Comes after the canvas, which asks for it.
    QPushButton *full,*metrics,*sound=nullptr,*files=nullptr,*code=nullptr;
    QMenu *rate=nullptr,*picture=nullptr,*phone=nullptr;
    PictureOffer pictures;
    QAction *tabAction=nullptr; // Into the window with the tabs, or out of it.
    QMenu *displayMenu,*monitors=nullptr,*visibility=nullptr,*micMenu=nullptr,*camMenu=nullptr;
    QAction *virtualAction;
    QMenu *virtualTargets=nullptr; // Where a new virtual screen opens, with several monitors.
    QVector<DisplayMode> modes;
    int currentMode=-1;
    bool modeChanged=false;
    void fillModes(QMenu *menu);
    QMenu *virtualList=nullptr;
    bool arrangeable=false;
    Abilities abilities=0;
    Config config;          // With the displays as last announced.
    QPushButton *inputBadge,*micBadge,*camBadge,*userBadge;
    QFrame *stallNotice=nullptr;
    QLabel *stallText=nullptr;
    QPushButton *stallAgain=nullptr;
    void ask(const QString &question,std::function<void()> yes);
    bool stalled=false;
    int mirrored=0;
    MicSelection microphones;
    Performance *panel;
    QTimer *meter;
    ViewSample sample;
    bool audioMuted=false,away=false,hidden=false;
    int ceiling=0;
    qint64 attended=0;
    bool textSupported=false, textMode=false;
    const int index;
    int count;
    const int session;
    int fps,requested;
    KeyboardHost keyboardHost=KeyboardHost::Legacy;
    bool securityKeys=false;
    int keyboardProfile=0;
    QHash<quint64,int> keys;
    QString typing;         // What the key being passed on should write.
    bool instant=true,holdMouse=true;
    QElapsedTimer toldHeld;
    QHash<int,int> remap;
    QElapsedTimer clock;
    int frames=0;
    qint64 bytes=0;
    double encode=0,decode=0;
};
}
