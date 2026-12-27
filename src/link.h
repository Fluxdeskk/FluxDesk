#pragma once
#include "stream.h"
#include "microphones.h"
#include "webcam.h"
#include "virtualscreen.h"
#include "colorprofile.h"
#include "gamepad.h"
#include "privacy.h"
#include "pointerhold.h"
#include "hostcontrol.h"
#include "elevation.h"
#include <QTcpServer>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QSslKey>
#include <QTimer>
#include <array>

namespace flux {
struct Net;
struct Invite {
    QHostAddress address;
    quint16 port = 0;
    QByteArray pin, key;
    QByteArray internet;
    static Invite parse(const QString &text);
    QString text() const;
    bool valid() const;
    bool localOnly() const {return internet.isEmpty() || (internet.size()>49 && quint8(internet[48])==255);}
};
class Link final : public QTcpServer {
    Q_OBJECT
public:
    using InputSink=std::function<void(const Display &,Input)>;
    explicit Link(CaptureFactory source=&capture,Microphones::Factory audioFactory={},InputSink sink=&inject);
    static bool directOnly();
    // For SSH to a saved computer, which uses the same routes and relays: the
    // peer and options for net/src/ssh/door.rs. No peer if it is out of reach.
    struct DoorRoute {QByteArray peer;int options=0;};
    static DoorRoute doorRoute(const QByteArray &door,const QByteArray &routes,RelayAccess relays,const QString &place={});
    static int savedOptions(RelayAccess relays);
    static void hear(); // The transport's log lines reach ours.
    ~Link() override;
    void host(Config config,QHostAddress ip,quint16 port = 43132);
    void hostInternet(Config config);
    // Host a viewer who came with the internet invitation of an earlier
    // session that admits several (Config::guests). See guestArrived.
    void adopt(Config config,QString invitation,quint64 guest);
    // `full`: there is no place for them, rather than that the session ends.
    static void turnAway(quint64 guest,bool full=false);
    // Host: who else uses a display now, empty for nobody else. Set it before
    // the session starts. See SharedInput::participant.
    std::function<QString(const Display &)> displayUsers;
    void join(const QString &text);
    void joinWithOptions(const QString &text,RelayAccess relays);
    // Set before opening a Personal link. A regular invitation never
    // becomes a reusable credential.
    using HostIdentity=std::function<QByteArray(bool local)>;
    using ViewerProof=std::function<QByteArray(const QByteArray &hostKey,const QByteArray &invitation)>;
    void allowPairing(HostIdentity identity);
    void offerPairing(ViewerProof proof);
    // `places`: where a viewer looks first, from Places::find().
    void openSaved(quint16 listenPort,QByteArray seed,QByteArray peers,RelayAccess relays,QList<QHostAddress> places={});
    // Host: who may come in from now on, while it still waits for someone.
    void allowSaved(const QByteArray &peers);
    void acceptSaved(Config config);
    // Whether a saved computer would accept a connection, without opening
    // one. Call it off the main thread. It can wait up to eight seconds.
    enum class Answer { None, Ready, Revoked };
    static Answer askSaved(QByteArray seed,const QByteArray &peer,RelayAccess relays,const std::atomic<quint8> &cancel,const QString &place={});
    void confirmPairing(QByteArray hostInfo);
    void approve();
    // Lets a viewer in who asked for more, but only to look.
    void approveWatching();
    void stop(QString message = {});
    // End the session but tell the other side to expect this computer back,
    // for example after a restart.
    void leave();
    // Do not wait any longer for an answer of the other side.
    void giveUp();
    // How the last session came to an end. Readable once finished() arrives.
    enum class Parting { Here, Ended, Returning, Lost };
    Parting parting() const {return how.load();}
    void input(int id,Input event);
    void presented(int id,quint32 sequence);
    void mute(bool enabled);
    void requestRate(int id,int fps);
    void revokeControl();
    void selectMicrophones(bool send,bool listen,QByteArray output);
    void revokeMicrophones();
    // Viewer: programs on the host may use the camera here. See webcam.h.
    void shareWebcam(bool on);
    void sendWebcam(QByteArray message);
    // Host: no longer.
    void revokeWebcam();
    void sendTool(QByteArray message);
    // Files, pictures and input each have their own way through the connection.
    bool hasLanes() const {return lanes;}
    void toolConsumed() {if (pendingTools) --pendingTools;}
    void recordSound(quint64 id) {audioCapture=id;}
    void soundConsumed() {if (queuedSound) --queuedSound;}
    void revokeTools();
    // Host: nobody is signed in who could use the session tools. The viewer's
    // question about them waits until someone is.
    void holdTools(bool hold);
    void renewLease(qint64 until);
    void enableVirtualScreen(ScreenFactory factory);
    // `wish` is the size it should have, if that computer can make it.
    void requestVirtualScreen(QSize wish={});
    void answerVirtualScreen(bool allow);
    // The newest one unless a display is named.
    void removeVirtualScreen(int id=-1);
    // Leave out abilities. Tests use this to act as an earlier version.
    void limitAbilities(quint32 allowed) {allowedAbilities=allowed;}
    void tellShape(const PointerShape &shape); // To the viewer, who draws the host's pointer.
    // Host: controllers can be used from now on, or no longer without a factory.
    void enableGamepads(PadFactory factory);
    // Host: the viewer may darken the displays here and block the input of
    // people here. If the session ends meanwhile, the computer locks first.
    void enablePrivacy(CoverFactory factory);
    // Viewer: ask for that, or end it.
    void setPrivacy(bool on);
    // Viewer: take HDR from displays that show it, or ordinary color.
    void setDeepColor(bool on);
    // Viewer: ask for the profiles of the host's displays, or no longer.
    void setColorMatching(bool on);
    // Host: where the profiles of displays come from. Tests use this.
    void setProfileSource(std::function<QByteArray(const Display &)> source) {profileSource=std::move(source);}
    // Why the displays of the host are visible again.
    enum class Uncovered : quint8 { Asked, Unavailable, Lost, EndedThere };
    // Viewer: what a controller here does.
    void pad(int index,bool connected,flux::PadState state);
    // Host: the viewer may ask for another display mode, or for a restart or
    // shutdown. The person here answers each with answerRequest() unless the
    // device was allowed that in advance. See hostlink.cpp.
    void enableDisplayModes(std::shared_ptr<Resolutions> modes,bool granted=false);
    void enablePower(std::shared_ptr<Power> power,bool granted=false);
    void answerRequest(bool allow);
    // Host: no more questions from this viewer about this computer, also from
    // one that only views. One that waits is not allowed.
    void withdrawRequests();
    // Host: questions in a row that were not allowed. Any thread. The next
    // question takes the focus only when there were none.
    int refusedQuestions() const {return controls->refused;}
    // Host: the original modes, now. They also come back when the session ends.
    void restoreDisplayModes();
    // Host: whoever controls this computer may also move its displays beside
    // each other, as they could in its settings. See arrangelink.cpp.
    void enableArranging(std::shared_ptr<Arranger> arranger);
    // Host: this viewer is a saved device and may use SSH here. See shelldoor.h.
    void offerShell(QByteArray key,QString account);
    // Host: where the displays are looked up. Tests use this.
    void setDisplaySource(std::function<QVector<Display>()> source) {controls->look=std::move(source);}
    // Host: a visit by invitation that loses its connection may come back
    // within this many seconds without a new question.
    void allowResume(int seconds);
    // What it takes to come back after this session was lost, or nothing.
    Resume resumption() const;
    // Host: wait for that viewer. Viewer: return to that host.
    void awaitResume(Resume ticket);
    void resume(Resume ticket);
    // Viewer: ask the host.
    void requestDisplayMode(int id,flux::DisplayMode mode);
    void restoreDisplayMode(int id);
    // A position for each display of the layout with that serial, in its order.
    // The one at 0,0 becomes the main display.
    void requestArrangement(int serial,QVector<QPoint> places);
    void requestPower(int action);
    // Host: while the viewer has control, it may ask for administrator access
    // on this computer. The person here answers each request with
    // answerElevation(), and then Windows asks too. See elevationlink.cpp.
    void enableElevation(ElevationFactory factory);
    void answerElevation(bool allow);
    // Viewer: ask the host. Either side: end it.
    void requestElevation();
    void endElevation();
    // Tests shorten how long a question waits for the person here.
    void limitQuestions(int ms) {controls->patience=elevation.patience=qint64(ms)*1000;}
signals:
    // Viewer: what the host offers now and this side understands.
    void abilitiesChanged(quint32 abilities);
    void virtualScreenRequested();
    void virtualScreenSetupFinished();
    void virtualScreenAction(QString text,bool enabled);
    void virtualScreenRefused(bool person); // By someone there, or it did not work.
    void displayAdded(int id,flux::Display display);
    void displayRemoved(int id);
    void invitation(QString text);
    // Another viewer came with this invitation. adopt() or turnAway() them.
    void guestArrived(quint64 guest,QString invitation);
    // Viewer: someone else uses this display now, or nobody else when empty.
    void displayUser(int id,QString name);
    void pending(QString address);
    void viewerIdentified(QByteArray info,QByteArray invitation,bool local);
    void hostSaved(QByteArray info);
    void returning(QByteArray publicKey);
    void waiting();
    void started(flux::Config cfg,bool hosting);
    void finished(QString message);
    void frame(int id,flux::Picture data);
    void cursor(int id,QPoint pos);
    void pointerShape(int system,QImage image,QPoint hot);
    // A program on the host turns its view with the mouse, or stopped doing so.
    void pointerHeld(bool held);
    // Viewer: a game on the host shakes one of the controllers.
    void padRumble(int index,int strong,int weak);
    // Host: a controller of the viewer arrived or left.
    void padsChanged(int count);
    void privacyChanged(bool on,flux::Link::Uncovered why);
    // Viewer: the profile of a display there, checked. Empty if unknown there.
    void colorProfile(int id,QByteArray icc);
    void ping(double ms);
    void encoder(int id,QString name);
    void warning(QString message);
    // Nothing arrives at the moment, or does again. `resumes` tells whether the
    // visit could go on in a new connection.
    void stalled(bool on,bool resumes);
    void route(QString description);
    void verification(QString code);
    void timing(int id,int medianUs,int p95Us,int mbps);
    void controlRevoked();
    void microphonesChanged(bool sending,bool listening,bool revoked);
    // Both sides: a webcam::Status, as the host sees it.
    void webcamChanged(int status);
    // Viewer: for the WebcamSender.
    void webcamAcknowledged(quint16 stream,quint32 number);
    void webcamLost();
    void toolsChanged(int permissions);
    void extendedTools();
    void toolReceived(QByteArray message);
    void systemSound(quint64 recording,QByteArray pcm);
    // Host: ask the person here. requestSettled() takes the question away.
    void displayModeRequested(int id,flux::DisplayMode mode);
    void powerRequested(int action);
    void requestSettled();
    // Host: which displays show another mode now, empty once none does.
    void displayModesChanged(QString summary);
    void displayChanged(int id,flux::Display display);
    // Host: it is somewhere else on the desktop now.
    void displayMoved(int id,flux::Display display);
    void resumed();
    // Viewer: what the host offers, and what changed there.
    void displayModes(int id,QVector<flux::DisplayMode> modes,int current,bool changed);
    void displayResized(int id,flux::Display display);
    // Viewer: where the displays are there, also when someone moved them. None
    // once the host no longer says.
    void displayLayout(int serial,QVector<flux::Arrange::Spot> spots);
    // Viewer: what became of requestArrangement(), as a HostWire::Answer.
    void arrangementAnswered(int answer);
    void powerOffered(int actions);
    // Viewer: the way to SSH on that computer, or no key if there is none.
    void shellOffered(QByteArray key,QString account);
    void hostGoing(int action);
    // Host: ask the person here about administrator access, and take the
    // question away again with elevationSettled().
    void elevationRequested();
    void elevationSettled();
    // Where administrator access stands, as an ElevationWire::Answer: the
    // host's own, or what the host told the viewer.
    void elevationChanged(int answer);
private:
    enum class Phase { Idle, Rendezvous, Listening, Handshake, Auth, Approval, Starting, Live, Ended };
    enum Kind : quint8 { Hello=1, Offer, Video, Ack, Control, Ping, Pong, Cursor, Pcm, Waiting, Ready, Timing, Preferences, Revoke,
                         MicPcm, MicState, Collaboration, Bulk, CameraFrame, ViewerInfo, HostInfo, Screen, Shape, Opus,
                         Able, PenPoint, Hold, Pad, Privacy, Profile, Machine, Users, WebcamFrame, WebcamState };
    quint32 allowedAbilities=~0u,peerAbilities=0,statedAbilities=0;
    // Host: when the viewer's abilities last changed, and how often since.
    qint64 abilitiesAt=0;
    int abilityChanges=0;
    bool deepColor=true;
    // Profiles travel only while the viewer asks for them. See profilelink.cpp.
    // `profilesAt` is when the host last read them, or when the viewer last asked.
    bool colorMatching=false,profilesAsked=false,profilesWanted=false;
    qint64 profilesAt=0;
    std::function<QByteArray(const Display &)> profileSource;
    ProfileSender profilesOut;
    ProfileReceiver profilesIn;
    void askProfiles();
    bool wantProfiles(bool on);
    void queueProfile(int i);
    void sendProfiles();
    bool receiveProfile(const QByteArray &b);
    void sayAbilities();
    bool statesAbilities=false; // The viewer listens for changes.
    quint32 abilities() const;
    bool can(Ability ability) const {return abilities()&peerAbilities&ability;}
    void stateAbilities();
    PadFactory padFactory;
    std::unique_ptr<VirtualPads> virtualPads;
    struct PadSlot {bool connected=false,unsent=false;PadState state;};
    std::array<PadSlot,maxPads> pads;
    void sendPads();
    void dropPads();
    ElevationState elevation;
    bool elevationOffered() const;
    bool elevationMessage(const QByteArray &body);
    void askElevation();
    void tellElevation(ElevationWire::Answer answer);
    void elevationEvent(quint32 serial,Elevation::Event event);
    void dropElevation(ElevationWire::Answer why);
    std::unique_ptr<HostControls> controls;
    quint32 hostWithheld() const;
    bool asking() const;
    bool machineMessage(const QByteArray &body);
    void offerHostControls();
    void viewerControls();
    void sendModes(int id);
    void modeAnswer(int id,quint8 answer,const DisplayMode &mode);
    void powerAnswer(int action,quint8 answer);
    void askMode(int id,const DisplayMode &mode);
    void changeMode();
    void nextRestore();
    void restoreMode(int id,bool tell);
    void modeApplied(int id,const DisplayMode &mode,const QVector<Display> &now,bool restoring);
    QString changedModes() const;
    void refitDisplay(int i,const Display &now);
    bool resizeView(int i,const QByteArray &body);
    void askPower(int action);
    void startPower();
    void powerStarted(int action,const QString &error);
    void armResume(const QByteArray &viewerKey);
    void withdrawResume();
    void withdrawHostControls();
    void hostTick(qint64 now);
    void endHostControls(QString &message);
    bool resumeHello();
    bool resumeProof(const QByteArray &body);
    void proveResume();
    bool resumeArmed() const;
    void lost();
    CoverFactory coverFactory;
    std::unique_ptr<Cover> cover;
    bool covered=false;
    quint32 covers=0; // Events of an earlier one are ignored.
    void coverDisplays();
    void coverEvent(quint32 number,Cover::Event event);
    void uncover(Uncovered why);
    // One virtual screen is set up at a time. Several can be open together when
    // both sides know how. Each keeps its display number until it is removed.
    enum class Extra { Off, Available, Requested, Creating, Offered };
    Extra extra=Extra::Off;
    struct Place {
        std::shared_ptr<void> lease;
        quint64 serial=0;    // Signals from an earlier screen here are ignored.
        bool leaving=false;  // Its last messages may still be on their way.
    };
    std::array<Place,maxDisplays> places;
    int originals=0;
    bool hostScreenRequests=false;
    ScreenFactory screenFactory;
    CancelScreen cancelScreen;
    VirtualScreen pendingScreen;
    QSize wishedSize;       // As the viewer asked, or none.
    int pendingPlace=-1;
    quint32 removeLater=0; // Screens to close once the one being added is settled.
    qint64 screenDeadline=0,lastScreenRequest=0;
    bool present(int id) const {return id>=0 && id<cfg.screens.size() && !cfg.screens[id].removed;}
    bool screenMessage(const QByteArray &body);
    void announceScreens();
    int freePlace() const;
    int newestScreen() const;
    void finishSetup(VirtualScreen screen);
    void closeScreen(int id,bool failed);
    void settleScreens();
    void dropScreen(int id);
    QTimer *lookout=nullptr;
    void watchDisplays();
    void lookAtDisplays();
    void followDisplays(const QVector<Display> &now);
    void moveTo(int id,QRect bounds);
    void tellLayout();
    bool settingUpScreen() const {return extra==Extra::Requested || extra==Extra::Creating || extra==Extra::Offered;}
    void askArrangement(const QByteArray &body);
    void arrange(const QVector<Display> &wanted,bool tell);
    bool layoutMessage(const QByteArray &body);
    void startDisplay(int i);
    bool saved=false, pairedHello=false, supportsVideo=true, ordinaryVideo=false, extendedKeys=false;
    HostIdentity hostIdentity;
    ViewerProof viewerProof;
    QByteArray pairingHost,viewerIdentity,authenticatedPeer;
    bool handleTool(const QByteArray &data);
    bool hasTools=false, negotiated=false, toolsRevoked=false, toolsHeld=false;
    QByteArray heldQuestion;
    bool extended=false,bulkReady=false;
    qint64 startedAt=0,activeAt=0,leaseUntil=0,toolWindow=0,lastSecurityRequest=0;
    int toolCount=0,filePackets=0,pendingTools=0;
    quint64 audioCapture=0;
    int queuedSound=0;
    void openInternet();
    static int postInternet(uintptr_t user,quint32 type,const uint8_t *data,size_t size);
    void internetEvent(quint32 type,QByteArray data);
    void hello();
    void settleMode();
    void incomingConnection(qintptr fd) override;
    void setup();
    void secure();
    void read();
    bool handle(Kind kind,int id,QByteArray body);
    // False if there was no room for it or no connection.
    bool send(Kind kind,int id,QByteArrayView data = {},const QByteArray &prefix = {},bool more = false);
    QPoint owed; // Relative motion that has not been sent yet.
    std::atomic<Parting> how{Parting::Here};
    bool comingBack=false;
    void begin();
    void sendShape();
    bool take(Kind kind,int id,QByteArray body);
    void sendSound(const QByteArray &pcm);
    std::unique_ptr<class SoundEncoder> soundEncoder;
    std::unique_ptr<class SoundDecoder> soundDecoder;
    bool compact=false,noOpus=false;
    int soundKbps=0;
    qint64 silence=0;
    bool receiveShape(const QByteArray &body);
    PointerHold hold;
    quint32 motions=0;
    qint64 typedAt=0;       // When the viewer last used a key.
    TypingPointer typingPointer;
    quint64 pointerKey=0;
    bool shapeSent=false;
    QSet<quint64> sentShapes;
    QHash<quint64,std::pair<QImage,QPoint>> shapes;
    void submit(int id,Picture picture);
    void fail(QString message);
    void tick();
    void probe(qint64 now);
    bool identity();
    Sound soundSender();
    QSslSocket *socket = nullptr;
    Net *net = nullptr;
    std::atomic<bool> lanes{false};
    // Files that the transport has no room for at the moment.
    void haul(QByteArray data);
    void unload();
    QList<QByteArray> freight;
    QTimer *unloading = nullptr;
    CaptureFactory source;
    InputSink inputSink;
    QTimer *userCheck=nullptr;
    QStringList toldUsers;  // What this viewer last heard about each display.
    std::atomic<qsizetype> queued{0};
    int pathRttUs = 0;
    qint64 offerSentAt=0,stalledAt=0,resumeAfter=0,ticked=0;
    std::array<qint64,16> probes{};
    unsigned nextProbe=0;
    std::array<std::array<qint64,256>,maxDisplays> receivedAt{};
    bool modern=false; // Both sides speak Weave 2.
    std::shared_ptr<Pipe> pipe;
    QString currentRoute,code;
    QSslCertificate cert;
    QSslKey privateKey;
    Config cfg;
    Invite invite;
    Phase phase = Phase::Idle;
    bool hosting = false, revoked = false;
    std::atomic<bool> muted{false};
    std::array<int,maxDisplays> rates{};
    QTimer *timer, *pointer;
    qint64 limit = 0, lastRead = 0;
    QByteArray buffer;
    std::array<std::unique_ptr<Sender>,maxDisplays> senders;
    std::array<std::unique_ptr<Receiver>,maxDisplays> receivers;
    std::array<quint32,maxDisplays> received{},acknowledged{},submitted{};
    std::array<Picture,maxDisplays> latest;
    Microphones::Factory audioFactory;
    std::unique_ptr<Microphones> microphones;
    std::unique_ptr<WebcamReceiver> webcams;
    bool webcamMessage(const QByteArray &b);
    bool webcamPicture(QByteArray b);
    void tellWebcam(webcam::Status status);
    std::unique_ptr<Audio> audio;
    std::atomic<int> pendingAudio{0};
    // Names this session in the log, as "Host session 3f9a2c1b", from the
    // first step to the last. The transport's thread reads it too.
    const quint32 serial=QRandomGenerator::global()->generate();
    QString tag() const;
    const char *stage() const;
    bool routine=false; // It ends because a limit was reached, not because something failed.
    friend void netNote(uintptr_t,int,const uint8_t *,size_t);
};
}
