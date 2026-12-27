#pragma once
#include "link.h"
#include "reception.h"
#include "nearby.h"
#include "viewer.h"
#include "design.h"
#include "knock.h"
#include "saveddevices.h"
#include "presence.h"
#include "unattended.h"
#include <QPointer>
#include <QThread>
#include <optional>
class QSystemTrayIcon;
class QStackedWidget;
class QLineEdit;
class QComboBox;
class QCheckBox;
class QPushButton;
class QLabel;
class QBoxLayout;
class QHBoxLayout;
class QVBoxLayout;
class QSpinBox;
class QButtonGroup;
class QFrame;
class QDialog;
namespace flux {
namespace parts {class Segments;}
namespace ui {class Landscape;}
class Circle;
class CodeDesk;
class CodeSearch;
class ComputerGrid;
class ComputerList;
class Library;
class ViewingSession;
class Team;
class TeamShare;
class TeamUnattended;
struct UnattendedRequest;
class Collaboration;
class Participants;
class SharedInput;
class McpServer;
class Update;
class UpdateWindow;
class ShellDoor;
class HandControl;
class Halls;
class Reception;
struct SshHost;
class Stats;
// What a flux:// link, "--connect <code or invitation>" or "--saved <id>" asks
// for. Only what could work is kept. None connects by itself.
struct Launch {
    QString invitation,saved;
    bool rejected=false; // Something that is not an invitation was given.
    static Launch parse(const QStringList &arguments); // Starting with the program, as QCoreApplication::arguments().
    QStringList arguments() const;
    bool empty() const {return invitation.isEmpty() && saved.isEmpty();}
    // Names a saved computer in a shortcut without its key.
    static QString savedId(const QByteArray &key);
    // Writes a shortcut to "<program> --saved <id>" in the folder. Returns its path, or empty.
    static QString shortcut(const QString &folder,const QString &name,const QByteArray &key);
};
class Home final : public QWidget {
    Q_OBJECT
    friend class McpTools; // AI agents operate this window, see mcp.h.
    friend struct NearbyTest;  // tests/nearby.cpp asks to be let in.
    friend struct SidesTest;   // tests/sides.cpp switches sides.
    friend struct CircleTest;  // tests/circle.cpp looks at the list of computers.
    friend struct VisitsTest;  // tests/visits.cpp looks at who is here.
    friend struct RelaysTest;  // tests/relays.cpp answers its question.
    friend struct SignedInTest; // tests/signedin.cpp changes the screen of a PC.
    friend struct GalleryTest; // tests/gallery.cpp puts it into states that need another computer.
public:
    Home();
    ~Home() override;
    void showPage(int id);
    // Fills in the Connect page or selects a saved computer, and shows the
    // window. The user still chooses Connect.
    bool open(const Launch &request);
    // A command of this person, which leaves the window as it is. See commands.h.
    QJsonObject obey(const QJsonObject &question);
    // A launch at sign-in: waits in the tray for allowed devices, or opens
    // minimized when nothing would answer them without the window.
    void startInBackground();
    // Anonymous usage statistics, see stats.h. Asks first, and only builds with a key have them.
    void startStatistics();
    // Looks for new versions and shows what an update did. See update.h and updatewindow.cpp.
    void startUpdates();
    void startHands();
    // Page margins adapt when the window shrinks. A hidden page's wrapped
    // labels must not lock the native window to the previous layout height.
    bool hasHeightForWidth() const override {return false;}
private:
    QWidget *connectPage(); // homepage.cpp
    QWidget *sharePage();   // sharingpages.cpp
    QWidget *sessionPage();
    QWidget *settingsPage(); // settingspage.cpp
    // A code that stands in for an invitation. See code.h.
    std::unique_ptr<CodeDesk> desk;
    std::unique_ptr<CodeSearch> search;
    void joinCode(const QString &digits,const QList<QHostAddress> &also={});
    void codeFailed(int problem);
    void shapeCode();
    void fitPaste();
    QList<QVBoxLayout *> cardLayouts;
    QBoxLayout *shareColumns=nullptr;
    QFrame *shareDivider=nullptr;
    QList<QHBoxLayout *> footers;
    QLabel *shareSummary=nullptr;
    void summarizeShare();
    void fillStep(QLabel *step,int number,bool done);
    // The first page: what to show for this person right now.
    void updateHome();
    void quickShare();
    void computerMenu(const Saved::Device &device,QMenu *menu);
    void noteComputer(const Saved::Device &device); // Its group and tags, in marksdialog.cpp.
    void openComputer(const Saved::Device &device);
    void askForCode(const QString &computer);
    ui::Landscape *banner=nullptr;
    ComputerGrid *computers=nullptr;
    ComputerList *allComputers=nullptr;
    QWidget *computersArea=nullptr,*howTo=nullptr,*shareCard=nullptr,*sessionCard=nullptr,*connectCard=nullptr;
    QLabel *shareNote=nullptr;
    // One question instead of many switches: may they use this computer, or
    // only watch? The Share page still has every switch.
    parts::Segments *quickLevel=nullptr,*shareLevel=nullptr,*grantLevel=nullptr;
    void setLevel(bool full);
    void chooseLevel(bool full);
    static bool preferControl();
    bool grantsControl() const;
    // Each moment of a session on the page both sides see.
    enum class Stage { Preparing, Inviting, Asking, Connecting, Comparing, Sharing };
    void stage(Stage next);
    Stage moment=Stage::Preparing;
    void showCode();
    void enterSession();
    void leaveSession();
    Config offered() const;
    QString describeShare(const Config &cfg) const;
    QFrame *codePanel=nullptr;
    QLabel *bigCode=nullptr,*linkHint=nullptr;
    QWidget *sessionForm=nullptr,*sessionPicture=nullptr;
    void fitSession();
    QPushButton *copyCode=nullptr;
    QWidget *inviteSteps=nullptr,*linkRow=nullptr,*sharingArea=nullptr,*grantRow=nullptr,*busyLine=nullptr;
    // What to do about a message, such as trying again.
    QPushButton *noticeAction=nullptr;
    std::function<void()> remedy;
    void offerRemedy(const QString &name,std::function<void()> action);
    std::function<void()> lastAttempt; // The connection to try again.
    // Settings, one topic at a time.
    void showSetting(QWidget *control);
    QButtonGroup *topics=nullptr;
    QStackedWidget *topicPages=nullptr;
    QWidget *topicNames=nullptr,*topicRule=nullptr;
    QComboBox *topicMenu=nullptr;
    QBoxLayout *homeColumns=nullptr;
    bool linkGiven=false; // Someone here copied the link of this share.
    int pageRoom=0,sectionSides=0; // How wide a page is, and what its margins take of that.
    void fitSettings();
    QWidget *accessList=nullptr;
    QVBoxLayout *accessRows=nullptr;
    void fillAccess();
    void checkConnection();
    void keepAwake();
    void themeChanged();
    parts::Segments *appearance=nullptr,*textSizes=nullptr;
    QFrame *sidebar();
    QWidget *toolbar();
    void openWorkspace(QString page={});
    void openLibrary(int index,QString filter={});
    void quickFind();
    void setTheme(bool dark);
    void updateWorkspace();
    void updateShareOptions();
    void updateCode(); // Whether someone here can write code together, and has news.
    // Applies a changed workspace settings profile to this window, without a restart.
    void applyProfile();
    void updateInternetAccess();
    void connectionChanged();
    void openRelays();
    void openProxy();
    // True if a question about relays has to be answered first. `then` runs after it.
    bool askAboutRelays(std::function<void()> then);
    void describeWays();
    // Saved devices that came through a hall, which stays open for more.
    void visitorArrived(int way,quint64 visitor,const QByteArray &peer);
    void tellOfVisit(const Saved::Device &device);
    void considerVisitor(Link *transport,int way,std::shared_ptr<SharedInput> input,const QByteArray &peer,int waited);
    void othersStay();      // The first of several left.
    void reviewVisits();    // Whose access ended leaves.
    int visitors() const;
    QList<Link *> arriving;
    bool leaving=false;                     // This window goes away.
    bool goesOn=false;                      // The visit, although its saved access was taken away here.
    // Where the picture comes from. Tests show something else.
    inline static CaptureFactory eyes=&capture;
    inline static std::function<QVector<Display>()> seen=&displays;
    inline static std::function<bool(bool,QString &)> permitted=&requestPermissions;
    static bool viewersChoose(); // The picture, within the limits in Settings.
    QPushButton *relaysButton=nullptr,*proxyButton=nullptr;
    QPointer<QDialog> relayQuestion;
    void joinInvitation(const QString &text);
    // By address, there and here, and the person's computers on Tailscale. See byaddress.cpp.
    std::unique_ptr<Knock> knock;
    QString knockName; // How the person knows that computer.
    QString givenCode;
    QString givenPassword; // For the next address, from an agent that already has it.
    QPointer<QDialog> passwordDialog,entranceDialog;
    // The other devices of this person, which show the same list. See circle.h.
    void openCircle(const QString &invitation={});
    Circle *circle=nullptr;
    QPushButton *ownDevices=nullptr;
    QPointer<QDialog> circleDialog;
    void joinAddress(const Places::Typed &place,const QString &name={});
    void addressAnswered();
    void askToEnter();
    void askPassword(const QString &why);
    void addressFailed(Knock::Problem problem);
    void leaveAddress(const QString &text);
    Reception *reception=nullptr;
    std::shared_ptr<Reception::Memory> doors=std::make_shared<Reception::Memory>(); // What both of them remember.
    Reception *openDoor(Reception *door);
    void receive();
    bool admitVisitor(const Saved::Device &device);
    bool tellDoor(bool local); // Whom it lets in now. False if nobody waits there.
    void openEntrance(); // entrancedialog.cpp
    void openAddresses(); // guarddialog.cpp
    // Being found on this network, and finding others there. See nearbypages.cpp.
    static bool findable();
    void beFound();
    void visitorAsks(const Reception::Question &question);
    void showVisitor(const Reception::Question &question);
    void letIn(quint64 question,bool control,bool always);
    void visitorLost();
    void lookNearby(bool on);
    void nearbyFound();
    void askThere();
    Reception *porch=nullptr; // Only for those who ask, at a port of its own.
    NearbyDesk *nearbyDesk=nullptr;
    NearbySearch *nearbySearch=nullptr;
    QList<Saved::Device> onNetwork;
    ComputerGrid *around=nullptr;
    QWidget *aroundArea=nullptr;
    QPointer<QDialog> visitorDialog;
    void dismissVisitor(); // The question of a stranger must not keep out those who may come in.
    struct Letting {quint64 question=0;bool always=false;std::function<void(const QString &)> give;};
    std::optional<Letting> letting; // Someone here just agreed, so nobody is asked again.
    void wake(const Saved::Device &device);
    void wakeAndOpen(const Saved::Device &device);
    void describeAddresses();
    bool addressesChanged(); // False if the service for access before sign-in did not hear of it.
    QPushButton *addressRules=nullptr;
    QPushButton *entrance=nullptr;
    static bool showsTailscale();
    static bool showsNetwork();
    void showNetwork(bool on);
    void lookOnTailscale();
    void tailscaleFound(const QList<Saved::Device> &found);
    ComputerGrid *tailnet=nullptr;
    QWidget *tailnetArea=nullptr;
    QList<Saved::Device> onTailscale;
    QList<QHostAddress> tailscaleAddresses;
    QElapsedTimer askedTailscale;
    bool askingTailscale=false;
    // SSH for saved devices to this computer, and from here to others. See
    // shelldoor.h and sshwindow.h.
    ShellDoor *door=nullptr;
    void offerShell(Link *to,const Saved::Device &device);
    void offerShell(); // To everyone who is here, after what they may do has changed.
    void bringDevice(const QByteArray &key,const QString &name);
    // Switching sides, in sides.cpp. First at the computer of whoever watches.
    void offerSides(ViewingSession *client,bool wanted=false);
    void askSides(ViewingSession *client,bool control);
    void sidesAnswered(ViewingSession *client,int answer);
    void watchSides();
    void wantSides();
    struct Turning {QPointer<ViewingSession> client;Config cfg;int number=0;bool agreed=false;};
    bool othersOpen(ViewingSession *client); // Whoever sees this screen would see those sessions, too.
    int turns=0;
    static inline int sidesWithin=40000; // Someone there has 30 seconds to decide. Tests are quicker.
    static inline int sidesLeave=5000;   // For the other side to end the session once it knows where to go.
    std::optional<Turning> turning;
    QPointer<QDialog> sidesDialog;
    QPushButton *askSwitch=nullptr;
    QString switchTo; // Where this computer goes once the visit is over.
    void addShells(QMenu *menu,const QByteArray &only={}); // Saved computers with a terminal, files and ports.
    void openRdp(const SshHost &host);
    bool openSsh(const QString &text); // False if it is something else.
    // AI agents through MCP, off until turned on. See mcp.h and mcppanel.cpp.
    McpServer *agents=nullptr;
    QPushButton *agentsBadge=nullptr;
    QPointer<QDialog> agentsDialog;
    void openAgents();
    void showAgents();
    Update *updates;
    HandControl *hands; // The pointer by hand movements, see handcontrol.h.
    QPushButton *updateBadge=nullptr;
    QPointer<UpdateWindow> updateWindow;
    QAction *trayUpdates=nullptr;
    bool justUpdated=false,accessBehind=false;
    void openUpdates();
    void showUpdates();
    void fitUpdateBadge();
    void checkAccessVersion();
    void leaveForUpdate();
    void returnAfterUpdate();
public:
    void reopenSessions(); // Those that were open when the app last ended.
private:
    Stats *stats;
    Team *team;
    TeamShare *teamShare=nullptr;
    // Unattended support for this computer from the workspace. hostUnattended() is in teamunattended.cpp.
    TeamUnattended *unattended=nullptr;
    void hostUnattended(TeamUnattended *by,const UnattendedRequest &request);
    // This computer as the workspace knows it, while nobody is signed in there.
    Team *station=nullptr;
    QByteArray stationMark; // Which key and list it answers with.
    void takeStation();
    void enrolled(bool on);
    bool answersWorkspace() const;
    // Whether who is here now can come in again without anyone here.
    bool comesBack() const;
    int outwaited=0;bool outwaiting=false; // Linux: for the service from before sign-in to leave.
    bool hostFor(TeamUnattended *by,const UnattendedRequest &request,const QVector<Display> &present);
    QPushButton *workspace,*optionsButton,*toolsButton,*codeButton,*sendFileButton;
    std::unique_ptr<Collaboration> tools;
    std::unique_ptr<Participants> participants;
    std::shared_ptr<SharedInput> sharedInput;
    // What the invitation offered when it admits several viewers.
    Config groupBase;
    QPushButton *viewersButton,*screenButton;
    QList<int> extraScreens; // Virtual screens of this share, by display number.
    void showScreens(const QString &label,bool enabled);
    void showEngines();
    QLabel *connectHint,*shareHeading;
    ShareOptions options;
    int recipient=0;
    bool inTeam=false;
    QPointer<QDialog> workspaceDialog;
    void refresh();
    void refreshNetworks(bool reset=false);
    RelayAccess relayAccess() const;
    void refreshDestinations();
    void updateMicrophones(MicSelection selection);
    void host();
    void join();
    enum class Role { Host, Viewer };
    void setup(Role role,Link *adopt=nullptr,QByteArray computer={});
    void refreshDevices();
    bool narrow(const Saved::Device &less);
    bool takeOutThere(const QList<QByteArray> &gone);
    void awaitService();
    void checkPresence();
    void showPresence();
    Presence::State presenceOf(const Saved::Device &device) const;
    void stopListeners();
    void listenForSaved();
    void reconnect(const Saved::Device &device);
    void rememberViewer(const Config &cfg);
    void forgetViewer();
    void endRecording(const QByteArray &key); // This device may not record anymore, now or later.
    Halls *halls=nullptr;
    QSystemTrayIcon *tray=nullptr;
    // An idle Personal host with an explicit saved grant stays available without its window.
    bool availableInBackground() const;
    void toTray(bool available=true); // To devices that may connect, or only because an agent still works elsewhere.
    QPushButton *allowedDevices,*forgetAccess,*startup;
    Presence *presence;
    QTimer *presenceTimer;
    QCheckBox *alwaysAllow;
    Saved::Device pendingDevice;
    QList<QHostAddress> pairingAddresses;
    Config shareRequest;
    bool reconnecting=false;
    // A saved computer that went away for a moment, such as for a restart or
    // because someone signed in there. Its windows open again as they were.
    struct Comeback {
        Saved::Device device;
        QList<WindowPlace> windows;
        QMap<int,int> recorded; // By hand until the connection was lost, see SessionRecorder::goOn().
        qint64 until=0;
        int hasty=0;
        bool announced=false,privacy=false;
        bool moves=false; // To another screen of the same computer, as this side chose.
        bool quiet=false; // Nobody has to watch it, such as after a start of the app.
        bool waking=false; // It slept or was off when someone chose it, so it is called until it answers.
        qint64 called=0;
        int refusals=0;       // It answered, and then it did not open.
        qint64 notBefore=0;
        std::shared_ptr<std::atomic<quint8>> given;
        Resume resume; // A visit by invitation, not a saved computer.
        int team=0;    // A computer of the workspace that answers by itself.
        bool teamControl=false;
        QString origin;  // Of the workspace.
        int asked=0;
    };
    std::optional<Comeback> comeback;
    QList<Comeback> teamWaiting; // Open again once this app is signed in to the workspace.
    void resumeTeam();
    void nextTeamSession();
    // Sessions that open again when the app starts, see lastsessions.cpp.
    static bool reopens();
    void setReopens(bool on);
    void watchSessions();
    void keepSessions();
    void rejoin();
    bool waitOn(const QString &reason);
    void showWaiting();
    void beforeQuit();
    void farewell();
    QList<Comeback> waiting;
    QTimer *keeping=nullptr,*rejoining=nullptr;
    QElapsedTimer asked;
    QString waitingText;    // What the notice says about them.
    bool closing=false;     // The window closes once a quiet attempt has stopped.
    bool going=false;       // The app or the computer goes off.
    // A visit while no display is on, such as with the lid closed.
    void admitWithoutDisplays(const Saved::Device &device,std::shared_ptr<std::atomic_bool> left,
                              std::function<bool(Config)> admit,std::function<void()> refuse);
    int admitting=0;        // Visitors who wait for a screen.
    void releaseScreen();
    std::shared_ptr<void> onlyScreen;
    bool expectReturn(const ViewingSession &client);
    int joiningTeam=0;     // The computer that the next team invitation leads to.
    bool joiningControl=false;
    QString joiningName;
    void askTeamAgain();
    void joinTeamComputer(const QString &invitation,int computer,bool control,const QString &name);
    void showReturn();
    void lookForReturn();
    void restoreWindows(ViewingSession *client);
    // The tabs of computers that went away, see hometabs.cpp.
    void keepTabs(ViewingSession *client,bool returning,const QString &why);
    bool toldInTab() const;
    void settleTabs();
    void giveUpTab(int kept);
    void openAgain(const QByteArray &computer);
    void tabsLeft();
    void stopWaiting();
    // Questions about this computer from the viewer, and visits that come
    // back after a lost connection. See hostrequests.cpp.
    void watchHostRequests();
    void offerHostControls(const Config &cfg);
    void askHost(const QString &question,const QString &detail,const QString &yes);
    bool awaitVisit(Resume ticket);
    bool expectResume(const ViewingSession &client);
    void resumeVisit();
    QPushButton *restoreDisplays=nullptr;
    QString visitor;          // Who the viewer of this share is.
    bool awaitingVisit=false; // A lost visit may come back.
    // Administrator access for the viewer on Windows: the question, and a
    // notice in front of everything while it is on. See elevationui.cpp.
    void watchElevation();
    void offerElevation(const Config &cfg);
    QString viewerName(bool start) const;
    QPointer<QWidget> elevationNotice;
    bool busy() const {return link || sharing || comeback || search || knock;}
    // The Windows service answers saved devices in place of this window.
    bool served=false,servedTeam=false; // Who answers before sign-in here, for devices and for a workspace.
    bool dormant=false,deaf=false,awaiting=false; // That service does not run now but goes by its list when it does, or it gives no answer.
    // Someone else, or a sign-in screen, is at the monitor, and the process for
    // access before sign-in answers there. Both would want the same port.
    bool aside=false;
    void lookAround();
    bool savedSomeone=false; // Another device may connect here since the last look.
    QTimer *settingsTimer;
    void openStartup();
    void remindOfAccess();
    void entranceChanged();
    Unattended::Settings streamSettings() const;
    void running(const Config &cfg,ViewingSession *client);
    void cleanup(ViewingSession *client,const QString &message);
    void populateSessions(QMenu *menu,ViewingSession *current,Viewer *origin=nullptr);
    void setMirroring(bool enabled);
    void updateTabs();
    void end();
    void status(QString title,QString text);
    void describe();
    void copy();
    void clearInvitation();
    void showHelp(QString query={});
    void updateSelection();
    void updateConnection();
    void setError(QString message);
    // Calm for what just happened, otherwise something went wrong.
    void showNotice(const QString &message,bool calm=false);
    void countdown(int seconds);
    void updateCountdown();
    void sessionCode(QString code);
    void resizeEvent(QResizeEvent *) override;
public:
    bool eventFilter(QObject *,QEvent *) override;
private:
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    void closeEvent(QCloseEvent *) override;
    QStackedWidget *pages;
    QVector<QPushButton *> tabs;
    QVector<QPushButton *> libraryNav;
    QVBoxLayout *libraryLayout;
    Library *library=nullptr;
    QPushButton *teamSpace,*finder,*sun,*moon;
    QLabel *notice,*state,*detail,*sub,*access,*summary,*local,*alert;
    QLineEdit *field,*invite;
    QComboBox *addresses,*rates,*resolutions;
    QComboBox *destination;
    QPointer<QScreen> chosenScreen;
    MicSelection microphones;
    QPushButton *microphoneOptions,*revokeMics,*sessionList;
    QPushButton *morePermissions;
    QAction *allowGamepads,*allowPrivacy;
    QAction *allowUsb=nullptr,*allowLend=nullptr;
    QPushButton *revokeCam;
    QWidget *mediaSettings=nullptr,*inputSettings=nullptr,*recordSettings=nullptr;
    void updateMorePermissions();
    void resetPermissions();
    void offerGamepads();
    void preparePrivacy();
    bool mirroring=false;
    QButtonGroup *modes;
    QFrame *side,*inputBox,*notification,*sessionEntry,*streamLimit;
    QLabel *noticeIcon=nullptr;
    QWidget *bar;
    QLabel *libraryTitle,*inviteLabel;
    QVBoxLayout *bodyLayout,*loginLayout,*sessionLayout;
    QList<QLayout *> rooms,strips; // Leave space for shadows beside the pages.
    QVector<QVBoxLayout *> sections;
    QPointer<QDialog> help;
    QLabel *error,*selected,*countLabel,*codeText,*sessionLabel,*sessionGraphic,*accessHint,*shareTitle,*uncapped;
    QPushButton *codeEntry=nullptr;
    QPushButton *helpButton,*paste,*go,*stepDown,*stepUp,*reveal,*openShare;
    QTimer *countTimer;
    qint64 deadline=0;
    QSpinBox *mbps;
    QCheckBox *control,*sound,*advance,*internetAccess,*fileSharing,*shareStatistics=nullptr;
    QPushButton *allow,*cancel,*copyButton,*share,*revoke;
    QVBoxLayout *monitorList;
    QVector<QCheckBox *> choices;
    QVector<Display> monitors,originalDisplays;
    QVector<Display> pendingDisplays; // What a saved device gets to see, until its visit has begun.
    QList<ViewingSession *> sessions;
    int sessionCounter=0;
    QStringList engines;
    QString routeName,verificationCode;
    QLabel *networkHint;
    bool online=false;
    Link *link=nullptr;
    bool hosting=false;
    int previous=0;
    bool disconnecting=false,sharing=false;
};
}
