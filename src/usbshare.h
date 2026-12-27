#pragma once
// USB devices of the viewer, used on the host. The host's own USB/IP client
// (usbip with vhci-hcd on Linux, usbip-win2 on Windows) attaches each device
// through a port on 127.0.0.1, and FluxDesk carries the standard USB/IP
// messages between that port and the device in the session's tool channel.
// Both people approve each device. Either can take it back at any time.
#include "usbip.h"
#include <QObject>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>

namespace flux {
namespace usb {
// A tool message, with its first byte, may be 32 KiB on every lane of the
// session. Requests and replies are cut into pieces below that.
constexpr int maxMessage=32768;
constexpr int piece=32000;
// Unacknowledged pieces in each direction. The bulk lane holds 48 messages
// and file transfers use up to 24 of them.
constexpr int window=8;
constexpr int maxDevices=8;            // Shared at once in one session.
// Messages of one side in a tenth of a second. The other side ends a session
// that brings more than 65536 in one, and a fast device with small requests
// would get there on a quick network.
constexpr int hurry=4500;
constexpr int maxPending=256;          // Requests the host lets wait for the viewer. More wait in the socket.
constexpr qint64 maxPendingBytes=16<<20;
constexpr int maxServed=512;           // Requests a viewer runs at once for one device.
constexpr qint64 maxServedBytes=32<<20;
constexpr int maxName=96;
// The byte after the tool byte.
enum Message : char { OfferDevice='O', Accept='A', Decline='D', Ready='R', End='E', Urb='U', Credit='K' };
// Why a device left, as the other side is told.
enum class Reason : quint8 { Stopped, Unplugged, Blocked, Broken, Unavailable, Detached, Busy };
// What the viewer says about a device. The host checks the real descriptors
// against it while its system reads them.
struct Offer {
    quint8 id=0;
    usbip::Device device;              // Speed, IDs, classes and configuration. No path or bus ID.
    Category category=Category::Other;
    QVector<std::array<quint8,4>> interfaces; // Each kind of interface: class, subclass, protocol, HID report category.
    QString name;
};
QByteArray encodeOffer(const Offer &offer);
// `message` starts with the id. False when anything in it is out of range.
bool decodeOffer(QByteArrayView message,Offer &out);
// The category of a device from its interfaces, as both sides judge it.
Category categoryOf(const Offer &offer);
// Adds a kind of interface once. A second HID report of the same kind makes it stricter.
void addInterface(Offer &offer,quint8 cls,quint8 subclass,quint8 protocol,Category report);
// Keyboards and mice cross only when FLUXDESK_USB_INPUT=1 on this computer.
bool inputAllowed();
// The user that has the open connection on 127.0.0.1 from port `peer` to port
// `port`, from the text of /proc/net/tcp or /proc/net/tcp6.
std::optional<quint32> tcpOwner(QByteArrayView table,quint16 port,quint16 peer);
}

// A device of this computer that could be lent.
struct UsbCandidate {
    QString key;          // Where it is plugged in, such as "1-2.3". Stable while it stays there.
    usb::Offer offer;     // Its id is chosen when it is offered.
    QString unavailable;  // Why it cannot be lent from here, if it cannot.
};
// A lent device. It runs requests and answers each submit exactly once,
// unless an unlink takes it back first, and answers each unlink.
class UsbDevice : public QObject {
    Q_OBJECT
public:
    // Empty when the device is ready, otherwise why it is not.
    virtual QString open()=0;
    virtual void submit(usbip::Request request)=0;
    virtual void unlink(const usbip::Request &request)=0;
    // Gives the device back to this computer, which may take a while after this
    // returns. Nothing is answered any more.
    virtual void close()=0;
signals:
    void reply(flux::usbip::Reply reply);
    void lost(QString why);
};
class UsbSource {
public:
    virtual ~UsbSource()=default;
    // May take a while. Runs on a worker thread.
    virtual QVector<UsbCandidate> devices()=0;
    virtual std::unique_ptr<UsbDevice> device(const QString &key)=0;
};
// Where this computer lends devices from: the system's USB/IP service, and
// libusb in builds that have it.
std::shared_ptr<UsbSource> usbSource();
// The USB/IP service of this system on 127.0.0.1: usbipd on Linux after
// "usbip bind", usbipd-win on Windows after "usbipd bind". Its answers are
// checked like those of the other computer.
std::shared_ptr<UsbSource> usbipdSource(quint16 port=3240);

// Raw access to one device, as libusb gives it. Tests use a fake.
class UsbPort {
public:
    enum Type : quint8 { Control, Isochronous, Bulk, Interrupt };
    enum Status : quint8 { Completed, Failed, TimedOut, Cancelled, Stall, Gone, Overflow }; // as libusb's
    // libusb's error codes.
    enum : int { Io=-1, Param=-2, Access=-3, NoDevice=-4, NotFound=-5, Busy=-6, Timeout=-7, TooMuch=-8, Pipe=-9,
                 Interrupted=-10, NoMemory=-11, NotSupported=-12 };
    struct Transfer {
        quint64 id=0;
        Type type=Control;
        quint8 endpoint=0;          // Its address, with 0x80 for IN.
        QByteArray buffer;          // Control: the setup and its data. IN: room for what comes.
        QVector<quint32> packets;   // Isochronous: packet lengths, packed one after another.
        bool zeroPacket=false;
    };
    struct Result {
        Status status=Completed;
        int actual=0;               // Without the setup.
        QByteArray data;            // IN: what came. Isochronous packets as packed in the buffer.
        QVector<std::pair<int,Status>> packets;
    };
    virtual ~UsbPort()=default;
    // A whole device (1) or configuration (2) descriptor.
    virtual QByteArray descriptor(quint8 type,quint8 index)=0;
    virtual int configuration()=0; // The active value, 0 when unconfigured, or an error.
    virtual bool driverActive(int interface)=0;
    virtual bool canDetach()=0;
    virtual int detach(int interface)=0;
    virtual int attach(int interface)=0;
    virtual int claim(int interface)=0;
    virtual int release(int interface)=0;
    virtual int setConfiguration(int value)=0;
    virtual int setAlternate(int interface,int alternate)=0;
    virtual int clearHalt(quint8 endpoint)=0;
    virtual int reset()=0;
    // `done` runs exactly once, on any thread, unless submit fails.
    virtual int submit(Transfer transfer,std::function<void(Result)> done)=0;
    virtual void cancel(quint64 id)=0;
    // Cancels every transfer and returns once each one has ended.
    virtual void stop()=0;
};
// FluxDesk's own minimal USB/IP server. It runs requests on a UsbPort and
// gives the device back to its drivers when it closes.
class UsbServer final : public UsbDevice {
    Q_OBJECT
public:
    explicit UsbServer(std::unique_ptr<UsbPort> port);
    ~UsbServer() override;
    QString open() override;
    void submit(usbip::Request request) override;
    void unlink(const usbip::Request &request) override;
    void close() override;
private:
    struct State;
    std::unique_ptr<State> s;
};

// The USB part of one session, on either side. Messages are session tools
// of the kind Usb, here without that first byte.
class UsbShare final : public QObject {
    Q_OBJECT
public:
    enum class Stage { Offered, Opening, Ready, Attached };
    struct Item {
        int id=0;
        QString name,key,busid;
        usb::Category category=usb::Category::Other;
        Stage stage=Stage::Offered;
        quint16 port=0;
    };
    explicit UsbShare(bool host,QObject *parent=nullptr);
    ~UsbShare() override;
    void receive(const QByteArray &message);
    // The session or its tools ended. Every device goes back, and nothing more is sent.
    void close();
    // Viewer: offer a device. Empty, or why it cannot be offered.
    void setSource(std::shared_ptr<UsbSource> source);
    std::shared_ptr<UsbSource> source() const;
    QString offer(const UsbCandidate &candidate);
    // Host: the person here decides about an offer.
    void accept(int id);
    void decline(int id);
    // Host: run this system's attach command. False if its tool is missing.
    bool attach(int id);
    // Host: the user of the client's end of a connection to an attach port. Only
    // root and this user may import. Linux reads /proc/net, other systems check
    // nobody unless this is set. Tests set their own.
    using Owner=std::function<std::optional<quint32>(quint16 port,quint16 peer)>;
    void setOwner(Owner owner);
    // Either side: take a device back.
    void remove(int id);
    QVector<Item> items() const;
    // What attaches a device on this system, or nothing where FluxDesk knows no USB/IP client.
    static QString attachCommand(quint16 port,const QString &busid);
    static QString attachTool();
    static bool canAttach();
signals:
    void send(QByteArray message);
    void offered(int id);
    void changed();
    void notice(QString message);
private:
    struct State;
    std::unique_ptr<State> s;
};

// The USB devices page of the session tools.
class UsbPanel final : public QWidget {
    Q_OBJECT
public:
    explicit UsbPanel(bool host,QWidget *parent=nullptr);
    ~UsbPanel() override;
    UsbShare *share() const {return usb;}
    void receive(const QByteArray &message);
signals:
    void send(QByteArray message);
    void notice(QString message);
private:
    void showEvent(QShowEvent *event) override;
    void render();
    void refresh();
    void ask(int id);
    void lend(const UsbCandidate &candidate);
    UsbShare *usb;
    bool hosting;
    struct View;
    std::unique_ptr<View> view;
};
}
