#pragma once
#include "link.h"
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
class CodeDesk;
class CodeSearch;
class ComputerGrid;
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
    friend struct GalleryTest; // tests/gallery.cpp puts it into states that need another computer.
public:
    Home();
    ~Home() override;
    void showPage(int id);
    // Fills in the Connect page or selects a saved computer, and shows the
    // window. The user still chooses Connect.
    bool open(const Launch &request);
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
    void openComputer(const Saved::Device &device);
    void askForCode(const QString &computer);
    ui::Landscape *banner=nullptr;
    ComputerGrid *computers=nullptr,*allComputers=nullptr;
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
    // Applies a changed workspace settings profile to this window, without a restart.
    void applyProfile();
    void updateInternetAccess();
    void joinInvitation(const QString &text);
    // By address, there and here, and the person's computers on Tailscale. See byaddress.cpp.
    std::unique_ptr<Knock> knock;
    QString knockName; // How the person knows that computer.
    QString givenPassword; // For the next address, from an agent that already has it.
    QPointer<QDialog> passwordDialog,entranceDialog;
    void joinAddress(const Places::Typed &place,const QString &name={});
    void addressAnswered();
    void askToEnter();
    void askPassword(const QString &why);
    void addressFailed(Knock::Problem problem);
    void leaveAddress(const QString &text);
    Reception *reception=nullptr;
    void receive();
    bool admitVisitor(const Saved::Device &device);
    void openEntrance(); // entrancedialog.cpp
    QPushButton *entrance=nullptr;
    static bool showsTailscale();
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
    void offerShell();
    void addShells(QMenu *menu,const QByteArray &only={}); // Saved computers with SSH.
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
    QPushButton *workspace,*optionsButton,*toolsButton,*sendFileButton;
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
    void startTransport(Link *transport);
    void refreshDevices();
    void checkPresence();
    void showPresence();
    Presence::State presenceOf(const Saved::Device &device) const;
    void stopListeners();
    void listenForSaved();
    void reconnect(const Saved::Device &device);
    void rememberViewer(const Config &cfg);
    void forgetViewer();
    Link *listeners[2]{};
    QSystemTrayIcon *tray=nullptr;
    // An idle Personal host with an explicit saved grant stays available without its window.
    bool availableInBackground() const;
    void toTray();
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
        qint64 until=0;
        int hasty=0;
        bool announced=false,privacy=false;
        bool quiet=false; // Nobody has to watch it, such as after a start of the app.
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
    // Someone else, or a sign-in screen, is at the monitor, and the process for
    // access before sign-in answers there. Both would want the same port.
    bool aside=false;
    void lookAround();
    bool savedSomeone=false; // Another device may connect here since the last look.
    QTimer *settingsTimer;
    void openStartup();
    void remindOfAccess();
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
    QWidget *mediaSettings=nullptr;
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
