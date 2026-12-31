#pragma once
#include <QByteArray>
#include <QByteArrayView>
#include <QImage>
#include <QMetaType>
#include <QRect>
#include <QString>
#include <QVector>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>
#include <algorithm>
#include "weave.h"
#include "pointerhold.h"

namespace flux {
using Clock = std::chrono::steady_clock;
inline qint64 micros() { return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count(); }
constexpr int maxPixels = 5120 * 2880;
constexpr int maxVideoBytes = 64*1024*1024;
// The offer has four fixed bytes and four bytes per display (128 bytes total).
constexpr int maxDisplays = 31;
constexpr qint64 maxSessionPixels = 8LL * 4096 * 2304;
inline bool supported(QSize s) {
    return s.width() >= 64 && s.height() >= 64 && s.width() <= 8192 && s.height() <= 8192
        && qint64(s.width()) * s.height() <= maxPixels;
}
enum class Mode : quint8 { Motion, Studio, Exact, Weave };
// Deep is H.265 with 10 bits, BT.2020 and PQ, and ordinary white at 203 nits.
// HEVC444 is Studio as H.265 4:4:4 with 8 bits, for hosts without H.264 4:4:4.
// VP9 and AV1 are Motion for a viewer that shows them, with 8 bits and 4:2:0.
enum class Codec : quint8 { RGB, AVC420, AVC444, Weave, Weave2, Deep, HEVC444, VP9, AV1 };
// Desktop sessions can use the built-in service. Diagnostics use only
// explicitly configured services. A local-only share overrides both.
enum class RelayAccess { Configured, Automatic, Disabled };
enum class KeyboardHost { Legacy, Windows, Apple, X11 };
constexpr int keypadFlag=int(Qt::KeypadModifier);
// What two current versions may do beyond the original messages. Each side
// states its own part, and only what both know and the host permits is used.
// Versions before 1.0.2 know the lower 32 bits and never hear of the others.
using Abilities=quint64;
enum Ability : Abilities {
    FreePointer=1,   // Relative motion, side buttons and clicks in place.
    PenInput=2,      // Pressure, tilt, rotation and the eraser.
    Gamepads=4,      // Controllers can be used now.
    PrivacyMode=8,   // Cover the host's displays and ignore its local input.
    ManyScreens=16,  // More than one virtual screen at a time.
    DeepColor=32,    // Video with 10 bits for each channel.
    DisplayModes=64, // The viewer may ask for another resolution there.
    PowerControl=128,// The viewer may ask the host to restart or shut down.
    ResumeVisit=256, // A visit by invitation may come back after a lost connection.
    RemotePrinting=512, // The host can add a printer that prints on the viewer's printers.
    UsbDevices=1024, // Understands the Usb tool, which lends USB devices of the viewer to the host.
    ColorProfiles=2048, // The host's display profiles, so that colors can match here.
    AnchoredPointers=4096, // Camera marks that stay on objects as the camera moves.
    StudioHevc=8192, // Studio may come as H.265 4:4:4 when H.264 4:4:4 cannot be made.
    ElevatedInput=16384, // The viewer may ask for administrator access on a Windows host.
    DisplayUsers=32768, // The host tells who else uses each display, when several viewers share them.
    ArrangeDisplays=65536, // The host tells where its displays are, and the viewer may move them.
    SmartKeys=524288, // The host maps keys by keyboard and layout, scrolls sideways and matches the lock keys. See keymapper.h.
    HostPointer=131072, // A Mac sends its pointer apart from the pictures, as others always do, and the viewer draws it.
    SecureShell=262144, // The host tells a saved device the way to its SSH server. See shelldoor.h.
    FinerWeave=1048576, // Weave 2 with film.h and letters.h, which takes far less on slow connections.
    ScreenWishes=2097152, // The viewer says which size a new virtual screen should have.
    Webcams=4194304, // Programs on the host can use the viewer's camera. See webcam.h.
    PictureChoice=8388608, // The viewer chooses mode, size, rate and speed, within the host's limits.
    OwnShell=16777216, // The host gives a saved device a terminal, files and ports by itself. See shelldoor.h.
    Vp9Video=33554432, // Motion may come as VP9, which a processor can make.
    Av1Video=67108864, // Motion may come as AV1.
    CopiedFiles=134217728, // Files that are copied on one side can be pasted on the other.
    InputBlock=268435456, // The viewer may keep people at the host from using it, with its displays visible.
    PointerPlace=536870912, // The host tells on which display its pointer and its active window are.
    SideSwitch=1073741824, // Viewer and host can trade places.
    AdminSignIn=2147483648, // The viewer may type the account of an administrator of a Windows host.
    OtherSessions=Abilities(1)<<32, // The viewer may choose between the people signed in to a Windows host.
    Introduces=Abilities(1)<<33, // Says which computer it is, so that two do not control each other in circles. See loopguard.h.
    PhoneHost=Abilities(1)<<34, // The host is a phone, with buttons for the viewer to press. See phonehost.h.
    Brings=Abilities(1)<<36, // The host may let a saved device bring the other devices of its person. See bringlink.cpp.
    Wakes=Abilities(1)<<35, // The host tells which network cards it has, and calls others that sleep in its network. See wake.h.
    OutOfReach=Abilities(1)<<41, // The host says why a click there did nothing, or where a window went. See reachlink.cpp.
    SharedDocuments=Abilities(1)<<40, // Both sides can write documents together. See shareddocs.h.
};
struct Display {
    QString id, name;
    QRect bounds;
    QSize pixels;
    bool portal=false; // The desktop itself asks which screen this is, after approval. See portaldesk.h.
    QString hardwareId;
    bool virtualScreen=false;
    bool removed=false; // An empty place, so that later displays keep their number.
    bool control=false; // For its capture: someone works there. A portal asks about that as well.
};
// Virtual screens one session can add. Each one needs its own capture.
constexpr int maxVirtualScreens = 4;
inline bool displaysIntact(const QVector<Display> &original,const QVector<Display> &current) {
    return !original.isEmpty() && std::all_of(original.begin(),original.end(),[&](const Display &old){
        return std::any_of(current.begin(),current.end(),[&](const Display &now){
            // What the desktop chose has the size that it turns out to have.
            return old.id==now.id && old.hardwareId==now.hardwareId && old.portal==now.portal &&
                   (old.portal || (old.bounds==now.bounds && old.pixels==now.pixels));
        });
    });
}
// The same, wherever they are now. Someone may arrange them during a session.
inline bool displaysPresent(QVector<Display> original,QVector<Display> current) {
    for (auto *list:{&original,&current}) for (auto &d:*list) d.bounds.moveTopLeft({});
    return displaysIntact(original,current);
}
enum Tool : quint8 { Chat=1, Clipboard=2, Files=4, Board=8, Recording=16, Camera=32, Usb=128 };
constexpr int legacyTools = Chat|Clipboard|Files|Board|Recording;
constexpr int allTools = legacyTools|Camera;
// Usb stays out of allTools. A host grants it only to a viewer that states UsbDevices.
inline QString virtualScreenName(int number) {
    return number>1 ? QString("Virtual screen %1").arg(number) : QString("Virtual screen");
}
struct ShareOptions {
    int tools=0;
    int invitationSeconds=600, durationSeconds=0, idleSeconds=0;
    QString watermark;
    bool managed=false;
};
struct Config {
    QVector<Display> screens;
    Mode mode = Mode::Studio;
    int fps = 120, mbps = 80;
    bool control = false, audio = false;
    int resolution = 0;
    bool liveControls = false;
    bool unicodeInput = false;
    KeyboardHost keyboardHost=KeyboardHost::Legacy;
    bool securityKeys=false;
    bool toolsOffered = false;
    bool compactStart = false; // Negotiated on the QUIC Ready message.
    bool compactUpdates = false;
    bool automaticNetwork = true;
    RelayAccess relays = RelayAccess::Configured; // Local choice, never read from a peer.
    // Local to a host: an internet invitation also admits this many more
    // viewers while the first one's session lasts.
    int guests = 0;
    bool hostMic = false, viewerMic = false;
    // Host permissions for current viewers. Never part of the original offer.
    bool gamepads = false, privacy = false;
    bool viewerCam = false; // Programs here may use the viewer's camera.
    bool lockAfter = false; // Local to a host: this computer locks when the session ends.
    // Local to a host that serves the sign-in screen. Ctrl+Alt+Del is always
    // there, and a display that changes means a short break, not the end.
    bool unattended = false;
    // Local to a host: this viewer can open the session again without anyone
    // here, so a display that goes away means a short break as well.
    bool resumable = false;
    // Local to a host: the viewer may choose the picture within these limits.
    bool pictureChoice = true;
    // Local to a host: Motion was chosen, but this viewer has no H.264. It gets
    // Weave unless it says that it shows VP9 or AV1.
    bool otherVideo = false;
    QByteArray viewerMicOutput; // Local playback device, never sent to a peer.
    ShareOptions options;
    QSize streamSize(int id) const {
        const auto input=screens.at(id).pixels;
        if (!resolution) return input;
        QSize box(resolution*16/9,resolution);
        if (input.height()>input.width()) box.transpose();
        if (input.width()<=box.width() && input.height()<=box.height()) return input;
        auto size=input.scaled(box,Qt::KeepAspectRatio);
        size=QSize(size.width()&~1,size.height()&~1);
        return supported(size) ? size : input;
    }
    bool supportedDisplays() const {
        if (screens.isEmpty() || screens.size()>maxDisplays) return false;
        qint64 pixels=0;
        for (const auto &s:screens) {
            if (s.removed) continue;
            if (!supported(s.pixels)) return false;
            pixels+=qint64(s.pixels.width())*s.pixels.height();
        }
        return pixels && pixels<=maxSessionPixels;
    }
    // The same share for someone who may look and nothing else.
    Config watching() const {
        auto less=*this;
        less.control=less.audio=less.gamepads=less.privacy=less.hostMic=less.viewerMic=less.viewerCam=false;
        less.options.tools&=~(Files|Usb|Clipboard);
        return less;
    }
    int virtualScreens() const {
        return int(std::count_if(screens.begin(),screens.end(),[](const Display &d){return d.virtualScreen && !d.removed;}));
    }
    // Virtual screens come after the others. A second one gets a number too.
    QString displayName(int id) const {
        if (!screens.at(id).virtualScreen) return QString("Display %1").arg(id+1);
        return virtualScreenName(id+1-int(std::count_if(screens.begin(),screens.end(),[](const Display &d){return !d.virtualScreen;})));
    }
};
// Pan is the wheel sideways. Locks says which of Caps Lock, Num Lock and
// Scroll Lock are on at the viewer, as LockKeys bits, and in the next byte
// which of them its keyboard has.
enum class Action : quint8 { Move, Down, Up, Scroll, KeyDown, KeyUp, Release, Text, WindowsSecurity, Pen, Pan, Locks };
enum LockKeys { CapsLock=1, NumLock=2, ScrollLock=4 };
// Where a key comes from, see keymapper.h. Exact keys mean themselves.
enum class KeyboardKind : quint8 { Exact, PC, Apple };
inline bool textScalar(qint32 value) {
    return value>=0x20 && value<=0x10ffff && !(value>=0x7f && value<=0x9f)
        && !(value>=0xd800 && value<=0xdfff);
}
// One reading of a pen. Pressure uses the whole range. Tilt is in degrees from
// upright, to the right and toward the person, and rotation is clockwise.
struct PenState {
    enum Flag : quint8 { Near=1, Touching=2, Barrel=4, Eraser=8 };
    quint8 flags = 0;
    quint16 pressure = 0, rotation = 0;
    qint8 tiltX = 0, tiltY = 0;
    bool operator==(const PenState &) const=default;
};
struct Input {
    Action action = Action::Move;
    quint16 x = 0, y = 0;
    qint32 code = 0;
    // For programs that hold the pointer, such as games. Motion is a distance
    // in x and y, and buttons and the wheel leave the pointer where it is.
    bool free = false;
    PenState pen;
    static Input moveBy(QPoint distance) {
        return {Action::Move,quint16(qint16(distance.x())),quint16(qint16(distance.y())),0,true};
    }
    QPoint distance() const {return {qint16(x),qint16(y)};}
    // A key has no position. It carries the character it makes at the viewer
    // there, and the kind of keyboard. Earlier versions send and read nothing.
    static Input key(Action action,int code,char32_t letter,KeyboardKind kind) {
        return {action,quint16(letter&0xffff),quint16((letter>>16&0x1f)|quint32(kind)<<14),code};
    }
    char32_t letter() const {return char32_t(y&0x1f)<<16|x;}
    KeyboardKind kind() const {const int k=y>>14;return k>2?KeyboardKind::Exact:KeyboardKind(k);}
};
// Left, right, middle, back and forward.
constexpr int mouseButtons = 5;
// The pixel of a display that a position means. A viewer that shows it one to
// one reaches every pixel this way, and hits the one it points at.
inline QPoint spotOn(const QRect &area,quint16 x,quint16 y) {
    return area.topLeft()+QPoint(qRound((area.width()-1)*x/65535.),qRound((area.height()-1)*y/65535.));
}
// Keep the codec's allocation alive across queued Qt signals. Views are
// borrowed only for synchronous decoding or copying into the transport.
class FrameBytes {
    QByteArray block;
    std::shared_ptr<const weave::Bytes> encoded;
public:
    FrameBytes(QByteArray data={}) : block(std::move(data)) {}
    FrameBytes(weave::Bytes data) {
        if (!data.empty()) encoded=std::make_shared<const weave::Bytes>(std::move(data));
    }
    qsizetype size() const { return encoded ? qsizetype(encoded->size()) : block.size(); }
    bool isEmpty() const { return !size(); }
    const char *constData() const {
        return encoded ? reinterpret_cast<const char *>(encoded->data()) : block.constData();
    }
    QByteArrayView view() const { return {constData(),size()}; }
};
struct Packet {
    Codec codec = Codec::RGB;
    quint32 sequence = 0, encodeUs = 0;
    FrameBytes data;
    bool packed=false; // Negotiated LZ4 wrapper on a Weave payload.
    // Weave 2 sends a change in several packets when a connection is slow.
    bool whole=true;   // The picture is complete once this one is drawn.
    quint32 inputs=0;  // Key presses the host had handled before it.
};
using Sound = std::function<void(QByteArray)>;
class Capture {
public:
    virtual ~Capture() = default;
    // Acquire the freshest available frame. All views expire at release().
    virtual bool acquire(int timeoutMs) = 0;
    virtual QImage pixels() = 0;
    virtual QImage sparsePixels() { return pixels(); }
    virtual bool nativeDamage() const { return false; }
    virtual std::span<const weave::Box> damage() const { return {}; }
    virtual void release() = 0;
    virtual void *texture() { return nullptr; }
    virtual quint32 vendor() const { return 0; }
    // An HDR display has a second picture on the graphics card, linear and
    // without limits. Everything else here is converted to ordinary color.
    virtual void *deepTexture() { return nullptr; }
    // How bright ordinary white is in it, in nits. Zero without HDR.
    virtual float white() const { return 0; }
    // Whether pictures include the pointer. Only a Mac can draw it into them.
    virtual void showPointer(bool) {}
};
QVector<Display> displays();
std::unique_ptr<Capture> capture(const Display &, int fps, Sound);
bool requestPermissions(bool control, QString &why);
#ifdef _WIN32
bool windowsSecurityAvailable();
// For the process that serves the sign-in screen. Capture and input then work
// on whichever desktop Windows shows, also while the computer is locked.
// `security` asks Windows for its Ctrl+Alt+Del screen. Call once, at the start.
void followInputDesktop(std::function<void()> security);
#endif
#if defined(__APPLE__) || defined(Q_OS_ANDROID)
void requestMicrophonePermission(QObject *context,std::function<void(bool)> done);
#endif
void inject(const Display &, Input);
int nativeKey(int code); // Physical key for hold accounting, or -1 when unsupported.
void releaseInput();
bool penSupported();     // Whether inject() can act as a pen with pressure.
void keepPen();          // Call often while a pen may rest in place.
#if !defined(_WIN32) && !defined(__APPLE__)
bool textSupported();    // Whether inject() can type any character. Windows and macOS always can.
#endif
QPoint cursorPosition();
QRect activeWindow(); // On the desktop. Empty if there is none or nobody may know.
PointerState pointerState(); // Shown if unknown.
// What the pointer looks like. `system` is a Qt::CursorShape, or -1 when the
// picture has to be sent. A key of zero means this platform cannot tell.
struct PointerShape {
    quint64 key=0;
    int system=-1;
    QImage image;
    QPoint hot;
};
PointerShape pointerShape(quint64 known);
bool soundSupported(); // Whether this computer can let others hear what it plays.
class Audio {
public:
    Audio();
    virtual ~Audio();
    virtual bool start(Sound send = {});
    struct Output {QString name; QByteArray id;};
    static QList<Output> outputs();
    virtual bool microphone(Sound send);
    virtual bool output(const QByteArray &id);
    virtual void play(const QByteArray &pcm);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}
Q_DECLARE_METATYPE(flux::Config)
Q_DECLARE_METATYPE(flux::Input)
Q_DECLARE_METATYPE(flux::Packet)
