#pragma once
#include <QByteArray>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QSslError>
#include <QTimer>
#include <QWidget>
#include <memory>

class QCheckBox;
class QLabel;
class QPushButton;
class QScrollArea;
class QSslSocket;

namespace flux {
// A viewer for computers that offer VNC (RFB 3.3 to 3.8, RFC 6143). The server
// is not trusted: every size, count and rectangle is checked before use, and
// anything out of bounds ends the session. VeNCrypt (TLS) and TigerVNC's
// RSA-AES encrypt the session when the server offers them.
class VncSession final : public QObject {
    Q_OBJECT
public:
    static constexpr int maxSide=16384;
    // 8K, or four 4K screens side by side: 128 MiB at four bytes a pixel.
    static constexpr qint64 maxArea=32LL*1024*1024;
    static constexpr int maxText=1024*1024;
    static constexpr int maxSubtypes=64;
    // What may arrive while a question waits for the person. Nothing should.
    static constexpr int maxWaiting=64*1024;
    // Pointer buttons. 4 to 7 are the wheel, pressed and released once per step.
    enum Button { Left=1, Middle=2, Right=4, WheelUp=8, WheelDown=16, WheelLeft=32, WheelRight=64 };
    // How a session is protected, weakest first. Encrypted alone does not
    // prove whose computer answers. Verified does, by certificate or by a
    // certificate or key the user trusted.
    enum class Protection { None, Encrypted, Verified };
    explicit VncSession(QObject *parent=nullptr);
    ~VncSession() override;
    void open(const QString &host,quint16 port);
    // Answer needsCredentials(). Apple's and the Plain and RSA-AES sign-ins use the user name.
    void authenticate(const QString &user,const QString &password);
    // The weakest protection to accept, such as what this computer offered
    // before. A server that offers less is refused before any sign-in.
    void setMinimum(Protection least) {minimum=least;}
    // Ask with unencrypted() before signing in without encryption.
    void setConfirmUnencrypted(bool on) {confirmPlain=on;}
    // The SHA-256 fingerprint of the certificate or key the user trusted for
    // this computer. Another one that the system does not vouch for ends the
    // session, and so does a security type that cannot show one.
    void setPinned(const QByteArray &fingerprint) {pin=fingerprint;}
    // Answers unencrypted() and untrusted().
    void allowUnencrypted(bool allow);
    void trust(bool accept);
    void close(const QString &reason={});
    bool live() const;
    Protection protection() const {return reached;}
    // How the session is protected, in a few words.
    QString security() const {return described;}
    // The session ended because the computer presented another identity, or
    // weaker protection, than the one recorded with setPinned() or setMinimum().
    bool identityChanged() const {return changed;}
    QString name() const {return title;}
    const QImage &framebuffer() const {return screen;}
    // No updates are requested while paused. The server keeps what changed.
    void setPaused(bool paused);
    // Text from the server's clipboard is only passed on when this is on.
    void setClipboardSharing(bool on) {sharing=on;}
    // With a local pointer the server sends its shape. Otherwise it draws
    // the pointer into the picture, which is right for watching.
    void setLocalCursor(bool on);
    void setHandshakeLimit(int ms) {handshakeMs=ms;}
    void key(quint32 keysym,bool down);
    void pointer(QPoint at,int buttons);
    void cutText(const QString &text);
    // The server takes text in every script, rather than Latin-1 only.
    bool unicodeClipboard() const {return extended;}
    void ctrlAltDel();
    // The X11 key symbol for a Qt key event, or 0 when there is none.
    static quint32 keysym(int key,const QString &text,Qt::KeyboardModifiers modifiers);
    // Single DES on one block, and the RFB answer to a challenge.
    static quint64 des(quint64 key,quint64 block);
    static QByteArray vncResponse(const QByteArray &challenge,const QByteArray &password);
    // AES-EAX as RSA-AES uses it: the ciphertext followed by a 16-byte tag.
    // open() returns false when the tag does not match.
    static QByteArray eaxSeal(const QByteArray &key,const QByteArray &nonce,const QByteArray &header,const QByteArray &message);
    static bool eaxOpen(const QByteArray &key,const QByteArray &nonce,const QByteArray &header,const QByteArray &sealed,QByteArray &message);
signals:
    void needsCredentials(bool user);
    // The server offers only sign-ins without encryption. Answer with allowUnencrypted().
    void unencrypted();
    // The server's certificate or key is not vouched for by the system and
    // was not trusted before. Answer with trust().
    void untrusted(QByteArray fingerprint,QString details);
    void ready(QSize size,QString name);
    void resized(QSize size);
    void updated(QRect area);
    // A complete update was drawn.
    void refreshed();
    // An empty image hides the pointer.
    void cursorChanged(QImage shape,QPoint hotspot);
    void clipboard(QString text);
    void bell();
    void closed(QString reason);
private:
    enum class Stage { Idle, Version, Types33, Types, Refused, Consent, VeVersion, VeAck, VeTypes, VeStart, Tls, Trust,
                       RsaKey, RsaRandom, RsaHash, RsaSubtype, Challenge, Apple, Credentials, Result, Failed, Init, Live, Closed };
    enum class Ask { Password, Apple, Plain, Rsa };
    struct Rect {
        int x=0,y=0,w=0,h=0;
        qint32 encoding=0;
        bool active=false,started=false;
        int row=0,tile=0;
        quint32 left=0;
        QRgb background=0xff000000u,foreground=0xffffffffu;
    };
    bool step();
    bool choose(const QList<quint32> &offered,int width);
    bool select(quint32 type,int width);
    bool security(quint32 type);
    bool startTls();
    void secured();
    void judge(const QList<QSslError> &errors);
    int verdict() const;
    bool exchange();
    bool receive(const QByteArray &data);
    bool initialise();
    bool message();
    bool extendedCut(const QByteArray &body);
    void sendCut(quint32 flags,const QByteArray &rest={});
    void provideCut();
    bool rectangle();
    bool copy();
    bool rre();
    bool hextile();
    bool zrle();
    bool cursor();
    bool resize(int w,int h);
    int hextileTile(const uchar *p,qsizetype size,int x,int y,int w,int h);
    bool zrleTiles(const uchar *p,qsizetype size);
    void finishRect();
    void finishUpdate();
    bool charge(qint64 pixels);
    void encodings();
    void request(bool incremental);
    void requestLater();
    bool fail(const QString &reason);
    bool refuse(const QString &reason);
    void process();
    void ask(bool user);
    QByteArray apple(const QString &user,const QString &password);
    void send(const QByteArray &data);
    void fill(int x,int y,int w,int h,QRgb color);
    qsizetype available() const {return input.size()-at;}
    const uchar *peek() const {return reinterpret_cast<const uchar *>(input.constData())+at;}
    quint8 u8(qsizetype offset) const {return peek()[offset];}
    quint16 u16(qsizetype offset) const;
    quint32 u32(qsizetype offset) const;
    void consume(qsizetype n) {at+=n;}
    QSslSocket *socket;
    QTimer handshake,pace;
    QElapsedTimer sinceRequest,arriving;
    int handshakeMs=15000;
    Stage stage=Stage::Idle;
    int version=8;
    // The extended clipboard: each side says that it has new text, and sends
    // it when the other asks.
    bool extended=false;
    quint32 unasked=0;     // Bytes of text that it takes without asking.
    QString offered;
    bool quick=true; // The last update was here within a moment.
    bool sharing=false,paused=false,waiting=false,fullNext=false,localCursor=true,busy=false,yielding=false;
    // What the viewer accepts, and how this session turned out.
    Protection minimum=Protection::None,reached=Protection::None;
    bool confirmPlain=false,changed=false,vouched=false;
    QByteArray pin,identity;
    QString described;
    // The chosen security type, and how many bytes announce it once allowed.
    quint32 method=0;
    int announce=0;
    Ask asking=Ask::Password;
    QList<QSslError> doubts;
    QByteArray input,challenge;
    qsizetype at=0;
    QString title;
    QImage screen;
    int rects=0;
    // Pixels the current update drew, and the largest screen it drew on.
    qint64 drawn=0,largest=0;
    Rect current;
    struct Apple {quint16 generator=0;QByteArray prime,key;} dh;
    struct Inflate;
    std::unique_ptr<Inflate> inflater;
    // RSA-AES: the key exchange, then AES-EAX frames in each direction.
    struct Rsa;
    struct Frames;
    std::unique_ptr<Rsa> rsa;
    std::unique_ptr<Frames> sealer,opener;
    QByteArray sealed;
};
class VncView;
class VncWindow final : public QWidget {
    Q_OBJECT
public:
    // Connects at once and asks before a sign-in without encryption, unless
    // the host is this computer, as with an SSH tunnel.
    VncWindow(const QString &host,quint16 port,QWidget *parent=nullptr);
    ~VncWindow() override;
    // The window deletes itself when closed.
    static VncWindow *open(const QString &host,quint16 port,QWidget *parent=nullptr);
    // Loopback addresses, where an SSH tunnel or similar protects the session.
    static bool protectedPath(const QString &host);
    VncSession *session() const {return link;}
    QWidget *view() const;
    void setViewOnly(bool on);
    void setFit(bool on);
protected:
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
private:
    void credentials(bool user);
    void confirmUnencrypted();
    void confirmIdentity(const QByteArray &fingerprint,const QString &details);
    void remember(const QString &field,const QVariant &value);
    // `pasting`: a paste shortcut follows, which takes what was here before too.
    void shareClipboard(bool pasting=false);
    void layoutView();
    VncSession *link;
    VncView *display;
    QScrollArea *area;
    QLabel *heading,*banner,*status;
    QPushButton *scale,*keys,*forget,*leave;
    QCheckBox *watch,*clip;
    QString host,place;
    quint64 agreed=0,before=0; // Revisions of the clipboard here: known there, and at the start.
    bool fit=true,ended=false;
};
}
