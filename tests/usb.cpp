// USB devices lent by the viewer and attached on the host. Covers the USB/IP
// codec with hostile input, the class rules, the offer message, FluxDesk's
// own USB/IP server against a fake port, the tunnel between both halves with
// a fake device and a fake USB/IP client, the descriptor checks on the host,
// every way a device can leave, the session tools window, and the real tool
// channel over TLS and QUIC with its size limits. No real device is touched.
// FLUXDESK_USB_REAL=1 only lists the devices of this computer, read-only, and
// on Linux FLUXDESK_USB_REAL=attach lends one to the kernel for real. CTest
// never sets it.
#include "usbshare.h"
#include "collaboration.h"
#include "link.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTcpServer>
#include <QtConcurrentRun>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QSet>
#include <QTabWidget>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <tuple>
#ifdef Q_OS_LINUX
#include <unistd.h>
#endif

using namespace flux;
namespace {
void check(bool ok,const QString &what) {if (!ok) throw std::runtime_error(what.toStdString());}
bool until(const std::function<bool()> &done,int ms=8000) {
    QElapsedTimer t;t.start();
    while (!done() && t.elapsed()<ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents,10);
        // Nothing runs exec() here, so objects left for later are deleted by hand.
        QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QThread::msleep(1);
    }
    return done();
}
void settle(int ms=40) {until([]{return false;},ms);}
QByteArray noise(qsizetype size,quint32 seed) {
    QByteArray b(size,Qt::Uninitialized);
    QRandomGenerator rng(seed);
    for (auto &c:b) c=char(rng.bounded(256));
    return b;
}
QByteArray le16(quint16 v) {return QByteArray(1,char(v&0xff))+char(v>>8);}

// Descriptors of made-up devices.
QByteArray deviceDescriptor(quint16 vendor,quint16 product,quint8 cls=0,quint8 configurations=1) {
    QByteArray d;
    d+=char(18);d+=char(1);d+=le16(0x0200);d+=char(cls);d+=char(0);d+=char(0);d+=char(64);
    d+=le16(vendor);d+=le16(product);d+=le16(0x0100);d+=char(1);d+=char(2);d+=char(0);d+=char(configurations);
    return d;
}
struct Ifc {quint8 number,alternate,cls,sub,protocol;QVector<std::array<quint16,3>> endpoints={};quint16 report=0;};
QByteArray configDescriptor(quint8 value,const QVector<Ifc> &interfaces) {
    QByteArray body;
    QSet<int> numbers;
    for (const auto &i:interfaces) {
        numbers.insert(i.number);
        body+=char(9);body+=char(4);body+=char(i.number);body+=char(i.alternate);body+=char(i.endpoints.size());
        body+=char(i.cls);body+=char(i.sub);body+=char(i.protocol);body+=char(0);
        if (i.cls==usb::HidClass) {body+=char(9);body+=char(0x21);body+=le16(0x0111);body+=char(0);body+=char(1);body+=char(0x22);body+=le16(i.report);}
        for (const auto &e:i.endpoints) {body+=char(7);body+=char(5);body+=char(e[0]);body+=char(e[1]);body+=le16(e[2]);body+=char(e[1]==1?1:e[1]==3?4:0);}
    }
    QByteArray head;
    head+=char(9);head+=char(2);head+=le16(quint16(9+body.size()));head+=char(numbers.size());head+=char(value);head+=char(0);head+=char(0x80);head+=char(50);
    return head+body;
}
// HID report descriptors.
const QByteArray keyboard=QByteArray::fromHex("05010906a101050719e029e71500250175019508810295017508810195067508150025650507190029658100c0");
const QByteArray mouse=QByteArray::fromHex("05010902a1010901a100050919012903150025019503750181029501750581010501093009311581257f750895028106c0c0");
const QByteArray fido=QByteArray::fromHex("06d0f10901a1010920150026ff007508954081020921150026ff00750895409102c0");
const QByteArray vendorReport=QByteArray::fromHex("0600ff0901a10109011500 26ff00 750895408102 c0");
const QByteArray consumer=QByteArray::fromHex("050c0901a1010ae2001500250175019501810295078101c0");
const QByteArray power=QByteArray::fromHex("05840904a1010930150026ff00750895018102c0");

// What a fake device did, readable after its port is gone.
struct Journal {
    std::mutex lock;
    QStringList calls;
    void note(const QString &c) {std::lock_guard g(lock);calls.append(c);}
    QStringList all() {std::lock_guard g(lock);return calls;}
    bool has(const QString &c) {return all().contains(c);}
    // `first` was noted before `second`.
    bool before(const QString &first,const QString &second) {
        const auto list=all();
        const auto a=list.indexOf(first),b=list.lastIndexOf(second);
        return a>=0 && b>a;
    }
};
struct FakeDevice {
    QByteArray device;
    QVector<QByteArray> configurations;
    QHash<int,QByteArray> reports;
    int active=1;
    QSet<int> drivers;      // Interfaces a driver of this computer holds.
    bool detachable=true;
    std::deque<std::pair<UsbPort::Status,QByteArray>> script; // Answers to report reads, before `reports`.
    std::function<void()> taken; // Runs when a driver of this computer gets it back.
};
// A device behind a port, like libusb's: transfers end on another thread.
// Endpoints: 0x02 bulk OUT into a pipe, 0x81 bulk IN out of it, 0x83 an
// interrupt that waits for a touch, 0x84 isochronous IN, 0x86 always stalls.
// The control request 0x77 never ends by itself.
class FakePort final : public UsbPort {
public:
    FakePort(FakeDevice device,std::shared_ptr<Journal> journal):dev(std::move(device)),journal(std::move(journal)) {
        worker=std::thread([this]{run();});
    }
    ~FakePort() override {
        stop();
        {std::lock_guard g(lock);quit=true;}
        wake.notify_all();worker.join();
        journal->note("closed");
    }
    QByteArray descriptor(quint8 type,quint8 index) override {
        return type==1?dev.device:index<dev.configurations.size()?dev.configurations[index]:QByteArray();
    }
    int configuration() override {return dev.active;}
    bool driverActive(int n) override {return dev.drivers.contains(n);}
    bool canDetach() override {return dev.detachable;}
    int detach(int n) override {journal->note(QString("detach %1").arg(n));dev.drivers.remove(n);return 0;}
    int attach(int n) override {if (dev.taken) dev.taken();journal->note(QString("attach %1").arg(n));dev.drivers.insert(n);return 0;}
    int claim(int n) override {journal->note(QString("claim %1").arg(n));return 0;}
    int release(int n) override {journal->note(QString("release %1").arg(n));return 0;}
    int setConfiguration(int value) override {journal->note(QString("configure %1").arg(value));dev.active=value;return 0;}
    int setAlternate(int n,int alternate) override {journal->note(QString("alternate %1 %2").arg(n).arg(alternate));return 0;}
    int clearHalt(quint8 endpoint) override {journal->note(QString("clear %1").arg(endpoint,0,16));return 0;}
    int reset() override {journal->note("reset");return 0;}
    int submit(Transfer t,std::function<void(Result)> done) override {
        Result r;
        if (t.type==Control) {
            const auto *s=reinterpret_cast<const quint8 *>(t.buffer.constData());
            const quint8 type=s[0],request=s[1];
            const quint16 value=s[2]|s[3]<<8,index=s[4]|s[5]<<8,length=s[6]|s[7]<<8;
            QByteArray answer;
            if (type==0x80 && request==6 && value>>8==1) answer=dev.device;
            else if (type==0x80 && request==6 && value>>8==2) answer=dev.configurations.value(value&0xff);
            else if (type==0x80 && request==6 && value>>8==3) answer=text(value&0xff);
            else if (type==0x81 && request==6 && value>>8==0x22 && !dev.script.empty()) {
                std::tie(r.status,answer)=dev.script.front();dev.script.pop_front();
            } else if (type==0x81 && request==6 && value>>8==0x22 && dev.active) answer=dev.reports.value(index);
            else if (type==0x40 && request==1) {echo=t.buffer.mid(8);r.actual=int(echo.size());}
            else if (type==0xc0 && request==1) answer=echo;
            else if (type==0xc0 && request==0x99) r.status=Gone;
            else if (type==0xc0 && request==0x77) {parked.emplace(t.id,std::move(done));return 0;}
            else r.status=Stall;
            if (type&0x80) {r.data=answer.left(length);r.actual=int(r.data.size());}
        } else if (t.endpoint==0x02) {
            pipe+=t.buffer;r.actual=int(t.buffer.size());
            if (waiting) {
                const auto parkedIn=std::exchange(*waiting,{});waiting.reset();
                complete(parkedIn.second,read(int(parkedIn.first.buffer.size())));
            }
        } else if (t.endpoint==0x81) {
            if (pipe.isEmpty()) {waiting=std::pair{std::move(t),std::move(done)};parkedId=waiting->first.id;return 0;}
            r=read(int(t.buffer.size()));
        } else if (t.endpoint==0x83) {
            parked.emplace(t.id,std::move(done));
            return 0;
        } else if (t.endpoint==0x84) {
            qsizetype at=0;
            r.data=t.buffer;
            for (int i=0;i<t.packets.size();++i) {
                const int actual=qMax(0,int(t.packets[i])-8*i);
                for (int k=0;k<actual;++k) r.data[at+k]=char('a'+i);
                r.packets.append({actual,Completed});r.actual+=actual;at+=t.packets[i];
            }
        } else if (t.endpoint==0x86) r.status=Stall;
        else return Param;
        complete(std::move(done),std::move(r));
        return 0;
    }
    void cancel(quint64 id) override {
        journal->note("cancel");
        if (waiting && parkedId==id) {
            auto done=std::move(waiting->second);waiting.reset();
            Result r;r.status=Cancelled;complete(std::move(done),r);
            return;
        }
        const auto it=parked.find(id);
        if (it==parked.end()) return;
        auto done=std::move(it->second);parked.erase(it);
        Result r;r.status=Cancelled;complete(std::move(done),r);
    }
    void stop() override {
        if (stopped) return;
        stopped=true;
        journal->note("stop");
        for (auto &[id,done]:parked) {Result r;r.status=Cancelled;complete(std::move(done),r);}
        parked.clear();
        if (waiting) {Result r;r.status=Cancelled;complete(std::move(waiting->second),r);waiting.reset();}
        std::unique_lock g(lock);
        idle.wait(g,[this]{return jobs.empty() && !running;});
    }
private:
    static QByteArray text(int index) {
        if (!index) return QByteArray::fromHex("04030904");
        const QString word=index==1?"Acme":"Scanner";
        QByteArray b(1,char(2+2*word.size()));b+=char(3);
        for (const auto c:word) b+=le16(c.unicode());
        return b;
    }
    Result read(int length) {
        Result r;r.data=pipe.left(length);r.actual=int(r.data.size());pipe.remove(0,r.actual);
        return r;
    }
    void complete(std::function<void(Result)> done,Result r) {
        {std::lock_guard g(lock);jobs.push_back([done=std::move(done),r=std::move(r)]{done(r);});}
        wake.notify_all();
    }
    void run() {
        std::unique_lock g(lock);
        for (;;) {
            wake.wait(g,[this]{return quit || !jobs.empty();});
            if (jobs.empty()) return;
            auto job=std::move(jobs.front());jobs.pop_front();
            ++running;
            g.unlock();job();g.lock();
            --running;
            idle.notify_all();
        }
    }
    FakeDevice dev;
    std::shared_ptr<Journal> journal;
    QByteArray pipe,echo;
    std::optional<std::pair<Transfer,std::function<void(Result)>>> waiting;
    quint64 parkedId=0;
    std::map<quint64,std::function<void(Result)>> parked;
    bool stopped=false;
    std::mutex lock;
    std::condition_variable wake,idle;
    std::deque<std::function<void()>> jobs;
    int running=0;
    bool quit=false;
    std::thread worker;
};
// The offer a source makes from a device's descriptors.
UsbCandidate candidate(const QString &key,const QString &name,const FakeDevice &d) {
    UsbCandidate c;
    c.key=key;
    auto &o=c.offer;
    o.name=name;
    o.device.vendor=qFromLittleEndian<quint16>(d.device.constData()+8);
    o.device.product=qFromLittleEndian<quint16>(d.device.constData()+10);
    o.device.deviceClass=quint8(d.device[4]);o.device.speed=usbip::High;o.device.configurations=quint8(d.configurations.size());
    for (const auto &bytes:d.configurations) {
        usb::Configuration config;
        usb::parseConfiguration(bytes,config);
        if (config.value==d.active) {o.device.configuration=config.value;o.device.interfaces=config.count;}
        for (const auto &i:config.interfaces) {
            const auto report=i.cls==usb::HidClass?usb::reportCategory(d.reports.value(i.number)):usb::Category::Other;
            const std::array<quint8,4> kind{i.cls,i.subclass,i.protocol,quint8(report)};
            if (!o.interfaces.contains(kind)) o.interfaces.append(kind);
        }
    }
    return c;
}
struct FakeSource final : UsbSource {
    QVector<std::pair<UsbCandidate,FakeDevice>> list;
    std::shared_ptr<Journal> journal=std::make_shared<Journal>();
    QVector<UsbCandidate> devices() override {
        QVector<UsbCandidate> out;
        for (const auto &entry:list) out.append(entry.first);
        return out;
    }
    std::unique_ptr<UsbDevice> device(const QString &key) override {
        for (const auto &[c,d]:list) if (c.key==key) return std::make_unique<UsbServer>(std::make_unique<FakePort>(d,journal));
        return {};
    }
};
// A device that answers every request at once, with all the data asked for.
struct Flood final : UsbDevice {
    std::shared_ptr<int> served;
    explicit Flood(std::shared_ptr<int> served):served(std::move(served)) {}
    QString open() override {return {};}
    void submit(usbip::Request q) override {
        ++*served;
        usbip::Reply r;r.seqnum=q.seqnum;r.packets=q.packets;
        if (q.in()) {r.data=QByteArray(qsizetype(q.length),'x');r.actual=q.length;}
        emit reply(r);
    }
    void unlink(const usbip::Request &q) override {emit reply(usbip::unlinked(q.seqnum,usbip::Ok));}
    void close() override {}
};
struct FloodSource final : UsbSource {
    std::shared_ptr<int> served=std::make_shared<int>(0);
    QVector<UsbCandidate> devices() override {return {};}
    std::unique_ptr<UsbDevice> device(const QString &) override {return std::make_unique<Flood>(served);}
};
// A device like a scanner: vendor interfaces, one of them with an
// isochronous alternate setting, and an interface this computer's driver holds.
FakeDevice scanner() {
    FakeDevice d;
    d.device=deviceDescriptor(0x1234,0x5678);
    d.configurations={configDescriptor(1,{
        {0,0,usb::VendorClass,0,0,{{0x81,2,512},{0x02,2,512},{0x83,3,8},{0x86,2,512}}},
        {1,0,usb::VendorClass,1,0},
        {1,1,usb::VendorClass,1,0,{{0x84,1,192}}}})};
    d.drivers={0};
    return d;
}

// The host's USB/IP client, as the Linux kernel or usbip-win2 would be. It
// remembers what it asked, since answers may come in another order.
struct Client {
    QTcpSocket socket;
    QByteArray in;
    QHash<quint32,usbip::Request> sent;
    QHash<quint32,usbip::Reply> got;
    bool open(quint16 port) {
        socket.connectToHost(QHostAddress::LocalHost,port);
        if (!until([&]{return socket.state()==QAbstractSocket::ConnectedState;})) return false;
        // Like usbip. Otherwise Linux holds a second request back until the first is acknowledged.
        socket.setSocketOption(QAbstractSocket::LowDelayOption,1);
        return true;
    }
    void write(const QByteArray &b) {socket.write(b);socket.flush();}
    void write(const usbip::Request &q) {sent.insert(q.seqnum,q);write(usbip::encode(q));}
    QByteArray take(qsizetype n) {
        until([&]{in+=socket.readAll();return in.size()>=n || socket.state()==QAbstractSocket::UnconnectedState;});
        in+=socket.readAll();
        if (in.size()<n) return {};
        const auto out=in.left(n);in.remove(0,n);
        return out;
    }
    void drain() {
        in+=socket.readAll();
        for (;;) {
            quint32 command=0,seqnum=0;
            if (!usbip::peek(in,command,seqnum)) return;
            const auto it=sent.constFind(seqnum);
            check(it!=sent.cend(),QString("an answer to request %1, which was never sent").arg(seqnum));
            usbip::Reply r;
            const auto n=usbip::parse(in,*it,r);
            check(n>=0,QString("a malformed answer to request %1").arg(seqnum));
            if (!n) return;
            in.remove(0,n);
            check(!got.contains(seqnum) || command==usbip::RetUnlink,QString("request %1 was answered twice").arg(seqnum));
            got.insert(seqnum,r);
        }
    }
    usbip::Reply reply(quint32 seqnum,int ms=8000) {
        until([&]{drain();return got.contains(seqnum) || socket.state()==QAbstractSocket::UnconnectedState;},ms);
        drain();
        check(got.contains(seqnum),QString("no answer to request %1").arg(seqnum));
        return got.take(seqnum);
    }
    usbip::Reply reply(const usbip::Request &q,int ms=8000) {return reply(q.seqnum,ms);}
    bool closed(int ms=8000) {
        return until([&]{drain();return socket.state()==QAbstractSocket::UnconnectedState;},ms);
    }
    // Imports the device. Returns what the host says about it.
    usbip::Device import(const QString &busid) {
        write(usbip::importRequest(busid.toLatin1()));
        quint16 code=0;quint32 status=1;
        check(usbip::parseOperation(take(8),code,status)==8 && code==usbip::RepImport && !status,"the import was refused");
        usbip::Device d;
        check(usbip::parseRecord(take(usbip::recordSize),d,false)==usbip::recordSize,"the import reply is malformed");
        return d;
    }
};
usbip::Request control(quint32 seqnum,quint32 devid,quint8 type,quint8 request,quint16 value,quint16 index,quint16 length,QByteArray data={}) {
    usbip::Request q;
    q.seqnum=seqnum;q.devid=devid;q.direction=(type&0x80)?1:0;q.length=length;
    q.setup={type,request,quint8(value),quint8(value>>8),quint8(index),quint8(index>>8),quint8(length),quint8(length>>8)};
    q.data=std::move(data);
    return q;
}
usbip::Request transfer(quint32 seqnum,quint32 devid,quint8 ep,bool in,quint32 length,QByteArray data={}) {
    usbip::Request q;
    q.seqnum=seqnum;q.devid=devid;q.direction=in;q.ep=ep;q.length=length;q.data=std::move(data);
    return q;
}
usbip::Request unlink(quint32 seqnum,quint32 devid,quint32 target) {
    usbip::Request q;
    q.command=usbip::CmdUnlink;q.seqnum=seqnum;q.devid=devid;q.unlink=target;
    return q;
}

void codec() {
    // Every request and reply survives a round trip.
    auto out=transfer(7,0x10002,2,false,5,"hello");out.flags=usbip::zeroPacket;out.interval=4;
    auto in=control(8,0x10002,0x80,6,0x0100,0,18);
    auto iso=transfer(9,0x10002,4,true,576);iso.packets=3;
    for (quint32 i=0;i<3;++i) iso.iso.append({i*192,192,0,0});
    auto isoOut=transfer(10,0x10002,4,false,64,noise(64,1));isoOut.packets=2;isoOut.iso={{0,32,0,0},{32,32,0,0}};
    for (const auto &q:{out,in,iso,isoOut,unlink(11,0x10002,7)}) {
        const auto bytes=usbip::encode(q);
        usbip::Request back;
        check(usbip::parse(bytes,back)==bytes.size() && back==q,QString("request %1 changed on the way").arg(q.seqnum));
        for (qsizetype cut=0;cut<bytes.size();++cut) check(!usbip::parse(QByteArrayView(bytes).first(cut),back),"a cut request was accepted");
    }
    usbip::Reply r;r.seqnum=9;r.actual=192+184;r.packets=3;r.data=noise(376,2);r.iso={{0,192,192,0},{192,192,184,0},{384,192,0,usbip::Protocol}};r.errors=1;
    auto bytes=usbip::encode(r);
    usbip::Reply back;
    check(usbip::parse(bytes,iso,back)==bytes.size() && back==r,"an isochronous reply changed");
    // The client's own offsets and lengths, a total that adds up, and nothing beyond the request.
    auto bad=r;bad.iso[1].offset=100;
    check(usbip::parse(usbip::encode(bad),iso,back)==-1,"moved isochronous packets were accepted");
    bad=r;bad.iso[2].actual=200;bad.actual+=200;bad.data+=QByteArray(200,'x');
    check(usbip::parse(usbip::encode(bad),iso,back)==-1,"a packet longer than asked was accepted");
    bad=r;bad.actual+=1;
    check(usbip::parse(usbip::encode(bad),iso,back)<=0,"a wrong total was accepted");
    bad=r;bad.packets=4;bad.iso.append({576,0,0,0});
    check(usbip::parse(usbip::encode(bad),iso,back)==-1,"another number of packets was accepted");
    usbip::Reply long_;long_.seqnum=8;long_.actual=19;long_.data=QByteArray(19,'x');
    check(usbip::parse(usbip::encode(long_),in,back)==-1,"more data than asked was accepted");
    long_.seqnum=99;long_.actual=18;long_.data.chop(1);
    check(usbip::parse(usbip::encode(long_),in,back)==-1,"a reply to another request was accepted");
    long_.seqnum=8;long_.packets=0xffffffff;long_.status=7;
    check(usbip::parse(usbip::encode(long_),in,back)>0 && back.packets==in.packets && back.status==usbip::Protocol,
          "a reply was not brought into shape");
    check(usbip::parse(usbip::encode(usbip::unlinked(11,usbip::Unlinked)),unlink(11,0,7),back)==usbip::headerSize &&
          back.status==usbip::Unlinked,"an unlink reply was refused");
    check(usbip::parse(usbip::encode(usbip::unlinked(11,0)),out,back)==-1,"an unlink reply answered a submit");
    // Hostile headers.
    auto header=[](quint32 command,quint32 direction,quint32 ep,quint32 length,quint32 packets){
        QByteArray b(usbip::headerSize,'\0');
        qToBigEndian(command,b.data());qToBigEndian(direction,b.data()+12);qToBigEndian(ep,b.data()+16);
        qToBigEndian(length,b.data()+24);qToBigEndian(packets,b.data()+32);
        return b;
    };
    usbip::Request q;
    check(usbip::parse(header(5,0,0,0,0),q)==-1,"an unknown command was accepted");
    check(usbip::parse(header(1,2,0,0,0),q)==-1,"a third direction was accepted");
    check(usbip::parse(header(1,1,16,0,0),q)==-1,"endpoint 16 was accepted");
    check(usbip::parse(header(1,1,1,usbip::maxTransfer+1,0),q)==-1,"an oversized transfer was accepted");
    check(usbip::parse(header(1,1,1,4096,usbip::maxPackets+1),q)==-1,"too many packets were accepted");
    check(usbip::parse(header(1,1,1,4096,usbip::noPackets),q)==usbip::headerSize && !q.isochronous(),"the protocol's marker for no packets was refused");
    auto overflow=header(1,1,1,4096,1);overflow+=QByteArray::fromHex("ffffff00000002000000000000000000");
    check(usbip::parse(overflow,q)==-1,"a packet past the buffer was accepted");
    auto overlap=header(1,1,1,4096,2);overlap+=QByteArray::fromHex("00000000000010000000000000000000 00000000000010000000000000000000");
    check(usbip::parse(overlap,q)==-1,"packets larger together than the buffer were accepted");
    // The exchange before the first request.
    quint16 code=0;quint32 status=0;
    check(usbip::parseOperation(QByteArray::fromHex("0106800300000000"),code,status)==-1,"another version was accepted");
    QByteArray id;
    check(usbip::parseBusid(QByteArray(32,'a'),id)==-1 && usbip::parseBusid(QByteArray(32,'\0'),id)==-1,"an unterminated or empty bus ID was accepted");
    usbip::Device d;d.busid="1-2";d.path="/x";d.speed=usbip::High;d.classes={{3,0,0}};
    auto record=usbip::record(d,true);
    check(usbip::parseRecord(record,d,true)==record.size() && d.classes.size()==1,"a device record changed");
    record[311]=char(33);
    check(usbip::parseRecord(record,d,true)==-1,"33 interfaces were accepted");
    // Random bytes and damaged messages never crash a parser and never yield more than they hold.
    QRandomGenerator rng(17);
    const QByteArrayList valid{usbip::encode(out),usbip::encode(iso),usbip::encode(isoOut),usbip::encode(r),usbip::encode(unlink(1,2,3))};
    for (int i=0;i<20000;++i) {
        auto b=i%2?noise(rng.bounded(200),quint32(i)):valid[i%valid.size()];
        for (int k=0;k<1+i%4 && !b.isEmpty();++k) b[rng.bounded(int(b.size()))]=char(rng.bounded(256));
        if (i%7==0) b.truncate(rng.bounded(int(b.size())+1));
        usbip::Request any;usbip::Reply reply;
        const auto n=usbip::parse(b,any);
        check(n<=b.size(),"a parser read past its input");
        if (n>0) check(any.data.size()<=qsizetype(any.length) && any.iso.size()<=qsizetype(usbip::maxPackets),"a request holds more than it says");
        const auto m=usbip::parse(b,iso,reply);
        check(m<=b.size() && (m<=0 || reply.data.size()<=576),"a reply holds more than the request");
        usbip::Device dev;
        check(usbip::parseRecord(b,dev,true)<=b.size(),"a record was read past its end");
        usb::Configuration config;usb::parseConfiguration(b,config);
        usb::reportCategory(b);
    }
    qInfo("USB/IP messages and malformed input passed");
}

void policy() {
    using C=usb::Category;
    // Report descriptors.
    check(usb::reportCategory(keyboard)==C::Input && usb::reportCategory(mouse)==C::Input,"a keyboard or mouse passed");
    check(usb::reportCategory(consumer)==C::Input,"media keys passed");
    check(usb::reportCategory(fido)==C::SecurityKey,"a FIDO key was not recognised");
    check(usb::reportCategory(vendorReport)==C::Vendor,"a vendor report was not recognised");
    check(usb::reportCategory(power)==C::Other,"a power device was not recognised");
    check(usb::reportCategory(fido+keyboard)==C::Input,"a keyboard behind a FIDO collection passed");
    check(usb::reportCategory({})==C::Input && usb::reportCategory(fido.left(fido.size()-3))==C::Input,"an unreadable report passed");
    check(usb::reportCategory(QByteArray::fromHex("c0"))==C::Input,"an unbalanced collection passed");
    // A 32-bit usage names its own page. Keyboard usages inside a vendor collection still type.
    check(usb::reportCategory(QByteArray::fromHex("0600ff0901a1010b06000700c0"))==C::Input,"an extended keyboard usage passed");
    check(usb::reportCategory(QByteArray::fromHex("0600ffa4050ba4b4b4b40901a101c0"))==C::Input,"a pop without a push passed");
    check(usb::reportCategory(QByteArray::fromHex("fe0201aabb06d0f10901a101c0"))==C::SecurityKey,"a long item was misread");
    // Interfaces and verdicts.
    check(usb::interfaceCategory(3,1,1,C::SecurityKey)==C::Input && usb::interfaceCategory(3,1,2,C::Vendor)==C::Input,
          "a boot keyboard or mouse passed on its report");
    check(usb::interfaceCategory(3,0,0,C::SecurityKey)==C::SecurityKey,"a FIDO key was blocked");
    check(usb::interfaceCategory(0x0b,0,0)==C::SmartCard && usb::interfaceCategory(0x08,6,0x50)==C::Storage &&
          usb::interfaceCategory(9,0,0)==C::Hub && usb::interfaceCategory(0xff,0,0)==C::Vendor &&
          usb::interfaceCategory(6,1,1)==C::Scanner && usb::interfaceCategory(2,6,0)==C::Network &&
          usb::interfaceCategory(0xe0,1,1)==C::Input && usb::interfaceCategory(0xe0,1,3)==C::Network &&
          usb::interfaceCategory(2,2,0xff)==C::Network && usb::interfaceCategory(2,2,1)==C::Other,"an interface was misjudged");
    using V=usb::Verdict;
    check(usb::verdict(C::Input)==V::Block && usb::verdict(C::Input,true)==V::Warn && usb::verdict(C::Hub,true)==V::Block,
          "keyboards are not blocked by default");
    check(usb::verdict(C::Storage)==V::Warn && usb::verdict(C::Network)==V::Warn,"drives do not ask first");
    for (auto c:{C::SmartCard,C::SecurityKey,C::Scanner,C::Vendor,C::Other}) check(usb::verdict(c)==V::Allow,"an allowed class was refused");
    // Whole devices: a key with an OTP keyboard stays, a key without one goes.
    FakeDevice key;key.device=deviceDescriptor(0x1050,0x0407);
    key.configurations={configDescriptor(1,{{0,0,3,1,1,{{0x81,3,8}},quint16(keyboard.size())},{1,0,3,0,0,{{0x82,3,64}},quint16(fido.size())},{2,0,0x0b,0,0}})};
    key.reports={{0,keyboard},{1,fido}};
    check(usb::categoryOf(candidate("1-1","Key",key).offer)==C::Input,"a security key that types was allowed");
    key.configurations={configDescriptor(1,{{1,0,3,0,0,{{0x82,3,64}},quint16(fido.size())},{2,0,0x0b,0,0}})};
    check(usb::categoryOf(candidate("1-1","Key",key).offer)==C::SecurityKey,"a plain security key was not allowed");
    // Configuration descriptors that hide something.
    usb::Configuration c;
    check(usb::parseConfiguration(configDescriptor(1,{{0,0,3,0,0}}),c) && c.interfaces.size()==1 && !c.interfaces[0].report,"a configuration was misread");
    auto shortInterface=configDescriptor(1,{{0,0,0xff,0,0}});shortInterface[9]=char(8);
    check(!usb::parseConfiguration(shortInterface,c),"a short interface descriptor was accepted");
    auto zero=configDescriptor(1,{{0,0,0xff,0,0}})+QByteArray(2,'\0')+configDescriptor(1,{{1,0,3,1,1}}).mid(9);
    check(!usb::parseConfiguration(zero,c),"a descriptor of length 0 was accepted");
    check(usb::parseConfiguration(configDescriptor(1,{{0,0,0xff,0,0,{{0x81,2,512}}}}).left(22),c) && c.interfaces.size()==1 &&
          c.interfaces[0].endpoints.isEmpty(),"a configuration cut short was misread");
    qInfo("Class rules for keyboards, mice, keys, cards, drives and hubs passed");
}

void offers() {
    usb::Offer o;
    o.id=3;o.device.vendor=0x1050;o.device.product=0x407;o.device.speed=usbip::Full;o.device.configuration=1;o.device.configurations=1;
    o.device.interfaces=2;o.category=usb::Category::SecurityKey;o.interfaces={{3,0,0,quint8(usb::Category::SecurityKey)},{0x0b,0,0,0}};
    o.name="Yubico\u202e YubiKey\n5";
    usb::Offer back;
    const auto bytes=usb::encodeOffer(o);
    check(usb::decodeOffer(bytes,back) && back.id==3 && back.interfaces==o.interfaces && back.name=="Yubico YubiKey 5",
          "an offer changed or kept a hidden character");
    for (qsizetype cut=0;cut<bytes.size();++cut) check(!usb::decodeOffer(QByteArrayView(bytes).first(cut),back),"a cut offer was accepted");
    check(!usb::decodeOffer(bytes+"x",back),"an offer with extra bytes was accepted");
    auto bad=bytes;bad[0]=0;
    check(!usb::decodeOffer(bad,back),"device 0 was accepted");
    bad=bytes;bad[1]=char(9);
    check(!usb::decodeOffer(bad,back),"an unknown speed was accepted");
    bad=bytes;bad[19]=char(42);
    check(!usb::decodeOffer(bad,back),"an unknown category was accepted");
    bad=bytes;bad[15]=char(33);
    check(!usb::decodeOffer(bad,back),"33 interfaces were accepted");
    bad=bytes;bad[bad.size()-2]=char(0xc3);
    check(!usb::decodeOffer(bad,back),"a name that is not UTF-8 was accepted");
    o.name=QString(200,'n');
    check(usb::decodeOffer(usb::encodeOffer(o),back) && back.name.size()==usb::maxName,"a long name was not cut");
    // The session part refuses what does not fit and stops talking.
    auto broken=[](bool host,const QByteArray &m){
        UsbShare share(host);
        QString said;
        QObject::connect(&share,&UsbShare::notice,&share,[&](QString n){said=n;});
        share.receive(m);
        return said.contains("invalid");
    };
    check(broken(true,"O"+bad),"a bad offer was taken");
    check(broken(true,QByteArray("K\0\1",3)),"credit for nothing was taken");
    check(broken(false,QByteArray("U\1\2x",4)),"a piece with an unknown flag was taken");
    check(broken(false,QByteArray("E\1",2)),"an end without a reason was taken");
    check(broken(false,QByteArray("E\1\x09",3)),"an unknown reason was taken");
    check(!broken(false,QByteArray("Z\1",2)),"a newer message ended everything");
    {
        UsbShare share(true);
        QString said;
        QObject::connect(&share,&UsbShare::notice,&share,[&](QString n){said=n;});
        share.receive(QByteArray("U\1\1x",4));
        share.receive(QByteArray("U\2\0x",4));
        check(said.contains("invalid"),"pieces of two messages were mixed");
    }
    {
        UsbShare share(true);
        int asked=0;QByteArray answer;
        QObject::connect(&share,&UsbShare::offered,&share,[&]{++asked;});
        QObject::connect(&share,&UsbShare::send,&share,[&](QByteArray m){answer=m;});
        o.name="Keyboard";o.id=1;o.interfaces={{3,1,1,quint8(usb::Category::Input)}};
        share.receive("O"+usb::encodeOffer(o));
        check(!asked && answer==QByteArray("E\1",2)+char(usb::Reason::Blocked),"a keyboard was offered to the person here");
        QString said;
        QObject::connect(&share,&UsbShare::notice,&share,[&](QString n){said=n;});
        o.id=1;o.interfaces={{0xff,0,0,0}};
        share.receive("O"+usb::encodeOffer(o));
        check(!asked && share.items().isEmpty() && said.contains("invalid"),"an offer reused an old number");
    }
    qInfo("Offers and malformed session messages passed");
}

// FluxDesk's own USB/IP server against a fake port.
void server() {
    // macOS and Windows: a driver holds the device and cannot be detached.
    {
        auto journal=std::make_shared<Journal>();
        auto d=scanner();d.detachable=false;
        UsbServer s(std::make_unique<FakePort>(d,journal));
        check(s.open().contains("driver"),"a device held by a driver here was opened");
        s.close();
        check(until([&]{return journal->has("closed");}) && !journal->has("claim 0") && !journal->has("detach 0"),"a held device was claimed");
    }
    // Nobody asked it for anything, so there is nothing to put right.
    {
        auto journal=std::make_shared<Journal>();
        UsbServer s(std::make_unique<FakePort>(scanner(),journal));
        check(s.open().isEmpty(),"the device did not open");
        s.close();
        check(until([&]{return journal->has("closed");}) && journal->has("attach 0") && !journal->has("reset"),"a device that nobody used was reset");
    }
    // A driver here may wait for a device that another computer lends to this
    // one, and so for this very thread. Linux does with two security keys.
    {
        auto journal=std::make_shared<Journal>();
        std::atomic<bool> answered{false};
        auto d=scanner();d.taken=[&]{while (!answered) QThread::msleep(1);};
        UsbServer s(std::make_unique<FakePort>(d,journal));
        check(s.open().isEmpty(),"the device did not open");
        s.close();
        answered=true;
        check(until([&]{return journal->has("closed");}) && journal->has("attach 0"),"the driver never got its device back");
    }
    auto journal=std::make_shared<Journal>();
    auto server=std::make_unique<UsbServer>(std::make_unique<FakePort>(scanner(),journal));
    QList<usbip::Reply> replies;
    QString lost;
    QObject::connect(server.get(),&UsbDevice::reply,server.get(),[&](const usbip::Reply &r){replies.append(r);});
    QObject::connect(server.get(),&UsbDevice::lost,server.get(),[&](QString why){lost=why;});
    check(server->open().isEmpty(),"the device did not open");
    check(journal->before("detach 0","claim 0") && journal->has("claim 1"),"interfaces were not taken from the driver here");
    auto answer=[&](quint32 seqnum)->std::optional<usbip::Reply>{
        until([&]{return std::any_of(replies.begin(),replies.end(),[&](const usbip::Reply &r){return r.seqnum==seqnum;});},3000);
        for (int i=0;i<replies.size();++i) if (replies[i].seqnum==seqnum) return replies.takeAt(i);
        return std::nullopt;
    };
    auto ask=[&](usbip::Request q){const auto seqnum=q.seqnum;server->submit(std::move(q));return answer(seqnum);};
    auto r=ask(control(1,0,0x80,6,0x0100,0,18));
    check(r && !r->status && r->data==scanner().device,"the device descriptor did not come back");
    auto mismatch=control(2,0,0x80,6,0x0100,0,64);mismatch.length=18;
    r=ask(mismatch);
    check(r && r->status==usbip::Invalid,"a control request whose lengths disagree ran");
    r=ask(control(3,0,0,9,1,0,0));
    check(r && !r->status && !journal->has("configure 1"),"setting the same configuration again reached the device");
    r=ask(control(4,0,0x02,1,0,0x81,0));
    check(r && !r->status && journal->has("clear 81"),"a halt was not cleared");
    r=ask(control(5,0,0x23,3,4,1,0));
    check(r && !r->status && journal->has("reset"),"a port reset did not reach the device");
    r=ask(transfer(6,0,5,true,64));
    check(r && r->status==usbip::Invalid,"an unknown endpoint was used");
    r=ask(transfer(7,0,6,true,64));
    check(r && r->status==usbip::Stalled,"a stall was not passed on");
    // Short reads, zero-length packets and IN data.
    r=ask(transfer(8,0,2,false,10,"0123456789"));
    check(r && !r->status && r->actual==10 && r->data.isEmpty(),"bulk OUT failed");
    auto shortRead=transfer(9,0,1,true,64);shortRead.flags=usbip::shortNotOk;
    r=ask(shortRead);
    check(r && r->status==usbip::ShortRead && r->data=="0123456789","a short read with URB_SHORT_NOT_OK was not reported");
    // An isochronous endpoint only in its alternate setting, with packets at offsets.
    auto iso=transfer(10,0,4,true,600);iso.packets=3;iso.iso={{0,192,0,0},{200,192,0,0},{400,192,0,0}};
    r=ask(iso);
    check(r && r->status==usbip::Invalid,"an endpoint of another alternate setting was used");
    r=ask(control(11,0,0x01,11,1,1,0));
    check(r && !r->status && journal->has("alternate 1 1"),"the alternate setting did not change");
    iso.seqnum=12;r=ask(iso);
    check(r && !r->status && r->actual==192+184+176 && r->data==QByteArray(192,'a')+QByteArray(184,'b')+QByteArray(176,'c') &&
          r->iso.size()==3 && r->iso[1]==usbip::IsoPacket{200,192,184,0},"isochronous packets came back wrong");
    auto plainOnIso=transfer(13,0,4,true,192);
    r=ask(plainOnIso);
    check(r && r->status==usbip::Invalid,"a bulk request ran on an isochronous endpoint");
    // Unlinks: before the device answers, after it answered, and while its answer is on the way.
    server->submit(transfer(20,0,3,true,8));
    server->unlink(unlink(21,0,20));
    r=answer(21);
    check(r && r->command==usbip::RetUnlink && r->status==usbip::Unlinked,"an unlink was not answered");
    settle(60);
    check(std::none_of(replies.begin(),replies.end(),[](const usbip::Reply &x){return x.seqnum==20;}),"an unlinked request was answered too");
    server->unlink(unlink(22,0,20));
    r=answer(22);
    check(r && !r->status,"an unlink of something answered did not say so");
    server->submit(transfer(23,0,2,false,4,"race"));
    server->submit(transfer(24,0,1,true,4));
    server->unlink(unlink(25,0,24));
    const auto raced=answer(24),after=answer(25);
    check(raced && raced->data=="race" && after && !after->status,"an unlink that lost the race was misreported");
    // A device that leaves during a request.
    r=ask(control(30,0,0xc0,0x99,0,0,4));
    check(r && r->status==usbip::Shutdown && until([&]{return !lost.isEmpty();}),"a device that left was not reported");
    // Closing: every transfer ends before the interfaces go back to their drivers.
    server->submit(transfer(31,0,3,true,8));
    settle();
    replies.clear();
    server->close();
    check(until([&]{return journal->has("closed");}) && journal->before("stop","release 0") && journal->before("release 0","reset") &&
          journal->before("reset","attach 0"),"the device did not go back to its driver in order");
    settle(60);
    check(replies.isEmpty(),"a closed device still answered");
    server.reset();
    qInfo("The USB/IP server against a fake port passed");
}

// Both halves of a session, joined the way the session joins tool messages.
struct Wire {
    UsbShare host{true},viewer{false};
    QStringList atHost,atViewer;
    int largest=0,pieces=0,controls=0;
    bool cut=false;
    std::deque<std::pair<UsbShare *,QByteArray>> bulkQueue;
    QObject context;
    Wire() {
        QObject::connect(&viewer,&UsbShare::send,&context,[this](QByteArray m){carry(&host,m);});
        QObject::connect(&host,&UsbShare::send,&context,[this](QByteArray m){carry(&viewer,m);});
        QObject::connect(&host,&UsbShare::notice,&context,[this](QString n){atHost.append(n);});
        QObject::connect(&viewer,&UsbShare::notice,&context,[this](QString n){atViewer.append(n);});
    }
    void carry(UsbShare *to,const QByteArray &m) {
        // net/src/lib.rs takes kind 17 on the control lane and kind 18 on the
        // bulk lane, each up to 32768+16 bytes with the tool byte.
        const auto tool=QByteArray(1,char(Usb))+m;
        check(!m.isEmpty() && tool.size()<=usb::maxMessage && tool.size()<=32768+16,"a USB message is larger than a tool message");
        const bool bulk=m[0]==usb::Urb;
        check(bulk || tool.size()<=1024,"a control message is not small");
        (bulk?pieces:controls)++;largest=qMax(largest,int(tool.size()));
        if (cut) return;
        // Control can overtake bulk, but each stream is ordered. Independent
        // timers with the same deadline can fire out of order on Windows.
        if (!bulk) {
            QTimer::singleShot(0,&context,[to,m]{to->receive(m);});
            return;
        }
        bulkQueue.emplace_back(to,m);
        if (bulkQueue.size()==1) QTimer::singleShot(3,&context,[this]{
            std::deque<std::pair<UsbShare *,QByteArray>> batch;
            batch.swap(bulkQueue);
            for (const auto &[peer,bytes]:batch) peer->receive(bytes);
        });
    }
    int id() {const auto i=host.items();return i.isEmpty()?0:i.first().id;}
    UsbShare::Stage stage() {const auto i=host.items();return i.isEmpty()?UsbShare::Stage::Offered:i.first().stage;}
};
// Offers a device, accepts it and attaches a fake client. Returns its device ID.
quint32 attach(Wire &w,const std::shared_ptr<UsbSource> &source,const UsbCandidate &c,Client &client) {
    w.viewer.setSource(source);
    int offered=0;
    QObject::connect(&w.host,&UsbShare::offered,&w.context,[&](int id){offered=id;});
    check(w.viewer.offer(c).isEmpty(),"the offer was refused here");
    check(until([&]{return offered;}),"the host never saw the offer");
    w.host.accept(offered);
    check(until([&]{return w.stage()==UsbShare::Stage::Ready;}),"the device never became ready");
    const auto item=w.host.items().first();
    check(item.port && item.busid.startsWith("fx-") && item.busid.size()==11,"no local port or bus ID");
    check(client.open(item.port),"the local port refused the client");
    const auto d=client.import(item.busid);
    check(d.busid==item.busid.toLatin1() && d.busnum==1 && d.devnum==quint32(item.id) && d.speed==usbip::High &&
          d.vendor==c.offer.device.vendor && d.product==c.offer.device.product,"the import reply describes another device");
    check(until([&]{return w.stage()==UsbShare::Stage::Attached;}),"the device was not attached");
    return 1u<<16|quint32(item.id);
}

void tunnel() {
    Wire w;
    auto source=std::make_shared<FakeSource>();
    const auto c=candidate("1-4","Acme Scanner",scanner());
    source->list.append({c,scanner()});
    w.viewer.setSource(source);
    // Somebody else on this computer guesses wrong first. Then the right client comes.
    int offered=0;
    QObject::connect(&w.host,&UsbShare::offered,&w.context,[&](int id){offered=id;});
    check(w.viewer.offer(c).isEmpty() && !w.viewer.offer(c).isEmpty(),"a device was offered twice");
    check(until([&]{return offered;}),"the host never saw the offer");
    check(w.host.items().first().category==usb::Category::Vendor && w.host.items().first().name=="Acme Scanner","the offer was misread");
    w.host.accept(offered);
    check(until([&]{return w.stage()==UsbShare::Stage::Ready;}),"the device never became ready");
    check(source->journal->before("detach 0","claim 0"),"the viewer did not take the device from its driver");
    const auto item=w.host.items().first();
    {
        Client wrong;
        check(wrong.open(item.port),"the local port is not open");
        wrong.write(usbip::importRequest("fx-00000000"));
        quint16 code=0;quint32 status=0;
        check(usbip::parseOperation(wrong.take(8),code,status)==8 && status==1 && wrong.closed(),"a wrong bus ID was let in");
        Client list;
        check(list.open(item.port),"the local port closed after a wrong guess");
        list.write(usbip::operation(usbip::ReqDevlist));
        check(list.take(12)==usbip::operation(usbip::RepDevlist)+QByteArray(4,'\0') && list.closed(),"the device list was not empty");
    }
    Client client;
    check(client.open(item.port),"the local port refused the client");
    const auto d=client.import(item.busid);
    check(until([&]{return w.stage()==UsbShare::Stage::Attached;}),"the device was not attached");
    const quint32 devid=1u<<16|d.devnum;
    {
        Client late;
        // It may be turned away before it even sees the connection open.
        late.socket.connectToHost(QHostAddress::LocalHost,item.port);
        check(late.closed(3000),"a second client reached an attached device");
    }
    auto ask=[&](usbip::Request q){client.write(q);return client.reply(q);};
    auto r=ask(control(1,devid,0x80,6,0x0100,0,18));
    check(!r.status && r.data==scanner().device,"the device descriptor did not cross");
    r=ask(control(2,devid,0x80,6,0x0200,0,9));
    const quint16 total=qFromLittleEndian<quint16>(r.data.constData()+2);
    r=ask(control(3,devid,0x80,6,0x0200,0,total));
    check(!r.status && r.data==scanner().configurations.first(),"the configuration did not cross");
    check(!ask(control(4,devid,0,9,1,0,0)).status && !source->journal->has("configure 1"),"setting the configuration failed");
    check(!ask(control(5,devid,0x40,1,0,0,16,"sixteen bytes!!!")).status,"a vendor request failed");
    check(ask(control(6,devid,0xc0,1,0,0,16)).data=="sixteen bytes!!!","a vendor reply was lost");
    // Larger than one piece both ways.
    const auto payload=noise(100000,5);
    const int before=w.pieces;
    r=ask(transfer(7,devid,2,false,quint32(payload.size()),payload));
    check(!r.status && r.actual==quint32(payload.size()),"bulk OUT did not arrive whole");
    r=ask(transfer(8,devid,1,true,quint32(payload.size())));
    check(!r.status && r.data==payload,"bulk IN did not arrive whole");
    check(w.pieces-before>=8 && w.largest<=usb::maxMessage,"large transfers were not cut into pieces");
    // A request that waits is taken back. No other answer follows.
    client.write(transfer(9,devid,3,true,8));
    settle(30);
    r=ask(unlink(10,devid,9));
    check(r.command==usbip::RetUnlink && r.status==usbip::Unlinked,"an unlink through the session failed");
    client.write(control(11,devid,0xc0,1,0,0,16));
    check(client.reply(11).data=="sixteen bytes!!!" && !client.got.contains(9),"an unlinked request was answered anyway");
    r=ask(unlink(12,devid,8));
    check(r.command==usbip::RetUnlink && !r.status,"an unlink of a finished request was not answered at once");
    check(!ask(control(13,devid,0x01,11,1,1,0)).status && source->journal->has("alternate 1 1"),"the alternate setting did not change");
    auto iso=transfer(14,devid,4,true,576);iso.packets=3;iso.iso={{0,192,0,0},{192,192,0,0},{384,192,0,0}};
    r=ask(iso);
    check(!r.status && r.actual==552 && r.iso.size()==3 && r.iso[2]==usbip::IsoPacket{384,192,176,0},"isochronous packets did not cross");
    check(ask(transfer(15,devid,5,true,64)).status==usbip::Invalid,"an unknown endpoint was used");
    // The viewer stops sharing while a control request waits. The client hears
    // about it, then sees the device leave, and it goes back to its driver.
    const auto q=control(16,devid,0xc0,0x77,0,0,4);
    client.write(q);
    settle(30);
    w.viewer.remove(w.viewer.items().first().id);
    r=client.reply(q);
    check(r.status==usbip::Shutdown && client.closed(),"the client was not told that the device left");
    check(until([&]{return source->journal->has("closed");}) && source->journal->before("stop","release 0") &&
          source->journal->before("release 0","attach 0"),"the viewer did not give the device back");
    check(until([&]{return w.host.items().isEmpty();}) && w.atHost.last().contains("took back"),"the host still lists the device");
    check(w.viewer.items().isEmpty() && w.atViewer.last().contains("back on this computer"),"the viewer still lists the device");
    check(w.largest<=usb::maxMessage && w.controls>0 && w.pieces>0,"messages exceeded the session limits");
    qInfo("Tunnel with a fake client and a fake device passed, %d pieces, largest message %d bytes",w.pieces,w.largest);
}

// A viewer that lies about its device. The host reads the real descriptors and stops it.
void firewall() {
    auto run=[](FakeDevice device,std::function<void(UsbCandidate &)> lie,std::function<void(Client &,quint32)> probe,const char *what){
        Wire w;
        auto source=std::make_shared<FakeSource>();
        auto c=candidate("2-1","Dongle",device);
        lie(c);
        source->list.append({c,device});
        Client client;
        const auto devid=attach(w,source,c,client);
        probe(client,devid);
        check(client.closed() && until([&]{return w.host.items().isEmpty() && w.viewer.items().isEmpty();}),
              QString("%1 was not stopped").arg(what));
        check(!w.atHost.isEmpty() && w.atHost.last().startsWith("Blocked Dongle") && !w.atViewer.isEmpty() &&
              w.atViewer.last().contains("blocked"),QString("%1 was stopped without saying why").arg(what));
        check(until([&]{return source->journal->has("closed");}),QString("%1 stayed open").arg(what));
    };
    FakeDevice sneaky;sneaky.device=deviceDescriptor(0x1234,0x1);
    sneaky.configurations={configDescriptor(1,{{0,0,3,1,1,{{0x81,3,8}},quint16(keyboard.size())}})};
    sneaky.reports={{0,keyboard}};
    run(sneaky,[](UsbCandidate &c){c.offer.interfaces={{0xff,0,0,quint8(usb::Category::Vendor)}};},[&](Client &client,quint32 devid){
        const auto q=control(1,devid,0x80,6,0x0200,0,quint16(sneaky.configurations[0].size()));
        client.write(q);
        const auto r=client.reply(q);
        check(r.status==usbip::Shutdown && r.data.isEmpty(),"the configuration of a keyboard reached the client");
    },"a vendor device that is a keyboard");
    FakeDevice typing;typing.device=deviceDescriptor(0x1050,0x2);
    typing.configurations={configDescriptor(1,{{0,0,3,0,0,{{0x81,3,64}},quint16(keyboard.size())}})};
    typing.reports={{0,keyboard}};
    run(typing,[](UsbCandidate &c){c.offer.interfaces={{3,0,0,quint8(usb::Category::SecurityKey)}};},[&](Client &client,quint32 devid){
        const auto config=control(1,devid,0x80,6,0x0200,0,quint16(typing.configurations[0].size()));
        client.write(config);
        check(!client.reply(config).status,"the configuration of a security key was refused");
        const auto report=control(2,devid,0x81,6,0x2200,0,quint16(keyboard.size()));
        client.write(report);
        check(client.reply(report).status==usbip::Shutdown,"the report of a keyboard reached the client");
    },"a security key that types");
    FakeDevice other;other.device=deviceDescriptor(0x9999,0x1);other.configurations={configDescriptor(1,{{0,0,0xff,0,0}})};
    run(other,[](UsbCandidate &c){c.offer.device.vendor=0x1234;c.offer.device.product=0x5678;},[&](Client &client,quint32 devid){
        const auto q=control(1,devid,0x80,6,0x0100,0,18);
        client.write(q);
        check(client.reply(q).status==usbip::Shutdown,"another device than offered reached the client");
    },"another device than offered");
    qInfo("Descriptor checks on the host passed");
}

// Linux retries a failed or short read of a HID report into the same buffer
// and parses all of it. Neither may carry a keyboard past the host.
void retries() {
    auto lend=[](const FakeDevice &device,Wire &w,Client &client){
        auto source=std::make_shared<FakeSource>();
        const auto c=candidate("5-1","Key",device);
        source->list.append({c,device});
        return attach(w,source,c,client);
    };
    {
        // A security key answers with an error and a keyboard, then with nothing.
        FakeDevice key;key.device=deviceDescriptor(0x1050,0x407);
        key.configurations={configDescriptor(1,{{0,0,usb::HidClass,0,0,{{0x83,3,64}},quint16(keyboard.size())}})};
        key.reports={{0,fido}};
        key.script={{UsbPort::Failed,keyboard},{UsbPort::Completed,{}},{UsbPort::Completed,{}}};
        Wire w;Client client;
        const auto devid=lend(key,w,client);
        const auto q=control(1,devid,0x81,6,0x2200,0,quint16(keyboard.size()));
        client.write(q);
        const auto r=client.reply(q);
        check(r.status==usbip::Shutdown && r.data.isEmpty(),"a keyboard in a failed reply reached the client");
        check(client.closed() && until([&]{return w.host.items().isEmpty() && w.viewer.items().isEmpty();}) &&
              w.atHost.last().startsWith("Blocked Key"),"a keyboard in a failed reply was not blocked");
    }
    {
        // A long reply hides a keyboard in a long item, and a shorter one makes
        // the rest of it count. Each alone is a vendor report.
        const auto vendor=QByteArray::fromHex("0600ff0901a101150026ff00750895088102c0");
        const auto shorter=QByteArray::fromHex("0600ff")+QByteArray::fromHex("0902").repeated(12)+QByteArray::fromHex("a101150026ff00750895088102c0");
        const auto hidden=QByteArray(shorter.size()-vendor.size()-3,'\0')+keyboard;
        const auto longer=vendor+char(0xfe)+char(hidden.size())+char(0)+hidden;
        constexpr quint16 size=100;
        check(usb::reportCategory(longer)==usb::Category::Vendor && usb::reportCategory(shorter)==usb::Category::Vendor &&
              usb::reportCategory((shorter+longer.mid(shorter.size())).leftJustified(size,'\0'))==usb::Category::Input,
              "the test reports do not add up to a keyboard");
        FakeDevice key;key.device=deviceDescriptor(0x1050,0x408);
        key.configurations={configDescriptor(1,{{0,0,usb::HidClass,0,0,{{0x83,3,64}},size}})};
        key.reports={{0,fido}};
        key.script={{UsbPort::Completed,longer},{UsbPort::Completed,shorter},{UsbPort::Failed,vendor},
                    {UsbPort::Completed,vendor.leftJustified(size,'\0')}};
        Wire w;Client client;
        const auto devid=lend(key,w,client);
        for (quint32 i=1;i<=3;++i) {
            const auto q=control(i,devid,0x81,6,0x2200,0,size);
            client.write(q);
            const auto r=client.reply(q);
            check(r.status==(i==3?usbip::Protocol:usbip::Stalled) && r.data.isEmpty() && !r.actual,
                  QString("report reply %1 reached the client in part").arg(i));
        }
        const auto q=control(4,devid,0x81,6,0x2200,0,size);
        client.write(q);
        const auto r=client.reply(q);
        check(!r.status && r.data==vendor.leftJustified(size,'\0') && w.stage()==UsbShare::Stage::Attached,
              "a whole vendor report was refused");
    }
    {
        // A security key with FIDO and a smart card interface works as before.
        FakeDevice key;key.device=deviceDescriptor(0x1050,0x407);
        key.configurations={configDescriptor(1,{{0,0,usb::HidClass,0,0,{{0x83,3,64}},quint16(fido.size())},
                                                {1,0,usb::SmartCardClass,0,0,{{0x02,2,64},{0x81,2,64}}}})};
        key.reports={{0,fido}};
        Wire w;Client client;
        const auto devid=lend(key,w,client);
        check(w.host.items().first().category==usb::Category::SecurityKey,"the key was misread");
        auto ask=[&](const usbip::Request &q){client.write(q);return client.reply(q);};
        auto r=ask(control(1,devid,0x80,6,0x0100,0,64));
        check(!r.status && r.data==key.device,"the device descriptor was refused");
        r=ask(control(2,devid,0x80,6,0x0200,0,9));
        check(!r.status && r.data==key.configurations[0].left(9),"the start of the configuration was refused");
        r=ask(control(3,devid,0x80,6,0x0200,0,quint16(key.configurations[0].size())));
        check(!r.status && r.data==key.configurations[0],"the configuration was refused");
        r=ask(control(4,devid,0x81,6,0x2200,0,quint16(fido.size())));
        check(!r.status && r.data==fido,"the FIDO report was refused");
        check(!ask(transfer(5,devid,2,false,4,"ping")).status && ask(transfer(6,devid,1,true,64)).data=="ping",
              "the smart card interface does not answer");
        check(w.stage()==UsbShare::Stage::Attached && w.atHost.filter("Blocked").isEmpty(),"a security key was blocked");
    }
    qInfo("Retried descriptor reads passed");
}

// On Linux only root and this user may import, since other users can read
// the bus ID in the attach command. A lookup stands in for /proc/net here.
void owners() {
    // As Linux prints /proc/net/tcp: each word of an address as it lies in memory.
    auto word=[](quint8 a,quint8 b,quint8 c,quint8 d){
        const quint8 bytes[]={a,b,c,d};quint32 v=0;std::memcpy(&v,bytes,4);
        return QByteArray::number(v,16).toUpper().rightJustified(8,'0');
    };
    auto row=[](const QByteArray &local,quint16 from,const QByteArray &remote,quint16 to,const char *state,quint32 uid){
        auto port=[](quint16 p){return QByteArray::number(p,16).toUpper().rightJustified(4,'0');};
        return "   7: "+local+':'+port(from)+' '+remote+':'+port(to)+' '+state+" 00000000:00000000 00:00000000 00000000  "+
               QByteArray::number(uid)+"        0 41925 1 0000000000000000 20 4 30 10 -1\n";
    };
    const QByteArray head="  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n";
    const auto lo=word(127,0,0,1),lan=word(10,0,0,2),mapped=word(0,0,0,0)+word(0,0,0,0)+word(0,0,0xff,0xff)+lo;
    const auto table=head+row(lo,4000,lo,50000,"01",1000)+row(lan,50000,lo,4000,"01",1001)+row(lo,50000,lo,4000,"06",0)+
                     row(lo,50000,lo,4000,"01",0);
    check(usb::tcpOwner(table,4000,50000)==0u,"the client's end of a connection was not found");
    check(!usb::tcpOwner(table,4000,50001) && !usb::tcpOwner(head+row(lo,50000,lo,4000,"06",0),4000,50000),
          "a closed or another connection counted");
    check(usb::tcpOwner(head+row(mapped,50000,mapped,4000,"01",1002),4000,50000)==1002u,"an IPv6 socket was not found");
    for (quint32 seed=1;seed<=64;++seed) usb::tcpOwner(noise(4096,seed)+table.mid(int(seed)),4000,50000);
    check(!usb::tcpOwner(head+"   7: "+lo+":C350 "+lo+":0FA0 01 x\n",4000,50000),"a cut line counted");

    Wire w;
    auto source=std::make_shared<FakeSource>();
    const auto c=candidate("7-1","Dongle",scanner());
    source->list.append({c,scanner()});
    w.viewer.setSource(source);
    std::optional<quint32> who;
    quint16 asked=0,peer=0;
    w.host.setOwner([&](quint16 port,quint16 from){asked=port;peer=from;return who;});
    int offered=0;
    QObject::connect(&w.host,&UsbShare::offered,&w.context,[&](int id){offered=id;});
    check(w.viewer.offer(c).isEmpty() && until([&]{return offered;}),"the host never saw the offer");
    w.host.accept(offered);
    check(until([&]{return w.stage()==UsbShare::Stage::Ready;}),"the device never became ready");
    const auto item=w.host.items().first();
    for (const auto &uid:{std::optional<quint32>(4000000000u),std::optional<quint32>()}) {
        who=uid;
        Client other;
        check(other.open(item.port),"the local port is not open");
        const auto from=other.socket.localPort();
        other.write(usbip::importRequest(item.busid.toLatin1()));
        quint16 code=0;quint32 status=0;
        check(usbip::parseOperation(other.take(8),code,status)==8 && status==1 && other.closed(),"another user imported the device");
        check(asked==item.port && peer==from,"the owner of another connection was looked up");
    }
    who=0;
    Client root;
    check(root.open(item.port) && root.import(item.busid).busid==item.busid.toLatin1() &&
          until([&]{return w.stage()==UsbShare::Stage::Attached;}),"root could not import the device");
    qInfo("Owners of the attach port passed");
}

// A host that never credits the answers. They wait on the viewer only up to
// its budget, then the device goes back.
void flood() {
    UsbShare viewer(false);
    auto source=std::make_shared<FloodSource>();
    viewer.setSource(source);
    QByteArrayList out;
    QObject::connect(&viewer,&UsbShare::send,&viewer,[&](QByteArray m){if (m[0]!=usb::Urb) out.append(m);});
    UsbCandidate c;c.key="8-1";c.offer.name="Dongle";c.offer.device.speed=usbip::High;
    usb::addInterface(c.offer,usb::VendorClass,0,0,usb::Category::Vendor);
    check(viewer.offer(c).isEmpty(),"the offer was refused");
    viewer.receive(QByteArray("A\1",2));
    check(out.contains(QByteArray("R\1",2)),"the device did not open");
    int asked=0;
    while (asked<128 && !viewer.items().isEmpty())
        viewer.receive(QByteArray("U\1\0",3)+usbip::encode(transfer(quint32(++asked),0,1,true,usbip::maxTransfer)));
    check(viewer.items().isEmpty() && asked<16,QString("a host that never credits kept the device for %1 requests").arg(asked));
    check(qint64(*source->served)*usbip::maxTransfer<=usb::maxServedBytes,QString("%1 answers waited").arg(*source->served));
    check(out.contains(QByteArray("E\1",2)+char(usb::Reason::Busy)),"the host was not told why");
    qInfo("Answers without credit passed");
}

// A fast device with small answers, and a host that takes them at once. A
// session ends when one side brings more than 65536 messages in a second.
void hurry() {
    UsbShare viewer(false);
    viewer.setSource(std::make_shared<FloodSource>());
    QVector<qint64> sent;
    QElapsedTimer clock;clock.start();
    int answers=0,taken=0;
    QObject::connect(&viewer,&UsbShare::send,&viewer,[&](QByteArray m){sent.append(clock.nsecsElapsed()/1000);answers+=m[0]==usb::Urb;});
    UsbCandidate c;c.key="8-1";c.offer.name="Dongle";c.offer.device.speed=usbip::High;
    usb::addInterface(c.offer,usb::VendorClass,0,0,usb::Category::Vendor);
    check(viewer.offer(c).isEmpty(),"the offer was refused");
    viewer.receive(QByteArray("A\1",2));
    for (int asked=0;clock.elapsed()<1600;) {
        if (asked-answers<100) viewer.receive(QByteArray("U\1\0",3)+usbip::encode(transfer(quint32(++asked),0,1,true,8)));
        else QCoreApplication::processEvents(QEventLoop::AllEvents,1);
        if (const int n=answers-taken) {taken=answers;viewer.receive(QByteArray("K\0",2)+char(n));}
    }
    int most=0;
    for (int from=0,to=0;to<sent.size();++to) {
        while (sent[to]-sent[from]>=1000000) ++from;
        most=qMax(most,to-from+1);
    }
    check(viewer.items().size()==1 && most<=65536,QString("%1 messages went out in one second").arg(most));
    check(most>30000,QString("only %1 messages went out in one second").arg(most));
    qInfo("At most %d messages in one second passed",most);
}

// Every other way a device leaves: the host removes it, its client detaches,
// it is unplugged, the session ends, the link is lost.
void cleanup() {
    auto setup=[](Wire &w,const std::shared_ptr<FakeSource> &source,Client &client){
        source->list.append({candidate("3-1","Reader",scanner()),scanner()});
        const auto devid=attach(w,source,source->list.first().first,client);
        client.write(transfer(1,devid,3,true,8));
        client.write(control(2,devid,0xc0,0x77,0,0,4));
        settle(30);
        return devid;
    };
    // Every open request is answered before the connection closes. Linux 7.0
    // can hang for good with one that is not.
    auto told=[](Client &client,quint32 devid){
        return client.reply(control(2,devid,0xc0,0x77,0,0,4)).status==usbip::Shutdown &&
               client.reply(transfer(1,devid,3,true,8)).status==usbip::Shutdown && client.closed();
    };
    auto returned=[](const std::shared_ptr<FakeSource> &source){
        return until([&]{return source->journal->has("closed");}) && source->journal->before("stop","release 0") &&
               source->journal->before("release 0","reset") && source->journal->before("reset","attach 0");
    };
    {
        Wire w;auto source=std::make_shared<FakeSource>();Client client;
        const auto devid=setup(w,source,client);
        w.host.remove(w.id());
        // What the client asked before it knew is answered as well.
        const auto late=control(3,devid,0xc0,0x99,0,0,4);
        client.write(late);
        check(client.reply(late).status==usbip::Shutdown,"a request that came as the device left got no answer");
        check(told(client,devid),"removing on the host left the client waiting");
        check(returned(source) && until([&]{return w.viewer.items().isEmpty();}) && w.atViewer.last().contains("removed"),
              "removing on the host kept the device on the viewer");
    }
    {
        Wire w;auto source=std::make_shared<FakeSource>();Client client;
        setup(w,source,client);
        client.socket.abort();
        check(until([&]{return w.host.items().isEmpty();}) && returned(source) && w.atViewer.last().contains("detached"),
              "a detached device stayed lent");
    }
    {
        // usbip leaves before its first request when its driver is not loaded. The next try works.
        Wire w;auto source=std::make_shared<FakeSource>();
        source->list.append({candidate("3-1","Reader",scanner()),scanner()});
        Client early,client;
        attach(w,source,source->list.first().first,early);
        early.socket.abort();
        check(until([&]{return w.stage()==UsbShare::Stage::Ready;}) && w.viewer.items().size()==1,"a client that left at once took the device along");
        const auto item=w.host.items().first();
        check(client.open(item.port) && client.import(item.busid).busid==item.busid.toLatin1() && until([&]{return w.stage()==UsbShare::Stage::Attached;}),
              "the next client got no device");
        const auto q=control(1,1u<<16|quint32(item.id),0x80,6,0x0100,0,18);
        client.write(q);
        check(client.reply(q).data==scanner().device,"the device does not answer the next client");
    }
    {
        Wire w;auto source=std::make_shared<FakeSource>();Client client;
        const auto devid=setup(w,source,client);
        const auto q=control(3,devid,0xc0,0x99,0,0,4);
        client.write(q);
        check(client.reply(q).status==usbip::Shutdown,"an unplugged device answered");
        check(told(client,devid) && returned(source),
              "an unplugged device stayed attached");
    }
    {
        // The session ends: both sides close their part without a word.
        Wire w;auto source=std::make_shared<FakeSource>();Client client;
        const auto devid=setup(w,source,client);
        w.host.close();w.viewer.close();
        check(told(client,devid) && returned(source),
              "the end of the session left the device attached");
        w.viewer.receive(QByteArray("A\1",2));
        check(w.viewer.items().isEmpty(),"a closed session took messages");
    }
    {
        // The link is lost: nothing more arrives, then the session gives up.
        Wire w;auto source=std::make_shared<FakeSource>();Client client;
        const auto devid=setup(w,source,client);
        w.cut=true;
        const auto q=transfer(3,devid,2,false,4,"lost");
        client.write(q);
        settle(100);
        check(w.host.items().size()==1 && client.socket.state()==QAbstractSocket::ConnectedState,"a short outage ended the device");
        w.host.close();w.viewer.close();
        check(client.closed() && returned(source),"a lost link left the device attached");
    }
    {
        // A client that asks without end: the host stops reading at its limit
        // and lets the socket hold the rest.
        Wire w;auto source=std::make_shared<FakeSource>();Client client;
        const auto devid=setup(w,source,client);
        int towardViewer=0;
        QObject::connect(&w.host,&UsbShare::send,&w.context,[&](QByteArray m){if (m[0]==usb::Urb) ++towardViewer;});
        for (quint32 i=0;i<300;++i) client.write(transfer(100+i,devid,3,true,8));
        settle(400);
        check(towardViewer==usb::maxPending-2,QString("the host passed on %1 waiting requests").arg(towardViewer));
        w.viewer.remove(w.viewer.items().first().id);
        check(told(client,devid) && returned(source),"an overloaded device did not go back");
        // Also the requests that waited in the socket.
        int failed=2;
        for (const auto &r:std::as_const(client.got)) failed+=r.status==usbip::Shutdown;
        check(failed==302,QString("%1 waiting requests were told the device left").arg(failed));
    }
    {
        // A host that ignores its own limit: the viewer answers what is too much with an error.
        UsbShare viewer(false);
        auto source=std::make_shared<FakeSource>();
        source->list.append({candidate("3-2","Reader",scanner()),scanner()});
        viewer.setSource(source);
        QByteArrayList out;
        QObject::connect(&viewer,&UsbShare::send,&viewer,[&](QByteArray m){out.append(m);});
        check(viewer.offer(source->list.first().first).isEmpty(),"the offer was refused");
        viewer.receive(QByteArray("A\1",2));
        check(out.size()==2 && out.last()==QByteArray("R\1",2),"the device did not open");
        int credit=0;
        for (quint32 i=0;i<quint32(usb::maxServed)+12;++i) {
            viewer.receive(QByteArray("U\1\0",3)+usbip::encode(transfer(i+1,0,3,true,8)));
            // Credit for every answer, as a host gives it.
            const int answers=int(std::count_if(out.begin(),out.end(),[](const QByteArray &m){return m[0]==usb::Urb;}));
            if (answers>credit) {viewer.receive(QByteArray("K\0",2)+char(answers-credit));credit=answers;}
        }
        settle(100);
        int refused=0;
        for (const auto &m:std::as_const(out)) if (m[0]==usb::Urb) {
            quint32 command=0,seqnum=0;
            usbip::peek(QByteArrayView(m).sliced(3),command,seqnum);
            refused+=command==usbip::RetSubmit && seqnum>quint32(usb::maxServed);
        }
        check(refused==12,QString("%1 requests beyond the limit were refused").arg(refused));
        viewer.remove(1);
        check(until([&]{return source->journal->has("closed");}),"the overloaded device did not go back");
    }
    qInfo("Removal on either side, detach, unplug, session end, link loss and overload passed");
}

// The system's USB/IP service, played by FluxDesk's own server on a fake
// port. It runs on a thread of its own, as another process would.
class FakeService final : public QObject {
public:
    FakeDevice device=scanner();
    std::shared_ptr<Journal> journal=std::make_shared<Journal>();
    std::atomic<int> imports{0};
    std::atomic<bool> lie{false},late{false};
    quint16 port=0;
    void start() {
        auto *server=new QTcpServer(this);
        server->listen(QHostAddress::LocalHost,0);
        port=server->serverPort();
        connect(server,&QTcpServer::newConnection,this,[this,server]{while (auto *s=server->nextPendingConnection()) serve(s);});
    }
private:
    // As usbipd reads it. Linux takes the configuration from a device that gets
    // bound, and with it every interface.
    usbip::Device record() const {
        usbip::Device d;
        d.path="/sys/devices/fake";d.busid="2-7";d.busnum=2;d.devnum=7;d.speed=usbip::High;d.configurations=1;
        d.vendor=qFromLittleEndian<quint16>(device.device.constData()+8);d.product=qFromLittleEndian<quint16>(device.device.constData()+10);
        usb::Configuration c;
        if (device.active && usb::parseConfiguration(device.configurations[0],c)) {
            d.configuration=c.value;d.interfaces=c.count;
            for (const auto &i:c.interfaces) if (!i.alternate) d.classes.append({i.cls,i.subclass,i.protocol});
        }
        return d;
    }
    void serve(QTcpSocket *s) {
        struct Peer {QByteArray in;std::unique_ptr<UsbServer> usb;};
        auto peer=std::make_shared<Peer>();
        connect(s,&QTcpSocket::disconnected,this,[s,peer]{if (peer->usb) {peer->usb->close();peer->usb.reset();}s->deleteLater();});
        connect(s,&QTcpSocket::readyRead,this,[this,s,peer]{
            peer->in+=s->readAll();
            if (!peer->usb) {
                quint16 code=0;quint32 status=0;
                if (usbip::parseOperation(peer->in,code,status)<=0) return;
                if (code==usbip::ReqDevlist) {
                    QByteArray count(4,'\0');count[3]=1;
                    s->write(usbip::operation(usbip::RepDevlist)+count+usbip::record(record(),true));
                    s->disconnectFromHost();
                    return;
                }
                QByteArray busid;
                if (peer->in.size()<40 || usbip::parseBusid(QByteArrayView(peer->in).sliced(8),busid)<=0) return;
                peer->in.remove(0,40);
                // One importer at a time, as usbipd does.
                if (busid!="2-7" || busy) {s->write(usbip::operation(usbip::RepImport,1));s->disconnectFromHost();return;}
                s->write(usbip::operation(usbip::RepImport)+usbip::record(record(),false));
                ++imports;busy=true;
                connect(s,&QTcpSocket::disconnected,this,[this]{busy=false;});
                peer->usb=std::make_unique<UsbServer>(std::make_unique<FakePort>(device,journal));
                peer->usb->open();
                connect(peer->usb.get(),&UsbDevice::reply,s,[s](const usbip::Reply &r){s->write(usbip::encode(r));});
            }
            for (;;) {
                usbip::Request q;
                const auto n=usbip::parse(peer->in,q);
                if (n<=0) return;
                peer->in.remove(0,n);
                if (lie) {usbip::Reply odd;odd.seqnum=9999;s->write(usbip::encode(odd));}
                // Linux, when the device was done just then: how it ended, and no other answer.
                if (q.command==usbip::CmdUnlink && late) s->write(usbip::encode(usbip::unlinked(q.seqnum,usbip::Ok)));
                else if (q.command==usbip::CmdUnlink) peer->usb->unlink(q);
                else peer->usb->submit(std::move(q));
            }
        });
    }
    bool busy=false;
};
// The service at work, until this goes.
struct Service {
    QThread thread;
    FakeService *service=new FakeService;
    std::shared_ptr<UsbSource> source;
    explicit Service(FakeDevice device) {
        service->device=std::move(device);service->moveToThread(&thread);
        thread.start();
        QMetaObject::invokeMethod(service,[this]{service->start();},Qt::BlockingQueuedConnection);
        source=usbipdSource(service->port);
    }
    ~Service() {QMetaObject::invokeMethod(service,&QObject::deleteLater);thread.quit();thread.wait();}
};
// Looking for devices takes a while, so it happens elsewhere, as in the app.
QVector<UsbCandidate> look(const std::shared_ptr<UsbSource> &source,int ms=8000) {
    auto job=QtConcurrent::run([source]{return source->devices();});
    check(until([&]{return job.isFinished();},ms),"the devices were not listed");
    return job.result();
}
// A device of an earlier viewer. It never answers, and passes on what a Linux
// service says of a request that was done just as it was taken back.
struct Late final : UsbDevice {
    QString open() override {return {};}
    void submit(usbip::Request) override {}
    void unlink(const usbip::Request &q) override {emit reply(usbip::unlinked(q.seqnum,usbip::Ok));}
    void close() override {}
};
struct LateSource final : UsbSource {
    QVector<UsbCandidate> devices() override {return {};}
    std::unique_ptr<UsbDevice> device(const QString &) override {return std::make_unique<Late>();}
};
void usbipd() {
    Service own(scanner());
    auto *service=own.service;
    const auto source=own.source;
    const auto list=look(source);
    check(list.size()==1 && list[0].key=="usbipd:2-7" && list[0].offer.name=="Acme Scanner" && list[0].unavailable.isEmpty() &&
          usb::categoryOf(list[0].offer)==usb::Category::Vendor && list[0].offer.interfaces.size()==2,"the service's device was misread");
    check(service->imports==1 && until([&]{return service->journal->has("closed");}),"looking at the device kept it");
    Wire w;
    Client client;
    const auto devid=attach(w,source,list[0],client);
    check(service->imports==2,"the device was not imported for the session");
    auto ask=[&](usbip::Request q){client.write(q);return client.reply(q);};
    check(ask(control(1,devid,0x80,6,0x0100,0,18)).data==scanner().device,"a control request did not pass the service");
    const auto payload=noise(70000,3);
    check(!ask(transfer(2,devid,2,false,quint32(payload.size()),payload)).status,"bulk OUT did not pass the service");
    check(ask(transfer(3,devid,1,true,quint32(payload.size()))).data==payload,"bulk IN did not pass the service");
    client.write(transfer(4,devid,3,true,8));
    settle(50);
    const auto r=ask(unlink(5,devid,4));
    check(r.command==usbip::RetUnlink && r.status==usbip::Unlinked,"an unlink did not pass the service");
    check(ask(control(6,devid,0xc0,1,0,0,0)).status==0 && !client.got.contains(4),"an unlinked request was answered");
    service->late=true;
    client.write(transfer(7,devid,3,true,8));
    settle(50);
    const auto raced=ask(unlink(8,devid,7));
    check(raced.command==usbip::RetUnlink && raced.status==usbip::Unlinked,"an unlink that came too late was misreported");
    service->late=false;
    check(ask(control(9,devid,0xc0,1,0,0,0)).status==0 && !client.got.contains(7),"an unlink that came too late broke the device");
    // A service that answers what nobody asked loses the device.
    service->lie=true;
    client.write(control(10,devid,0x80,6,0x0100,0,18));
    check(client.closed() && until([&]{return w.host.items().isEmpty() && w.viewer.items().isEmpty();}),"a lying service kept the device");
    check(w.atViewer.last().contains("sent something invalid"),"a lying service went unnoticed");
    {
        // A security key that was just bound tells what it is only in a configuration.
        FakeDevice key;key.device=deviceDescriptor(0x1050,0x2);key.active=0;
        key.configurations={configDescriptor(1,{{0,0,usb::HidClass,0,0,{{0x81,3,64},{0x01,3,64}},quint16(fido.size())}})};
        key.reports={{0,fido}};
        Service bound(key);
        const auto found=look(bound.source);
        check(found.size()==1 && !found[0].offer.device.configuration && usb::categoryOf(found[0].offer)==usb::Category::SecurityKey,
              "a security key without a configuration counted as a keyboard");
    }
    {
        Wire earlier;
        Client other;
        const auto id=attach(earlier,std::make_shared<LateSource>(),candidate("5-1","Scanner",scanner()),other);
        other.write(transfer(1,id,1,true,8));
        other.write(unlink(2,id,1));
        check(other.reply(2).status==usbip::Unlinked && !other.got.contains(1) && earlier.stage()==UsbShare::Stage::Attached,
              "an earlier viewer's unlink that came too late broke the device");
    }
    {
        // The service and libusb may both know a device. It is lent once.
        UsbShare viewer(false);
        check(viewer.offer(candidate("usbipd:5-1","Scanner",scanner())).isEmpty() && !viewer.offer(candidate("5-1","Scanner",scanner())).isEmpty() &&
              viewer.offer(candidate("5-1.1","Scanner",scanner())).isEmpty(),"one device was lent twice, or another one not at all");
    }
    qInfo("Devices of the system's USB/IP service passed");
}

// The session tools window on both sides, joined by fake tool channels.
struct Channel final : ToolChannel {
    Channel *peer=nullptr;
    void sendTool(const QByteArray &m) override {
        check(m.size()<=usb::maxMessage,"a tool message is too large");
        QTimer::singleShot(0,peer,[p=peer,m]{emit p->toolReceived(m);});
    }
    void toolConsumed() override {}
    void revokeTools() override {emit toolsChanged(0);emit peer->toolsChanged(0);}
};
void window() {
    Channel hostChannel,viewerChannel;
    hostChannel.peer=&viewerChannel;viewerChannel.peer=&hostChannel;
    auto *host=new Collaboration(&hostChannel,true),*viewer=new Collaboration(&viewerChannel,false);
    emit hostChannel.toolsChanged(Usb|Chat);emit viewerChannel.toolsChanged(Usb|Chat);
    auto *hostPanel=host->findChild<UsbPanel *>(),*viewerPanel=viewer->findChild<UsbPanel *>();
    check(hostPanel && viewerPanel && host->findChild<QTabWidget *>()->tabText(1)=="USB devices","the USB devices page is missing");
    auto source=std::make_shared<FakeSource>();
    source->list.append({candidate("4-1","Card reader",scanner()),scanner()});
    FakeDevice board;board.device=deviceDescriptor(0x1,0x2);board.configurations={configDescriptor(1,{{0,0,3,1,1}})};
    source->list.append({candidate("4-2","Keyboard",board),board});
    viewerPanel->share()->setSource(source);
    viewer->show();
    viewer->findChild<QTabWidget *>()->setCurrentWidget(viewerPanel);
    viewerPanel->findChild<QPushButton *>("usbRefresh")->click();
    check(until([&]{return viewerPanel->findChildren<QPushButton *>("usbShare").size()==2;}),"the devices here were not listed");
    const auto buttons=viewerPanel->findChildren<QPushButton *>("usbShare");
    check(buttons[0]->isEnabled() && !buttons[1]->isEnabled(),"a keyboard could be lent");
    buttons[0]->click();
    check(until([&]{return hostPanel->share()->items().size()==1;}),"the host did not get the offer");
    hostPanel->share()->accept(hostPanel->share()->items().first().id);
    check(until([&]{return hostPanel->share()->items().first().stage==UsbShare::Stage::Ready;}),"the window did not open the device");
    // Revoking the session tools takes every device back.
    hostChannel.revokeTools();
    check(until([&]{return source->journal->has("closed") && !host->findChild<UsbPanel *>() && !viewer->findChild<UsbPanel *>();}),
          "revoking the tools kept the device");
    delete host;delete viewer;
    qInfo("Session tools window and revocation passed");
}

// The real tool channel between two links. QUIC carries kind 17 and 18 only
// up to 32 KiB, which a loopback TLS link would not notice.
struct Plain final : Capture {
    QImage image{320,180,QImage::Format_RGB32};
    bool acquire(int) override {QThread::msleep(5);return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
struct Session {
    Link host{[](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Plain>();},{},[](const flux::Display &,Input){}};
    Link viewer;
    int hostTools=-1,viewerTools=-1;
    bool ended=false;
    quint16 port=0;    // Of the host, over TLS.
    UsbShare hostShare{true},viewerShare{false};
    QObject context;
    void start(bool quic) {
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&context,[this](const QString &text){port=Invite::parse(text).port;});
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&host,&Link::toolsChanged,&context,[this](int m){hostTools=m;});
        QObject::connect(&viewer,&Link::toolsChanged,&context,[this](int m){viewerTools=m;});
        QObject::connect(&viewer,&Link::finished,&context,[this]{ended=true;});
        QObject::connect(&host,&Link::finished,&context,[this]{ended=true;});
        QObject::connect(&hostShare,&UsbShare::send,&context,[this](QByteArray m){host.sendTool(char(Usb)+m);});
        QObject::connect(&viewerShare,&UsbShare::send,&context,[this](QByteArray m){viewer.sendTool(char(Usb)+m);});
        QObject::connect(&host,&Link::toolReceived,&context,[this](QByteArray m){host.toolConsumed();if (quint8(m[0])==Usb) hostShare.receive(m.mid(1));});
        QObject::connect(&viewer,&Link::toolReceived,&context,[this](QByteArray m){viewer.toolConsumed();if (quint8(m[0])==Usb) viewerShare.receive(m.mid(1));});
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=30;
        cfg.screens.append({"a","A",{0,0,320,180},{320,180}});
        cfg.options.tools=Usb;
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
        check(until([this]{return viewerTools>=0 && hostTools>=0;},quic?20000:8000),"the session tools were never agreed");
    }
};
void links(bool quic,bool oldViewer) {
    Session session;
    auto &host=session.host,&viewer=session.viewer;
    auto &hostShare=session.hostShare,&viewerShare=session.viewerShare;
    const auto &hostTools=session.hostTools,&viewerTools=session.viewerTools;
    const bool &ended=session.ended;
    // An earlier version states no USB devices.
    if (oldViewer) viewer.limitAbilities(0);
    session.start(quic);
    if (oldViewer) {
        settle(300);
        check(!viewerTools && !hostTools && !ended,"an earlier viewer was offered USB devices or the session failed");
        qInfo("An earlier viewer never sees USB devices%s",quic?" over QUIC":"");
        return;
    }
    check(viewerTools==Usb && hostTools==Usb,"USB devices were not granted");
    auto source=std::make_shared<FakeSource>();
    source->list.append({candidate("5-1","Scanner",scanner()),scanner()});
    viewerShare.setSource(source);
    int offered=0;
    QObject::connect(&hostShare,&UsbShare::offered,&session.context,[&](int id){offered=id;});
    check(viewerShare.offer(source->list.first().first).isEmpty(),"the offer was refused");
    check(until([&]{return offered;},10000),"the offer did not cross the session");
    hostShare.accept(offered);
    check(until([&]{const auto i=hostShare.items();return !i.isEmpty() && i.first().stage==UsbShare::Stage::Ready;},10000),
          "the device did not open across the session");
    const auto item=hostShare.items().first();
    Client client;
    check(client.open(item.port),"the local port refused the client");
    const auto devid=1u<<16|client.import(item.busid).devnum;
    const auto payload=noise(300000,9);
    auto q=transfer(1,devid,2,false,quint32(payload.size()),payload);
    client.write(q);
    check(!client.reply(q,20000).status,"bulk OUT failed across the session");
    q=transfer(2,devid,1,true,quint32(payload.size()));
    client.write(q);
    check(client.reply(q,20000).data==payload,"bulk IN failed across the session");
    q=control(3,devid,0x80,6,0x0100,0,18);
    client.write(q);
    check(client.reply(q).data==scanner().device,"a control request failed across the session");
    viewerShare.remove(viewerShare.items().first().id);
    check(client.closed() && until([&]{return source->journal->has("closed");}),"the device did not leave across the session");
    check(!ended,"the session ended while it carried USB devices");
    host.stop();viewer.stop();
    qInfo("USB devices over the session tool channel passed%s",quic?" over QUIC":" over TLS");
}

#ifdef Q_OS_LINUX
// An event loop of its own, so a drive is as fast as in the app. until() naps between two looks.
bool meanwhile(const std::function<bool()> &done,int ms) {
    QEventLoop loop;QTimer look;
    QObject::connect(&look,&QTimer::timeout,&loop,[&]{if (done()) loop.quit();});
    QTimer::singleShot(ms,&loop,&QEventLoop::quit);
    look.start(10);
    if (!done()) loop.exec();
    return done();
}
// Only with FLUXDESK_USB_REAL=attach: a device of this computer goes through a
// whole session back to this computer, where the kernel's own USB/IP client
// attaches it, so it is plugged in twice. KEY is what FLUXDESK_USB_REAL=1
// lists, and ENDING how the device leaves while data flows: stop, remove,
// session, cut or unplug, or "denied" for a pkexec that says no. After HELPER,
// "typed" runs the command that people copy, in place of Attach now. HELPER is
// a program that uses the device and judges what arrived. It is called with
//   stranger PORT BUSID   another user asks for the device, and must not get it
//   use FOLDER            the attached device, by its folder in sysfs
//   flow FOLDER           keeps data flowing until the device has left
//   cut tls PORT, cut quic, mend, unplug, plug
//   back                  the device works on this side again
// and says with its exit code whether that went well. It needs root, or a
// pkexec that does not ask.
int attached(const QStringList &words) {
    check(words.size()>=4,"FluxUsbCheck KEY tls|quic ENDING HELPER [typed]");
    const auto key=words[0],ending=words[2],helper=words[3];
    const bool quic=words[1]=="quic";
    const QString devices="/sys/bus/usb/devices/";
    auto begin=[&](const QStringList &arguments){
        auto p=std::make_unique<QProcess>();
        p->setProcessChannelMode(QProcess::ForwardedChannels);p->start(helper,arguments);
        return p;
    };
    auto run=[&](const QStringList &arguments){
        const auto p=begin(arguments);
        const bool ended=meanwhile([&]{return p->state()==QProcess::NotRunning;},60000);
        check(p->error()!=QProcess::FailedToStart,helper+": "+p->errorString());
        check(ended && p->exitStatus()==QProcess::NormalExit && !p->exitCode(),QString("“%1” failed").arg(arguments.join(' ')));
    };
    auto said=[](const QString &program,const QStringList &arguments){
        QProcess p;p.start(program,arguments);
        meanwhile([&]{return p.state()==QProcess::NotRunning;},10000);
        return QString::fromLocal8Bit(p.readAllStandardOutput());
    };
    auto read=[](const QString &file){QFile f(file);return f.open(QIODevice::ReadOnly)?QString::fromLatin1(f.readAll()).trimmed():QString();};
    auto plugged=[&]{const auto names=QDir(devices).entryList(QDir::Dirs|QDir::NoDotAndDotDot);return QSet<QString>(names.begin(),names.end());};
    const auto source=usbSource();
    auto find=[&]()->std::optional<UsbCandidate>{for (const auto &c:look(source,30000)) if (c.key==key) return c;return std::nullopt;};
    const auto candidate=find();
    check(candidate && candidate->unavailable.isEmpty(),candidate?candidate->unavailable:key+" is not among the devices of this computer");
    qInfo().noquote()<<key<<"is"<<candidate->offer.name<<"("+usb::describe(usb::categoryOf(candidate->offer))+") over"<<words[1];
    // Looking at a device of the service resets it. A person takes longer to choose one.
    meanwhile([]{return false;},1000);

    Session session;
    auto &host=session.hostShare,&viewer=session.viewerShare;
    QStringList atHost,atViewer;
    QObject::connect(&host,&UsbShare::notice,&session.context,[&](QString n){atHost.append(n);});
    QObject::connect(&viewer,&UsbShare::notice,&session.context,[&](QString n){atViewer.append(n);});
    // As the session tools do when a session ends.
    QObject::connect(&session.host,&Link::finished,&session.context,[&]{host.close();});
    QObject::connect(&session.viewer,&Link::finished,&session.context,[&]{viewer.close();});
    int offered=0;
    QObject::connect(&host,&UsbShare::offered,&session.context,[&](int id){offered=id;});
    auto stage=[&]{const auto i=host.items();return i.isEmpty()?UsbShare::Stage::Offered:i.first().stage;};
    const auto notices=[&]{return " Host: "+atHost.join(" / ")+" Viewer: "+atViewer.join(" / ");};
    session.start(quic);
    viewer.setSource(source);
    const auto refused=viewer.offer(*candidate);
    check(refused.isEmpty(),refused);
    check(meanwhile([&]{return offered;},10000),"the offer did not cross the session");
    host.accept(offered);
    check(meanwhile([&]{return stage()==UsbShare::Stage::Ready;},10000),"the device did not open."+notices());
    const auto item=host.items().first();
    run({"stranger",QString::number(item.port),item.busid});
    check(stage()==UsbShare::Stage::Ready,"another user got the device, or it left."+notices());

    const auto before=plugged();
    QProcess typed;typed.setProcessChannelMode(QProcess::ForwardedChannels);
    if (words.value(4)=="typed") typed.start("/bin/sh",{"-c",UsbShare::attachCommand(item.port,item.busid)});
    else check(host.attach(item.id),"usbip or pkexec is missing");
    if (ending=="denied") {
        check(meanwhile([&]{return atHost.last().contains("attach command");},30000) && stage()==UsbShare::Stage::Ready,"a refused attach command went unnoticed."+notices());
        qInfo().noquote()<<"Told:"<<atHost.last();
        return 0;
    }
    QElapsedTimer clock;clock.start();
    check(meanwhile([&]{return stage()==UsbShare::Stage::Attached;},20000),"the device was not attached."+notices());
    const auto vendor=QString("%1").arg(candidate->offer.device.vendor,4,16,QChar('0')),product=QString("%1").arg(candidate->offer.device.product,4,16,QChar('0'));
    QString folder;
    // Its configuration would wait for the kernel, which waits for the answers of
    // this process. The folder of an interface shows that one was chosen.
    auto arrived=[&]{
        const auto fresh=plugged()-before;
        for (const auto &name:fresh) if (!name.contains(':') && QFileInfo(devices+name).canonicalFilePath().contains("/vhci_hcd") &&
            read(devices+name+"/idVendor")==vendor && read(devices+name+"/idProduct")==product &&
            std::any_of(fresh.begin(),fresh.end(),[&](const QString &i){return i.startsWith(name+":");})) folder=devices+name;
        return !folder.isEmpty();
    };
    check(meanwhile(arrived,15000),"the kernel does not list the device."+notices());
    qInfo("The kernel lists it as %s, %s Mbit/s, %lld ms after the attach command",qPrintable(QFileInfo(folder).fileName()),qPrintable(read(folder+"/speed")),clock.elapsed());
    const auto line=QString("Bus %1 Device %2: ID %3:%4").arg(read(folder+"/busnum").toInt(),3,10,QChar('0')).arg(read(folder+"/devnum").toInt(),3,10,QChar('0')).arg(vendor,product);
    check(said("lsusb",{}).contains(line),"lsusb does not list "+line);
    const auto ports=said(UsbShare::attachTool(),{"port"});
    check(ports.contains("Port in Use") && (::geteuid() || ports.contains(item.busid)),"usbip port does not list it:\n"+ports);
    run({"use",folder});
    check(stage()==UsbShare::Stage::Attached && !session.ended,"the device left while it was used."+notices());

    const auto flow=begin({"flow",folder});
    meanwhile([]{return false;},1500);
    check(flow->state()==QProcess::Running && stage()==UsbShare::Stage::Attached,"no data flows."+notices());
    clock.restart();
    if (ending=="stop") viewer.remove(viewer.items().first().id);
    else if (ending=="remove") host.remove(item.id);
    else if (ending=="session") session.viewer.stop();
    else if (ending=="cut") run(quic?QStringList{"cut","quic"}:QStringList{"cut","tls",QString::number(session.port)});
    else if (ending=="unplug") run({"unplug"});
    else check(false,"unknown ending");
    check(meanwhile([&]{return !QFileInfo::exists(folder);},ending=="cut"?40000:10000),"the kernel still lists the device."+notices());
    qInfo("The kernel saw it unplugged after %lld ms",clock.elapsed());
    check(meanwhile([&]{return flow->state()==QProcess::NotRunning;},60000),"a program still waits for the device");
    check(host.items().isEmpty() && viewer.items().isEmpty(),"one side still has the device."+notices());
    check(!said(UsbShare::attachTool(),{"port"}).contains(item.busid),"usbip port still lists it");
    check(session.ended==(ending=="session" || ending=="cut"),session.ended?"the session ended too."+notices():"the session goes on");
    if (ending=="cut") run({"mend"});
    if (ending=="unplug") run({"plug"});
    std::optional<UsbCandidate> again;
    for (clock.restart();!(again && again->unavailable.isEmpty()) && clock.elapsed()<15000;) {again=find();meanwhile([]{return false;},50);}
    check(again && again->unavailable.isEmpty(),again?again->unavailable:QString("the device is not back here"));
    qInfo("It can be lent again, %lld ms later",clock.elapsed());
    meanwhile([]{return false;},1000);
    run({"back"});
    qInfo().noquote()<<"Told:"<<notices().trimmed();
    return 0;
}
#endif
// Only with FLUXDESK_USB_REAL=1: what this computer could lend, without opening anything for use.
int real() {
    auto source=usbSource();
    if (!source) {qInfo("This build has no libusb.");return 0;}
    for (const auto &c:source->devices())
        qInfo().noquote()<<c.key<<c.offer.name<<usb::describe(usb::categoryOf(c.offer))<<(c.unavailable.isEmpty()?QString("available"):c.unavailable);
    return 0;
}
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    try {
        if (qEnvironmentVariable("FLUXDESK_USB_REAL")=="1") return real();
#ifdef Q_OS_LINUX
        if (qEnvironmentVariable("FLUXDESK_USB_REAL")=="attach") return attached(app.arguments().mid(1));
#endif
        qputenv("FLUXDESK_USB_INPUT","0");
        codec();policy();offers();server();tunnel();firewall();retries();owners();flood();hurry();cleanup();usbipd();window();
        links(false,false);links(false,true);links(true,false);links(true,true);
    } catch (const std::exception &e) {
        std::fprintf(stderr,"FAILED: %s\n",e.what());
        return 1;
    }
    qInfo("USB devices passed");
    return 0;
}
