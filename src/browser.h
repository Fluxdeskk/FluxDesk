#pragma once
#include "sharedinput.h"
#include "team.h"
#include <QCryptographicHash>
#include <QDialog>
#include <QElapsedTimer>
#include <QTemporaryFile>
#include <memory>
#include <optional>
class QCheckBox;
class QComboBox;
class QPushButton;
class QLabel;
namespace flux {
class SoundEncoder;
// Besides the picture of one display, the host can let a browser guest use
// the pointer and keyboard, hear this computer and exchange files. Each grant
// is separate, off by default and revocable. The values are the workspace
// policy bits for the same permissions.
enum WebGrant { WebFiles=4, WebControl=32, WebSound=64 };
namespace web {
// AES-256-GCM with the key from the link fragment. The first nonce byte names
// the sender and the associated data names the session, the kind of message
// and its number, so the server cannot reflect, replay or swap messages.
enum Sender : char { Host='H', Guest='G' };
QByteArray seal(QByteArrayView plain,const QByteArray &key,const QByteArray &aad,Sender from=Host);
// Empty unless authentic, from the expected sender and at most `limit` bytes.
QByteArray open(QByteArrayView text,const QByteArray &key,const QByteArray &aad,Sender from,int limit);
QByteArray label(const QString &id,const char *kind,qint64 number,qint64 part=-1);
constexpr int chunk=65536;                // File bytes in one message.
constexpr qint64 maxFile=64LL*1024*1024;
constexpr int maxInput=2048;              // Bytes of one sealed batch of guest input.
constexpr int maxCopied=65536;            // Bytes of copied text. To paste it comes with its key.
}
// Guest pointer and keyboard events, checked before any reaches the shared
// input. Positions are within the shown display, keys come from a fixed
// table and a burst beyond a human pace releases everything.
class GuestInput {
public:
    GuestInput(Link::InputSink sink,Display shown):sink(std::move(sink)),shown(std::move(shown)) {}
    enum Result { Applied, Skipped, Malformed, Throttled };
    // One sealed batch as the server delivers it. The server can drop batches
    // but not replay or reorder them: an old number is skipped, and a gap
    // releases everything first, since a lost batch may have released a key.
    Result receive(const QString &id,const QByteArray &key,qint64 number,const QString &sealed,qint64 ms);
    Result apply(const QByteArray &plain,qint64 ms);
    void release() {sink(shown,{Action::Release});}
    // Gets the text of a paste before the key that pastes it is pressed.
    // `seen` is the last message on copied text that the guest had by then.
    std::function<void(const QString &text,qint64 seen)> paste;
    // KeyboardEvent.code, a key's place on a US layout, to the key the
    // desktop viewer sends for it. Zero for any other key.
    static int key(QStringView code);
    static constexpr int maxEvents=64,burst=240,perSecond=120;
private:
    Link::InputSink sink;
    Display shown;
    double tokens=burst;
    qint64 refilled=-1,last=0;
};
// Copied text goes both ways while a guest may control. The guest hears of what
// someone copies here from then on, never of what was there before.
class GuestClipboard final : public QObject {
public:
    // The first byte of a message, before the text. Ready also says that the
    // guest may paste its own text here.
    enum Kind : char { Ready, Text, Other, TooLong };
    void start();
    void stop();
    bool active() const {return on;}
    void greet();
    // What the guest should hear next, only the latest, or nothing.
    struct News { qint64 number=0; QByteArray plain; };
    News take();
    void paste(const QString &text,qint64 seen);
private:
    void look();
    void copied();
    void tell(Kind kind,const QByteArray &text={});
    bool on=false;
    qint64 number=0,newest=0;
    quint64 revision=0;
    QByteArray waiting;
};
// One file from the guest. It is written to a hidden file in the folder the
// host chose and gets its name only after size and SHA-256 match the offer.
class GuestFile {
public:
    QString begin(const QString &folder,const QString &name,qint64 size,const QByteArray &sha256);
    QString add(const QByteArray &bytes);
    bool active() const {return bool(staging);}
    bool complete() const {return staging && received==total;}
    QString keep(QString &error);
    void cancel() {staging.reset();}
    qint64 size() const {return total;}
    qint64 done() const {return received;}
    // The name to save under, or empty if the guest's name cannot be one.
    static QString portable(const QString &name);
    // A sealed offer once opened: the name, the size the server also saw and
    // the SHA-256. The name is empty when anything is out of bounds.
    struct Offer { QString name; qint64 size=0; QByteArray sha256; };
    static Offer parse(const QByteArray &plain,qint64 size);
private:
    std::unique_ptr<QTemporaryFile> staging;
    QCryptographicHash hash{QCryptographicHash::Sha256};
    QString folder,name;
    QByteArray expected;
    qint64 total=0,received=0;
};
class BrowserShare final : public QDialog {
public:
    // Tests replace the platform input with a recorder.
    BrowserShare(Team *client,QWidget *parent,Link::InputSink output=&inject);
    ~BrowserShare() override;
    static QByteArray seal(QByteArray image,const QByteArray &key,const QString &id,int sequence);
    struct Frame { QImage marked; QByteArray packet; QString error; };
    static Frame prepare(QImage image,const QImage &previous,const QString &watermark,
                         const QByteArray &key,const QString &id,int sequence);
    // System sound for the guest: 48 kHz stereo becomes 16 kHz mono PCM, or
    // Opus packets when this edition has the codec and the guest decodes it.
    static QByteArray soundChunk(const QByteArray &pcm,SoundEncoder *opus=nullptr);
    // The native display behind the shared screen, for input and sound.
    static std::optional<Display> nativeDisplay(QScreen *screen);
private:
    friend struct BrowserTest; // tests/browser.cpp grants without a screen or a dialog of the system.
    struct Tap;
    struct Outgoing { int number=0; QString name; QByteArray bytes; int next=0; bool busy=false; };
    void start();
    void step();
    void publish(const QByteArray &frame={});
    void clearSecret();
    void finish(QString why);
    void grant(int bit,bool on);
    void sendGrants();
    bool place();
    void aim(const Display &target);
    void stop(int bits);
    void relay(const QJsonObject &reply);
    void guestInput(const QJsonArray &messages);
    void pumpClipboard();
    void listen(const QString &codec);
    void pumpSound();
    void offerFile();
    void pumpFile();
    void outgoing(const QJsonObject &state);
    void incoming(const QJsonObject &state);
    void decide(bool accept);
    void answerFile(int number,bool accept);
    void offer(const QString &path);
    void note(const QString &text);
    int pace() const;
    QPointer<Team> team;
    QList<QPointer<QScreen>> displays;
    QPointer<QScreen> screen;
    std::optional<Display> shown;
    QRect placed;
    QComboBox *choice;
    QPushButton *create,*copy,*approve,*sendFile,*acceptFile,*declineFile;
    QCheckBox *control,*sound,*files;
    QLabel *status,*transfer;
    QTimer timer;
    QElapsedTimer pictured;
    QString link,id,code;
    QByteArray key;
    QImage previous;
    int seq=0;
    int wanted=0,granted=0;
    bool live=false,ended=false,granting=false;
    Link::InputSink output;
    std::shared_ptr<SharedInput> shared;
    std::unique_ptr<GuestInput> input;
    int strikes=0;
    GuestClipboard clipboard;
    bool copies=false,clipBusy=false;
    std::shared_ptr<Tap> tap;
    std::shared_ptr<Capture> soundSource;
    std::unique_ptr<Audio> loopback;
    std::unique_ptr<SoundEncoder> encoder;
    QByteArray soundPcm;
    QString codec;
    qint64 soundSeq=0,silent=0;
    bool soundBusy=false;
    Outgoing out;
    GuestFile upload;
    int offered=0,uploadNumber=0,uploadNext=0,lastUpload=0;
    GuestFile::Offer proposal;
    QString folder;
};
}
