#include "usbshare.h"
#include "language.h"
#include "log.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <QtEndian>
#include <deque>
#include <map>
#include <mutex>
#ifdef Q_OS_UNIX
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#include <QSettings>
#endif

namespace flux {
namespace usb {
namespace {
// Names come from the other computer. One line of visible text, nothing that
// reorders or hides what follows.
QString clean(const QString &name) {
    QString out;
    for (const auto c:name) out+=c.isPrint()?c:QChar(' ');
    out=out.simplified();
    while (out.toUtf8().size()>maxName) out.chop(1);
    return out;
}
}
QByteArray encodeOffer(const Offer &o) {
    QByteArray b;
    const auto &d=o.device;
    auto put16=[&](quint16 v){b.append(char(v>>8));b.append(char(v));};
    b.append(char(o.id));b.append(char(d.speed));put16(d.vendor);put16(d.product);put16(d.release);
    for (quint8 v:{d.deviceClass,d.subclass,d.protocol,d.configuration,d.configurations,d.interfaces}) b.append(char(v));
    b.append(char(o.category));b.append(char(o.interfaces.size()));
    for (const auto &i:o.interfaces) for (auto v:i) b.append(char(v));
    const auto name=clean(o.name).toUtf8();
    b.append(char(name.size()));b.append(name);
    return b;
}
bool decodeOffer(QByteArrayView m,Offer &out) {
    if (m.size()<17) return false;
    auto u8=[&](qsizetype i){return quint8(m[i]);};
    auto u16=[&](qsizetype i){return quint16(u8(i)<<8|u8(i+1));};
    Offer o;
    auto &d=o.device;
    o.id=u8(0);d.speed=u8(1);d.vendor=u16(2);d.product=u16(4);d.release=u16(6);
    d.deviceClass=u8(8);d.subclass=u8(9);d.protocol=u8(10);d.configuration=u8(11);d.configurations=u8(12);d.interfaces=u8(13);
    const int category=u8(14),count=u8(15);
    if (!o.id || d.speed>usbip::SuperPlus || d.interfaces>usbip::maxInterfaces || category>quint8(Category::Hub) ||
        count>usbip::maxInterfaces) return false;
    o.category=Category(category);
    const qsizetype at=16+4*count;
    if (m.size()<at+1) return false;
    for (int i=0;i<count;++i) {
        const std::array<quint8,4> f{u8(16+4*i),u8(17+4*i),u8(18+4*i),u8(19+4*i)};
        if (f[3]>quint8(Category::Hub)) return false;
        o.interfaces.append(f);
    }
    const int length=u8(at);
    if (length>maxName || m.size()!=at+1+length) return false;
    const auto raw=m.sliced(at+1,length).toByteArray();
    const auto name=QString::fromUtf8(raw);
    if (name.toUtf8()!=raw) return false;
    o.name=clean(name);
    if (o.name.isEmpty()) o.name=tr("USB device %1:%2").arg(d.vendor,4,16,QChar('0')).arg(d.product,4,16,QChar('0'));
    out=std::move(o);
    return true;
}
Category categoryOf(const Offer &o) {
    auto c=o.device.deviceClass==HubClass?Category::Hub:Category::Other;
    for (const auto &i:o.interfaces) c=strictest(c,interfaceCategory(i[0],i[1],i[2],Category(i[3])));
    return c;
}
bool inputAllowed() {return qEnvironmentVariable("FLUXDESK_USB_INPUT")=="1";}
void addInterface(Offer &o,quint8 cls,quint8 subclass,quint8 protocol,Category report) {
    for (auto &k:o.interfaces) if (k[0]==cls && k[1]==subclass && k[2]==protocol) {
        k[3]=quint8(strictest(Category(k[3]),report));
        return;
    }
    o.interfaces.append({cls,subclass,protocol,quint8(report)});
}
std::optional<quint32> tcpOwner(QByteArrayView table,quint16 port,quint16 peer) {
    // The kernel prints each word of an address as it holds it in memory.
    const auto loopback=[](const QByteArray &field,quint16 want){
        const auto colon=field.indexOf(':');
        if ((colon!=8 && colon!=32) || field.size()!=colon+5) return false;
        bool ok=true;
        QByteArray bytes;
        for (int i=0;i<colon && ok;i+=8) {const quint32 w=field.mid(i,8).toUInt(&ok,16);bytes.append(reinterpret_cast<const char *>(&w),4);}
        const QByteArray v4("\x7f\0\0\1",4);
        return ok && (bytes==v4 || bytes==QByteArray(10,'\0')+"\xff\xff"+v4) && field.sliced(colon+1).toUInt(&ok,16)==want && ok;
    };
    for (const auto &line:table.toByteArray().split('\n')) {
        // "sl local remote state queues timer retransmits uid ...". Only an open
        // connection counts: Linux shows closed ones as root's.
        const auto f=line.simplified().split(' ');
        if (f.size()<8 || f[3]!="01" || !loopback(f[1],peer) || !loopback(f[2],port)) continue;
        bool ok=false;
        const quint32 uid=f[7].toUInt(&ok);
        if (ok) return uid;
    }
    return std::nullopt;
}
}

namespace {
qint32 statusOf(int error) {
    switch (error) {
    case UsbPort::Pipe: return usbip::Stalled;
    case UsbPort::NoDevice: return usbip::Shutdown;
    case UsbPort::Timeout: return usbip::TimedOut;
    case UsbPort::TooMuch: return usbip::Overflow;
    case UsbPort::Busy: return usbip::Busy;
    case UsbPort::NoMemory: return usbip::NoMemory;
    case UsbPort::Param: case UsbPort::Access: case UsbPort::NotFound: case UsbPort::NotSupported: return usbip::Invalid;
    default: return error>=0?qint32(usbip::Ok):qint32(usbip::Protocol);
    }
}
qint32 statusOf(UsbPort::Status status) {
    switch (status) {
    case UsbPort::Completed: return usbip::Ok;
    case UsbPort::TimedOut: return usbip::TimedOut;
    case UsbPort::Cancelled: return usbip::Unlinked;
    case UsbPort::Stall: return usbip::Stalled;
    case UsbPort::Gone: return usbip::Shutdown;
    case UsbPort::Overflow: return usbip::Overflow;
    default: return usbip::Protocol;
    }
}
// Held while a device goes back to this computer.
std::mutex &returning() {static std::mutex lock;return lock;}
}

struct UsbServer::State {
    UsbServer *self;
    std::unique_ptr<UsbPort> port;
    // Transfers end on another thread, also when the server has gone.
    struct Gate {std::mutex lock;UsbServer *server=nullptr;};
    std::shared_ptr<Gate> gate=std::make_shared<Gate>();
    QVector<usb::Configuration> configurations;
    int active=0;
    QHash<int,int> alternates;
    QHash<quint8,usb::Endpoint> endpoints;
    QVector<int> claimed,detached;
    struct Served {usbip::Request request;quint64 transfer=0;quint32 unlink=0;};
    QHash<quint32,Served> served;
    QHash<quint64,quint32> transfers;
    quint64 next=0;
    bool closed=false,used=false;
    const usb::Configuration *configuration(int value) const {
        for (const auto &c:configurations) if (c.value==value) return &c;
        return nullptr;
    }
    void map() {
        endpoints.clear();
        if (const auto *c=configuration(active))
            for (const auto &i:c->interfaces) if (i.alternate==alternates.value(i.number,0))
                for (const auto &e:i.endpoints) endpoints.insert(e.address,e);
    }
    QString claimAll() {
        QVector<int> numbers;
        if (const auto *c=configuration(active)) for (const auto &i:c->interfaces) if (!numbers.contains(i.number)) numbers.append(i.number);
        for (int n:numbers) {
            if (port->driverActive(n)) {
                // macOS and Windows keep a device their own driver uses.
                if (!port->canDetach() || port->detach(n)<0) {releaseAll();return tr("A driver of this computer is using it.");}
                if (!detached.contains(n)) detached.append(n);
            }
            if (const int e=port->claim(n);e<0) {
                releaseAll();
                return e==UsbPort::Busy || e==UsbPort::Access ? tr("Another program is using it.") : tr("It could not be claimed.");
            }
            claimed.append(n);
        }
        alternates.clear();map();
        return {};
    }
    void releaseAll() {for (int n:std::exchange(claimed,{})) port->release(n);}
    void answer(const usbip::Request &q,qint32 status) {emit self->reply(usbip::failure(q,status));}
    qint32 configure(int value) {
        if (value==active) return usbip::Ok;
        if (value && !configuration(value)) return usbip::Invalid;
        releaseAll();
        if (const int e=port->setConfiguration(value);e<0) {claimAll();return statusOf(e);}
        active=value;
        if (!claimAll().isEmpty()) {emit self->lost(tr("This computer took the device back."));return usbip::Protocol;}
        return usbip::Ok;
    }
    qint32 choose(int interface,int alternate) {
        if (!claimed.contains(interface)) return usbip::Invalid;
        if (const int e=port->setAlternate(interface,alternate);e<0) return statusOf(e);
        alternates[interface]=alternate;map();
        return usbip::Ok;
    }
    void control(usbip::Request q) {
        const quint8 type=q.setup[0],request=q.setup[1];
        const quint16 value=q.setup[2]|q.setup[3]<<8,index=q.setup[4]|q.setup[5]<<8,length=q.setup[6]|q.setup[7]<<8;
        if (length!=q.length || (length && bool(type&0x80)!=q.in())) return answer(q,usbip::Invalid);
        // Requests that change how the device is set up go through the system,
        // which keeps its own view of the device in step.
        if (type==0x00 && request==5) return answer(q,usbip::Ok); // The address here stays.
        if (type==0x00 && request==9) return answer(q,configure(value&0xff));
        if (type==0x01 && request==11) return answer(q,choose(index&0xff,value&0xff));
        if (type==0x02 && request==1 && value==0) return answer(q,statusOf(port->clearHalt(quint8(index))));
        if (type==0x23 && request==3 && value==4) {
            const int e=port->reset();
            alternates.clear();map();
            answer(q,statusOf(e));
            if (e==UsbPort::NoDevice || e==UsbPort::NotFound) emit self->lost(tr("It left after a reset."));
            return;
        }
        UsbPort::Transfer t;t.type=UsbPort::Control;t.endpoint=q.in()?0x80:0;
        t.buffer=QByteArray(reinterpret_cast<const char *>(q.setup.data()),8)+(q.in()?QByteArray(length,'\0'):q.data);
        start(std::move(q),std::move(t));
    }
    void transfer(usbip::Request q) {
        const quint8 address=quint8(q.ep|(q.in()?0x80:0));
        const auto e=endpoints.constFind(address);
        if (e==endpoints.cend() || !e->type() || (e->type()==1)!=q.isochronous()) return answer(q,usbip::Invalid);
        UsbPort::Transfer t;t.endpoint=address;
        t.type=e->type()==1?UsbPort::Isochronous:e->type()==2?UsbPort::Bulk:UsbPort::Interrupt;
        if (q.isochronous()) {
            // The port packs packets one after another. USB/IP has them at offsets.
            qsizetype total=0;
            for (const auto &p:q.iso) {t.packets.append(p.length);total+=p.length;}
            if (q.in()) t.buffer=QByteArray(total,'\0');
            else for (const auto &p:q.iso) t.buffer+=q.data.mid(p.offset,p.length);
        } else t.buffer=q.in()?QByteArray(qsizetype(q.length),'\0'):q.data;
        t.zeroPacket=!q.in() && (q.flags&usbip::zeroPacket);
        start(std::move(q),std::move(t));
    }
    void start(usbip::Request q,UsbPort::Transfer t) {
        const quint64 id=t.id=++next;
        const quint32 seqnum=q.seqnum;
        q.data.clear();
        served.insert(seqnum,{std::move(q),id,0});transfers.insert(id,seqnum);
        const int e=port->submit(std::move(t),[gate=gate,id](UsbPort::Result r){
            std::lock_guard guard(gate->lock);
            if (auto *server=gate->server)
                QMetaObject::invokeMethod(server,[server,id,r=std::move(r)]() mutable {server->s->finish(id,std::move(r));},Qt::QueuedConnection);
        });
        if (e>=0) return;
        transfers.remove(id);
        const auto request=served.take(seqnum).request;
        answer(request,statusOf(e));
        if (e==UsbPort::NoDevice) emit self->lost(tr("It was unplugged."));
    }
    void finish(quint64 id,UsbPort::Result r) {
        const auto t=transfers.constFind(id);
        if (t==transfers.cend()) return;
        const auto seqnum=*t;transfers.erase(t);
        const auto done=served.take(seqnum);
        const auto &q=done.request;
        if (done.unlink && r.status==UsbPort::Cancelled) {emit self->reply(usbip::unlinked(done.unlink,usbip::Unlinked));return;}
        usbip::Reply a;a.seqnum=seqnum;a.packets=q.packets;a.status=statusOf(r.status);
        if (q.isochronous()) {
            qsizetype at=0;
            for (int i=0;i<q.iso.size();++i) {
                const auto &p=q.iso[i];
                const auto got=i<r.packets.size()?r.packets[i]:std::pair<int,UsbPort::Status>{0,UsbPort::Failed};
                quint32 actual=quint32(qBound(0,got.first,int(p.length)));
                if (q.in()) {const auto bytes=r.data.mid(at,actual);actual=quint32(bytes.size());a.data+=bytes;}
                at+=p.length;
                const qint32 status=statusOf(got.second);
                a.iso.append({p.offset,p.length,actual,status});a.actual+=actual;
                if (status) ++a.errors;
            }
        } else {
            a.actual=quint32(qBound(qint64(0),qint64(r.actual),qint64(q.length)));
            if (q.in()) {a.data=r.data.left(a.actual);a.actual=quint32(a.data.size());}
            if (!a.status && q.in() && (q.flags&usbip::shortNotOk) && a.actual<q.length) a.status=usbip::ShortRead;
        }
        emit self->reply(a);
        if (done.unlink) emit self->reply(usbip::unlinked(done.unlink,usbip::Ok));
        if (r.status==UsbPort::Gone) emit self->lost(tr("It was unplugged."));
    }
};
UsbServer::UsbServer(std::unique_ptr<UsbPort> port):s(std::make_unique<State>()) {
    s->self=this;s->port=std::move(port);s->gate->server=this;
}
UsbServer::~UsbServer() {close();}
QString UsbServer::open() {
    if (s->closed) return tr("It was closed.");
    {std::lock_guard wait(returning());} // It may still be on its way back from the last time.
    auto &p=*s->port;
    const auto device=p.descriptor(1,0);
    if (device.size()<18 || quint8(device[1])!=1) return tr("It did not describe itself.");
    for (int i=0;i<quint8(device[17]);++i) {
        usb::Configuration c;
        const auto bytes=p.descriptor(2,quint8(i));
        if (!bytes.isEmpty() && usb::parseConfiguration(bytes,c) && c.value) s->configurations.append(c);
    }
    s->active=p.configuration();
    if (s->active<0) return tr("It does not answer.");
    return s->claimAll();
}
void UsbServer::submit(usbip::Request q) {
    if (s->closed) return;
    s->used=true;
    if (q.ep) s->transfer(std::move(q));
    else s->control(std::move(q));
}
void UsbServer::unlink(const usbip::Request &q) {
    if (s->closed) return;
    const auto it=s->served.find(q.unlink);
    if (it==s->served.end() || it->unlink) {emit reply(usbip::unlinked(q.seqnum,usbip::Ok));return;}
    it->unlink=q.seqnum;
    s->port->cancel(it->transfer);
}
void UsbServer::close() {
    if (s->closed) return;
    s->closed=true;
    {std::lock_guard guard(s->gate->lock);s->gate->server=nullptr;}
    s->served.clear();s->transfers.clear();
    // Every transfer ends first. Then the interfaces go back to the drivers
    // that had them. That takes a while, and a driver may wait for a device
    // which another computer lends to this one, so nobody waits for it here.
    QThreadPool::globalInstance()->start([port=std::shared_ptr<UsbPort>(std::move(s->port)),claimed=std::exchange(s->claimed,{}),
                                          detached=std::exchange(s->detached,{}),used=s->used]() mutable {
        std::lock_guard guard(returning());
        port->stop();
        for (int n:claimed) port->release(n);
        // It may be in the middle of something, such as a drive that still wants to
        // send the rest of a file. A driver here would wait long for its answer.
        if (used && port->canDetach()) port->reset();
        for (int n:detached) port->attach(n);
        port.reset();
    });
}

namespace {
bool readUpTo(QTcpSocket &s,QByteArray &into,qsizetype size,int ms) {
    QElapsedTimer clock;clock.start();
    while (into.size()<size) {
        if (!s.bytesAvailable() && !s.waitForReadyRead(int(qMax<qint64>(1,ms-clock.elapsed())))) return false;
        into+=s.read(size-into.size());
        if (clock.elapsed()>ms && into.size()<size) return false;
    }
    return true;
}
// Imports one device from the service. Empty, or why it failed.
QString import(QTcpSocket &s,quint16 port,const QByteArray &busid,usbip::Device &device) {
    s.setProxy(QNetworkProxy::NoProxy);
    s.connectToHost(QHostAddress::LocalHost,port);
    if (!s.waitForConnected(1500)) return tr("The USB/IP service of this computer does not answer.");
    s.write(usbip::importRequest(busid));
    QByteArray head,body;
    quint16 code=0;quint32 status=1;
    if (!readUpTo(s,head,8,3000) || usbip::parseOperation(head,code,status)!=8 || code!=usbip::RepImport)
        return tr("The USB/IP service of this computer did not answer.");
    if (status) return tr("The USB/IP service keeps it for someone else.");
    if (!readUpTo(s,body,usbip::recordSize,3000) || usbip::parseRecord(body,device,false)!=usbip::recordSize || device.busid!=busid)
        return tr("The USB/IP service answered for another device.");
    return {};
}
usbip::Request ask(quint32 seqnum,quint32 devid,quint8 type,quint8 request,quint16 value,quint16 index,quint16 length) {
    usbip::Request q;
    q.seqnum=seqnum;q.devid=devid;q.direction=1;q.length=length;
    q.setup={type,request,quint8(value),quint8(value>>8),quint8(index),quint8(index>>8),quint8(length),quint8(length>>8)};
    return q;
}
// A device of the system's USB/IP service. Requests keep numbers of their
// own here, since the service and the other computer count separately.
class UsbipdDevice final : public UsbDevice {
public:
    UsbipdDevice(QByteArray busid,quint16 port):busid(std::move(busid)),port(port) {}
    ~UsbipdDevice() override {close();}
    QString open() override {
        usbip::Device d;
        if (auto why=import(socket,port,busid,d);!why.isEmpty()) return why;
        // Requests are small and must not wait for the answer to an earlier one.
        socket.setSocketOption(QAbstractSocket::LowDelayOption,1);
        devid=d.busnum<<16|d.devnum;
        connect(&socket,&QTcpSocket::readyRead,this,[this]{read();});
        connect(&socket,&QTcpSocket::disconnected,this,[this]{fail(tr("The USB/IP service of this computer let it go."));});
        return {};
    }
    void submit(usbip::Request q) override {
        if (closed) return;
        const quint32 host=q.seqnum,local=++next;
        q.seqnum=local;q.devid=devid;
        socket.write(usbip::encode(q));
        q.data.clear();
        sent.insert(local,{host,std::move(q)});locals.insert(host,local);
    }
    void unlink(const usbip::Request &q) override {
        if (closed) return;
        const auto it=locals.constFind(q.unlink);
        if (it==locals.cend()) {emit reply(usbip::unlinked(q.seqnum,usbip::Ok));return;}
        usbip::Request u;u.command=usbip::CmdUnlink;u.seqnum=++next;u.devid=devid;u.unlink=*it;
        socket.write(usbip::encode(u));
        sent.insert(u.seqnum,{q.seqnum,u});
    }
    // The device stays with the service, which keeps it for the next import.
    void close() override {
        if (closed) return;
        closed=true;
        socket.disconnect(this);socket.abort();
        sent.clear();locals.clear();
    }
private:
    void fail(const QString &why) {
        if (closed) return;
        close();
        emit lost(why);
    }
    void read() {
        input+=socket.readAll();
        while (!closed) {
            quint32 command=0,seqnum=0;
            if (!usbip::peek(input,command,seqnum)) return;
            const auto it=sent.constFind(seqnum);
            usbip::Reply r;
            const qsizetype n=it==sent.cend()?-1:usbip::parse(input,it->request,r);
            if (n<0) return fail(tr("The USB/IP service of this computer sent something invalid."));
            if (!n) return;
            input.remove(0,n);
            const auto done=sent.take(seqnum);
            if (r.command==usbip::RetSubmit) locals.remove(done.host);
            else if (const auto taken=sent.constFind(done.request.unlink);taken!=sent.cend()) {
                // The service answers a submit before its unlink, so this one gets no
                // answer any more. Linux then passes on how the device ended it, and
                // that is success if it was done just before.
                locals.remove(taken->host);sent.erase(taken);
                r.status=usbip::Unlinked;
            } else r.status=usbip::Ok;
            r.seqnum=done.host;
            emit reply(r);
        }
    }
    struct Sent {quint32 host=0;usbip::Request request;};
    QTcpSocket socket;
    QByteArray busid,input;
    quint16 port;
    quint32 devid=0,next=0;
    QHash<quint32,Sent> sent;          // By the service's number.
    QHash<quint32,quint32> locals;     // The service's number of each submit of the other computer.
    bool closed=false;
};
// Where a device is plugged in. The service and libusb may both know it.
QString place(const QString &key) {return key.startsWith("usbipd:")?key.mid(7):key;}
class UsbipdSource final : public UsbSource {
public:
    explicit UsbipdSource(quint16 port):port(port) {}
    QVector<UsbCandidate> devices() override {
        QVector<UsbCandidate> out;
        QTcpSocket s;s.setProxy(QNetworkProxy::NoProxy);
        s.connectToHost(QHostAddress::LocalHost,port);
        if (!s.waitForConnected(500)) {
            qCDebug(lcUsb).noquote()<<"The USB/IP service on port"<<port<<"does not answer:"<<s.errorString();
            return out;
        }
        s.write(usbip::operation(usbip::ReqDevlist));
        QByteArray b;
        quint16 code=0;quint32 status=1;
        if (!readUpTo(s,b,12,3000) || usbip::parseOperation(b,code,status)!=8 || code!=usbip::RepDevlist || status) return out;
        const quint32 count=qMin<quint32>(qFromBigEndian<quint32>(b.constData()+8),64);
        QVector<usbip::Device> listed;
        for (quint32 i=0;i<count;++i) {
            b.clear();
            usbip::Device d;
            if (!readUpTo(s,b,usbip::recordSize,3000) || quint8(b[311])>usbip::maxInterfaces ||
                !readUpTo(s,b,usbip::recordSize+4*quint8(b[311]),3000) || usbip::parseRecord(b,d,true)<=0) break;
            listed.append(d);
        }
        s.abort();
        for (const auto &d:std::as_const(listed)) out.append(inspect(d));
        return out;
    }
    std::unique_ptr<UsbDevice> device(const QString &key) override {
        if (!key.startsWith("usbipd:")) return {};
        return std::make_unique<UsbipdDevice>(key.mid(7).toLatin1(),port);
    }
private:
    // The list has neither names nor HID reports. A short import reads them.
    UsbCandidate inspect(const usbip::Device &listed) {
        UsbCandidate c;
        c.key="usbipd:"+QString::fromLatin1(listed.busid);
        auto &o=c.offer;
        o.device=listed;o.device.path.clear();o.device.busid.clear();o.device.classes.clear();
        o.name=tr("USB device %1:%2").arg(listed.vendor,4,16,QChar('0')).arg(listed.product,4,16,QChar('0'));
        for (const auto &k:listed.classes) usb::addInterface(o,k[0],k[1],k[2],k[0]==usb::HidClass?usb::Category::Input:usb::Category::Other);
        QTcpSocket s;usbip::Device d;
        if (auto why=import(s,port,listed.busid,d);!why.isEmpty()) {c.unavailable=why;return c;}
        const quint32 devid=d.busnum<<16|d.devnum;
        quint32 seqnum=0;
        QByteArray in;
        auto answer=[&](const usbip::Request &q)->QByteArray{
            s.write(usbip::encode(q));
            usbip::Reply r;
            for (qsizetype n=0;!(n=usbip::parse(in,q,r));) {
                if (!s.waitForReadyRead(2000)) return {};
                in+=s.readAll();
            }
            const auto n=usbip::parse(in,q,r);
            if (n<0) return {};
            in.remove(0,n);
            return r.status?QByteArray():r.data;
        };
        auto get=[&](quint8 type,quint16 value,quint16 index,quint16 length){return answer(ask(++seqnum,devid,type,6,value,index,length));};
        auto text=[&](quint8 index){
            if (!index) return QString();
            const auto b=get(0x80,0x0300|index,0x0409,255);
            if (b.size()<4 || quint8(b[1])!=3) return QString();
            return QString::fromUtf16(reinterpret_cast<const char16_t *>(b.constData()+2),(b.size()-2)/2).trimmed();
        };
        const auto device=get(0x80,0x0100,0,18);
        if (device.size()==18) {
            const auto maker=text(quint8(device[14])),product=text(quint8(device[15]));
            if (!product.isEmpty()) o.name=maker.isEmpty() || product.startsWith(maker)?product:maker+" "+product;
        }
        const auto head=get(0x80,0x0200,0,9);
        usb::Configuration config;
        if (head.size()==9 && usb::parseConfiguration(get(0x80,0x0200,0,qFromLittleEndian<quint16>(head.constData()+2)),config)) {
            // Linux takes the configuration from a device when usbip gets it, and an
            // interface tells what it reports only in one. Without that a security
            // key would count as a keyboard. The client chooses it again later.
            if (!listed.configuration && config.value && std::any_of(config.interfaces.begin(),config.interfaces.end(),[](const auto &i){return i.cls==usb::HidClass;})) {
                auto q=ask(++seqnum,devid,0x00,9,config.value,0,0);q.direction=0;
                answer(q);
            }
            o.interfaces.clear();
            for (const auto &i:config.interfaces)
                usb::addInterface(o,i.cls,i.subclass,i.protocol,i.cls!=usb::HidClass?usb::Category::Other:
                                  i.report?usb::reportCategory(get(0x81,0x2200,i.number,i.report)):usb::Category::Input);
        }
        s.abort();
        return c;
    }
    quint16 port;
};
// Devices of several sources. One that the service has is not taken from it again by libusb.
class Sources final : public UsbSource {
public:
    QVector<std::shared_ptr<UsbSource>> parts;
    QVector<UsbCandidate> devices() override {
        QVector<UsbCandidate> out;
        QSet<QString> seen;
        for (const auto &part:std::as_const(parts)) for (const auto &c:part->devices()) {
            const auto where=place(c.key);
            if (seen.contains(where)) continue;
            seen.insert(where);out.append(c);
        }
        return out;
    }
    std::unique_ptr<UsbDevice> device(const QString &key) override {
        for (const auto &part:std::as_const(parts)) if (auto d=part->device(key)) return d;
        return {};
    }
};
}
#ifdef FLUX_LIBUSB
std::shared_ptr<UsbSource> libusbSource();
#endif
std::shared_ptr<UsbSource> usbipdSource(quint16 port) {return std::make_shared<UsbipdSource>(port);}
std::shared_ptr<UsbSource> usbSource() {
    auto all=std::make_shared<Sources>();
    all->parts.append(usbipdSource());
#ifdef FLUX_LIBUSB
    if (auto s=libusbSource()) all->parts.append(std::move(s));
#endif
    return all;
}

namespace {
using usb::Reason;
// The client's driver addresses the device with this bus and its id.
constexpr quint32 bus=1;
constexpr qint64 maxQueued=2<<20; // Pieces waiting for credit before the host stops reading its client.
// How the log names a device: its name and its vendor and product IDs.
QString named(const QString &name,const usbip::Device &d) {
    return QString("\"%1\" (%2:%3)").arg(name).arg(d.vendor,4,16,QChar('0')).arg(d.product,4,16,QChar('0'));
}
}
struct UsbShare::State {
    UsbShare *self;
    bool host=false,dead=false;
    std::shared_ptr<UsbSource> source;
    struct Device {
        int id=0;
        Stage stage=Stage::Offered;
        QString name;
        usb::Category category=usb::Category::Other;
        qint64 waiting=0;                // Bytes of its pieces that wait for credit.
        // The viewer's side.
        QString key;
        UsbCandidate candidate;
        std::unique_ptr<UsbDevice> lent;
        QHash<quint32,qint64> busy;      // Submits being served, with their size.
        QHash<quint32,quint32> unlinks;  // Unlinks being served, with their submit.
        qint64 busyBytes=0;
        // The host's side.
        usb::Offer offer;
        QPointer<QTcpServer> server;
        QPointer<QTcpSocket> client;
        QPointer<QProcess> tool;
        QByteArray busid,input;
        bool imported=false,asked=false,paused=false;
        int strikes=0;
        QHash<quint32,usbip::Request> pending;  // Submits waiting for the viewer, without their data.
        QHash<quint32,quint32> unlinking;       // Unlinks waiting for the viewer, with their submit.
        qint64 pendingBytes=0;
    };
    std::map<int,std::unique_ptr<Device>> devices;
    // Pieces of requests or replies wait here for credit, in order.
    struct Piece {int id;QByteArray bytes;bool last;};
    std::deque<Piece> queue;
    qint64 queued=0;
    bool midway=false;
    int unacked=0,received=0;
    QTimer flush,later;
    QElapsedTimer slice;
    int hurried=0;        // Messages since `slice` began.
    // A request or reply arriving in pieces.
    int assembling=-1;
    bool dropping=false;
    QByteArray partial;
    int lastOffer=0,nextId=0;
    UsbShare::Owner owner;
    quint32 root=0,me=0;  // Users that may import, as the owner shows them.

    Device *find(int id) {
        const auto it=devices.find(id);
        return it==devices.end()?nullptr:it->second.get();
    }
    bool live(const Device &d) const {return host?d.stage==Stage::Attached:d.stage==Stage::Ready;}
    QString about(const Device &d) const {return named(d.name,host?d.offer.device:d.candidate.offer.device);}
    void control(char type,int id,QByteArray tail={}) {
        if (dead) return;
        QByteArray m(1,type);m.append(char(id));m.append(tail);
        emit self->send(m);
    }
    void post(int id,const QByteArray &pdu) {
        if (dead) return;
        auto *d=find(id);
        for (qsizetype at=0;at<pdu.size();at+=usb::piece) {
            const bool last=at+usb::piece>=pdu.size();
            QByteArray m;m.reserve(3+qMin<qsizetype>(usb::piece,pdu.size()-at));
            m.append(char(usb::Urb));m.append(char(id));m.append(char(last?0:1));m.append(pdu.constData()+at,qMin<qsizetype>(usb::piece,pdu.size()-at));
            queued+=m.size();
            if (d) d->waiting+=m.size();
            queue.push_back({id,std::move(m),last});
        }
        pump();
    }
    void count() {
        if (!slice.isValid() || slice.elapsed()>=100) {slice.start();hurried=0;}
        ++hurried;
    }
    void pump() {
        while (!dead && unacked<usb::window && !queue.empty()) {
            if (hurried>=usb::hurry && slice.elapsed()<100) {if (!later.isActive()) later.start(int(100-slice.elapsed()));return;}
            count();
            auto p=std::move(queue.front());queue.pop_front();
            queued-=p.bytes.size();midway=!p.last;++unacked;
            if (auto *d=find(p.id)) d->waiting-=p.bytes.size();
            emit self->send(p.bytes);
        }
        if (host && queued<maxQueued) for (auto &[id,d]:devices) if (d->paused) wake(id);
    }
    // A device that leaves loses what still waits for credit, except the rest
    // of a piece in flight. The other side expects it complete.
    void purge(int id) {
        auto it=queue.begin();
        if (midway) while (it!=queue.end()) {const bool last=it->last;++it;if (last) break;}
        while (it!=queue.end()) {
            if (it->id==id) {queued-=it->bytes.size();it=queue.erase(it);}
            else ++it;
        }
    }
    void credit(bool now) {
        if (!received || dead) return;
        if (!now && received<usb::window/2) {if (!flush.isActive()) flush.start();return;}
        QByteArray m(1,usb::Credit);m.append(char(received>>8));m.append(char(received));
        received=0;count();
        emit self->send(m);
    }
    void wake(int id) {QMetaObject::invokeMethod(self,[this,id]{read(id);},Qt::QueuedConnection);}
    QString farewell(const Device &d,Reason why,bool here) const {
        const auto &n=d.name;
        if (host) switch (why) {
            case Reason::Stopped: return here?tr("%1 was removed.").arg(n):tr("The other person took back %1.").arg(n);
            case Reason::Unplugged: return tr("%1 was unplugged on the other computer.").arg(n);
            case Reason::Unavailable: return tr("%1 could not be opened on the other computer.").arg(n);
            case Reason::Detached: return tr("%1 was detached here.").arg(n);
            case Reason::Busy: return tr("%1 stopped after too many requests.").arg(n);
            case Reason::Blocked: return tr("Blocked %1.").arg(n);
            default: return tr("%1 stopped. The USB/IP messages were invalid.").arg(n);
        }
        switch (why) {
        case Reason::Stopped: return here?tr("%1 is back on this computer.").arg(n):tr("The other person removed %1. It is back on this computer.").arg(n);
        case Reason::Unplugged: return tr("%1 was unplugged.").arg(n);
        case Reason::Unavailable: return tr("%1 could not be shared.").arg(n);
        case Reason::Detached: return tr("%1 was detached on the other computer. It is back on this computer.").arg(n);
        case Reason::Busy: return tr("The other computer cannot take %1 now.").arg(n);
        case Reason::Blocked: return tr("The other computer blocked %1.").arg(n);
        default: return tr("%1 stopped. The USB/IP messages were invalid.").arg(n);
        }
    }
    // Ends one device. `tell` sends the reason to the other side.
    void end(Device &d,Reason why,bool tell,bool here,QString text={},bool quiet=false) {
        const int id=d.id;
        if (text.isEmpty() && !quiet) text=farewell(d,why,here);
        const auto line=QString("USB device %1 %2 ended: %3").arg(about(d),host?"from the other computer":"offered to the other computer",
                                                                 text.isEmpty()?tr("USB sharing closed."):text);
        if (why==Reason::Stopped || why==Reason::Detached) qCInfo(lcUsb).noquote()<<line;
        else qCWarning(lcUsb).noquote()<<line;
        if (assembling==id) {dropping=true;partial.clear();}
        purge(id);
        if (host) {
            if (d.client) {
                if (d.imported) takeLeave(d);
                else letGo(d.client);
            }
            if (d.server) {d.server->close();d.server->deleteLater();}
            if (d.tool && d.tool->state()!=QProcess::NotRunning) d.tool->kill();
        } else if (d.lent) {
            d.lent->close();
            // It may be the sender of the signal that ends it.
            d.lent.release()->deleteLater();
        }
        if (tell) control(usb::End,id,QByteArray(1,char(why)));
        devices.erase(id);
        emit self->changed();
        if (!text.isEmpty()) emit self->notice(text);
    }
    void letGo(QTcpSocket *socket) {
        socket->disconnect(self);
        QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
        socket->disconnectFromHost();
        if (socket->state()!=QAbstractSocket::UnconnectedState)
            QTimer::singleShot(2000,socket,[socket]{socket->abort();socket->deleteLater();});
        else socket->deleteLater();
    }
    // The client's driver hears about everything it asked for, then sees the device
    // leave. A transfer that is still open when the connection closes makes it wait for
    // seconds, and can hang in Linux 7.0 for good. So what was still on its way here gets
    // an answer too, for a moment. The socket may outlive the session for that.
    void takeLeave(Device &d) {
        QTcpSocket *const socket=d.client;
        socket->disconnect(self);socket->setParent(nullptr);
        struct Rest {QByteArray input;QSet<quint32> told;};
        const auto rest=std::make_shared<Rest>(Rest{std::move(d.input),{}});
        const auto say=[socket,rest](const usbip::Reply &r){
            if (rest->told.contains(r.seqnum)) return;
            rest->told.insert(r.seqnum);
            socket->write(usbip::encode(r));
        };
        for (auto it=d.unlinking.cbegin();it!=d.unlinking.cend();++it)
            say(usbip::unlinked(it.key(),d.pending.remove(it.value())?usbip::Unlinked:usbip::Ok));
        for (const auto &q:std::as_const(d.pending)) say(usbip::failure(q,usbip::Shutdown));
        const auto late=[socket,rest,say]{
            rest->input+=socket->readAll();
            usbip::Request q;
            for (qsizetype used;(used=usbip::parse(rest->input,q))>0;rest->input.remove(0,used))
                say(q.command==usbip::CmdUnlink?usbip::unlinked(q.seqnum,usbip::Ok):usbip::failure(q,usbip::Shutdown));
            socket->flush();
        };
        late();
        if (socket->state()==QAbstractSocket::UnconnectedState) {socket->deleteLater();return;}
        QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
        QObject::connect(socket,&QTcpSocket::readyRead,socket,late);
        QTimer::singleShot(100,socket,[socket]{socket->disconnectFromHost();});
        QTimer::singleShot(2000,socket,[socket]{socket->abort();socket->deleteLater();});
    }
    void closeAll(bool tell) {
        while (!devices.empty()) end(*devices.begin()->second,tell?Reason::Broken:Reason::Stopped,tell,true,{},true);
        queue.clear();queued=0;midway=false;unacked=received=0;flush.stop();later.stop();
        assembling=-1;dropping=false;partial.clear();
    }
    void broken() {
        if (dead) return;
        qCWarning(lcUsb)<<"USB sharing stopped: the other computer sent an invalid message.";
        closeAll(true);
        dead=true;
        emit self->notice(tr("USB devices stopped. The other computer sent something invalid."));
    }
    void piece(const QByteArray &m) {
        if (m.size()<4 || quint8(m[2])>1) return broken();
        const int id=quint8(m[1]);
        const bool more=m[2];
        ++received;
        // A sender finishes one request or reply before it starts the next.
        if (assembling>=0 && assembling!=id) return broken();
        if (assembling<0) {
            assembling=id;partial.clear();
            const auto *d=find(id);
            dropping=!d || !live(*d);
        }
        if (!dropping) {
            if (partial.size()+m.size()-3>usbip::maxMessage) return broken();
            partial.append(m.constData()+3,m.size()-3);
        }
        if (!more) {
            assembling=-1;
            const auto pdu=std::exchange(partial,{});
            if (!std::exchange(dropping,false)) if (auto *d=find(id)) host?fromViewer(*d,pdu):fromHost(*d,pdu);
        }
        credit(false);
    }
    // The viewer's side.
    void fromHost(Device &d,const QByteArray &pdu) {
        usbip::Request q;
        if (usbip::parse(pdu,q)!=pdu.size() || d.busy.contains(q.seqnum) || d.unlinks.contains(q.seqnum))
            return end(d,Reason::Broken,true,true);
        // Answers count until they leave with the host's credit. The host never
        // lets more wait than fits here, so one that asks on without taking its
        // answers loses the device.
        const qint64 size=q.command==usbip::CmdUnlink?0:qint64(q.length)+q.iso.size()*16;
        if (d.waiting && d.busyBytes+d.waiting+size>usb::maxServedBytes) return end(d,Reason::Busy,true,true);
        if (q.command==usbip::CmdUnlink) {
            if (!d.busy.contains(q.unlink)) return post(d.id,usbip::encode(usbip::unlinked(q.seqnum,usbip::Ok)));
            d.unlinks.insert(q.seqnum,q.unlink);
            d.lent->unlink(q);
            return;
        }
        if (d.busy.size()>=usb::maxServed || d.busyBytes+size>usb::maxServedBytes)
            return post(d.id,usbip::encode(usbip::failure(q,usbip::NoMemory)));
        d.busy.insert(q.seqnum,size);d.busyBytes+=size;
        d.lent->submit(std::move(q));
    }
    void replied(Device &d,const usbip::Reply &r) {
        if (r.command==usbip::RetUnlink) {
            const auto target=d.unlinks.take(r.seqnum);
            if (r.status==usbip::Unlinked) d.busyBytes-=d.busy.take(target);
        } else d.busyBytes-=d.busy.take(r.seqnum);
        post(d.id,usbip::encode(r));
    }
    void open(Device &d) {
        d.stage=Stage::Opening;
        auto device=source?source->device(d.key):nullptr;
        const QString why=device?device->open():tr("It is no longer connected.");
        if (!why.isEmpty()) {
            if (device) device->close();
            return end(d,Reason::Unavailable,true,true,tr("%1 could not be shared. %2").arg(d.name,why));
        }
        const int id=d.id;
        QObject::connect(device.get(),&UsbDevice::reply,self,[this,id](const usbip::Reply &r){if (auto *x=find(id)) replied(*x,r);});
        QObject::connect(device.get(),&UsbDevice::lost,self,[this,id](QString why){
            if (auto *x=find(id)) end(*x,Reason::Unplugged,true,true,tr("%1 left. %2").arg(x->name,why));
        });
        d.lent=std::move(device);d.stage=Stage::Ready;
        qCInfo(lcUsb).noquote()<<"Lent USB device"<<about(d)<<"at"<<d.key<<"to the other computer.";
        control(usb::Ready,id);
        emit self->changed();
        emit self->notice(tr("%1 is in use on the other computer until you stop sharing it.").arg(d.name));
    }
    // The host's side.
    void offered(QByteArrayView m) {
        usb::Offer o;
        if (!usb::decodeOffer(m,o) || o.id<=lastOffer) return broken();
        lastOffer=o.id;
        o.category=usb::categoryOf(o);
        if (usb::verdict(o.category,usb::inputAllowed())==usb::Verdict::Block) {
            qCInfo(lcUsb).noquote()<<"Refused USB device"<<named(o.name,o.device)<<"from the other computer:"<<usb::describe(o.category)<<"devices are blocked.";
            control(usb::End,o.id,QByteArray(1,char(Reason::Blocked)));
            emit self->notice(tr("Blocked %1. %2 devices are not used from another computer.").arg(o.name,usb::describe(o.category)));
            return;
        }
        if (devices.size()>=usb::maxDevices) {
            control(usb::End,o.id,QByteArray(1,char(Reason::Busy)));
            emit self->notice(tr("Remove a USB device before you accept another."));
            return;
        }
        auto d=std::make_unique<Device>();
        d->id=o.id;d->name=o.name;d->category=o.category;d->offer=std::move(o);
        const int id=d->id;
        devices[id]=std::move(d);
        emit self->changed();
        emit self->offered(id);
    }
    void ready(Device &d) {
        auto *server=new QTcpServer(self);
        server->setProxy(QNetworkProxy::NoProxy);
        server->setMaxPendingConnections(1);
        if (!server->listen(QHostAddress::LocalHost,0)) {
            delete server;
            return end(d,Reason::Unavailable,true,true,tr("%1 could not get a local port.").arg(d.name));
        }
        d.server=server;
        // Any program here may reach the port. Only the bus ID in the command
        // lets one in, and on Linux only when root or this user runs it.
        d.busid="fx-"+QByteArray::number(QRandomGenerator::system()->generate(),16).rightJustified(8,'0');
        d.stage=Stage::Ready;
        const int id=d.id;
        QObject::connect(server,&QTcpServer::newConnection,self,[this,id]{incoming(id);});
        emit self->changed();
        emit self->notice(tr("%1 is ready. Attach it with the command under USB devices.").arg(d.name));
    }
    void incoming(int id) {
        auto *d=find(id);
        if (!d || !d->server) return;
        while (auto *socket=d->server->nextPendingConnection()) {
            if (d->client || d->stage!=Stage::Ready) {socket->abort();socket->deleteLater();continue;}
            socket->setParent(self);
            d->client=socket;
            // What the client sends beyond this waits in its own socket.
            socket->setReadBufferSize(1<<20);
            socket->setSocketOption(QAbstractSocket::LowDelayOption,1);
            // A client that connects and stays silent would keep the port from the real one.
            QTimer::singleShot(5000,self,[this,id,socket=QPointer(socket)]{
                auto *x=find(id);
                if (socket && x && x->client==socket && !x->imported) drop(*x);
            });
            QObject::connect(socket,&QTcpSocket::readyRead,self,[this,id]{read(id);});
            QObject::connect(socket,&QTcpSocket::disconnected,self,[this,id,socket]{
                auto *x=find(id);
                if (!x || x->client!=socket) return;
                if (x->asked) return end(*x,Reason::Detached,true,true);
                // It never used the device. usbip leaves like this when its driver is
                // not loaded, or still busy with another device. Then it can try again.
                x->client=nullptr;x->input.clear();
                socket->deleteLater();
                if (!std::exchange(x->imported,false)) return;
                qCInfo(lcUsb).noquote()<<"The USB/IP client left USB device"<<about(*x)<<"before it used it.";
                x->stage=Stage::Ready;
                emit self->changed();
            });
        }
    }
    void drop(Device &d) {
        if (d.client) letGo(d.client);
        d.client=nullptr;d.input.clear();
    }
    bool overloaded(const Device &d) const {
        return d.pending.size()>=usb::maxPending || d.pendingBytes>=usb::maxPendingBytes || queued>=maxQueued;
    }
    void read(int id) {
        for (;;) {
            auto *d=find(id);
            if (!d || !d->client) return;
            if (d->imported && overloaded(*d)) {d->paused=true;return;}
            d->paused=false;
            if (d->client->bytesAvailable()) d->input+=d->client->read(qMin<qint64>(d->client->bytesAvailable(),usbip::maxMessage));
            const qsizetype used=d->imported?request(*d):handshake(*d);
            if (used<0) return;
            // Handing a request on may have ended the device.
            d=find(id);
            if (!d || !d->client) return;
            if (!used) {
                if (!d->client->bytesAvailable()) return;
                continue;
            }
            d->input.remove(0,used);
        }
    }
    // The bus ID shows in the command lines of pkexec, sh and usbip, which every
    // user here may read. Attaching on Linux runs as root.
    bool mayImport(const QTcpSocket &socket) const {
        if (!owner) return true;
        const auto uid=owner(socket.localPort(),socket.peerPort());
        return uid && (*uid==root || *uid==me);
    }
    qsizetype handshake(Device &d) {
        quint16 code=0;quint32 status=0;
        const auto head=usbip::parseOperation(d.input,code,status);
        if (head<0 || (head && code!=usbip::ReqImport && code!=usbip::ReqDevlist)) {drop(d);return -1;}
        if (!head) return 0;
        if (code==usbip::ReqDevlist) {
            // Nothing is listed. The bus ID in the attach command is the only way in.
            d.client->write(usbip::operation(usbip::RepDevlist)+QByteArray(4,'\0'));
            drop(d);
            return -1;
        }
        QByteArray busid;
        const auto rest=usbip::parseBusid(QByteArrayView(d.input).sliced(8),busid);
        if (!rest) return 0;
        if (rest<0 || busid!=d.busid || !mayImport(*d.client)) {
            qCWarning(lcUsb).noquote()<<"Refused a USB/IP import of"<<about(d)<<"from local port"<<d.client->peerPort()<<
                (rest<0 || busid!=d.busid?"with a wrong bus ID.":"by a user who may not use it.");
            d.client->write(usbip::operation(usbip::RepImport,1));
            drop(d);
            if (++d.strikes>=3) end(d,Reason::Broken,true,true,tr("Other programs here kept asking for %1. It was removed.").arg(d.name));
            return -1;
        }
        auto record=d.offer.device;
        record.path="/fluxdesk/"+d.busid;record.busid=d.busid;record.busnum=bus;record.devnum=quint32(d.id);
        // The Linux client knows two kinds of hub: up to USB 2 and USB 3.
        if (record.speed>usbip::Super) record.speed=usbip::Super;
        d.client->write(usbip::operation(usbip::RepImport)+usbip::record(record,false));
        d.imported=true;d.stage=Stage::Attached;
        qCInfo(lcUsb).noquote()<<"USB device"<<about(d)<<"from the other computer is attached here.";
        emit self->changed();
        emit self->notice(tr("%1 is attached.").arg(d.name));
        return 8+usbip::busidSize;
    }
    qsizetype request(Device &d) {
        usbip::Request q;
        const auto used=usbip::parse(d.input,q);
        if (!used) return 0;
        d.asked=true;
        if (used<0 || d.pending.contains(q.seqnum) || d.unlinking.contains(q.seqnum) ||
            (q.command==usbip::CmdSubmit && q.devid!=(bus<<16|quint32(d.id)))) {
            end(d,Reason::Broken,true,true,tr("%1 stopped. The USB/IP client here sent something invalid.").arg(d.name));
            return -1;
        }
        if (q.command==usbip::CmdUnlink) {
            // Answered already. The client hears that at once.
            if (!d.pending.contains(q.unlink)) {d.client->write(usbip::encode(usbip::unlinked(q.seqnum,usbip::Ok)));return used;}
            d.unlinking.insert(q.seqnum,q.unlink);
            post(d.id,usbip::encode(q));
            return used;
        }
        const auto pdu=usbip::encode(q);
        q.data.clear();d.pendingBytes+=q.length;
        d.pending.insert(q.seqnum,std::move(q));
        post(d.id,pdu);
        return used;
    }
    // The device describes itself while the system here reads its
    // descriptors. It may only be what the person here accepted. Failed
    // replies count too, and lose their data: Linux keeps it in the buffer
    // that the next attempt reads into, and parses the bytes left from both.
    QString allowed(const Device &d,const usbip::Request &q,usbip::Reply &r) const {
        if (q.ep || !q.in()) return {};
        const QByteArray b=r.data;
        if (r.status) {r.data.clear();r.actual=0;}
        if ((q.setup[0]&0xe0)!=0x80 || q.setup[1]!=6) return {};
        const int kind=q.setup[3];
        const bool input=usb::inputAllowed();
        const auto refuse=[&](const QString &what){return tr("Blocked %1. It described itself as %2.").arg(d.name,what);};
        if (kind==1) {
            // Byte by byte, since a short reply leaves the rest of an earlier one.
            const auto &o=d.offer.device;
            const char ids[]={char(o.vendor),char(o.vendor>>8),char(o.product),char(o.product>>8)};
            if (b.size()>=5 && quint8(b[4])==usb::HubClass) return refuse(tr("a hub"));
            if (b.size()>8 && b.mid(8,4)!=QByteArray(ids,qMin<qsizetype>(4,b.size()-8))) return refuse(tr("another device"));
        } else if (kind==2 || kind==7) {
            // Linux reads again after a reply of another type, into the same buffer.
            usb::Configuration c;
            if ((b.size()>=2 && quint8(b[1])!=2 && quint8(b[1])!=7) || !usb::parseConfiguration(b,c)) return refuse(tr("something unreadable"));
            for (const auto &i:c.interfaces) {
                const bool offered=std::any_of(d.offer.interfaces.begin(),d.offer.interfaces.end(),[&](const auto &f){
                    return f[0]==i.cls && f[1]==i.subclass && f[2]==i.protocol;
                });
                const auto category=usb::interfaceCategory(i.cls,i.subclass,i.protocol,usb::Category::Other);
                if (!offered) return refuse(tr("more than it offered"));
                if (usb::verdict(category,input)==usb::Verdict::Block) return refuse(usb::describe(category).toLower());
            }
        } else if (kind==0x22) {
            if (!b.isEmpty() && !input && usb::reportCategory(b)==usb::Category::Input) return refuse(tr("a keyboard or mouse"));
            // usbhid parses its whole buffer after a short reply too. Only a
            // reply that fills it is passed on, so the client parses what was checked.
            if (!r.status && b.size()!=qsizetype(q.length)) r=usbip::failure(q,usbip::Stalled);
        }
        return {};
    }
    void fromViewer(Device &d,const QByteArray &pdu) {
        quint32 command=0,seqnum=0;
        usbip::peek(pdu,command,seqnum);
        usbip::Request unlink;
        const usbip::Request *q=nullptr;
        if (command==usbip::RetSubmit) {
            const auto it=d.pending.constFind(seqnum);
            if (it!=d.pending.cend()) q=&*it;
        } else if (command==usbip::RetUnlink && d.unlinking.contains(seqnum)) {
            unlink.command=usbip::CmdUnlink;unlink.seqnum=seqnum;unlink.unlink=d.unlinking.value(seqnum);
            q=&unlink;
        }
        usbip::Reply r;
        if (!q || usbip::parse(pdu,*q,r)!=pdu.size() || !d.client) return end(d,Reason::Broken,true,true);
        if (command==usbip::RetUnlink) {
            d.unlinking.remove(seqnum);
            if (d.pending.contains(unlink.unlink)) {
                // Taken back, so no other answer follows for that submit. Earlier
                // viewers pass on what a Linux service says, which may be success.
                r.status=usbip::Unlinked;
                d.pendingBytes-=d.pending.take(unlink.unlink).length;
            } else r.status=usbip::Ok;
        } else {
            if (const auto why=allowed(d,*q,r);!why.isEmpty()) return end(d,Reason::Blocked,true,true,why);
            d.pendingBytes-=q->length;
            d.pending.remove(seqnum);
        }
        d.client->write(usbip::encode(r));
        if (d.paused) wake(d.id);
    }
};

#ifdef Q_OS_LINUX
namespace {
// How root shows in /proc/net here. A user namespace that leaves root out, such
// as Flatpak's sandbox, shows it and every other user it leaves out as one uid.
quint32 rootSeen() {
    QFile map("/proc/self/uid_map");
    if (!map.open(QIODevice::ReadOnly)) return 0;
    for (const auto &line:map.readAll().split('\n')) {
        const auto f=line.simplified().split(' ');
        if (f.size()==3 && f[1]=="0" && f[2]!="0") return f[0].toUInt();
    }
    QFile overflow("/proc/sys/kernel/overflowuid");
    bool ok=false;
    const quint32 uid=overflow.open(QIODevice::ReadOnly)?overflow.readAll().trimmed().toUInt(&ok):0;
    return ok?uid:65534;
}
std::optional<quint32> procOwner(quint16 port,quint16 peer) {
    for (const char *name:{"/proc/net/tcp","/proc/net/tcp6"}) {
        QFile f(QString::fromLatin1(name));
        if (f.open(QIODevice::ReadOnly)) if (const auto uid=usb::tcpOwner(f.readAll(),port,peer)) return uid;
    }
    return std::nullopt;
}
// Fixed system locations only, never a search of PATH. These programs run as root.
QString installed(std::initializer_list<const char *> places) {
    for (const char *p:places) if (QFileInfo(QString::fromLatin1(p)).isExecutable()) return QString::fromLatin1(p);
    return {};
}
QString pkexec() {return installed({"/usr/bin/pkexec"});}
}
#endif
UsbShare::UsbShare(bool host,QObject *parent):QObject(parent),s(std::make_unique<State>()) {
    s->self=this;s->host=host;
    // Fewer than half of the window can wait a moment, which saves messages.
    s->flush.setSingleShot(true);s->flush.setInterval(2);
    connect(&s->flush,&QTimer::timeout,this,[this]{s->credit(true);});
    s->later.setSingleShot(true);s->later.setTimerType(Qt::PreciseTimer);
    connect(&s->later,&QTimer::timeout,this,[this]{s->pump();});
#ifdef Q_OS_UNIX
    s->me=::geteuid();
#endif
#ifdef Q_OS_LINUX
    if (host) {s->root=rootSeen();s->owner=procOwner;}
#endif
}
UsbShare::~UsbShare() {
    blockSignals(true);
    close();
}
void UsbShare::close() {
    s->closeAll(false);
    s->dead=true;
}
void UsbShare::setSource(std::shared_ptr<UsbSource> source) {s->source=std::move(source);}
void UsbShare::setOwner(Owner owner) {s->owner=std::move(owner);}
std::shared_ptr<UsbSource> UsbShare::source() const {return s->source;}
void UsbShare::receive(const QByteArray &m) {
    if (s->dead || m.isEmpty()) return;
    const char type=m[0];
    if (type==usb::Urb) return s->piece(m);
    if (type==usb::Credit) {
        if (m.size()!=3) return s->broken();
        const int n=quint8(m[1])<<8|quint8(m[2]);
        if (!n || n>s->unacked) return s->broken();
        s->unacked-=n;
        return s->pump();
    }
    if (type==usb::OfferDevice) return s->host?s->offered(QByteArrayView(m).sliced(1)):s->broken();
    // Other types are for newer versions.
    if (!QByteArrayView("ADRE").contains(type)) return;
    if (m.size()!=(type==usb::End?3:2) || (type==usb::End && quint8(m[2])>quint8(usb::Reason::Busy))) return s->broken();
    auto *d=s->find(quint8(m[1]));
    // A device may have left here while the message was on its way.
    if (!d) return;
    if (type==usb::End) return s->end(*d,usb::Reason(quint8(m[2])),false,false);
    if (s->host) {
        if (type==usb::Ready && d->stage==Stage::Opening) s->ready(*d);
        return;
    }
    if (d->stage!=Stage::Offered) return;
    if (type==usb::Accept) return s->open(*d);
    if (type==usb::Decline) {
        const auto text=tr("The other person declined %1.").arg(d->name);
        s->devices.erase(d->id);
        emit changed();emit notice(text);
    }
}
QString UsbShare::offer(const UsbCandidate &c) {
    if (s->host || s->dead) return tr("USB devices are not available in this session.");
    if (!c.unavailable.isEmpty()) return c.unavailable;
    const auto category=usb::categoryOf(c.offer);
    if (usb::verdict(category,usb::inputAllowed())==usb::Verdict::Block)
        return tr("%1 devices cannot be lent to another computer.").arg(usb::describe(category));
    for (const auto &[id,d]:s->devices) if (place(d->key)==place(c.key)) return tr("It is shared already.");
    if (s->devices.size()>=usb::maxDevices) return tr("Stop sharing another device first.");
    if (s->nextId>=255) return tr("Reconnect to share more devices.");
    if (c.offer.interfaces.size()>usbip::maxInterfaces) return tr("It has too many kinds of interfaces.");
    auto d=std::make_unique<State::Device>();
    d->id=++s->nextId;d->key=c.key;d->candidate=c;d->name=c.offer.name;d->category=category;
    d->candidate.offer.id=quint8(d->id);d->candidate.offer.category=category;
    const int id=d->id;
    const auto message=QByteArray(1,usb::OfferDevice)+usb::encodeOffer(d->candidate.offer);
    s->devices[id]=std::move(d);
    emit send(message);
    emit changed();
    return {};
}
void UsbShare::accept(int id) {
    auto *d=s->find(id);
    if (!s->host || !d || d->stage!=Stage::Offered) return;
    d->stage=Stage::Opening;
    s->control(usb::Accept,id);
    emit changed();
}
void UsbShare::decline(int id) {
    auto *d=s->find(id);
    if (!s->host || !d || d->stage!=Stage::Offered) return;
    s->control(usb::Decline,id);
    s->devices.erase(id);
    emit changed();
}
void UsbShare::remove(int id) {
    if (auto *d=s->find(id)) s->end(*d,usb::Reason::Stopped,true,true);
}
QVector<UsbShare::Item> UsbShare::items() const {
    QVector<Item> out;
    for (const auto &[id,d]:s->devices) {
        Item i;
        i.id=id;i.name=d->name;i.key=d->key;i.category=d->category;i.stage=d->stage;
        i.busid=QString::fromLatin1(d->busid);i.port=d->server?d->server->serverPort():0;
        out.append(i);
    }
    return out;
}
QString UsbShare::attachCommand(quint16 port,const QString &busid) {
#if defined(Q_OS_LINUX)
    return QString("sudo modprobe vhci-hcd && sudo usbip --tcp-port %1 attach -r 127.0.0.1 -b %2").arg(port).arg(busid);
#elif defined(Q_OS_WIN)
    return QString("usbip.exe --tcp-port %1 attach -r 127.0.0.1 -b %2").arg(port).arg(busid);
#else
    Q_UNUSED(port);Q_UNUSED(busid);
    return {};
#endif
}
bool UsbShare::canAttach() {
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}
QString UsbShare::attachTool() {
#if defined(Q_OS_LINUX)
    // It needs root. pkexec asks for it.
    const auto tool=installed({"/usr/sbin/usbip","/usr/bin/usbip","/sbin/usbip","/usr/local/sbin/usbip"});
    if (tool.isEmpty() || (::geteuid() && pkexec().isEmpty())) return {};
    return tool;
#elif defined(Q_OS_WIN)
    // Only where an administrator installed it, never from PATH or the environment,
    // because attaching asks Windows to run it with administrator rights.
    const QSettings machine("HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion",QSettings::Registry64Format);
    const auto folder=machine.value("ProgramFilesDir").toString();
    const auto installed=folder.isEmpty()?QString():QDir(folder).filePath("USBip/usbip.exe");
    return !installed.isEmpty() && QFileInfo::exists(installed)?installed:QString();
#else
    return {};
#endif
}
bool UsbShare::attach(int id) {
    auto *d=s->find(id);
    const auto tool=attachTool();
    if (!s->host || !d || d->stage!=Stage::Ready || !d->server || d->tool || tool.isEmpty()) return false;
    const auto port=QString::number(d->server->serverPort()),busid=QString::fromLatin1(d->busid);
    QString program;QStringList arguments;
#ifdef Q_OS_WIN
    program=tool;
    arguments={"--tcp-port",port,"attach","-r","127.0.0.1","-b",busid};
#elif defined(Q_OS_LINUX)
    // The values are arguments of the script, never part of it. Root finds
    // modprobe in system folders only.
    const QStringList script{"-c","PATH=/usr/sbin:/usr/bin:/sbin:/bin; modprobe vhci-hcd 2>/dev/null; "
                             "exec \"$0\" --tcp-port \"$1\" attach -r 127.0.0.1 -b \"$2\"",tool,port,busid};
    if (::geteuid()) {program=pkexec();arguments=QStringList{"/bin/sh"}+script;}
    else {program="/bin/sh";arguments=script;}
    if (program.isEmpty()) return false;
#else
    return false;
#endif
    auto *p=new QProcess(this);
    d->tool=p;
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p,&QProcess::finished,this,[this,p,busid](int code,QProcess::ExitStatus status){
        const auto output=QString::fromLocal8Bit(p->readAll()).simplified().left(240);
        p->deleteLater();
        if (status!=QProcess::NormalExit || code) {
            // The bus ID lets a program here import the device. It stays out of the log.
            qCWarning(lcUsb).noquote()<<QString("The USB/IP attach command %1: %2").arg(status!=QProcess::NormalExit?QString("crashed"):
                QString("ended with exit code %1").arg(code),QString(output).replace(busid,"…"));
            emit notice(tr("The attach command failed. %1").arg(output));
        }
    });
    connect(p,&QProcess::errorOccurred,this,[this,p](QProcess::ProcessError error){
        if (error!=QProcess::FailedToStart) return;
        qCWarning(lcUsb).noquote()<<"Could not run the USB/IP attach command"<<p->program()+":"<<p->errorString();
        p->deleteLater();
        emit notice(tr("The attach command could not start."));
    });
    p->start(program,arguments);
    return true;
}

struct UsbPanel::View {
    QLabel *note=nullptr;
    QVBoxLayout *rows=nullptr;
    QPushButton *refresh=nullptr;
    QVector<UsbCandidate> candidates;
    bool listing=false,listed=false;
};
namespace {
QLabel *text(const QString &line,const char *style={}) {
    auto *l=new QLabel(line);l->setTextFormat(Qt::PlainText);l->setWordWrap(true);
    if (style) l->setObjectName(style);
    return l;
}
QPushButton *action(QLayout *row,const QString &label,const QString &name) {
    auto *b=new QPushButton(label);b->setAutoDefault(false);b->setObjectName(name);row->addWidget(b);
    return b;
}
QString nothing() {
#if defined(Q_OS_LINUX)
    return tr("No USB device can be lent. Share one with “sudo usbip bind -b <bus ID>” and the usbipd service.");
#elif defined(Q_OS_WIN)
    return tr("No USB device can be lent. Share one with “usbipd bind --busid <bus ID>” from usbipd-win.");
#else
    return tr("No USB device can be lent.");
#endif
}
QString stageText(UsbShare::Stage stage,bool host) {
    switch (stage) {
    case UsbShare::Stage::Offered: return host?tr("Waiting for your answer"):tr("Waiting for the other person");
    case UsbShare::Stage::Opening: return host?tr("Opening on the other computer"):tr("Opening");
    case UsbShare::Stage::Ready: return host?tr("Ready to attach"):tr("In use on the other computer");
    default: return tr("Attached");
    }
}
}
UsbPanel::UsbPanel(bool host,QWidget *parent):QWidget(parent),usb(new UsbShare(host,this)),hosting(host),view(std::make_unique<View>()) {
    setObjectName("usbDevices");
    auto *v=new QVBoxLayout(this);v->setContentsMargins(14,14,14,14);v->setSpacing(10);
    view->note=text(host?tr("Devices that the other person lends appear here. You decide about each one. "
                         "Programs here can use an attached device until you remove it or the session ends.")
                        :tr("Lend a device of this computer to the other one. It leaves this computer until you stop "
                         "sharing it or the session ends. Keyboards, mice and hubs stay here."),"note");
    v->addWidget(view->note);
    auto *scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);
    auto *list=new QWidget;view->rows=new QVBoxLayout(list);view->rows->setContentsMargins(0,0,0,0);view->rows->setSpacing(8);
    scroll->setWidget(list);v->addWidget(scroll,1);
    if (!host) {
        auto *row=new QHBoxLayout;row->addStretch();v->addLayout(row);
        view->refresh=action(row,tr("Refresh"),"usbRefresh");
        connect(view->refresh,&QPushButton::clicked,this,&UsbPanel::refresh);
        usb->setSource(usbSource());
    }
    connect(usb,&UsbShare::send,this,&UsbPanel::send);
    connect(usb,&UsbShare::notice,this,&UsbPanel::notice);
    connect(usb,&UsbShare::changed,this,&UsbPanel::render);
    connect(usb,&UsbShare::offered,this,&UsbPanel::ask);
    render();
}
UsbPanel::~UsbPanel() {delete usb;}
void UsbPanel::receive(const QByteArray &message) {usb->receive(message);}
void UsbPanel::refresh() {
    const auto source=usb->source();
    if (!source || view->listing) return;
    view->listing=true;render();
    auto *watch=new QFutureWatcher<QVector<UsbCandidate>>(this);
    connect(watch,&QFutureWatcherBase::finished,this,[this,watch]{
        view->candidates=watch->result();view->listing=false;view->listed=true;
        watch->deleteLater();render();
    });
    watch->setFuture(QtConcurrent::run([source]{return source->devices();}));
}
void UsbPanel::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    // Devices are looked at only once someone opens this page.
    if (!hosting && !view->listed) refresh();
}
void UsbPanel::render() {
    while (auto *item=view->rows->takeAt(0)) {
        if (auto *w=item->widget()) w->deleteLater();
        delete item;
    }
    auto row=[&](const QString &line){
        auto *frame=new QWidget;auto *h=new QHBoxLayout(frame);h->setContentsMargins(0,0,0,0);h->setSpacing(8);
        h->addWidget(text(line),1);view->rows->addWidget(frame);
        return h;
    };
    const auto items=usb->items();
    if (hosting) {
        if (!UsbShare::canAttach()) view->rows->addWidget(text(tr("This computer has no USB/IP client that FluxDesk knows. "
                                                               "Devices can be attached on Linux and Windows."),"warning"));
        if (items.isEmpty()) view->rows->addWidget(text(tr("Nothing is lent yet."),"note"));
        const bool tool=!UsbShare::attachTool().isEmpty();
        for (const auto &i:items) {
            auto *h=row(i.name+"  ·  "+usb::describe(i.category)+"  ·  "+stageText(i.stage,true));
            if (i.stage==UsbShare::Stage::Offered) {
                connect(action(h,tr("Decide…"),"usbDecide"),&QPushButton::clicked,this,[this,id=i.id]{ask(id);});
                continue;
            }
            if (i.stage==UsbShare::Stage::Ready && tool)
                connect(action(h,tr("Attach now"),"usbAttach"),&QPushButton::clicked,this,[this,id=i.id]{
                    if (!usb->attach(id)) emit notice(tr("The attach command is not available here."));
                });
            connect(action(h,tr("Remove"),"usbRemove"),&QPushButton::clicked,this,[this,id=i.id]{usb->remove(id);});
            const auto command=UsbShare::attachCommand(i.port,i.busid);
            if (i.stage==UsbShare::Stage::Ready && !command.isEmpty()) {
                auto *line=new QLineEdit(command);line->setReadOnly(true);line->setObjectName("usbCommand");
                line->setAccessibleName(tr("Attach command"));view->rows->addWidget(line);
            }
        }
    } else {
        if (!usb->source()) {
            view->rows->addWidget(text(tr("This copy of FluxDesk cannot lend USB devices."),"warning"));
            view->refresh->setEnabled(false);
            return;
        }
        for (const auto &i:items) {
            auto *h=row(i.name+"  ·  "+usb::describe(i.category)+"  ·  "+stageText(i.stage,false));
            connect(action(h,tr("Stop sharing"),"usbStop"),&QPushButton::clicked,this,[this,id=i.id]{usb->remove(id);});
        }
        if (view->listing) view->rows->addWidget(text(tr("Looking for devices…"),"note"));
        else if (view->listed && view->candidates.isEmpty()) view->rows->addWidget(text(nothing(),"note"));
        for (const auto &c:std::as_const(view->candidates)) {
            // The service does not list a device while it is lent, but libusb does.
            if (std::any_of(items.begin(),items.end(),[&](const UsbShare::Item &i){return place(i.key)==place(c.key);})) continue;
            const auto category=usb::categoryOf(c.offer);
            QString why=c.unavailable;
            if (why.isEmpty() && usb::verdict(category,usb::inputAllowed())==usb::Verdict::Block) why=tr("Stays on this computer.");
            auto *h=row(c.offer.name+"  ·  "+usb::describe(category)+(why.isEmpty()?QString():"  ·  "+why));
            auto *share=action(h,tr("Share"),"usbShare");
            share->setEnabled(why.isEmpty());
            connect(share,&QPushButton::clicked,this,[this,c]{lend(c);});
        }
    }
    view->rows->addStretch();
}
void UsbPanel::ask(int id) {
    const auto items=usb->items();
    const auto it=std::find_if(items.begin(),items.end(),[id](const UsbShare::Item &i){return i.id==id;});
    if (it==items.end() || it->stage!=UsbShare::Stage::Offered) return;
    QString detail=tr("Programs here can use it until you remove it or the session ends.");
    if (it->category==usb::Category::Storage) detail=tr("It is a drive. Files on it could harm this computer, so open only what you trust. %1").arg(detail);
    if (it->category==usb::Category::Network) detail=tr("It is a network adapter. It could carry the network traffic of this computer. %1").arg(detail);
    if (it->category==usb::Category::Input) detail=tr("It can type and move the pointer here. %1").arg(detail);
    auto *box=new QMessageBox(QMessageBox::Question,tr("USB device"),
        tr("The other person lends “%1” (%2). Use it on this computer?").arg(it->name,usb::describe(it->category)),
        QMessageBox::Yes|QMessageBox::No,this);
    box->setAttribute(Qt::WA_DeleteOnClose);box->setInformativeText(detail);box->setDefaultButton(QMessageBox::No);
    box->button(QMessageBox::Yes)->setText(tr("Use it"));box->button(QMessageBox::No)->setText(tr("Decline"));
    connect(usb,&UsbShare::changed,box,[this,box,id]{
        if (!box->isVisible()) return;
        const auto now=usb->items();
        if (std::none_of(now.begin(),now.end(),[id](const UsbShare::Item &i){return i.id==id && i.stage==UsbShare::Stage::Offered;}))
            box->done(QMessageBox::Cancel);
    });
    connect(box,&QMessageBox::finished,this,[this,id](int result){
        if (result==QMessageBox::Yes) usb->accept(id);
        else if (result==QMessageBox::No) usb->decline(id);
    });
    box->open();
}
void UsbPanel::lend(const UsbCandidate &c) {
    const auto category=usb::categoryOf(c.offer);
    auto go=[this,c]{
        const auto why=usb->offer(c);
        emit notice(why.isEmpty()?tr("Offered %1. The other person decides.").arg(c.offer.name):why);
    };
    if (usb::verdict(category,usb::inputAllowed())!=usb::Verdict::Warn) return go();
    const QString what=category==usb::Category::Storage?tr("The other computer can read, change and erase everything on “%1”."):
                       category==usb::Category::Network?tr("The other computer gets “%1” and the network behind it."):
                       tr("“%1” can type and move the pointer on the other computer.");
    auto *box=new QMessageBox(QMessageBox::Warning,tr("Lend a USB device"),what.arg(c.offer.name),QMessageBox::Yes|QMessageBox::Cancel,this);
    box->setAttribute(Qt::WA_DeleteOnClose);box->setDefaultButton(QMessageBox::Cancel);
    box->setInformativeText(tr("This computer cannot use it while it is lent."));
    box->button(QMessageBox::Yes)->setText(tr("Lend it"));
    connect(box,&QMessageBox::finished,this,[go](int result){if (result==QMessageBox::Yes) go();});
    box->open();
}
}
