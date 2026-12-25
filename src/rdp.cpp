#include "rdp.h"
#include "language.h"
#include "brandinfo.h"
#include "parts.h"
#include "clipboard.h"
#include "log.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QSettings>
#include <QTimeZone>
#include <QUrl>
#include <QtEndian>
#ifdef FLUX_FREERDP
#include "localclipboard.h"
#include "managed.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QRegion>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <freerdp/freerdp.h>
#include <freerdp/channels/channels.h>
#include <freerdp/channels/disp.h>
#include <freerdp/client.h>
#include <freerdp/client/cliprdr.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/disp.h>
#include <freerdp/codec/color.h>
#include <freerdp/event.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/graphics.h>
#include <freerdp/input.h>
#include <freerdp/locale/locale.h>
#include <winpr/string.h>
#include <winpr/synch.h>
#include <winpr/user.h>
#endif
// After FreeRDP, whose Windows headers define X509_NAME, which OpenSSL undoes.
#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <algorithm>
#include <ctime>

namespace flux::Rdp {
namespace {
// The most that 4 MiB of text can take on the way: a line end is one byte in
// UTF-8, and four as CR LF in UTF-16.
constexpr qsizetype maxClipboard=4*qsizetype(ClipboardContents::maxText)+2;
constexpr quint32 E=Extended;
QString name(const X509_NAME *value) {
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new(BIO_s_mem()),&BIO_free);
    if (!value || !bio || X509_NAME_print_ex(bio.get(),value,0,XN_FLAG_RFC2253&~ASN1_STRFLGS_ESC_MSB)<0) return {};
    char *data=nullptr;
    const long size=BIO_get_mem_data(bio.get(),&data);
    // The computer chooses these names. Show a bounded amount.
    return size>0?QString::fromUtf8(data,int(std::min(size,512L))):QString();
}
QDateTime when(const ASN1_TIME *time) {
    std::tm value{};
    if (!time || ASN1_TIME_to_tm(time,&value)!=1) return {};
    return QDateTime(QDate(value.tm_year+1900,value.tm_mon+1,value.tm_mday),
                     QTime(value.tm_hour,value.tm_min,value.tm_sec),QTimeZone::UTC);
}
}
Keys keys(const QString &platform) {
    if (platform=="windows") return Keys::Windows;
    if (platform=="cocoa") return Keys::Mac;
    // Both report XKB key codes, which are evdev codes plus 8.
    if (platform=="xcb" || platform.startsWith("wayland")) return Keys::Xkb;
    return Keys::None;
}
quint32 fromWindows(quint32 scan,quint32 virtualKey) {
    // Windows reports Pause without the extended bit and NumLock with it,
    // the reverse of what the keys send.
    if (virtualKey==0x13) return Pause;
    if (virtualKey==0x90) return 0x45;
    const quint32 code=scan&0xff;
    if (!code) return 0;
    if (code==0x36) return 0x36;
    return code|(scan&0x100?E:0);
}
quint32 fromXkb(quint32 keycode) {
    if (keycode<9 || keycode>255) return 0;
    const quint32 key=keycode-8;
    // From Escape to the keypad, evdev numbers the keys like set 1.
    if (key<=83) return key;
    switch (key) {
    case 86: return 0x56;
    case 87: return 0x57;
    case 88: return 0x58;
    case 89: return 0x73;
    case 92: return 0x79;
    case 93: return 0x70;
    case 94: return 0x7b;
    case 96: return E|0x1c;
    case 97: return E|0x1d;
    case 98: return E|0x35;
    case 99: return E|0x37;
    case 100: return E|0x38;
    case 102: return E|0x47;
    case 103: return E|0x48;
    case 104: return E|0x49;
    case 105: return E|0x4b;
    case 106: return E|0x4d;
    case 107: return E|0x4f;
    case 108: return E|0x50;
    case 109: return E|0x51;
    case 110: return E|0x52;
    case 111: return E|0x53;
    case 113: return E|0x20;
    case 114: return E|0x2e;
    case 115: return E|0x30;
    case 117: return 0x59;
    case 119: return Pause;
    case 121: return 0x7e;
    case 122: return 0x72;
    case 123: return 0x71;
    case 124: return 0x7d;
    case 125: return E|0x5b;
    case 126: return E|0x5c;
    case 127: return E|0x5d;
    case 163: return E|0x19;
    case 164: return E|0x22;
    case 165: return E|0x10;
    case 166: return E|0x24;
    case 194: return 0x76;
    default: break;
    }
    if (key>=183 && key<=193) return 0x64+(key-183);
    return 0;
}
quint32 fromMac(quint32 virtualKey) {
    // Indexed by the kVK codes of HIToolbox. Command keys are the Windows keys.
    static const quint16 table[128]={
        0x1e,0x1f,0x20,0x21,0x23,0x22,0x2c,0x2d,0x2e,0x2f,0x56,0x30,0x10,0x11,0x12,0x13,
        0x15,0x14,0x02,0x03,0x04,0x05,0x07,0x06,0x0d,0x0a,0x08,0x0c,0x09,0x0b,0x1b,0x18,
        0x16,0x1a,0x17,0x19,0x1c,0x26,0x24,0x28,0x25,0x27,0x2b,0x33,0x35,0x31,0x32,0x34,
        0x0f,0x39,0x29,0x0e,0,0x01,E|0x5c,E|0x5b,0x2a,0x3a,0x38,0x1d,0x36,E|0x38,E|0x1d,0,
        0x68,0x53,0,0x37,0,0x4e,0,0x45,E|0x30,E|0x2e,E|0x20,E|0x35,E|0x1c,0,0x4a,0x69,
        0x6a,0x59,0x52,0x4f,0x50,0x51,0x4b,0x4c,0x4d,0x47,0x6b,0x48,0x49,0x7d,0x73,0x7e,
        0x3f,0x40,0x41,0x3d,0x42,0x43,0x71,0x57,0x72,0x64,0x67,0x65,0,0x44,E|0x5d,0x58,
        0,0x66,E|0x52,E|0x47,E|0x49,E|0x53,0x3e,E|0x4f,0x3c,E|0x51,0x3b,E|0x4b,E|0x4d,E|0x50,E|0x48,0};
    return virtualKey<128?table[virtualKey]:0;
}
quint32 fromQt(int key,Qt::KeyboardModifiers modifiers) {
    if (modifiers&Qt::KeypadModifier) {
        switch (key) {
        case Qt::Key_0: case Qt::Key_Insert: return 0x52;
        case Qt::Key_1: case Qt::Key_End: return 0x4f;
        case Qt::Key_2: case Qt::Key_Down: return 0x50;
        case Qt::Key_3: case Qt::Key_PageDown: return 0x51;
        case Qt::Key_4: case Qt::Key_Left: return 0x4b;
        case Qt::Key_5: case Qt::Key_Clear: return 0x4c;
        case Qt::Key_6: case Qt::Key_Right: return 0x4d;
        case Qt::Key_7: case Qt::Key_Home: return 0x47;
        case Qt::Key_8: case Qt::Key_Up: return 0x48;
        case Qt::Key_9: case Qt::Key_PageUp: return 0x49;
        case Qt::Key_Period: case Qt::Key_Comma: case Qt::Key_Delete: return 0x53;
        case Qt::Key_Plus: return 0x4e;
        case Qt::Key_Minus: return 0x4a;
        case Qt::Key_Asterisk: return 0x37;
        case Qt::Key_Slash: return E|0x35;
        case Qt::Key_Enter: case Qt::Key_Return: return E|0x1c;
        case Qt::Key_Equal: return 0x59;
        default: break;
        }
    }
    static const quint8 letters[26]={0x1e,0x30,0x2e,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
                                     0x31,0x18,0x19,0x10,0x13,0x1f,0x14,0x16,0x2f,0x11,0x2d,0x15,0x2c};
    if (key>=Qt::Key_A && key<=Qt::Key_Z) return letters[key-Qt::Key_A];
    if (key>=Qt::Key_1 && key<=Qt::Key_9) return 0x02+quint32(key-Qt::Key_1);
    if (key>=Qt::Key_F1 && key<=Qt::Key_F10) return 0x3b+quint32(key-Qt::Key_F1);
    if (key>=Qt::Key_F13 && key<=Qt::Key_F23) return 0x64+quint32(key-Qt::Key_F13);
#ifdef Q_OS_MACOS
    // Qt calls Command the control key. Keep the physical keys, as the VNC viewer does.
    const bool command=!QCoreApplication::testAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
#else
    const bool command=false;
#endif
    switch (key) {
    case Qt::Key_0: case Qt::Key_ParenRight: return 0x0b;
    case Qt::Key_Exclam: return 0x02;
    case Qt::Key_At: return 0x03;
    case Qt::Key_NumberSign: return 0x04;
    case Qt::Key_Dollar: return 0x05;
    case Qt::Key_Percent: return 0x06;
    case Qt::Key_AsciiCircum: return 0x07;
    case Qt::Key_Ampersand: return 0x08;
    case Qt::Key_Asterisk: return 0x09;
    case Qt::Key_ParenLeft: return 0x0a;
    case Qt::Key_Minus: case Qt::Key_Underscore: return 0x0c;
    case Qt::Key_Equal: case Qt::Key_Plus: return 0x0d;
    case Qt::Key_BracketLeft: case Qt::Key_BraceLeft: return 0x1a;
    case Qt::Key_BracketRight: case Qt::Key_BraceRight: return 0x1b;
    case Qt::Key_Semicolon: case Qt::Key_Colon: return 0x27;
    case Qt::Key_Apostrophe: case Qt::Key_QuoteDbl: return 0x28;
    case Qt::Key_QuoteLeft: case Qt::Key_AsciiTilde: return 0x29;
    case Qt::Key_Backslash: case Qt::Key_Bar: return 0x2b;
    case Qt::Key_Comma: case Qt::Key_Less: return 0x33;
    case Qt::Key_Period: case Qt::Key_Greater: return 0x34;
    case Qt::Key_Slash: case Qt::Key_Question: return 0x35;
    case Qt::Key_Space: return 0x39;
    case Qt::Key_Escape: return 0x01;
    case Qt::Key_Backspace: return 0x0e;
    case Qt::Key_Tab: case Qt::Key_Backtab: return 0x0f;
    case Qt::Key_Return: return 0x1c;
    case Qt::Key_Enter: return E|0x1c;
    case Qt::Key_Shift: return 0x2a;
    case Qt::Key_Control: return command?E|0x5b:0x1d;
    case Qt::Key_Meta: return command?0x1d:E|0x5b;
    case Qt::Key_Alt: return 0x38;
    case Qt::Key_AltGr: return E|0x38;
    case Qt::Key_CapsLock: return 0x3a;
    case Qt::Key_NumLock: return 0x45;
    case Qt::Key_ScrollLock: return 0x46;
    case Qt::Key_Super_L: return E|0x5b;
    case Qt::Key_Super_R: return E|0x5c;
    case Qt::Key_Menu: return E|0x5d;
    case Qt::Key_F11: return 0x57;
    case Qt::Key_F12: return 0x58;
    case Qt::Key_F24: return 0x76;
    case Qt::Key_Insert: return E|0x52;
    case Qt::Key_Delete: return E|0x53;
    case Qt::Key_Home: return E|0x47;
    case Qt::Key_End: return E|0x4f;
    case Qt::Key_PageUp: return E|0x49;
    case Qt::Key_PageDown: return E|0x51;
    case Qt::Key_Left: return E|0x4b;
    case Qt::Key_Up: return E|0x48;
    case Qt::Key_Right: return E|0x4d;
    case Qt::Key_Down: return E|0x50;
    case Qt::Key_Print: return E|0x37;
    case Qt::Key_SysReq: return 0x54;
    case Qt::Key_Pause: return Pause;
    case Qt::Key_Cancel: return E|0x46;
    case Qt::Key_VolumeMute: return E|0x20;
    case Qt::Key_VolumeDown: return E|0x2e;
    case Qt::Key_VolumeUp: return E|0x30;
    case Qt::Key_MediaTogglePlayPause: case Qt::Key_MediaPlay: return E|0x22;
    case Qt::Key_MediaStop: return E|0x24;
    case Qt::Key_MediaPrevious: return E|0x10;
    case Qt::Key_MediaNext: return E|0x19;
    default: return 0;
    }
}
quint32 scancode(Keys source,quint32 nativeScanCode,quint32 nativeVirtualKey,int key,Qt::KeyboardModifiers modifiers) {
    quint32 code=0;
    switch (source) {
    case Keys::Windows: code=fromWindows(nativeScanCode,nativeVirtualKey); break;
    case Keys::Xkb: code=fromXkb(nativeScanCode); break;
    // macOS has no scan codes. Its virtual key codes name positions, and 0 is A.
    case Keys::Mac: code=fromMac(nativeVirtualKey); break;
    case Keys::None: break;
    }
    if (!code) code=fromQt(key,modifiers);
    // Ctrl+Pause is Break, which has a make code of its own.
    if (code==Pause && modifiers&Qt::ControlModifier) code=E|0x46;
    return code;
}
Trust check(const QByteArray &pinned,const QByteArray &presented) {
    if (presented.size()!=32) return Trust::Unreadable;
    if (pinned.isEmpty()) return Trust::New;
    // A damaged pin fails closed, like a different certificate.
    return pinned==presented?Trust::Pinned:Trust::Changed;
}
Certificate certificate(const QByteArray &pem) {
    Certificate out;
    // A chain takes a few kilobytes. Anything far larger is not one.
    if (pem.isEmpty() || pem.size()>(1<<20)) return out;
    std::unique_ptr<BIO,decltype(&BIO_free)> bio(BIO_new_mem_buf(pem.constData(),int(pem.size())),&BIO_free);
    if (!bio) return out;
    std::unique_ptr<X509,decltype(&X509_free)> cert(PEM_read_bio_X509(bio.get(),nullptr,nullptr,nullptr),&X509_free);
    if (!cert) return out;
    unsigned char *der=nullptr;
    const int size=i2d_X509(cert.get(),&der);
    if (size<=0) return out;
    const QByteArray bytes(reinterpret_cast<const char *>(der),size);
    OPENSSL_free(der);
    out.sha256=QCryptographicHash::hash(bytes,QCryptographicHash::Sha256);
    // Windows shows the SHA-1 thumbprint of its Remote Desktop certificate.
    out.sha1=QCryptographicHash::hash(bytes,QCryptographicHash::Sha1);
    out.subject=name(X509_get_subject_name(cert.get()));
    out.issuer=name(X509_get_issuer_name(cert.get()));
    out.from=when(X509_get0_notBefore(cert.get()));
    out.until=when(X509_get0_notAfter(cert.get()));
    return out;
}
QString pretty(const QByteArray &digest) {return QString::fromLatin1(digest.toHex(':').toUpper());}
QString redirectRefused(const QString &host,quint16 port,const QString &target) {
    const auto other=target.simplified().left(100);
    return tr("%1:%2 tried to pass the session on to %3. FluxDesk does not follow such redirections, because it "
                   "cannot check that computer's certificate against the one you trusted and would send it your password. "
                   "Connect to that computer directly.").arg(host).arg(port).arg(other.isEmpty()?tr("another computer"):other);
}
QString pinKey(const QString &host,quint16 port) {
    return "rdpCertificates/"+QString::fromLatin1(QUrl::toPercentEncoding(host.toLower()+':'+QString::number(port)));
}
QByteArray pinned(const QString &host,quint16 port) {
    const auto value=QSettings().value(pinKey(host,port)).toString().toLatin1();
    if (value.isEmpty()) return {};
    const auto digest=QByteArray::fromHex(value);
    // An unreadable entry stays a pin, so it cannot be replaced without asking.
    return digest.size()==32?digest:value;
}
void pin(const QString &host,quint16 port,const QByteArray &sha256) {
    QSettings().setValue(pinKey(host,port),QString::fromLatin1(sha256.toHex()));
}
void forget(const QString &host,quint16 port) {QSettings().remove(pinKey(host,port));}
QByteArray clipboardData(const QString &text) {
    QString lines;
    lines.reserve(text.size()+text.size()/16+1);
    for (qsizetype i=0;i<text.size();++i) {
        if (text[i]=='\n' && (!i || text[i-1]!='\r')) lines+='\r';
        lines+=text[i];
    }
    QByteArray data(2*lines.size()+2,0);
    qToLittleEndian<quint16>(lines.utf16(),lines.size(),data.data());
    return data;
}
QString clipboardText(const QByteArray &data) {
    if (data.size()>maxClipboard) return {};
    const auto units=data.size()/2;
    const auto at=[&](qsizetype i){return QChar(qFromLittleEndian<quint16>(data.constData()+2*i));};
    // Windows sends the whole memory block, which can go on behind the NUL.
    qsizetype end=0;
    while (end<units && !at(end).isNull()) ++end;
    if (end==units && data.size()%2) return {};
    QString text;
    text.reserve(end);
    for (qsizetype i=0;i<end;++i) if (at(i)!='\r' || i+1==end || at(i+1)!='\n') text+=at(i);
    // Half of a surrogate pair becomes a question mark. What toUtf8() makes of one depends on Qt's version.
    if (!text.isValidUtf16()) for (qsizetype i=0;i<text.size();++i) {
        if (text[i].isHighSurrogate() && i+1<text.size() && text[i+1].isLowSurrogate()) ++i;
        else if (text[i].isSurrogate()) text[i]='?';
    }
    return text.toUtf8().size()>ClipboardContents::maxText?QString():text;
}
}

#ifdef FLUX_FREERDP
namespace flux {
namespace {
// MS-RDPBCGR protocol bits, which FreeRDP keeps in private headers.
constexpr UINT32 protocolTls=0x1,protocolNla=0x2,protocolNlaEx=0x8;
std::mutex runningLock;
std::condition_variable runningDone;
int running=0;
// Connections end on their own thread. Name lookups cannot be interrupted,
// so closing a window does not wait for them. The application does, briefly.
void waitForConnections() {
    std::unique_lock hold(runningLock);
    runningDone.wait_for(hold,std::chrono::seconds(5),[]{return running==0;});
}
struct Client;
}
struct RdpShared {
    enum Kind { Key, Unicode, Mouse, ExtendedMouse, Size, Suppress, Offer };
    struct Input {int kind=0;quint32 code=0;int x=0,y=0;bool flag=false;};
    enum class Ask { None, Credentials, Trust };
    std::mutex lock;
    std::condition_variable answered;
    // Cleared when the session goes, so nothing is posted to it afterwards.
    RdpSession *owner=nullptr;
    bool closing=false,accepted=false,posted=false,changed=false;
    Ask asking=Ask::None;
    std::string user,domain,password;
    QString refusal;
    std::deque<Input> inputs;
    HANDLE wake=nullptr;
    // The clipboard channel calls back on a thread of its own, neither the
    // connection's nor the window's, so all of this is under the lock.
    bool sharing=true;
    bool offered=false;               // The server counts on text from here.
    bool asked=false;                 // It waits for that text,
    std::optional<QByteArray> reply;  // which is ready to go.
    int awaited=0;                    // Texts still to come from there.
    bool outdated=false;              // Something was copied here after them.
    QString arrived;                  // The newest one, on its way to the window's thread.
    // Drawn on the connection thread, copied out on the window's thread.
    QImage front;
    QRegion dirty;
    // FreeRDP's context while the thread owns it, for aborting from outside.
    std::mutex contextLock;
    rdpContext *context=nullptr;
    // Only the connection thread uses these.
    QString host;
    quint16 port=0;
    QSize desktop;
    quint32 layout=0;
    bool clipboard=true;
    QHash<quintptr,QPair<QImage,QPoint>> cursors;
    ~RdpShared() {if (wake) (void)CloseHandle(wake);}
    // Runs f(session) on the session's thread, unless the session is gone.
    template<class F> void postLocked(F &&f) {
        if (owner) QMetaObject::invokeMethod(owner,[o=owner,f=std::forward<F>(f)]{f(o);},Qt::QueuedConnection);
    }
    template<class F> void post(F &&f) {std::lock_guard hold(lock);postLocked(std::forward<F>(f));}
    bool wait(std::unique_lock<std::mutex> &hold) {
        answered.wait(hold,[this]{return asking==Ask::None || closing;});
        const bool ok=!closing && accepted;
        asking=Ask::None;accepted=false;
        return ok;
    }
    void answer(Ask which,bool value) {
        {
            std::lock_guard hold(lock);
            if (asking!=which) return;
            accepted=value;asking=Ask::None;
        }
        answered.notify_all();
    }
    static void start(const std::shared_ptr<RdpShared> &self);
    static void run(std::shared_ptr<RdpShared> self);
    bool configure(rdpSettings *settings);
    void loop(rdpContext *context);
    void drain(rdpContext *context);
    QString describe(rdpContext *context);
    static BOOL clientNew(freerdp *instance,rdpContext *context);
    static BOOL preConnect(freerdp *instance);
    static BOOL postConnect(freerdp *instance);
    static void postDisconnect(freerdp *instance);
    static BOOL authenticate(freerdp *instance,char **user,char **password,char **domain,rdp_auth_reason reason);
    static int verify(freerdp *instance,const BYTE *data,size_t length,const char *host,UINT16 port,DWORD flags);
    static BOOL redirect(freerdp *instance);
    static DWORD refuseNew(freerdp *,const char *,UINT16,const char *,const char *,const char *,const char *,DWORD) {return 0;}
    static DWORD refuseChanged(freerdp *,const char *,UINT16,const char *,const char *,const char *,const char *,
                               const char *,const char *,const char *,DWORD) {return 0;}
    static int logonError(freerdp *,UINT32,UINT32) {return 1;}
    static BOOL beginPaint(rdpContext *context);
    static BOOL endPaint(rdpContext *context);
    static BOOL desktopResize(rdpContext *context);
    static BOOL playSound(rdpContext *context,const PLAY_SOUND_UPDATE *);
    static BOOL pointerNew(rdpContext *context,rdpPointer *pointer);
    static void pointerFree(rdpContext *context,rdpPointer *pointer);
    static BOOL pointerSet(rdpContext *context,rdpPointer *pointer);
    static BOOL pointerNull(rdpContext *context);
    static BOOL pointerDefault(rdpContext *context);
    static BOOL pointerPosition(rdpContext *,UINT32,UINT32) {return TRUE;}
    static void channelConnected(void *context,const ChannelConnectedEventArgs *event);
    static void channelDisconnected(void *context,const ChannelDisconnectedEventArgs *event);
    static UINT displayCaps(DispClientContext *disp,UINT32,UINT32,UINT32);
    static BOOL channelData(freerdp *instance,UINT16 id,const BYTE *data,size_t size,UINT32 flags,size_t total);
    static UINT clipboardStarts(CliprdrClientContext *clip,const CLIPRDR_MONITOR_READY *);
    static UINT clipboardOffered(CliprdrClientContext *clip,const CLIPRDR_FORMAT_LIST *list);
    static UINT clipboardAsked(CliprdrClientContext *clip,const CLIPRDR_FORMAT_DATA_REQUEST *request);
    static UINT clipboardArrived(CliprdrClientContext *clip,const CLIPRDR_FORMAT_DATA_RESPONSE *response);
    void offer(rdpContext *context,bool text);
    void arrive(const QString &text,size_t size);
};
namespace {
// FreeRDP allocates the context with this size and the common client part first.
struct Client {
    rdpClientContext common;
    RdpShared *shared;
    DispClientContext *disp;
    BOOL displayReady;
    CliprdrClientContext *clip;
};
RdpShared *of(rdpContext *context) {return reinterpret_cast<Client *>(context)->shared;}
void replace(char **slot,const std::string &value) {
    free(*slot);
    *slot=_strdup(value.c_str());
}
void wipe(std::string &secret) {
    std::fill(secret.begin(),secret.end(),'\0');
    secret.clear();
}
// Nothing in here means that there is no such text.
void give(CliprdrClientContext *clip,const QByteArray &data) {
    CLIPRDR_FORMAT_DATA_RESPONSE response{};
    response.common.msgType=CB_FORMAT_DATA_RESPONSE;
    response.common.msgFlags=data.isEmpty()?CB_RESPONSE_FAIL:CB_RESPONSE_OK;
    response.common.dataLen=UINT32(data.size());
    response.requestedFormatData=reinterpret_cast<const BYTE *>(data.constData());
    (void)clip->ClientFormatDataResponse(clip,&response);
}
}
void RdpShared::start(const std::shared_ptr<RdpShared> &self) {
    static const bool registered=(qAddPostRoutine(waitForConnections),true);
    Q_UNUSED(registered);
    {std::lock_guard hold(runningLock);++running;}
    try {
        std::thread([self]() mutable {
            run(std::move(self));
            std::lock_guard hold(runningLock);
            --running;
            runningDone.notify_all();
        }).detach();
    } catch (const std::system_error &e) {
        {std::lock_guard hold(runningLock);--running;}
        qCWarning(lcRemote).noquote()<<QString("Could not start the RDP connection thread for %1:%2: %3").arg(self->host).arg(self->port)
            .arg(e.what());
        self->post([](RdpSession *o){o->finish(tr("The connection thread could not start."),false);});
    }
}
void RdpShared::run(std::shared_ptr<RdpShared> self) {
    RDP_CLIENT_ENTRY_POINTS entry{};
    entry.Size=sizeof(entry);
    entry.Version=RDP_CLIENT_INTERFACE_VERSION;
    entry.ContextSize=sizeof(Client);
    entry.ClientNew=clientNew;
    QString reason;
    UINT32 error=0;
    bool connected=false;
    if (auto *context=freerdp_client_context_new(&entry)) {
        reinterpret_cast<Client *>(context)->shared=self.get();
        if (!self->configure(context->settings)) reason=tr("FreeRDP refused the connection settings.");
        else {
            {std::lock_guard hold(self->contextLock);self->context=context;}
            bool closing;
            {std::lock_guard hold(self->lock);closing=self->closing;}
            connected=!closing && freerdp_connect(context->instance);
            if (connected) self->loop(context);
            reason=self->describe(context);
            error=freerdp_get_last_error(context);
            (void)freerdp_disconnect(context->instance);
            std::lock_guard hold(self->contextLock);
            self->context=nullptr;
        }
        freerdp_client_context_free(context);
    } else reason=tr("FreeRDP could not start.");
    std::lock_guard hold(self->lock);
    // One line for each connection, with what FreeRDP reported. Only a disconnect from this side is routine.
    const QString where=self->host+':'+QString::number(self->port);
    if (self->closing && self->refusal.isEmpty())
        qCInfo(lcRemote).noquote()<<QString(connected?"Disconnected from RDP server %1.":"Cancelled the connection to RDP server %1.").arg(where);
    else qCWarning(lcRemote).noquote()<<QString(connected?"RDP session with %1 ended: %2%3":"RDP connection to %1 failed: %2%3")
        .arg(where,reason.simplified(),error?QString(" (FreeRDP %1, 0x%2: %3)").arg(QString::fromUtf8(freerdp_get_last_error_name(error)),
            QString::number(error,16).rightJustified(8,'0'),QString::fromUtf8(freerdp_get_last_error_string(error))):QString());
    self->postLocked([reason,changed=self->changed](RdpSession *o){o->finish(reason,changed);});
}
bool RdpShared::configure(rdpSettings *settings) {
    const auto name=host.toUtf8();
    bool ok=freerdp_settings_set_string(settings,FreeRDP_ServerHostname,name.constData())
         && freerdp_settings_set_uint32(settings,FreeRDP_ServerPort,port)
         && freerdp_settings_set_uint32(settings,FreeRDP_DesktopWidth,UINT32(desktop.width()))
         && freerdp_settings_set_uint32(settings,FreeRDP_DesktopHeight,UINT32(desktop.height()))
         && freerdp_settings_set_uint32(settings,FreeRDP_ColorDepth,32)
         && freerdp_set_connection_type(settings,CONNECTION_TYPE_LAN)
         && (!layout || freerdp_settings_set_uint32(settings,FreeRDP_KeyboardLayout,layout));
    const struct {FreeRDP_Settings_Keys_Bool key;BOOL value;} flags[]={
        // TLS or Network Level Authentication. RDP's own encryption cannot
        // tell the real computer from an impostor.
        {FreeRDP_RdpSecurity,FALSE},{FreeRDP_TlsSecurity,TRUE},{FreeRDP_NlaSecurity,TRUE},{FreeRDP_ExtSecurity,FALSE},
        {FreeRDP_RdstlsSecurity,FALSE},{FreeRDP_AadSecurity,FALSE},
        // FluxDesk decides about every certificate and keeps its own pins.
        {FreeRDP_ExternalCertificateManagement,TRUE},{FreeRDP_IgnoreCertificate,FALSE},{FreeRDP_AutoAcceptCertificate,FALSE},
        // Nothing but keyboard, mouse and copied text leaves this computer.
        {FreeRDP_RedirectClipboard,clipboard},{FreeRDP_RedirectDrives,FALSE},{FreeRDP_RedirectHomeDrive,FALSE},
        {FreeRDP_RedirectPrinters,FALSE},{FreeRDP_RedirectSmartCards,FALSE},{FreeRDP_RedirectSerialPorts,FALSE},
        {FreeRDP_RedirectParallelPorts,FALSE},{FreeRDP_AudioPlayback,FALSE},{FreeRDP_AudioCapture,FALSE},
        {FreeRDP_MultiTouchInput,FALSE},
        // These give the session a message channel, which servers can use
        // regardless. FreeRDP then loads its device channel, here without devices.
        {FreeRDP_NetworkAutoDetect,TRUE},{FreeRDP_SupportHeartbeatPdu,TRUE},{FreeRDP_SupportMultitransport,FALSE},
        {FreeRDP_AutoReconnectionEnabled,FALSE},
        {FreeRDP_SupportGraphicsPipeline,TRUE},{FreeRDP_SupportDisplayControl,TRUE},
        // Channels draw on the connection thread, so pictures need no other lock.
        {FreeRDP_SynchronousDynamicChannels,TRUE},
        {FreeRDP_SoftwareGdi,TRUE},{FreeRDP_RemoteFxCodec,TRUE},{FreeRDP_NSCodec,TRUE},{FreeRDP_SurfaceCommandsEnabled,TRUE},
        {FreeRDP_FrameMarkerCommandEnabled,TRUE},{FreeRDP_SurfaceFrameMarkerEnabled,TRUE},
        {FreeRDP_GfxH264,FALSE},{FreeRDP_GfxAVC444,FALSE},{FreeRDP_GfxAVC444v2,FALSE}};
    for (const auto &flag:flags) ok=ok && freerdp_settings_set_bool(settings,flag.key,flag.value);
    return ok;
}
void RdpShared::loop(rdpContext *context) {
    if (clipboard && !reinterpret_cast<Client *>(context)->clip)
        qCWarning(lcRemote)<<"This FreeRDP was built without its clipboard channel (CHANNEL_CLIPRDR_CLIENT), so RDP sessions have no clipboard.";
    while (!freerdp_shall_disconnect_context(context)) {
        {
            std::lock_guard hold(lock);
            if (closing) break;
        }
        HANDLE handles[MAXIMUM_WAIT_OBJECTS]={};
        DWORD count=0;
        handles[count++]=wake;
        const DWORD more=freerdp_get_event_handles(context,handles+count,MAXIMUM_WAIT_OBJECTS-count);
        if (!more) break;
        count+=more;
        if (WaitForMultipleObjects(count,handles,FALSE,INFINITE)==WAIT_FAILED) break;
        if (!freerdp_check_event_handles(context)) break;
        drain(context);
    }
}
void RdpShared::drain(rdpContext *context) {
    std::deque<Input> batch;
    std::optional<QByteArray> text;
    {
        std::lock_guard hold(lock);
        batch.swap(inputs);
        text.swap(reply);
        if (text) asked=false;
        (void)ResetEvent(wake);
    }
    auto *client=reinterpret_cast<Client *>(context);
    auto *input=context->input;
    if (text && client->clip) give(client->clip,*text);
    for (const auto &in:batch) {
        switch (in.kind) {
        case Key:
            // Pause goes as one sequence on press, and nothing on release.
            if (in.code==Rdp::Pause) {if (in.flag) (void)freerdp_input_send_keyboard_pause_event(input);}
            else (void)freerdp_input_send_keyboard_event_ex(input,in.flag,in.x!=0,in.code);
            break;
        case Unicode:
            (void)freerdp_input_send_unicode_keyboard_event(input,in.flag?0:KBD_FLAGS_RELEASE,UINT16(in.code));
            break;
        case Mouse:
            (void)freerdp_input_send_mouse_event(input,UINT16(in.code),UINT16(in.x),UINT16(in.y));
            break;
        case ExtendedMouse:
            (void)freerdp_input_send_extended_mouse_event(input,UINT16(in.code),UINT16(in.x),UINT16(in.y));
            break;
        case Size:
            if (client->disp && client->displayReady && (in.x!=context->gdi->width || in.y!=context->gdi->height)) {
                DISPLAY_CONTROL_MONITOR_LAYOUT monitor{};
                monitor.Flags=DISPLAY_CONTROL_MONITOR_PRIMARY;
                // Display control takes even widths from 200 to 8192 pixels.
                monitor.Width=UINT32(std::clamp(in.x,200,8192))&~1u;
                monitor.Height=UINT32(std::clamp(in.y,200,8192));
                monitor.Orientation=ORIENTATION_LANDSCAPE;
                monitor.DesktopScaleFactor=100;
                monitor.DeviceScaleFactor=100;
                (void)client->disp->SendMonitorLayout(client->disp,1,&monitor);
            }
            break;
        case Suppress:
            if (context->gdi) (void)gdi_send_suppress_output(context->gdi,in.flag);
            break;
        case Offer: offer(context,in.flag);break;
        default: break;
        }
    }
}
void RdpShared::offer(rdpContext *context,bool text) {
    auto *clip=reinterpret_cast<Client *>(context)->clip;
    if (!clip) return;
    {
        std::lock_guard hold(lock);
        // Without text here, what was copied there stays.
        if (!text && !offered) return;
        offered=text;
    }
    CLIPRDR_FORMAT format{};
    format.formatId=CF_UNICODETEXT;
    CLIPRDR_FORMAT_LIST list{};
    list.common.msgType=CB_FORMAT_LIST;
    list.numFormats=text?1:0;
    list.formats=&format;
    (void)clip->ClientFormatList(clip,&list);
    // Channels only line up what they send, and keys would overtake it. A
    // paste must find the new text, so the line goes out before the next key.
    while (WaitForSingleObject(freerdp_channels_get_event_handle(context->instance),0)==WAIT_OBJECT_0)
        if (freerdp_channels_process_pending_messages(context->instance)<0) break;
}
QString RdpShared::describe(rdpContext *context) {
    {
        std::lock_guard hold(lock);
        if (!refusal.isEmpty()) return refusal;
        if (closing) return tr("Disconnected.");
    }
    const UINT32 error=freerdp_get_last_error(context);
    const QString where=host+":"+QString::number(port);
    switch (error) {
    case FREERDP_ERROR_SUCCESS: break;
    case FREERDP_ERROR_CONNECT_CANCELLED: return tr("Sign-in cancelled.");
    case FREERDP_ERROR_AUTHENTICATION_FAILED: case FREERDP_ERROR_CONNECT_LOGON_FAILURE: case FREERDP_ERROR_CONNECT_WRONG_PASSWORD:
        return tr("The computer did not accept the account name or password.");
    case FREERDP_ERROR_CONNECT_ACCOUNT_LOCKED_OUT: return tr("This account is locked on the computer.");
    case FREERDP_ERROR_CONNECT_PASSWORD_EXPIRED: case FREERDP_ERROR_CONNECT_PASSWORD_MUST_CHANGE:
    case FREERDP_ERROR_CONNECT_PASSWORD_CERTAINLY_EXPIRED:
        return tr("The password has expired. Change it at the computer first.");
    case FREERDP_ERROR_CONNECT_LOGON_TYPE_NOT_GRANTED: case FREERDP_ERROR_INSUFFICIENT_PRIVILEGES:
    case FREERDP_ERROR_SERVER_INSUFFICIENT_PRIVILEGES:
        return tr("This account may not sign in remotely. The computer's administrator can add it to Remote Desktop users.");
    case FREERDP_ERROR_DNS_NAME_NOT_FOUND: case FREERDP_ERROR_DNS_ERROR: return tr("Cannot find %1.").arg(host);
    case FREERDP_ERROR_CONNECT_FAILED: case FREERDP_ERROR_CONNECT_TRANSPORT_FAILED:
        return tr("Cannot reach %1. Check that Remote Desktop is on and allowed through the firewall.").arg(where);
    case FREERDP_ERROR_SECURITY_NEGO_CONNECT_FAILED:
        return tr("The computer at %1 did not agree on a secure Remote Desktop connection. FluxDesk needs TLS or Network Level Authentication.").arg(where);
    case FREERDP_ERROR_TLS_CONNECT_FAILED: return tr("The encrypted connection to %1 failed.").arg(where);
    default: break;
    }
    if (GET_FREERDP_ERROR_CLASS(error)==FREERDP_ERROR_ERRINFO_CLASS)
        return tr("The computer ended the session. %1").arg(QString::fromUtf8(freerdp_get_error_info_string(GET_FREERDP_ERROR_TYPE(error))));
    if (error) return tr("Remote Desktop failed. %1").arg(QString::fromUtf8(freerdp_get_last_error_string(error)));
    return tr("The computer ended the session.");
}
BOOL RdpShared::clientNew(freerdp *instance,rdpContext *) {
    // The defaults ask questions on a terminal. Every answer comes from here.
    instance->PreConnect=preConnect;
    instance->PostConnect=postConnect;
    instance->PostDisconnect=postDisconnect;
    instance->AuthenticateEx=authenticate;
    instance->VerifyX509Certificate=verify;
    instance->VerifyCertificateEx=refuseNew;
    instance->VerifyChangedCertificateEx=refuseChanged;
    instance->Redirect=redirect;
    instance->LogonErrorInfo=logonError;
    instance->ReceiveChannelData=channelData;
    return TRUE;
}
BOOL RdpShared::preConnect(freerdp *instance) {
    auto *s=of(instance->context);
    {
        std::lock_guard hold(s->lock);
        if (s->closing) return FALSE;
    }
    return PubSub_SubscribeChannelConnected(instance->context->pubSub,channelConnected)>=0
        && PubSub_SubscribeChannelDisconnected(instance->context->pubSub,channelDisconnected)>=0;
}
BOOL RdpShared::postConnect(freerdp *instance) {
    auto *context=instance->context;
    auto *s=of(context);
    const UINT32 protocol=freerdp_settings_get_uint32(context->settings,FreeRDP_SelectedProtocol);
    if (!(protocol&(protocolTls|protocolNla|protocolNlaEx))) {
        std::lock_guard hold(s->lock);
        s->refusal=tr("The computer offered only RDP's own encryption, which FluxDesk does not use.");
        return FALSE;
    }
    if (!gdi_init(instance,PIXEL_FORMAT_BGRA32)) return FALSE;
    auto *update=context->update;
    update->BeginPaint=beginPaint;
    update->EndPaint=endPaint;
    update->DesktopResize=desktopResize;
    update->PlaySound=playSound;
    rdpPointer pointer{};
    pointer.size=sizeof(pointer);
    pointer.New=pointerNew;
    pointer.Free=pointerFree;
    pointer.Set=pointerSet;
    pointer.SetNull=pointerNull;
    pointer.SetDefault=pointerDefault;
    pointer.SetPosition=pointerPosition;
    graphics_register_pointer(context->graphics,&pointer);
    const QSize size(context->gdi->width,context->gdi->height);
    const QString security=protocol&(protocolNla|protocolNlaEx)?tr("Network Level Authentication"):"TLS";
    qCInfo(lcRemote).noquote()<<QString("RDP session with %1:%2 started: %3 (protocol 0x%4), %5 × %6.").arg(s->host).arg(s->port).arg(security)
        .arg(protocol,0,16).arg(size.width()).arg(size.height());
    std::lock_guard hold(s->lock);
    s->front=QImage(size,QImage::Format_RGB32);
    if (s->front.isNull()) return FALSE;
    s->front.fill(Qt::black);
    s->dirty=QRegion(s->front.rect());
    s->postLocked([size,security](RdpSession *o){
        o->present();
        o->connected=true;
        emit o->ready(size,security);
    });
    return TRUE;
}
void RdpShared::postDisconnect(freerdp *instance) {
    (void)PubSub_UnsubscribeChannelConnected(instance->context->pubSub,channelConnected);
    (void)PubSub_UnsubscribeChannelDisconnected(instance->context->pubSub,channelDisconnected);
    gdi_free(instance);
}
BOOL RdpShared::authenticate(freerdp *instance,char **user,char **password,char **domain,rdp_auth_reason reason) {
    auto *s=of(instance->context);
    // Gateways, smart cards and other sign-in methods are not offered.
    if (reason!=AUTH_NLA && reason!=AUTH_TLS && reason!=AUTH_RDP) return FALSE;
    std::unique_lock hold(s->lock);
    if (s->closing) return FALSE;
    s->asking=Ask::Credentials;
    s->postLocked([required=reason==AUTH_NLA,name=QString::fromUtf8(*user?*user:""),
                   where=QString::fromUtf8(*domain?*domain:"")](RdpSession *o){emit o->needsCredentials(required,name,where);});
    const bool ok=s->wait(hold);
    if (ok) {
        replace(user,s->user);
        replace(domain,s->domain);
        replace(password,s->password);
    }
    wipe(s->password);
    return ok && *user && *domain && *password;
}
int RdpShared::verify(freerdp *instance,const BYTE *data,size_t length,const char *host,UINT16 port,DWORD flags) {
    auto *s=of(instance->context);
    // Only the computer itself presents a certificate: there is no gateway, and
    // redirect() ends the session before FreeRDP connects to another computer.
    if (flags&(VERIFY_CERT_FLAG_GATEWAY|VERIFY_CERT_FLAG_REDIRECT) || !data || length>(1u<<20)) return 0;
    const auto offered=Rdp::certificate(QByteArray(reinterpret_cast<const char *>(data),qsizetype(length)));
    std::unique_lock hold(s->lock);
    if (s->closing) return 0;
    s->asking=Ask::Trust;
    s->postLocked([where=QString::fromUtf8(host?host:""),port,offered](RdpSession *o){o->certificateOffered(where,port,offered);});
    return s->wait(hold)?1:0;
}
// FreeRDP calls this after it applied a server redirection and before it
// connects to the other computer, which would otherwise receive the password
// with a certificate that the first computer named and no pin checked.
BOOL RdpShared::redirect(freerdp *instance) {
    auto *s=of(instance->context);
    const char *to=freerdp_settings_get_string(instance->context->settings,FreeRDP_ServerHostname);
    std::lock_guard hold(s->lock);
    s->refusal=Rdp::redirectRefused(s->host,s->port,QString::fromUtf8(to?to:""));
    return FALSE;
}
BOOL RdpShared::beginPaint(rdpContext *context) {
    if (auto hwnd=context->gdi->primary->hdc->hwnd) {
        hwnd->invalid->null=TRUE;
        hwnd->ninvalid=0;
    }
    return TRUE;
}
BOOL RdpShared::endPaint(rdpContext *context) {
    auto *gdi=context->gdi;
    auto hwnd=gdi->primary->hdc->hwnd;
    if (!hwnd || hwnd->invalid->null || hwnd->ninvalid<1) return TRUE;
    auto *s=of(context);
    std::lock_guard hold(s->lock);
    if (s->front.width()!=gdi->width || s->front.height()!=gdi->height) {
        s->front=QImage(gdi->width,gdi->height,QImage::Format_RGB32);
        if (s->front.isNull()) return FALSE;
        s->dirty=QRegion(s->front.rect());
    }
    for (INT32 i=0;i<hwnd->ninvalid;++i) {
        const auto &area=hwnd->cinvalid[i];
        const QRect rect=QRect(area.x,area.y,area.w,area.h)&s->front.rect();
        if (rect.isEmpty()) continue;
        for (int y=rect.top();y<=rect.bottom();++y) {
            const auto *from=reinterpret_cast<const quint32 *>(gdi->primary_buffer+size_t(y)*gdi->stride)+rect.x();
            auto *to=reinterpret_cast<quint32 *>(s->front.scanLine(y))+rect.x();
            for (int x=0;x<rect.width();++x) to[x]=from[x]|0xff000000u;
        }
        s->dirty+=rect;
    }
    if (!s->posted) {
        s->posted=true;
        s->postLocked([](RdpSession *o){o->present();});
    }
    return TRUE;
}
BOOL RdpShared::desktopResize(rdpContext *context) {
    auto *s=of(context);
    const UINT32 w=freerdp_settings_get_uint32(context->settings,FreeRDP_DesktopWidth);
    const UINT32 h=freerdp_settings_get_uint32(context->settings,FreeRDP_DesktopHeight);
    if (!w || !h || w>UINT32(RdpSession::maxSide) || h>UINT32(RdpSession::maxSide) || !gdi_resize(context->gdi,w,h)) {
        qCWarning(lcRemote).noquote()<<QString("RDP server %1:%2 resized its desktop to %3 × %4, which FluxDesk cannot show.")
            .arg(s->host).arg(s->port).arg(w).arg(h);
        return FALSE;
    }
    std::lock_guard hold(s->lock);
    s->front=QImage(int(w),int(h),QImage::Format_RGB32);
    if (s->front.isNull()) return FALSE;
    s->front.fill(Qt::black);
    s->dirty=QRegion(s->front.rect());
    if (!s->posted) {
        s->posted=true;
        s->postLocked([](RdpSession *o){o->present();});
    }
    return TRUE;
}
BOOL RdpShared::playSound(rdpContext *context,const PLAY_SOUND_UPDATE *) {
    of(context)->post([](RdpSession *o){emit o->bell();});
    return TRUE;
}
BOOL RdpShared::pointerNew(rdpContext *context,rdpPointer *pointer) {
    auto *s=of(context);
    // Large pointers have at most 384 pixels a side. Others stay the system pointer.
    if (!pointer->width || !pointer->height || pointer->width>384 || pointer->height>384) return TRUE;
    QImage image(int(pointer->width),int(pointer->height),QImage::Format_ARGB32);
    if (image.isNull() || !freerdp_image_copy_from_pointer_data(image.bits(),PIXEL_FORMAT_BGRA32,UINT32(image.bytesPerLine()),0,0,
            pointer->width,pointer->height,pointer->xorMaskData,pointer->lengthXorMask,pointer->andMaskData,
            pointer->lengthAndMask,pointer->xorBpp,&context->gdi->palette)) return TRUE;
    const QPoint hot(int(std::min(pointer->xPos,pointer->width-1)),int(std::min(pointer->yPos,pointer->height-1)));
    s->cursors.insert(quintptr(pointer),{image,hot});
    return TRUE;
}
void RdpShared::pointerFree(rdpContext *context,rdpPointer *pointer) {of(context)->cursors.remove(quintptr(pointer));}
BOOL RdpShared::pointerSet(rdpContext *context,rdpPointer *pointer) {
    auto *s=of(context);
    const auto shape=s->cursors.value(quintptr(pointer));
    s->post([shape](RdpSession *o){emit o->cursorChanged(shape.first,shape.second,false);});
    return TRUE;
}
BOOL RdpShared::pointerNull(rdpContext *context) {
    of(context)->post([](RdpSession *o){emit o->cursorChanged({},{},true);});
    return TRUE;
}
BOOL RdpShared::pointerDefault(rdpContext *context) {
    of(context)->post([](RdpSession *o){emit o->cursorChanged({},{},false);});
    return TRUE;
}
void RdpShared::channelConnected(void *context,const ChannelConnectedEventArgs *event) {
    auto *client=static_cast<Client *>(context);
    // The common handler starts the graphics pipeline on FreeRDP's drawing surface.
    freerdp_client_OnChannelConnectedEventHandler(context,event);
    if (strcmp(event->name,DISP_DVC_CHANNEL_NAME)==0) {
        client->disp=static_cast<DispClientContext *>(event->pInterface);
        client->disp->custom=client;
        client->disp->DisplayControlCaps=displayCaps;
    } else if (strcmp(event->name,CLIPRDR_SVC_CHANNEL_NAME)==0) {
        client->clip=static_cast<CliprdrClientContext *>(event->pInterface);
        client->clip->custom=client;
        client->clip->MonitorReady=clipboardStarts;
        client->clip->ServerFormatList=clipboardOffered;
        client->clip->ServerFormatDataRequest=clipboardAsked;
        client->clip->ServerFormatDataResponse=clipboardArrived;
    }
}
void RdpShared::channelDisconnected(void *context,const ChannelDisconnectedEventArgs *event) {
    auto *client=static_cast<Client *>(context);
    if (strcmp(event->name,DISP_DVC_CHANNEL_NAME)==0) {
        client->disp=nullptr;
        client->displayReady=FALSE;
    } else if (strcmp(event->name,CLIPRDR_SVC_CHANNEL_NAME)==0) client->clip=nullptr;
    freerdp_client_OnChannelDisconnectedEventHandler(context,event);
}
UINT RdpShared::displayCaps(DispClientContext *disp,UINT32,UINT32,UINT32) {
    auto *client=static_cast<Client *>(disp->custom);
    client->displayReady=TRUE;
    client->shared->post([](RdpSession *o){
        o->displayControl=true;
        emit o->resizeAvailable();
    });
    return CHANNEL_RC_OK;
}
BOOL RdpShared::channelData(freerdp *instance,UINT16 id,const BYTE *data,size_t size,UINT32 flags,size_t total) {
    // How long a text is only shows when it comes, and FreeRDP would collect
    // all of it. Drop what is too long piece by piece instead.
    if (total>size_t(Rdp::maxClipboard)+8 && id==freerdp_channels_get_id_by_name(instance,CLIPRDR_SVC_CHANNEL_NAME)) {
        if (flags&CHANNEL_FLAG_FIRST) of(instance->context)->arrive({},total);
        return TRUE;
    }
    return freerdp_channels_data(instance,id,data,size,flags,total);
}
// An error from any of these would end the whole session, so none returns one.
UINT RdpShared::clipboardStarts(CliprdrClientContext *clip,const CLIPRDR_MONITOR_READY *) {
    CLIPRDR_GENERAL_CAPABILITY_SET general{};
    general.capabilitySetType=CB_CAPSTYPE_GENERAL;
    general.capabilitySetLength=CB_CAPSTYPE_GENERAL_LEN;
    general.version=CB_CAPS_VERSION_2;
    general.generalFlags=CB_USE_LONG_FORMAT_NAMES;
    CLIPRDR_CAPABILITIES able{};
    able.common.msgType=CB_CLIP_CAPS;
    able.cCapabilitiesSets=1;
    able.capabilitySets=reinterpret_cast<CLIPRDR_CAPABILITY_SET *>(&general);
    (void)clip->ClientCapabilities(clip,&able);
    auto *s=static_cast<Client *>(clip->custom)->shared;
    std::lock_guard hold(s->lock);
    s->asked=false;s->reply.reset();
    s->awaited=0;s->outdated=false;s->arrived.clear();
    // The server waits for a first list, even if there is nothing to offer.
    s->offered=true;
    s->postLocked([](RdpSession *o){o->startClipboard();});
    return CHANNEL_RC_OK;
}
UINT RdpShared::clipboardOffered(CliprdrClientContext *clip,const CLIPRDR_FORMAT_LIST *list) {
    CLIPRDR_FORMAT_LIST_RESPONSE seen{};
    seen.common.msgType=CB_FORMAT_LIST_RESPONSE;
    seen.common.msgFlags=CB_RESPONSE_OK;
    (void)clip->ClientFormatListResponse(clip,&seen);
    const bool text=std::any_of(list->formats,list->formats+list->numFormats,
        [](const CLIPRDR_FORMAT &format){return format.formatId==CF_UNICODETEXT;});
    auto *s=static_cast<Client *>(clip->custom)->shared;
    {
        std::lock_guard hold(s->lock);
        s->offered=false;
        if (!text || !s->sharing) return CHANNEL_RC_OK;
        ++s->awaited;s->outdated=false;
    }
    CLIPRDR_FORMAT_DATA_REQUEST request{};
    request.common.msgType=CB_FORMAT_DATA_REQUEST;
    request.requestedFormatId=CF_UNICODETEXT;
    (void)clip->ClientFormatDataRequest(clip,&request);
    return CHANNEL_RC_OK;
}
UINT RdpShared::clipboardAsked(CliprdrClientContext *clip,const CLIPRDR_FORMAT_DATA_REQUEST *request) {
    auto *s=static_cast<Client *>(clip->custom)->shared;
    {
        std::lock_guard hold(s->lock);
        // A server asks again only after an answer. More at once gets a no.
        if (request->requestedFormatId==CF_UNICODETEXT && s->owner && !s->asked) {
            s->asked=true;
            s->postLocked([](RdpSession *o){o->giveClipboard();});
            return CHANNEL_RC_OK;
        }
    }
    give(clip,{});
    return CHANNEL_RC_OK;
}
UINT RdpShared::clipboardArrived(CliprdrClientContext *clip,const CLIPRDR_FORMAT_DATA_RESPONSE *response) {
    const bool ok=response->common.msgFlags&CB_RESPONSE_OK && response->requestedFormatData;
    const auto size=ok?response->common.dataLen:0;
    static_cast<Client *>(clip->custom)->shared->arrive(ok?Rdp::clipboardText(QByteArray::fromRawData(
        reinterpret_cast<const char *>(response->requestedFormatData),size)):QString(),size);
    return CHANNEL_RC_OK;
}
void RdpShared::arrive(const QString &text,size_t size) {
    std::lock_guard hold(lock);
    // Nobody asked for it, or something was copied here since.
    if (!awaited) return;
    --awaited;
    if (outdated || !sharing) return;
    if (text.isEmpty()) {
        if (size>2) qCWarning(lcRemote).noquote()<<QString("Did not take clipboard text of %1 bytes from RDP server %2:%3: it is damaged or over 4 MiB.")
            .arg(size).arg(host).arg(port);
        return;
    }
    const bool waiting=!arrived.isEmpty();
    arrived=text;
    if (!waiting) postLocked([](RdpSession *o){o->placeClipboard();});
}

RdpSession::RdpSession(QObject *parent) : QObject(parent),sharing(!Managed::denied("clipboardSync")) {
    connect(&LocalClipboard::shared(),&LocalClipboard::changed,this,&RdpSession::offerClipboard);
}
RdpSession::~RdpSession() {
    if (!shared) return;
    {
        std::lock_guard hold(shared->lock);
        shared->owner=nullptr;
    }
    close();
}
void RdpSession::open(const QString &host,quint16 port,QSize desktop) {
    if (shared || ended) return;
    target=host;targetPort=port;
    shared=std::make_shared<RdpShared>();
    shared->owner=this;
    shared->host=host;
    shared->port=port;
    desktop=desktop.expandedTo(QSize(200,200)).boundedTo(QSize(maxSide,maxSide));
    shared->desktop=QSize(desktop.width()&~1,desktop.height());
    shared->clipboard=!Managed::denied("clipboardSync");
    shared->sharing=sharing;
    // The keyboard layout only matters before Windows knows the account,
    // as on its sign-in screen. Afterwards the account's own layout applies.
    if (const auto *method=QGuiApplication::inputMethod()) {
        const auto locale=method->locale().name().toUtf8();
        const auto layout=freerdp_detect_keyboard_layout_from_locale(locale.constData());
        if (layout>0) shared->layout=quint32(layout);
    }
    shared->wake=CreateEvent(nullptr,TRUE,FALSE,nullptr);
    if (!shared->wake) {
        // WinPR reports Windows error codes on every system.
        qCWarning(lcRemote).noquote()<<QString("Could not create the wake event for RDP server %1:%2, error %3.").arg(host).arg(port)
            .arg(GetLastError());
        return finish(tr("Cannot prepare the connection."),false);
    }
    RdpShared::start(shared);
}
void RdpSession::close() {
    if (!shared) {
        if (!ended) finish({},false);
        return;
    }
    {
        std::lock_guard hold(shared->lock);
        shared->closing=true;
        shared->asking=RdpShared::Ask::None;
        if (shared->wake) (void)SetEvent(shared->wake);
    }
    shared->answered.notify_all();
    std::lock_guard hold(shared->contextLock);
    if (shared->context) (void)freerdp_abort_connect_context(shared->context);
}
void RdpSession::finish(const QString &reason,bool changed) {
    if (ended) return;
    ended=true;connected=false;displayControl=false;clipboardReady=false;
    LocalClipboard::shared().unwatch(this);
    emit closed(reason,changed);
}
void RdpSession::present() {
    QRegion area;
    bool grew=false;
    {
        std::lock_guard hold(shared->lock);
        shared->posted=false;
        if (screen.size()!=shared->front.size()) {
            screen=shared->front.copy();
            grew=true;
        } else {
            for (const QRect &rect:shared->dirty) {
                for (int y=rect.top();y<=rect.bottom();++y)
                    memcpy(screen.scanLine(y)+rect.x()*4,shared->front.constScanLine(y)+rect.x()*4,size_t(rect.width())*4);
            }
        }
        area=grew?QRegion(screen.rect()):shared->dirty;
        shared->dirty={};
    }
    if (grew && connected) emit resized(screen.size());
    for (const QRect &rect:area) emit updated(rect);
}
void RdpSession::certificateOffered(const QString &host,quint16 port,const Rdp::Certificate &offered) {
    const auto known=Rdp::pinned(host,port);
    switch (Rdp::check(known,offered.sha256)) {
    case Rdp::Trust::Pinned: return shared->answer(RdpShared::Ask::Trust,true);
    case Rdp::Trust::Unreadable:
        {
            std::lock_guard hold(shared->lock);
            shared->refusal=tr("The computer sent a certificate that FluxDesk cannot read.");
        }
        return shared->answer(RdpShared::Ask::Trust,false);
    case Rdp::Trust::Changed:
        {
            std::lock_guard hold(shared->lock);
            shared->changed=true;
            shared->refusal=tr("The certificate of %1:%2 changed since you trusted it, so FluxDesk did not connect. "
                "Someone may be intercepting the connection.\n\nTrusted: %3\nOffered: %4\n\n"
                "If the computer's administrator replaced the certificate, compare the offered fingerprint at the computer, "
                "then choose Forget certificate and connect again.").arg(host).arg(port)
                .arg(known.size()==32?Rdp::pretty(known):tr("unreadable entry"),Rdp::pretty(offered.sha256));
        }
        return shared->answer(RdpShared::Ask::Trust,false);
    case Rdp::Trust::New:
        pendingHost=host;pendingPort=port;pendingPin=offered.sha256;
        emit needsTrust(host,port,Rdp::pretty(offered.sha256),Rdp::pretty(offered.sha1),offered.subject,offered.issuer,
                        offered.from,offered.until);
        return;
    }
}
void RdpSession::trust(bool accept) {
    if (!shared || pendingPin.isEmpty()) return;
    if (accept) {
        Rdp::pin(pendingHost,pendingPort,pendingPin);
        qCInfo(lcRemote).noquote()<<QString("Pinned the certificate of RDP server %1:%2 at the user's request, SHA-256 %3.")
            .arg(pendingHost).arg(pendingPort).arg(Rdp::pretty(pendingPin));
    } else {
        std::lock_guard hold(shared->lock);
        shared->refusal=tr("You did not trust the computer's certificate, so FluxDesk did not connect.");
    }
    pendingPin.clear();
    shared->answer(RdpShared::Ask::Trust,accept);
}
void RdpSession::authenticate(const QString &user,const QString &domain,const QString &password) {
    if (!shared) return;
    {
        std::lock_guard hold(shared->lock);
        if (shared->asking!=RdpShared::Ask::Credentials) return;
        shared->user=user.toStdString();
        shared->domain=domain.toStdString();
        shared->password=password.toStdString();
    }
    shared->answer(RdpShared::Ask::Credentials,true);
}
void RdpSession::cancelSignIn() {if (shared) shared->answer(RdpShared::Ask::Credentials,false);}
void RdpSession::queue(int kind,quint32 code,int x,int y,bool flag) {
    if (!shared || !connected) return;
    std::lock_guard hold(shared->lock);
    auto &inputs=shared->inputs;
    // Only the newest position of a run of moves matters.
    if (kind==RdpShared::Mouse && code==PTR_FLAGS_MOVE && !inputs.empty() && inputs.back().kind==RdpShared::Mouse &&
        inputs.back().code==PTR_FLAGS_MOVE) {
        inputs.back().x=x;inputs.back().y=y;
    } else if (inputs.size()<4096 || kind==RdpShared::Offer) inputs.push_back({kind,code,x,y,flag});
    (void)SetEvent(shared->wake);
}
void RdpSession::key(quint32 scancode,bool down,bool repeat) {
    // The key may paste what was copied a moment ago, so that goes first.
    if (down && !repeat) renewClipboard();
    if (scancode) queue(RdpShared::Key,scancode,repeat?1:0,0,down);
}
void RdpSession::text(const QString &characters) {
    for (const QChar c:characters.left(256)) {
        queue(RdpShared::Unicode,c.unicode(),0,0,true);
        queue(RdpShared::Unicode,c.unicode(),0,0,false);
    }
}
void RdpSession::pointer(QPoint at,int now) {
    if (!connected || screen.isNull()) return;
    at=QPoint(std::clamp(at.x(),0,screen.width()-1),std::clamp(at.y(),0,screen.height()-1));
    const int changed=buttons^now;
    if (changed) renewClipboard(); // A menu can paste too.
    if (!changed && at!=last) queue(RdpShared::Mouse,PTR_FLAGS_MOVE,at.x(),at.y());
    const struct {int bit;quint32 flag;bool extended;} keys[]={
        {Left,PTR_FLAGS_BUTTON1,false},{Right,PTR_FLAGS_BUTTON2,false},{Middle,PTR_FLAGS_BUTTON3,false},
        {Back,PTR_XFLAGS_BUTTON1,true},{Forward,PTR_XFLAGS_BUTTON2,true}};
    for (const auto &button:keys) {
        if (!(changed&button.bit)) continue;
        const quint32 down=now&button.bit?(button.extended?PTR_XFLAGS_DOWN:PTR_FLAGS_DOWN):0;
        queue(button.extended?RdpShared::ExtendedMouse:RdpShared::Mouse,button.flag|down,at.x(),at.y());
    }
    buttons=now;last=at;
}
void RdpSession::wheel(QPoint at,int vertical,int horizontal) {
    if (!connected || screen.isNull()) return;
    at=QPoint(std::clamp(at.x(),0,screen.width()-1),std::clamp(at.y(),0,screen.height()-1));
    // An event carries at most 255 units, so larger turns go one notch at a time.
    const auto send=[&](int amount,quint32 axis){
        for (amount=std::clamp(amount,-1200,1200);amount;) {
            const int step=std::clamp(amount,-120,120);
            queue(RdpShared::Mouse,axis|(quint32(step)&WheelRotationMask),at.x(),at.y());
            amount-=step;
        }
    };
    send(vertical,PTR_FLAGS_WHEEL);
    // Qt counts a turn to the left as positive, RDP a turn to the right.
    send(-horizontal,PTR_FLAGS_HWHEEL);
    last=at;
}
void RdpSession::ctrlAltDel() {
    for (quint32 code:{0x1du,0x38u,Rdp::Extended|0x53u}) key(code,true);
    for (quint32 code:{Rdp::Extended|0x53u,0x38u,0x1du}) key(code,false);
}
void RdpSession::setPaused(bool paused) {queue(RdpShared::Suppress,0,0,0,paused);}
void RdpSession::requestSize(QSize size) {
    if (displayControl && size.isValid()) queue(RdpShared::Size,0,size.width(),size.height());
}
void RdpSession::setClipboardSharing(bool on) {
    on=on && !Managed::denied("clipboardSync");
    if (sharing==on) return;
    sharing=on;
    if (!shared) return;
    {
        std::lock_guard hold(shared->lock);
        shared->sharing=on;
    }
    if (on && clipboardReady) LocalClipboard::shared().watch(this);
    else LocalClipboard::shared().unwatch(this);
    offerClipboard();
}
// Text that someone at this computer copied. Never a password or an invitation.
QString RdpSession::copied() const {
    const auto *data=sharing?QGuiApplication::clipboard()->mimeData():nullptr;
    // A picture alone would be decoded only to be refused.
    if (!data || (!data->hasText() && !data->hasUrls())) return {};
    ClipboardContents::Kept why;
    // What another session brought goes on once someone uses this one.
    return ClipboardContents::take(data,false,LocalClipboard::shared().author()!=this,false,why).text.text;
}
void RdpSession::renewClipboard() {
    if (!clipboardReady || !sharing) return;
    auto &clipboard=LocalClipboard::shared();
    if (clipboard.revision()!=offeredAt && clipboard.author()!=this) offerClipboard();
}
void RdpSession::startClipboard() {
    if (ended) return;
    clipboardReady=true;
    if (sharing) LocalClipboard::shared().watch(this);
    offerClipboard();
}
// Only tells that there is text. The computer asks for it when someone pastes.
void RdpSession::offerClipboard() {
    if (!clipboardReady) return;
    offeredAt=LocalClipboard::shared().revision();
    const bool text=!copied().isEmpty();
    {
        // This is newer than any text still on its way here.
        std::lock_guard hold(shared->lock);
        shared->outdated=true;
        shared->arrived.clear();
    }
    queue(RdpShared::Offer,0,0,0,text);
}
void RdpSession::giveClipboard() {
    const auto text=copied();
    auto data=text.isEmpty()?QByteArray():Rdp::clipboardData(text);
    std::lock_guard hold(shared->lock);
    if (!shared->asked) return;
    shared->reply=std::move(data);
    (void)SetEvent(shared->wake);
}
void RdpSession::placeClipboard() {
    // If something was copied here meanwhile, this notices and drops the text.
    LocalClipboard::shared().look();
    QString text;
    {
        std::lock_guard hold(shared->lock);
        text.swap(shared->arrived);
    }
    if (!text.isEmpty()) LocalClipboard::shared().place(ClipboardText{text,{}}.mime(),this);
}

class RdpView final : public QWidget {
public:
    RdpView(RdpSession *session,QWidget *parent) : QWidget(parent),link(session) {
        setFocusPolicy(Qt::StrongFocus);setMouseTracking(true);
        setAttribute(Qt::WA_OpaquePaintEvent);
        setAccessibleName(tr("Remote screen"));
    }
    bool fit=true,viewOnly=false;
    // Where the remote screen appears in this widget.
    QRectF target() const {
        const auto &image=link->framebuffer();
        if (image.isNull()) return {};
        if (!fit) return QRectF(QPointF(0,0),QSizeF(image.size()));
        const auto scaled=QSizeF(image.size()).scaled(QSizeF(size()),Qt::KeepAspectRatio);
        return QRectF(QPointF((width()-scaled.width())/2,(height()-scaled.height())/2),scaled);
    }
    QPoint remote(QPointF at) const {
        const auto box=target();
        const auto &image=link->framebuffer();
        if (box.isEmpty()) return {};
        return QPoint(int((at.x()-box.x())*image.width()/box.width()),int((at.y()-box.y())*image.height()/box.height()));
    }
    void changed(QRect area) {
        const auto box=target();
        const auto &image=link->framebuffer();
        if (box.isEmpty() || image.isNull()) return update();
        const double sx=box.width()/image.width(),sy=box.height()/image.height();
        update(QRectF(box.x()+area.x()*sx,box.y()+area.y()*sy,area.width()*sx,area.height()*sy).toAlignedRect().adjusted(-1,-1,1,1));
    }
    void shape(const QImage &image,QPoint hot,bool hidden) {
        pointerImage=image;pointerHot=hot;pointerHidden=hidden;shaped=true;
        showPointer();
    }
    void showPointer() {
        if (viewOnly || !link->live() || !shaped || (pointerImage.isNull() && !pointerHidden)) return setCursor(Qt::ArrowCursor);
        if (pointerHidden) return setCursor(Qt::BlankCursor);
        const auto box=target();
        const double scale=std::clamp(box.isEmpty()?1.0:box.width()/link->framebuffer().width(),0.25,4.0);
        const auto image=pointerImage.scaled(std::max(1,int(pointerImage.width()*scale)),std::max(1,int(pointerImage.height()*scale)),
                                             Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
        setCursor(QCursor(QPixmap::fromImage(image),int(pointerHot.x()*scale),int(pointerHot.y()*scale)));
    }
    void releaseAll() {
        for (const auto code:std::as_const(held)) link->key(code,false);
        held.clear();
        if (buttons) {buttons=0;link->pointer(last,0);}
    }
protected:
    void paintEvent(QPaintEvent *event) override {
        QPainter p(this);
        p.fillRect(event->rect(),QColor(20,20,20));
        const auto &image=link->framebuffer();
        if (image.isNull()) return;
        const auto box=target();
        if (fit) {
            p.setRenderHint(QPainter::SmoothPixmapTransform,box.width()<image.width());
            p.drawImage(box,image);
        } else p.drawImage(event->rect(),image,event->rect());
    }
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        if (shaped) showPointer();
    }
    bool event(QEvent *event) override {
        if (!viewOnly && event->type()==QEvent::ShortcutOverride) {event->accept();return true;}
        // Tab belongs to the remote computer, not to focus navigation.
        if (!viewOnly && event->type()==QEvent::KeyPress) {
            auto *key=static_cast<QKeyEvent *>(event);
            if (key->key()==Qt::Key_Tab || key->key()==Qt::Key_Backtab) {keyPressEvent(key);return true;}
        }
        return QWidget::event(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (viewOnly) return QWidget::keyPressEvent(event);
        const auto source=event->spontaneous()?Rdp::keys(QGuiApplication::platformName()):Rdp::Keys::None;
        const auto id=identity(event,source);
        // A held key keeps its scancode, even if a modifier changed meanwhile.
        auto code=held.value(id);
        if (!code) code=Rdp::scancode(source,event->nativeScanCode(),event->nativeVirtualKey(),event->key(),event->modifiers());
        if (!code) {
            // No key position, so send what it typed.
            if (!event->text().isEmpty() && event->text().front().isPrint()) link->text(event->text());
            return;
        }
        held.insert(id,code);
        link->key(code,true,event->isAutoRepeat());
    }
    void keyReleaseEvent(QKeyEvent *event) override {
        if (viewOnly) return QWidget::keyReleaseEvent(event);
        if (event->isAutoRepeat()) return;
        const auto source=event->spontaneous()?Rdp::keys(QGuiApplication::platformName()):Rdp::Keys::None;
        if (const auto code=held.take(identity(event,source))) link->key(code,false);
    }
    void focusOutEvent(QFocusEvent *event) override {
        releaseAll();
        QWidget::focusOutEvent(event);
    }
    void mousePressEvent(QMouseEvent *event) override {mouse(event,true);}
    void mouseReleaseEvent(QMouseEvent *event) override {mouse(event,false);}
    void mouseMoveEvent(QMouseEvent *event) override {
        if (viewOnly) return;
        last=remote(event->position());
        link->pointer(last,buttons);
    }
    void wheelEvent(QWheelEvent *event) override {
        // Watching only, so let the surrounding area scroll instead.
        if (viewOnly) return event->ignore();
        last=remote(event->position());
        link->wheel(last,event->angleDelta().y(),event->angleDelta().x());
        event->accept();
    }
private:
    static quint64 identity(QKeyEvent *event,Rdp::Keys source) {
        if (source==Rdp::Keys::Mac) return (quint64(2)<<40)|event->nativeVirtualKey();
        return event->nativeScanCode()?(quint64(1)<<40)|event->nativeScanCode():quint64(quint32(event->key()));
    }
    void mouse(QMouseEvent *event,bool down) {
        if (viewOnly) return;
        const auto button=event->button();
        const int bit=button==Qt::LeftButton?RdpSession::Left:button==Qt::RightButton?RdpSession::Right:
                      button==Qt::MiddleButton?RdpSession::Middle:button==Qt::BackButton?RdpSession::Back:
                      button==Qt::ForwardButton?RdpSession::Forward:0;
        if (!bit) return;
        if (down) setFocus(Qt::MouseFocusReason);
        buttons=down?buttons|bit:buttons&~bit;
        last=remote(event->position());
        link->pointer(last,buttons);
    }
    RdpSession *link;
    QHash<quint64,quint32> held;
    QImage pointerImage;
    QPoint pointerHot,last;
    int buttons=0;
    bool shaped=false,pointerHidden=false;
};

RdpWindow::RdpWindow(const QString &hostName,quint16 portNumber,QWidget *parent) : QWidget(parent,Qt::Window),host(hostName),port(portNumber) {
    setWindowTitle(tr("RDP · %1").arg(host));setObjectName("rdp");
    if (auto *where=QGuiApplication::primaryScreen()) resize(QSize(1120,740).boundedTo(where->availableSize()*9/10));
    link=new RdpSession(this);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(12,10,12,10);v->setSpacing(8);
    auto *top=new QHBoxLayout;v->addLayout(top);
    heading=new QLabel(host);heading->setObjectName("heading");heading->setTextFormat(Qt::PlainText);top->addWidget(heading,1);
    watch=new QCheckBox(tr("View only"));top->addWidget(watch);
    clip=new QCheckBox(tr("Share clipboard"));top->addWidget(clip);
    clip->setToolTip(tr("Copied text goes to the other clipboard while this is on."));
    clip->setChecked(link->clipboardSharing());
    // A settings profile of this computer can turn clipboard sharing off.
    if (Managed::denied("clipboardSync")) {clip->setEnabled(false);clip->setToolTip(tr("Set by your workspace."));}
    scale=new QPushButton(tr("Actual size"));top->addWidget(scale);
    scale->setToolTip(tr("In Fit to window the remote desktop follows the window size when the computer allows it."));
    keys=new QPushButton(tr("Ctrl+Alt+Del"));top->addWidget(keys);
    forget=new QPushButton(tr("Forget certificate"));top->addWidget(forget);forget->hide();
    leave=new QPushButton(tr("Disconnect"));top->addWidget(leave);
    // Keyboard focus stays on the remote screen.
    for (QWidget *w:{static_cast<QWidget *>(watch),static_cast<QWidget *>(clip),static_cast<QWidget *>(scale),
                     static_cast<QWidget *>(keys),static_cast<QWidget *>(forget),static_cast<QWidget *>(leave)}) w->setFocusPolicy(Qt::NoFocus);
    keys->setEnabled(false);
    area=new QScrollArea;area->setFrameShape(QFrame::NoFrame);area->setAlignment(Qt::AlignCenter);
    display=new RdpView(link,area);
    area->setWidget(display);area->setWidgetResizable(true);
    v->addWidget(area,1);
    status=new QLabel(tr("Connecting to %1…").arg(host));status->setObjectName("note");status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *foot=new QHBoxLayout;v->addLayout(foot);foot->addWidget(status,1);foot->addWidget(parts::label(brand::madeBy(),"maker"));
    // Asking for a new size on every step of a drag would make Windows redraw
    // the desktop each time.
    settle.setSingleShot(true);settle.setInterval(400);
    connect(&settle,&QTimer::timeout,this,[this]{
        if (fit && link->resizable() && link->live() && !watch->isChecked()) link->requestSize(wanted());
    });
    connect(link,&RdpSession::needsCredentials,this,&RdpWindow::credentials);
    connect(link,&RdpSession::needsTrust,this,&RdpWindow::certificate);
    connect(link,&RdpSession::ready,this,[this](QSize size,QString security){
        status->setText(tr("Connected · %1 × %2 · %3").arg(size.width()).arg(size.height()).arg(security));
        keys->setEnabled(!watch->isChecked());
        layoutView();
        display->setFocus();
    });
    connect(link,&RdpSession::resized,this,[this](QSize size){
        status->setText(tr("Connected · %1 × %2").arg(size.width()).arg(size.height()));
        layoutView();
    });
    connect(link,&RdpSession::updated,display,[this](QRect changed){display->changed(changed);});
    connect(link,&RdpSession::cursorChanged,display,[this](QImage image,QPoint hot,bool hidden){display->shape(image,hot,hidden);});
    connect(link,&RdpSession::resizeAvailable,this,[this]{if (fit) settle.start();});
    connect(link,&RdpSession::bell,this,[]{QApplication::beep();});
    connect(link,&RdpSession::closed,this,[this](QString why,bool changed){
        ended=true;
        status->setText(why.isEmpty()?tr("Disconnected."):why);
        for (QWidget *w:{static_cast<QWidget *>(keys),static_cast<QWidget *>(watch),static_cast<QWidget *>(clip)}) w->setEnabled(false);
        forget->setVisible(changed);
        leave->setText(tr("Close"));
        display->viewOnly=true;
        display->showPointer();
    });
    connect(watch,&QCheckBox::toggled,this,&RdpWindow::setViewOnly);
    connect(clip,&QCheckBox::toggled,link,&RdpSession::setClipboardSharing);
    connect(scale,&QPushButton::clicked,this,[this]{setFit(!fit);});
    connect(keys,&QPushButton::clicked,link,&RdpSession::ctrlAltDel);
    connect(forget,&QPushButton::clicked,this,[this]{
        if (QMessageBox::question(this,tr("Forget certificate"),
                tr("Forget the trusted certificate of %1:%2? The next connection shows the new fingerprint "
                        "and asks you to check it.").arg(host).arg(port))!=QMessageBox::Yes) return;
        Rdp::forget(host,port);
        forget->hide();
        status->setText(tr("The certificate was forgotten. Open RDP again to check the new one."));
    });
    connect(leave,&QPushButton::clicked,this,[this]{
        if (ended) close();
        else link->close();
    });
    // Connect once the window has its size, which becomes the desktop size.
    QTimer::singleShot(0,this,[this]{
        if (started) return;
        started=true;
        link->open(host,port,wanted());
    });
}
RdpWindow::~RdpWindow() {ui::silenceDialogs(this);}
RdpWindow *RdpWindow::open(const QString &host,quint16 port,QWidget *parent) {
    Q_UNUSED(parent);
    auto *window=new RdpWindow(host,port);
    // It deletes itself, but not under a question that is open, see closeEvent().
    window->show();window->raise();window->activateWindow();
    return window;
}
QWidget *RdpWindow::view() const {return display;}
QSize RdpWindow::wanted() const {
    const auto size=isVisible()?area->viewport()->size():QSize(1280,800);
    return QSize(std::clamp(size.width(),200,RdpSession::maxSide)&~1,std::clamp(size.height(),200,RdpSession::maxSide));
}
void RdpWindow::setViewOnly(bool on) {
    if (watch->isChecked()!=on) {
        const QSignalBlocker block(watch);
        watch->setChecked(on);
    }
    if (on) display->releaseAll();
    display->viewOnly=on;
    keys->setEnabled(!on && link->live());
    display->showPointer();
}
void RdpWindow::setFit(bool on) {
    fit=on;display->fit=on;
    scale->setText(on?tr("Actual size"):tr("Fit to window"));
    layoutView();
    if (on) settle.start();
}
void RdpWindow::layoutView() {
    if (fit) {
        area->setWidgetResizable(true);
        display->setMinimumSize(0,0);display->setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
    } else {
        area->setWidgetResizable(false);
        const auto size=link->framebuffer().size();
        display->setFixedSize(size.isEmpty()?QSize(1,1):size);
    }
    display->update();
    display->showPointer();
}
void RdpWindow::credentials(bool required,const QString &user,const QString &domainName) {
    QDialog dialog(this);dialog.setWindowTitle(tr("Sign in to %1").arg(host));
    auto *form=new QFormLayout(&dialog);
    auto *note=new QLabel(required?tr("Enter a Windows account of this computer. Nothing is saved.")
                                  :tr("Enter a Windows account, or leave the password empty to sign in on the remote screen. Nothing is saved."));
    note->setWordWrap(true);form->addRow(note);
    auto *name=new QLineEdit(account.isEmpty()?user:account);name->setObjectName("account");
    name->setPlaceholderText(tr("name, DOMAIN\\name or name@domain"));form->addRow(tr("Account"),name);
    auto *where=new QLineEdit(domain.isEmpty()?domainName:domain);where->setObjectName("domain");
    where->setPlaceholderText(tr("Optional"));form->addRow(tr("Domain"),where);
    auto *secret=new QLineEdit;secret->setObjectName("password");secret->setEchoMode(QLineEdit::Password);form->addRow(tr("Password"),secret);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);form->addRow(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    const auto complete=[=]{
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!required || (!name->text().trimmed().isEmpty() && !secret->text().isEmpty()));
    };
    connect(name,&QLineEdit::textChanged,&dialog,complete);
    connect(secret,&QLineEdit::textChanged,&dialog,complete);
    complete();
    (name->text().isEmpty()?name:secret)->setFocus();
    const QPointer<QObject> here(this);
    const bool given=dialog.exec()==QDialog::Accepted;
    if (!here) return; // The window went while the question was open.
    if (!given) {
        secret->clear();
        return link->cancelSignIn();
    }
    QString person=name->text().trimmed(),group=where->text().trimmed();
    // DOMAIN\name is common. Windows takes name@domain as it is.
    if (group.isEmpty() && person.contains('\\')) {group=person.section('\\',0,0);person=person.section('\\',1);}
    account=person;domain=group;
    status->setText(tr("Signing in…"));
    link->authenticate(person,group,secret->text());
    secret->clear();
}
void RdpWindow::certificate(const QString &where,quint16 at,const QString &sha256,const QString &sha1,
                            const QString &subject,const QString &issuer,const QDateTime &from,const QDateTime &until) {
    QDialog dialog(this);dialog.setObjectName("rdpCertificate");dialog.setWindowTitle(tr("Check the computer's certificate"));
    auto *v=new QVBoxLayout(&dialog);
    const auto text=[&](const QString &value,bool mono=false){
        auto *label=new QLabel(value);
        // The computer chooses the names in its certificate, so they stay plain text.
        label->setTextFormat(Qt::PlainText);label->setWordWrap(true);label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        if (mono) label->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        v->addWidget(label);
        return label;
    };
    text(tr("FluxDesk has not connected to %1:%2 before. Compare the fingerprint with the one the computer shows "
                 "before you continue. On Windows, certlm.msc lists the thumbprint under Remote Desktop, Certificates. "
                 "FluxDesk remembers this certificate and refuses a different one later.").arg(where).arg(at));
    text(tr("SHA-256 fingerprint"));
    text(sha256,true);
    text(tr("Windows thumbprint (SHA-1)"));
    text(sha1,true);
    const auto now=QDateTime::currentDateTimeUtc();
    text(tr("Issued to: %1\nIssued by: %2\nValid from %3 to %4%5").arg(subject.isEmpty()?QString("unnamed"):subject,
         issuer.isEmpty()?QString("unnamed"):issuer,QLocale().toString(from.toLocalTime(),QLocale::ShortFormat),
         QLocale().toString(until.toLocalTime(),QLocale::ShortFormat),
         until.isValid() && until<now?tr("\nThis certificate has expired."):from.isValid() && from>now?tr("\nThis certificate is not valid yet."):QString()));
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto *go=buttons->addButton(tr("Trust and connect"),QDialogButtonBox::AcceptRole);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    go->setAutoDefault(false);
    v->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    const QPointer<QObject> here(this);
    const bool yes=dialog.exec()==QDialog::Accepted;
    if (here) link->trust(yes);
}
void RdpWindow::changeEvent(QEvent *event) {
    if (event->type()==QEvent::WindowStateChange) link->setPaused(isMinimized());
    QWidget::changeEvent(event);
}
void RdpWindow::showEvent(QShowEvent *event) {
    link->setPaused(isMinimized());
    QWidget::showEvent(event);
}
void RdpWindow::hideEvent(QHideEvent *event) {
    link->setPaused(true);
    QWidget::hideEvent(event);
}
void RdpWindow::closeEvent(QCloseEvent *event) {
    link->close();
    QWidget::closeEvent(event);
    if (event->isAccepted()) ui::discard(this);
}
void RdpWindow::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (fit && link->resizable()) settle.start();
}
}
#endif
