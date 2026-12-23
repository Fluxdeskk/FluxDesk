#include "usbip.h"
#include <QtEndian>
#include <algorithm>
#include <iterator>

namespace flux::usbip {
namespace {
quint32 be32(QByteArrayView b,qsizetype at) {return qFromBigEndian<quint32>(b.data()+at);}
quint16 be16(QByteArrayView b,qsizetype at) {return qFromBigEndian<quint16>(b.data()+at);}
void put32(QByteArray &b,quint32 v) {char c[4];qToBigEndian(v,c);b.append(c,4);}
void put16(QByteArray &b,quint16 v) {char c[2];qToBigEndian(v,c);b.append(c,2);}
// Linux keeps errors between -4095 and -1. Anything else would confuse a driver.
qint32 sane(qint32 status) {return status>0 || status<-4095 ? qint32(Protocol) : status;}
void putIso(QByteArray &b,const QVector<IsoPacket> &iso) {
    for (const auto &p:iso) {put32(b,p.offset);put32(b,p.length);put32(b,p.actual);put32(b,quint32(p.status));}
}
IsoPacket getIso(QByteArrayView b,qsizetype at) {return {be32(b,at),be32(b,at+4),be32(b,at+8),qint32(be32(b,at+12))};}
// A zero-terminated string in a fixed field.
bool text(QByteArrayView field,QByteArray &to) {
    const auto end=field.indexOf('\0');
    if (end<0) return false;
    to=field.first(end).toByteArray();
    return true;
}
void fixed(QByteArray &b,const QByteArray &s,int size) {
    auto v=s.left(size-1);v.resize(size,'\0');b.append(v);
}
}
QByteArray encode(const Request &r) {
    QByteArray b;b.reserve(headerSize+(r.in()?0:r.data.size())+r.iso.size()*16);
    put32(b,r.command);put32(b,r.seqnum);put32(b,r.devid);put32(b,r.direction);put32(b,r.ep);
    if (r.command==CmdUnlink) {put32(b,r.unlink);b.append(24,'\0');return b;}
    put32(b,r.flags);put32(b,r.length);put32(b,r.startFrame);put32(b,r.packets);put32(b,r.interval);
    b.append(reinterpret_cast<const char *>(r.setup.data()),8);
    if (!r.in()) b.append(r.data);
    if (r.isochronous()) putIso(b,r.iso);
    return b;
}
QByteArray encode(const Reply &r) {
    QByteArray b;b.reserve(headerSize+r.data.size()+r.iso.size()*16);
    // A server leaves the device, direction and endpoint at zero.
    put32(b,r.command);put32(b,r.seqnum);b.append(12,'\0');put32(b,quint32(r.status));
    if (r.command==RetUnlink) {b.append(24,'\0');return b;}
    put32(b,r.actual);put32(b,r.startFrame);put32(b,r.packets);put32(b,r.errors);b.append(8,'\0');
    b.append(r.data);putIso(b,r.iso);
    return b;
}
bool peek(QByteArrayView in,quint32 &command,quint32 &seqnum) {
    if (in.size()<8) return false;
    command=be32(in,0);seqnum=be32(in,4);
    return true;
}
qsizetype parse(QByteArrayView in,Request &out) {
    if (in.size()<headerSize) return 0;
    Request r;
    r.command=be32(in,0);r.seqnum=be32(in,4);r.devid=be32(in,8);
    if (r.command==CmdUnlink) {r.unlink=be32(in,20);out=std::move(r);return headerSize;}
    r.direction=be32(in,12);r.ep=be32(in,16);
    if (r.command!=CmdSubmit || r.direction>1 || r.ep>15) return -1;
    r.flags=be32(in,20);r.length=be32(in,24);r.startFrame=be32(in,28);r.packets=be32(in,32);r.interval=be32(in,36);
    std::copy_n(reinterpret_cast<const quint8 *>(in.data())+40,8,r.setup.begin());
    if (r.length>maxTransfer || (r.isochronous() && r.packets>maxPackets)) return -1;
    const qsizetype data=r.in()?0:r.length,iso=r.isochronous()?qsizetype(r.packets)*16:0;
    if (in.size()<headerSize+data+iso) return 0;
    r.data=in.sliced(headerSize,data).toByteArray();
    quint64 total=0;
    for (qsizetype i=0;i<iso/16;++i) {
        const auto p=getIso(in,headerSize+data+i*16);
        // Each packet lies in the buffer and all of them fit in it together,
        // so neither side ever holds more than the request's length.
        if (p.offset>r.length || p.length>r.length-p.offset) return -1;
        total+=p.length;
        r.iso.append({p.offset,p.length,0,0});
    }
    if (total>r.length) return -1;
    out=std::move(r);
    return headerSize+data+iso;
}
qsizetype parse(QByteArrayView in,const Request &q,Reply &out) {
    if (in.size()<headerSize) return 0;
    Reply r;
    r.command=be32(in,0);r.seqnum=be32(in,4);r.status=sane(qint32(be32(in,20)));
    if (r.seqnum!=q.seqnum || r.command!=(q.command==CmdUnlink?RetUnlink:RetSubmit)) return -1;
    if (r.command==RetUnlink) {out=std::move(r);return headerSize;}
    r.actual=be32(in,24);r.startFrame=be32(in,28);r.packets=be32(in,32);r.errors=be32(in,36);
    const bool iso=q.isochronous();
    if (r.actual>q.length || (iso && (r.packets!=q.packets || q.iso.size()!=qsizetype(q.packets)))) return -1;
    // Linux answers other transfers with 0 packets and the protocol says
    // 0xffffffff. The client gets back what it sent.
    if (!iso) {r.packets=q.packets;r.errors=0;}
    const qsizetype data=q.in()?r.actual:0,descriptors=iso?qsizetype(q.packets)*16:0;
    if (in.size()<headerSize+data+descriptors) return 0;
    r.data=in.sliced(headerSize,data).toByteArray();
    quint64 total=0;
    for (qsizetype i=0;i<descriptors/16;++i) {
        auto p=getIso(in,headerSize+data+i*16);
        // A client keeps its own offsets and lengths. Different ones would
        // move data past the end of its buffer.
        const auto &asked=q.iso.at(i);
        if (p.offset!=asked.offset || p.length!=asked.length || p.actual>p.length) return -1;
        p.status=sane(p.status);total+=p.actual;
        r.iso.append(p);
    }
    if (iso && total!=r.actual) return -1;
    if (iso) r.errors=qMin(r.errors,q.packets);
    out=std::move(r);
    return headerSize+data+descriptors;
}
Reply failure(const Request &q,qint32 status) {
    Reply r;r.seqnum=q.seqnum;r.status=status;r.packets=q.packets;
    for (const auto &p:q.iso) r.iso.append({p.offset,p.length,0,status});
    if (q.isochronous()) r.errors=q.packets;
    return r;
}
Reply unlinked(quint32 seqnum,qint32 status) {
    Reply r;r.command=RetUnlink;r.seqnum=seqnum;r.status=status;
    return r;
}
QByteArray operation(quint16 code,quint32 status) {
    QByteArray b;put16(b,version);put16(b,code);put32(b,status);
    return b;
}
qsizetype parseOperation(QByteArrayView in,quint16 &code,quint32 &status) {
    if (in.size()<8) return 0;
    if (be16(in,0)!=version) return -1;
    code=be16(in,2);status=be32(in,4);
    return 8;
}
QByteArray importRequest(QByteArrayView busid) {
    auto b=operation(ReqImport);fixed(b,busid.toByteArray(),busidSize);
    return b;
}
qsizetype parseBusid(QByteArrayView in,QByteArray &busid) {
    if (in.size()<busidSize) return 0;
    return text(in.first(busidSize),busid) && !busid.isEmpty() ? busidSize : -1;
}
QByteArray record(const Device &d,bool classes) {
    QByteArray b;b.reserve(recordSize+(classes?d.classes.size()*4:0));
    fixed(b,d.path,256);fixed(b,d.busid,busidSize);
    put32(b,d.busnum);put32(b,d.devnum);put32(b,d.speed);put16(b,d.vendor);put16(b,d.product);put16(b,d.release);
    for (quint8 v:{d.deviceClass,d.subclass,d.protocol,d.configuration,d.configurations}) b.append(char(v));
    b.append(char(classes?d.classes.size():d.interfaces));
    if (classes) for (const auto &c:d.classes) {b.append(char(c[0]));b.append(char(c[1]));b.append(char(c[2]));b.append('\0');}
    return b;
}
qsizetype parseRecord(QByteArrayView in,Device &out,bool classes) {
    if (in.size()<recordSize) return 0;
    Device d;
    if (!text(in.first(256),d.path) || !text(in.sliced(256,busidSize),d.busid) || d.busid.isEmpty()) return -1;
    d.busnum=be32(in,288);d.devnum=be32(in,292);d.speed=be32(in,296);
    d.vendor=be16(in,300);d.product=be16(in,302);d.release=be16(in,304);
    d.deviceClass=quint8(in[306]);d.subclass=quint8(in[307]);d.protocol=quint8(in[308]);
    d.configuration=quint8(in[309]);d.configurations=quint8(in[310]);d.interfaces=quint8(in[311]);
    if (d.speed>SuperPlus || d.interfaces>maxInterfaces) return -1;
    if (!classes) {out=std::move(d);return recordSize;}
    const qsizetype size=recordSize+qsizetype(d.interfaces)*4;
    if (in.size()<size) return 0;
    for (int i=0;i<d.interfaces;++i) {
        const auto at=recordSize+i*4;
        d.classes.append({quint8(in[at]),quint8(in[at+1]),quint8(in[at+2])});
    }
    out=std::move(d);
    return size;
}
}

namespace flux::usb {
bool parseConfiguration(QByteArrayView b,Configuration &out) {
    Configuration c;
    int current=-1;
    bool ok=true;
    for (qsizetype at=0;at+2<=b.size();) {
        const int length=quint8(b[at]),type=quint8(b[at+1]);
        // Hosts stop at a descriptor shorter than its own header. A short
        // interface could be read differently by different hosts.
        if (length<2) {ok=false;break;}
        if (at+length>b.size()) break; // The request asked for less.
        const auto d=b.sliced(at,length);
        if (type==2 || type==7) {
            if (at || length<9) {ok=false;break;}
            c.count=quint8(d[4]);c.value=quint8(d[5]);
        } else if (type==4) {
            if (length<9) {ok=false;break;}
            c.interfaces.append({quint8(d[2]),quint8(d[3]),quint8(d[5]),quint8(d[6]),quint8(d[7])});
            current=int(c.interfaces.size())-1;
        } else if (type==5) {
            if (length<7 || current<0) {ok=false;break;}
            c.interfaces[current].endpoints.append({quint8(d[2]),quint8(d[3]),qFromLittleEndian<quint16>(d.data()+4)});
        } else if (type==0x21 && current>=0 && c.interfaces[current].cls==HidClass && length>=9) {
            for (int i=6;i+3<=length && i<6+3*quint8(d[5]);i+=3)
                if (quint8(d[i])==0x22) {c.interfaces[current].report=qFromLittleEndian<quint16>(d.data()+i+1);break;}
        }
        at+=length;
    }
    out=std::move(c);
    return ok;
}
Category reportCategory(QByteArrayView r) {
    // Usage pages that move a pointer, type, press media or system keys, or
    // steer a game: generic desktop, simulation, VR, sport, game, keyboard,
    // consumer, digitizer, eye trackers, braille and arcade.
    static constexpr quint32 input[]={0x01,0x02,0x03,0x04,0x05,0x07,0x0c,0x0d,0x12,0x41,0x91};
    const auto risky=[](quint32 page){return std::find(std::begin(input),std::end(input),page)!=std::end(input);};
    quint32 page=0,first=0;
    QVector<quint32> pushed;
    int depth=0;
    bool usage=false,any=false,fido=false,other=false,inputs=false;
    for (qsizetype at=0;at<r.size();) {
        const quint8 prefix=quint8(r[at]);
        if (prefix==0xfe) { // A long item. None is defined, so its data is skipped.
            if (at+3>r.size() || at+3+quint8(r[at+1])>r.size()) return Category::Input;
            at+=3+quint8(r[at+1]);
            continue;
        }
        const int size=(prefix&3)==3?4:(prefix&3),type=(prefix>>2)&3,tag=prefix>>4;
        if (at+1+size>r.size()) return Category::Input;
        quint32 value=0;
        for (int i=0;i<size;++i) value|=quint32(quint8(r[at+1+i]))<<(8*i);
        at+=1+size;
        if (type==1) {
            if (tag==0) {page=value&0xffff;inputs|=risky(page);}
            else if (tag==10) {if (pushed.size()>=16) return Category::Input;pushed.append(page);}
            else if (tag==11) {if (pushed.isEmpty()) return Category::Input;page=pushed.takeLast();}
        } else if (type==2) {
            if (tag<=2) { // usage, minimum and maximum
                const quint32 used=size==4?value>>16:page;
                inputs|=risky(used);
                if (tag==0 && !usage) {first=used;usage=true;}
            }
        } else if (type==0) {
            if (tag==10) {
                if (!depth && value==1) {
                    const auto app=usage?first:page;
                    any=true;
                    if (app==0xf1d0) fido=true;
                    else if (risky(app)) inputs=true;
                    else if (app<0xff00) other=true;
                }
                if (++depth>32) return Category::Input;
            } else if (tag==12) {
                if (!depth) return Category::Input;
                --depth;
            }
            usage=false; // Local items end with each main item.
        } else return Category::Input;
    }
    // Hosts refuse a report whose collections do not close.
    if (inputs || !any || depth) return Category::Input;
    if (other) return Category::Other;
    return fido?Category::SecurityKey:Category::Vendor;
}
Category interfaceCategory(quint8 cls,quint8 sub,quint8 protocol,Category report) {
    switch (cls) {
    case HubClass: return Category::Hub;
    // Boot keyboards and mice work without any report descriptor.
    case HidClass: return sub==1 && (protocol==1 || protocol==2) ? Category::Input : report;
    case StorageClass: return Category::Storage;
    case SmartCardClass: return Category::SmartCard;
    case ImageClass: return Category::Scanner;
    case VendorClass: return Category::Vendor;
    // Ethernet, ATM, EEM, NCM and MBIM, and RNDIS in its several disguises.
    case CommClass: return sub==6 || sub==7 || sub==12 || sub==13 || sub==14 || (sub==2 && protocol==0xff) ?
                           Category::Network : Category::Other;
    // A Bluetooth radio can bring its own keyboards and mice.
    case WirelessClass: return sub==1 && protocol==3 ? Category::Network :
                               sub==1 && (protocol==1 || protocol==4) ? Category::Input : Category::Other;
    case MiscClass: return sub==4 ? Category::Network : Category::Other;
    default: return Category::Other;
    }
}
Category strictest(Category a,Category b) {return quint8(a)>=quint8(b)?a:b;}
Verdict verdict(Category c,bool input) {
    if (c==Category::Hub || (c==Category::Input && !input)) return Verdict::Block;
    if (c==Category::Storage || c==Category::Network || c==Category::Input) return Verdict::Warn;
    return Verdict::Allow;
}
QString describe(Category c) {
    switch (c) {
    case Category::Vendor: return "Vendor device or dongle";
    case Category::Scanner: return "Scanner or camera";
    case Category::SmartCard: return "Smart card reader";
    case Category::SecurityKey: return "Security key";
    case Category::Network: return "Network adapter";
    case Category::Storage: return "Drive";
    case Category::Input: return "Keyboard, mouse or other input";
    case Category::Hub: return "USB hub";
    default: return "USB device";
    }
}
}
