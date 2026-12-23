#pragma once
// USB/IP as the Linux kernel's usbip tools and usbip-win2 speak it, and the
// descriptor checks that decide which devices may cross a session. Peers are
// not trusted. Every length is checked before it is used, and a message that
// does not fit exactly is refused.
#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QVector>
#include <array>

namespace flux::usbip {
constexpr quint16 version=0x0111;
constexpr int headerSize=48;           // Every request and reply starts with this.
constexpr int recordSize=312;          // One device in OP_REP_DEVLIST and OP_REP_IMPORT.
constexpr int busidSize=32;
constexpr quint32 maxTransfer=4<<20;   // Larger requests are refused.
constexpr quint32 maxPackets=1024;     // Isochronous packets in one request, as in the Linux stub.
constexpr quint32 noPackets=0xffffffff;// The protocol's number of packets for other transfers. Linux sends 0.
constexpr int maxInterfaces=32;
constexpr qsizetype maxMessage=headerSize+maxTransfer+maxPackets*16;
enum : quint32 { CmdSubmit=1, CmdUnlink=2, RetSubmit=3, RetUnlink=4 };
enum : quint16 { ReqDevlist=0x8005, RepDevlist=0x0005, ReqImport=0x8003, RepImport=0x0003 };
// Linux errno values. USB/IP carries them on every platform.
enum Status : qint32 { Ok=0, NoEntry=-2, NoMemory=-12, Busy=-16, NoDevice=-19, Invalid=-22, Stalled=-32, Protocol=-71,
                       Overflow=-75, Unlinked=-104, Shutdown=-108, TimedOut=-110, ShortRead=-121 };
// URB flags that mean the same in every version of the protocol.
constexpr quint32 shortNotOk=0x0001, zeroPacket=0x0040;
enum Speed : quint32 { UnknownSpeed, Low, Full, High, Wireless, Super, SuperPlus };

struct IsoPacket {
    quint32 offset=0,length=0,actual=0;
    qint32 status=0;
    bool operator==(const IsoPacket &) const=default;
};
// CMD_SUBMIT or CMD_UNLINK.
struct Request {
    quint32 command=CmdSubmit,seqnum=0,devid=0,direction=0,ep=0;
    quint32 flags=0,length=0,startFrame=0,packets=0,interval=0;
    std::array<quint8,8> setup{};
    QByteArray data;           // What an OUT transfer sends.
    QVector<IsoPacket> iso;
    quint32 unlink=0;          // The submit that CMD_UNLINK takes back.
    bool in() const {return direction==1;}
    bool isochronous() const {return packets && packets!=noPackets;}
    bool operator==(const Request &) const=default;
};
// RET_SUBMIT or RET_UNLINK.
struct Reply {
    quint32 command=RetSubmit,seqnum=0;
    qint32 status=0;
    quint32 actual=0,startFrame=0,packets=0,errors=0;
    QByteArray data;           // What an IN transfer received, without the gaps between packets.
    QVector<IsoPacket> iso;
    bool operator==(const Reply &) const=default;
};
// A device in OP_REP_DEVLIST or OP_REP_IMPORT.
struct Device {
    QByteArray path,busid;
    quint32 busnum=0,devnum=0,speed=0;
    quint16 vendor=0,product=0,release=0;
    quint8 deviceClass=0,subclass=0,protocol=0,configuration=0,configurations=0,interfaces=0;
    QVector<std::array<quint8,3>> classes; // Only in OP_REP_DEVLIST.
};

QByteArray encode(const Request &request);
QByteArray encode(const Reply &reply);
// The parsers return how many bytes the message at the front takes, 0 when
// more bytes are needed and -1 when the stream cannot be trusted any more.
qsizetype parse(QByteArrayView in,Request &out);
// A reply has no length of its own. It is read with the request it answers.
qsizetype parse(QByteArrayView in,const Request &request,Reply &out);
// The command and sequence number of the message at the front.
bool peek(QByteArrayView in,quint32 &command,quint32 &seqnum);
// The answer to a submit that ended without data, and to an unlink.
Reply failure(const Request &request,qint32 status);
Reply unlinked(quint32 seqnum,qint32 status);

// The exchange before the first request.
QByteArray operation(quint16 code,quint32 status=0);
qsizetype parseOperation(QByteArrayView in,quint16 &code,quint32 &status);
QByteArray importRequest(QByteArrayView busid);
// The bus ID of OP_REQ_IMPORT, after the 8 bytes every operation starts with.
qsizetype parseBusid(QByteArrayView in,QByteArray &busid);
QByteArray record(const Device &device,bool classes);
qsizetype parseRecord(QByteArrayView in,Device &out,bool classes);
}

namespace flux::usb {
enum : quint8 { AudioClass=0x01, CommClass=0x02, HidClass=0x03, ImageClass=0x06, PrinterClass=0x07, StorageClass=0x08,
                HubClass=0x09, SmartCardClass=0x0b, VideoClass=0x0e, WirelessClass=0xe0, MiscClass=0xef, VendorClass=0xff };
// What a device is for, from the strictest of its interfaces.
enum class Category : quint8 { Other, Vendor, Scanner, SmartCard, SecurityKey, Network, Storage, Input, Hub };
enum class Verdict : quint8 { Allow, Warn, Block };
struct Endpoint {
    quint8 address=0,attributes=0;
    quint16 maxPacket=0;
    int type() const {return attributes&3;} // 0 control, 1 isochronous, 2 bulk, 3 interrupt
};
struct Interface {
    quint8 number=0,alternate=0,cls=0,subclass=0,protocol=0;
    quint16 report=0; // Length of the HID report descriptor.
    QVector<Endpoint> endpoints;
};
// Every interface and alternate setting of one configuration.
struct Configuration {
    quint8 value=0,count=0;
    QVector<Interface> interfaces;
};
// Reads what is there of a configuration descriptor, which may be cut short.
// False when a descriptor in it is malformed, which also ends the check.
bool parseConfiguration(QByteArrayView bytes,Configuration &out);
// What the application collections of a HID report descriptor are for.
// Input when it is unreadable.
Category reportCategory(QByteArrayView report);
// `report` matters for HID only, and is Input while the report is unknown.
Category interfaceCategory(quint8 cls,quint8 subclass,quint8 protocol,Category report=Category::Input);
Category strictest(Category a,Category b);
// Keyboards, mice and other input are blocked unless `input` allows them.
Verdict verdict(Category category,bool input=false);
QString describe(Category category);
}
