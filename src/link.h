#pragma once
#include "lagwatch.h"
#include "stream.h"
#include "wake.h"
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
    // `places`: where a viewer looks first, from Places::find(). `hall`: this
    // host stays where it is and takes in several devices at the same time. It
    // never becomes a session. Each visitor arrives with visitorArrived() and
    // gets a Link of its own with adoptSaved(). Its end is the end of them all.
    void openSaved(quint16 listenPort,QByteArray seed,QByteArray peers,RelayAccess relays,QList<QHostAddress> places={},bool hall=false);
    void adoptSaved(quint64 visitor,QByteArray peer);
    // A hall that is shut says that it is busy. Visits go on.
    void admitVisitors(bool on);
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
    // Host: at most this many pictures a second, whatever the viewer asks for.
    // One of many viewers gets a share. None: as the viewer asks.
    void limitRate(int most);
    void revokeControl();
    void selectMicrophones(bool send,bool listen,QByteArray output);
    void revokeMicrophones();
    // Viewer: programs on the host may use the camera here. See webcam.h.
    void shareWebcam(bool on);
    void sendWebcam(QByteArray message);
    // Host: no longer.
    void revokeWebcam();
    void sendTool(QByteArray message);
    // Documents that everyone in a session writes together, see shareddocs.h.
    // This side knows them from now on, or no longer. `large` messages go the
    // way of files, so that they hold up nothing else.
    void shareDocuments(bool on);
    void sendDocument(QByteArray message,bool large);
    void documentConsumed(qsizetype bytes) {documentBytes=std::max<qsizetype>(0,documentBytes-bytes);}
    // Files, pictures and input each have their own way through the connection.
    bool hasLanes() const {return lanes;}
    void toolConsumed() {if (pendingTools) --pendingTools;}
    void recordSound(quint64 id) {audioCapture=id;}
    void soundConsumed() {if (queuedSound) --queuedSound;}
    void revokeTools();
    void withdrawRecording(); // Host: for this visit, also when it continues after a lost connection.
    // Host: nobody is signed in who could use the session tools. The viewer's
    // question about them waits until someone is. Recording needs nobody
    // there, so a viewer who may do that hears so at once.
    void holdTools(bool hold);
    void renewLease(qint64 until);
    void enableVirtualScreen(ScreenFactory factory);
    // `wish` is the size it should have, if that computer can make it.
    void requestVirtualScreen(QSize wish={});
    void answerVirtualScreen(bool allow);
    // The newest one unless a display is named.
    void removeVirtualScreen(int id=-1);
    // Viewer: asks the host to call a computer that sleeps in its network.
    void wakeThere(const QByteArray &cards);
    // Switching sides: the viewer offers to show its own computer, the person
    // at the host answers with answerRequest() or asked for it first, and then
    // the viewer gives an invitation that leads there. See sideslink.cpp.
    void allowSides(bool on);                  // Host, for the one it is about.
    void wantSides();                          // Host.
    void offerSides(bool control);             // Viewer.
    void giveSides(const QString &invitation); // Viewer.
    // Host: who is signed in to this Windows PC, for a saved device that may
    // choose whose screen it sees, and what became of a choice. Without a list
    // it may not. Viewer: chooses one. See sessionslink.cpp.
    void offerPeople(std::optional<QVector<SignedIn>> people);
    void answerSession(int answer);
    void requestSession(quint32 id);
    // Host: whether this saved device may bring the other devices of its
    // person, and what came of one. Viewer: brings one, by the key it uses here.
    void letBring(bool on);
    void answerBrought(const QByteArray &key,bool in);
    void bring(const QByteArray &key,const QString &name);
    // Tests say which cards there are, and see who would be called.
    std::function<QList<Wake::Card>()> cardSource;
    std::function<void(const QList<Wake::Card> &)> caller;
    // Leave out abilities. Tests use this to act as an earlier version.
    void limitAbilities(Abilities allowed) {allowedAbilities=allowed;}
    void withoutAvc() {avcDecoder=false;} // The same as a viewer whose FFmpeg has no H.264.
    void tellShape(const PointerShape &shape); // To the viewer, who draws the host's pointer.
    // Host: controllers can be used from now on, or no longer without a factory.
    void enableGamepads(PadFactory factory);
    // Host: the viewer may darken the displays here and block the input of
    // people here. If the session ends meanwhile, the computer locks first.
    void enablePrivacy(CoverFactory factory,Abilities kinds=PrivacyMode|InputBlock); // `kinds` is what this computer can do of it.
    // Viewer: ask for that, or end it.
    void setPrivacy(bool on);
    void setInputBlock(bool on);
    void followPlace(bool on); // Viewer: placeChanged() tells from now on, or no longer.
    void setActivePlace(std::function<std::pair<QPoint,QRect>()> look); // For tests.
    void setReach(Reach reach); // Host: how it looks at windows and moves them. A Windows host does that by itself.
    // Viewer: take HDR from displays that show it, or ordinary color.
    void setDeepColor(bool on);
    // Viewer: ask for the profiles of the host's displays, or no longer.
    void setColorMatching(bool on);
    // Host: where the profiles of displays come from. Tests use this.
    void setProfileSource(std::function<QByteArray(const Display &)> source) {profileSource=std::move(source);}
    // Why the displays of the host are visible again.
    enum class Uncovered : quint8 { Asked, Unavailable, Lost, EndedThere };
    // What became of the question that a Wayland desktop asks the person there. The last is only for people there.
    enum class DesktopNews : quint8 { Asks=1, Shared, Unanswered, TurnedDown, Stopped, NoControl };
    // Viewer: what a controller here does.
    void pad(int index,bool connected,flux::PadState state);
    // Host: the viewer may ask for another display mode, or for a restart or
    // shutdown. The person here answers each with answerRequest() unless the
    // device was allowed that in advance. See hostlink.cpp.
    void enableDisplayModes(std::shared_ptr<Resolutions> modes,bool granted=false);
    void grantDisplayModes(bool on) {controls->modesGranted=on;} // Without a question, or with one again.
    void enablePower(std::shared_ptr<Power> power,bool granted=false);
    // What a saved device may do without a question changed during its visit. `asks`: otherwise someone here decides.
    void grantPower(bool on,bool asks);
    void lockWhenOver(bool on) {cfg.lockAfter=on;}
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
    // The same for a terminal, files and ports without an SSH server. An
    // empty key takes the offer back.
    void offerOwnShell(QByteArray key,QString account);
    // Host: where the displays are looked up. Tests use this.
    // Which computer this side runs on, for tests with both ends on one.
    void setComputer(QByteArray identity) {controls->computer=std::move(identity);}
    // Viewer: ends if one of these controls this computer. See LoopGuard::visitors().
    void avoid(const QByteArray &visitors);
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
    // Viewer: another picture, within what pictureOffered() said. Host: whether
    // that is possible, also during the session. See picturelink.cpp.
    void requestPicture(flux::PictureChoiceNow wish);
    void allowPictureChoice(bool on);
    // Host: while the viewer has control, it may ask for administrator access
    // on this computer. The person here answers each request with
    // answerElevation(), and then Windows asks too. See elevationlink.cpp.
    // With `accounts`, the viewer may also type the account of an administrator.
    void enableElevation(ElevationFactory factory,bool accounts=false);
    void answerElevation(bool allow);
    // Viewer: ask the host. Either side: end it.
    void requestElevation();
    void requestElevationAs(AdminAccountPtr account);
    void endElevation();
    // Host: this is a phone. Its viewers may press its buttons while they
    // control it. Call it again when something changed. See phonehost.h.
    void enablePhone(PhoneState state,std::function<void(flux::PhoneAct)> press);
    void requestPhone(flux::PhoneAct act); // Viewer: press one.
    // Tests shorten how long a question waits for the person here.
    void limitQuestions(int ms) {controls->patience=elevation.patience=qint64(ms)*1000;}
signals:
    // Viewer: what the host offers now and this side understands.
    void abilitiesChanged(flux::Abilities abilities);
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
    // A hall: this device is at the door. adoptSaved() or turnAway() it.
    void visitorArrived(quint64 visitor,QByteArray publicKey);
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
    // People there see everything, but their keyboard and mouse do nothing.
    void inputBlockChanged(bool on,flux::Link::Uncovered why);
    void desktopNews(int id,flux::Link::DesktopNews what); // Both sides.
    // The displays with the pointer and with the active window there. -1: none that is shared.
    void placeChanged(int pointer,int window);
    void outOfReach(int why); // Viewer: a HostWire::Reach.
    // Viewer: the profile of a display there, checked. Empty if unknown there.
    void colorProfile(int id,QByteArray icc);
    void ping(double ms);
    void encoder(int id,QString name);
    void warning(QString message);
    void soundBegan(); // Viewer: something can be heard after a silence.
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
    // Both sides know them and may use them, or no longer.
    // `mark` belongs to this connection, and both sides know it: the key or
    // certificate of the host, or that of the viewer between saved devices.
    // Someone in between, who has a connection to each of them, has two.
    void documentsReady(bool on,QByteArray mark={});
    void documentReceived(QByteArray message);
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
    void visitorIntroduced(); // LoopGuard::visitors() changed.
    // Viewer: what can be chosen for the picture and what is now, or no modes.
    void pictureOffered(flux::PictureOffer offer);
    // Host: the viewer chose another one.
    void pictureChanged(flux::Mode mode,int height,int mbps);
    // Viewer: the network cards of the host, to wake it another time, as Wake::pack() writes them.
    void cardsTold(QByteArray cards);
    void sidesPossible(bool on);             // Host: the viewer can switch sides, so someone here may ask for it.
    void sidesOffered(bool control);         // Host. See answerRequest().
    void sidesInvited(QString invitation);   // Host: where to go once this session is over.
    void sidesAnswered(int answer);          // Viewer: one of HostWire::SidesAnswer.
    void sessionChosen(quint32 id);          // Host. See offerPeople().
    void signedInTold(QVector<flux::SignedIn> people); // Viewer.
    void sessionAnswered(int answer);        // Viewer: a Sessions::Answer.
    void bringRequested(QByteArray key,QString name); // Host. See bring().
    void mayBring(bool on);                  // Viewer.
    void brought(QByteArray key,bool in);    // Viewer.
    void phoneOffered(flux::PhoneState state); // Viewer: the host is a phone, and this works there now.
    // Viewer: the way to SSH on that computer, or no key if there is none.
    void shellOffered(QByteArray key,QString account);
    void ownShellOffered(QByteArray key,QString account,int system);
    void hostGoing(int action);
    // Host: ask the person here about administrator access, and take the
    // question away again with elevationSettled(). `account` is the one that
    // the viewer typed for it, if any.
    void elevationRequested(QString account);
    void elevationSettled();
    // Where administrator access stands, as an ElevationWire::Answer: the
    // host's own, or what the host told the viewer.
    void elevationChanged(int answer);
private:
    enum class Phase { Idle, Rendezvous, Listening, Handshake, Auth, Approval, Starting, Live, Ended };
    enum Kind : quint8 { Hello=1, Offer, Video, Ack, Control, Ping, Pong, Cursor, Pcm, Waiting, Ready, Timing, Preferences, Revoke,
                         MicPcm, MicState, Collaboration, Bulk, CameraFrame, ViewerInfo, HostInfo, Screen, Shape, Opus,
                         Able, PenPoint, Hold, Pad, Privacy, Profile, Machine, Users, WebcamFrame, WebcamState, DocumentPart };
    Abilities allowedAbilities=~Abilities(0),peerAbilities=0,statedAbilities=0;
    Abilities peerStated=0; // Viewer: all that the host stated in this session.
    Abilities unable=0;     // Viewer: what did not work here after all. See giveUpCodec().
    quint32 peerLater=0; // The upper half of the viewer's, which comes first.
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
    Abilities abilities() const;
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
    void askElevation(AdminAccountPtr account);
    void tellElevation(ElevationWire::Answer answer);
    void elevationEvent(quint32 serial,Elevation::Event event);
    void dropElevation(ElevationWire::Answer why);
    std::unique_ptr<HostControls> controls;
    Abilities hostWithheld() const;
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
    // A display may get another size at any time. Earlier viewers only expect
    // that where they may change it themselves.
    bool takesSizes() const {return can(DisplayModes) || can(Introduces);}
    void watchPlace(bool on);
    void lookAtPlace();
    quint64 aboutToAct(); // Host: before a click or a key goes on,
    void acted(bool clicked,quint64 before); // and after it, with what the other one said.
    void lookAround();
    void weigh(const InFront &seen,bool clicked,bool typed);
    void tellReach(HostWire::Reach what);
    void askComputer(const QByteArray &question);
    bool computerMessage(const QByteArray &b);
    void forgetComputer();
    void tellPhone();
    bool phoneMessage(const QByteArray &body);
    void tellPeople(bool news=false);
    bool askedForSession(const QByteArray &body);
    bool heardPeople(const QByteArray &body);
    bool lookAgain(int id,quint64 serial,const QString &reason);
    void giveUpDisplay(int id);
    void refitDisplay(int i,const Display &now);
    bool resizeView(int i,const QByteArray &body);
    PictureOffer pictureOffer() const;
    bool offersPicture() const; // Host: whether this viewer may choose the picture at all.
    void keepLimits();
    void tellPicture();
    void askPicture(const PictureChoiceNow &wish);
    void changePicture(const PictureChoiceNow &next);
    static bool pictureMarker(const QByteArray &body);
    bool repicture(int i,const QByteArray &body);
    std::array<std::optional<Mode>,maxDisplays> modes; // Viewer: of a display that is ahead of the others.
    Mode modeOf(int id) const {return modes[size_t(id)].value_or(cfg.mode);}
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
    Abilities coverKinds=PrivacyMode|InputBlock;
    std::unique_ptr<Cover> cover;
    bool covered=false;      // In the dark, so that nobody may see what this session leaves open.
    Cover::Style coverStyle=Cover::Dark;
    bool blockEnded=false;   // Someone here took their keyboard and mouse back.
    quint32 covers=0; // Events of an earlier one are ignored.
    void coverDisplays(Cover::Style style);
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
    void openEarly(); // The captures, while the viewer still answers.
    bool hall=false;
    bool saved=false, pairedHello=false, supportsVideo=true, ordinaryVideo=false, extendedKeys=false;
    HostIdentity hostIdentity;
    ViewerProof viewerProof;
    QByteArray pairingHost,viewerIdentity,authenticatedPeer,ownKey; // `ownKey`: of a viewer that is a saved device.
    bool handleTool(const QByteArray &data);
    bool endsRecordings=false,recordingEnded=false; // Host: whether the viewer does it when told, and whether it was.
    bool hasTools=false, negotiated=false, toolsRevoked=false, toolsHeld=false, mayRecord=false, avcDecoder=true;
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
    void tellCards();
    bool heardCards(const QByteArray &b);
    bool askedToWake(const QByteArray &b);
    void sidesAnswer(int answer);
    bool askedForSides(const QByteArray &b);
    bool heardSides(const QByteArray &b);
    void watchDesktop(int id);
    void lookAtDesktop();
    void leaveDesktop();
    void tellDesktop(int id,DesktopNews what);
    bool desktopEnded(int id,const QString &reason);
    bool heardDesktop(const QByteArray &b);
    void tellBring();
    bool askedToBring(const QByteArray &b);
    bool heardBring(const QByteArray &b);
    Mode pictureMode() const; // What the picture is made for. A viewer without H.264 gets Motion in another way.
    void incomingConnection(qintptr fd) override;
    void setup();
    void secure();
    void read();
    bool handle(Kind kind,int id,QByteArray body);
    // False if there was no room for it or no connection.
    bool send(Kind kind,int id,QByteArrayView data = {},const QByteArray &prefix = {},bool more = false);
    QPoint owed; // Relative motion that has not been sent yet.
    // Viewer: keys and characters that found the queue to the network full, as
    // when a whole text is typed at once. They follow in order in a moment.
    QList<std::pair<int,QByteArray>> waitingInput;
    void sendWaitingInput();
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
    void giveUpCodec(Codec codec);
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
    static constexpr char documentMark=64; // What the first byte of a tool never is.
    bool documents=false,documentsTold=false;
    qsizetype documentBytes=0; // Not consumed yet.
    bool documentMessage(QByteArray b);
    void tellDocuments();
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
    int mostRate = 0;
    int rateOf(int i) const {return mostRate ? qMin(rates[i],mostRate) : rates[i];}
    QTimer *timer, *pointer;
    // For the log: how long pictures took since the last look, see LagWatch.
    LagWatch lag;
    int typical=0,slowest=0;
    void watchLag();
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
    qint64 heardAt=0;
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
