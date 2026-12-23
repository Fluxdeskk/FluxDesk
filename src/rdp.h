#pragma once
#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QImage>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <memory>

class QLabel;
class QPushButton;
class QScrollArea;
class QCheckBox;

namespace flux {
// The parts of the built-in RDP client that need no FreeRDP. Every build
// compiles and tests them, so they stay right when the client is off.
namespace Rdp {
// Keys travel as physical positions, so the remote keyboard layout picks the
// character. A scancode is the set 1 make code, plus Extended for E0 keys.
constexpr quint32 Extended=0x100;
// Pause has no make code of its own. RDP sends it as one sequence on press.
constexpr quint32 Pause=0x1000;
// What the native codes of a key event mean, by Qt platform plugin.
enum class Keys { None, Windows, Xkb, Mac };
Keys keys(const QString &platform);
quint32 fromWindows(quint32 scanCode,quint32 virtualKey);
quint32 fromXkb(quint32 keycode);
quint32 fromMac(quint32 virtualKey);
// A US layout, for synthetic events and platforms without native codes.
quint32 fromQt(int key,Qt::KeyboardModifiers modifiers);
// The scancode for a key event, or zero when it has none.
quint32 scancode(Keys source,quint32 nativeScanCode,quint32 nativeVirtualKey,int key,Qt::KeyboardModifiers modifiers);

// Computers present a certificate that is trusted on first use and pinned by
// its SHA-256 fingerprint. A different certificate later is refused.
enum class Trust { New, Pinned, Changed, Unreadable };
Trust check(const QByteArray &pinned,const QByteArray &presented);
struct Certificate {
    QByteArray sha256,sha1;
    QString subject,issuer;
    QDateTime from,until;
    bool valid() const {return sha256.size()==32;}
};
// The first certificate of PEM text, as servers send their chain.
Certificate certificate(const QByteArray &pem);
QString pretty(const QByteArray &digest);
// FluxDesk does not follow a server redirection, as RD Connection Broker farms
// send: FreeRDP would accept the certificate that the first computer names for
// the next one without its pin, and send the password there again. The reason
// names the other computer, which the server chose, on one short line.
QString redirectRefused(const QString &host,quint16 port,const QString &target);
// Pins live in the user's settings, one per host and port.
QString pinKey(const QString &host,quint16 port);
QByteArray pinned(const QString &host,quint16 port);
void pin(const QString &host,quint16 port,const QByteArray &sha256);
void forget(const QString &host,quint16 port);

// Clipboard text travels as little-endian UTF-16 with CR LF line ends and a
// closing NUL. What cannot be used, or is over the 4 MiB that FluxDesk
// exchanges anywhere, comes back empty.
QByteArray clipboardData(const QString &text);
QString clipboardText(const QByteArray &data);
}

#ifdef FLUX_FREERDP
struct RdpShared;
// A Remote Desktop client built on FreeRDP. The connection runs on its own
// thread. Sign-in and new certificates come back as signals and wait for an
// answer. The client accepts TLS and Network Level Authentication only. It
// exchanges copied text, and offers no drives, printers, sound or other
// redirection.
class RdpSession final : public QObject {
    Q_OBJECT
public:
    enum Button { Left=1, Right=2, Middle=4, Back=8, Forward=16 };
    static constexpr int maxSide=8192;
    explicit RdpSession(QObject *parent=nullptr);
    ~RdpSession() override;
    // The desktop size is a wish. The computer can choose another.
    void open(const QString &host,quint16 port,QSize desktop);
    void close();
    bool live() const {return connected;}
    QString host() const {return target;}
    quint16 port() const {return targetPort;}
    const QImage &framebuffer() const {return screen;}
    // Answer needsCredentials(). Nothing is kept after FreeRDP has it.
    void authenticate(const QString &user,const QString &domain,const QString &password);
    void cancelSignIn();
    // Answer needsTrust(). Accepting pins the certificate for this host and port.
    void trust(bool accept);
    void key(quint32 scancode,bool down,bool repeat=false);
    void text(const QString &characters);
    void pointer(QPoint at,int buttons);
    // Wheel steps in eighths of a degree, as Qt reports them.
    void wheel(QPoint at,int vertical,int horizontal);
    void ctrlAltDel();
    // The computer stops sending pictures while paused.
    void setPaused(bool paused);
    // Asks for a new desktop size through the display control channel.
    void requestSize(QSize size);
    bool resizable() const {return displayControl;}
    // Copied text goes both ways by itself while this is on. It is on from the
    // start, unless the workspace turned clipboard sharing off.
    void setClipboardSharing(bool on);
    bool clipboardSharing() const {return sharing;}
signals:
    // Network Level Authentication requires a password. Over plain TLS the
    // computer can show its own sign-in screen instead.
    void needsCredentials(bool required,QString user,QString domain);
    void needsTrust(QString host,quint16 port,QString sha256,QString sha1,QString subject,QString issuer,QDateTime from,QDateTime until);
    void ready(QSize size,QString security);
    void resized(QSize size);
    void updated(QRect area);
    // A null image means the system pointer. Hidden means no pointer at all.
    void cursorChanged(QImage shape,QPoint hotspot,bool hidden);
    void resizeAvailable();
    void bell();
    // certificateChanged reports a refused pin mismatch.
    void closed(QString reason,bool certificateChanged);
private:
    friend struct RdpShared;
    void present();
    void finish(const QString &reason,bool changed);
    void certificateOffered(const QString &host,quint16 port,const Rdp::Certificate &certificate);
    void queue(int type,quint32 code,int x=0,int y=0,bool flag=false);
    QString copied() const;
    void startClipboard();
    void offerClipboard();
    void renewClipboard();
    quint64 offeredAt=0; // The revision of the clipboard here that the computer knows of.
    void giveClipboard();
    void placeClipboard();
    std::shared_ptr<RdpShared> shared;
    QImage screen;
    QString target,pendingHost;
    quint16 targetPort=3389,pendingPort=0;
    QByteArray pendingPin;
    QPoint last;
    int buttons=0;
    bool connected=false,displayControl=false,ended=false,sharing,clipboardReady=false;
};
class RdpView;
class RdpWindow final : public QWidget {
    Q_OBJECT
public:
    // Connects at once. The window deletes itself when closed through open().
    RdpWindow(const QString &host,quint16 port,QWidget *parent=nullptr);
    ~RdpWindow() override;
    static RdpWindow *open(const QString &host,quint16 port,QWidget *parent=nullptr);
    RdpSession *session() const {return link;}
    QWidget *view() const;
    void setViewOnly(bool on);
    void setFit(bool on);
protected:
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    void credentials(bool required,const QString &user,const QString &domain);
    void certificate(const QString &host,quint16 port,const QString &sha256,const QString &sha1,
                     const QString &subject,const QString &issuer,const QDateTime &from,const QDateTime &until);
    void layoutView();
    QSize wanted() const;
    RdpSession *link;
    RdpView *display;
    QScrollArea *area;
    QLabel *heading,*status;
    QPushButton *scale,*keys,*leave,*forget;
    QCheckBox *watch,*clip;
    QTimer settle;
    QString host,account,domain;
    quint16 port;
    bool fit=true,ended=false,started=false;
};
#endif
}
