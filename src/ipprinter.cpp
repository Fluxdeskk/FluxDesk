#include "ipprinter.h"
#include "log.h"
#include "printing.h"
#include <QElapsedTimer>
#include <QHostAddress>
#include <QLocale>
#include <QRandomGenerator>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <QtEndian>
#include <deque>
#include <map>
#include <optional>

namespace flux {
namespace ipp {
namespace {
quint16 get16(QByteArrayView b,qsizetype at) {return qFromBigEndian<quint16>(b.data()+at);}
quint32 get32(QByteArrayView b,qsizetype at) {return qFromBigEndian<quint32>(b.data()+at);}
void put16(QByteArray &b,quint16 v) {char c[2];qToBigEndian(v,c);b.append(c,2);}
void put32(QByteArray &b,quint32 v) {char c[4];qToBigEndian(v,c);b.append(c,4);}
// Attribute names are keywords. Vendors add dots, as in com.apple.print.
bool validName(QByteArrayView name) {
    if (name.isEmpty() || name.size()>255) return false;
    for (const char c:name)
        if (!((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='-' || c=='_' || c=='.')) return false;
    return true;
}
bool ascii(QByteArrayView text,bool spaces) {
    for (const char c:text) if (uchar(c)<(spaces?0x20:0x21) || uchar(c)>0x7e) return false;
    return true;
}
bool utf8(QByteArrayView text) {return !text.contains('\0') && QString::fromUtf8(text).toUtf8()==text;}
bool validValue(quint8 tag,QByteArrayView v) {
    if (tag>=0x10 && tag<=0x1f) return v.isEmpty(); // Out-of-band values carry nothing.
    switch (tag) {
    case Integer: case Enumeration: return v.size()==4;
    case Boolean: return v.size()==1 && uchar(v[0])<=1;
    case OctetString: return true;
    case DateTime: return v.size()==11;
    case Resolution: return v.size()==9 && (v[8]==3 || v[8]==4);
    case Range: return v.size()==8 && qint32(get32(v,0))<=qint32(get32(v,4));
    case BeginCollection: case EndCollection: return v.isEmpty();
    case TextWithLanguage: case NameWithLanguage: {
        if (v.size()<4) return false;
        const int language=get16(v,0);
        if (4+language>v.size() || 4+language+get16(v,2+language)!=v.size()) return false;
        return ascii(v.sliced(2,language),false) && utf8(v.sliced(4+language));
    }
    case Text: case Name: return utf8(v);
    case Keyword: case UriScheme: case Charset: case Language: case Uri: return !v.isEmpty() && ascii(v,false);
    case MimeType: return !v.isEmpty() && ascii(v,true);
    case MemberName: return validName(v);
    default: return false;
    }
}
void put(QByteArray &out,quint8 tag,QByteArrayView name,QByteArrayView value) {
    out.append(char(tag));put16(out,quint16(name.size()));out.append(name);
    put16(out,quint16(value.size()));out.append(value);
}
void putValue(QByteArray &out,QByteArrayView name,const Value &v) {
    put(out,v.tag,name,v.tag==BeginCollection?QByteArrayView():QByteArrayView(v.bytes));
    if (v.tag!=BeginCollection) return;
    for (const auto &member:v.members) {
        put(out,MemberName,{},member.name);
        for (const auto &value:member.values) putValue(out,{},value);
    }
    put(out,EndCollection,{},{});
}
}
qint32 Value::number() const {
    if ((tag==Integer || tag==Enumeration) && bytes.size()==4) return qint32(get32(bytes,0));
    if (tag==Boolean && bytes.size()==1) return bytes[0];
    return 0;
}
const Attribute *Group::find(QByteArrayView name) const {
    for (const auto &a:attributes) if (a.name==name) return &a;
    return nullptr;
}
bool decode(QByteArrayView b,Message &m,qsizetype *data) {
    m=Message{};
    if (b.size()<9) return false;
    m.major=quint8(b[0]);m.minor=quint8(b[1]);m.code=get16(b,2);m.id=qint32(get32(b,4));
    qsizetype p=8;
    int items=0;
    std::vector<Value *> open;  // Collections that have not ended yet.
    QSet<QByteArray> names;     // Of the current group. None may appear twice.
    while (p<b.size() && p<=maxAttributes) {
        const quint8 tag=quint8(b[p++]);
        if (tag==EndOfAttributes) {
            if (!open.empty()) return false;
            if (data) *data=p;
            return true;
        }
        if (tag<0x10) {
            if (!open.empty() || int(m.groups.size())>=maxGroups) return false;
            m.groups.push_back({tag,{}});names.clear();
            continue;
        }
        if (m.groups.empty() || p+4>b.size()) return false;
        const int nameLength=get16(b,p);p+=2;
        if (p+nameLength+2>b.size()) return false;
        const auto name=b.sliced(p,nameLength);p+=nameLength;
        const int valueLength=get16(b,p);p+=2;
        if (valueLength>maxValue || p+valueLength>b.size()) return false;
        const auto bytes=b.sliced(p,valueLength);p+=valueLength;
        if (++items>maxItems || !validValue(tag,bytes)) return false;
        std::vector<Value> *values=nullptr;
        if (!open.empty()) {
            // A collection holds member names, their values and its end.
            auto &members=open.back()->members;
            const bool unfinished=!members.empty() && members.back().values.empty();
            if (nameLength) return false;
            if (tag==EndCollection) {
                if (unfinished) return false;
                open.pop_back();
                continue;
            }
            if (tag==MemberName) {
                if (unfinished || members.size()>=64) return false;
                for (const auto &member:members) if (member.name==bytes) return false;
                members.push_back({bytes.toByteArray(),{}});
                continue;
            }
            if (members.empty()) return false;
            values=&members.back().values;
        } else {
            if (tag==EndCollection || tag==MemberName) return false;
            auto &group=m.groups.back();
            if (nameLength) {
                auto key=name.toByteArray();
                if (!validName(name) || names.contains(key)) return false;
                names.insert(key);
                group.attributes.push_back({std::move(key),{}});
            } else if (group.attributes.empty()) return false;
            values=&group.attributes.back().values;
        }
        values->push_back({tag,tag==BeginCollection?QByteArray():bytes.toByteArray(),{}});
        // While a collection is open only its own members grow, so the
        // pointers to it and to the ones around it stay valid.
        if (tag==BeginCollection) {
            if (int(open.size())>=maxDepth) return false;
            open.push_back(&values->back());
        }
    }
    return false;
}
QByteArray encode(const Message &m) {
    QByteArray out;
    out.append(char(m.major));out.append(char(m.minor));put16(out,m.code);put32(out,quint32(m.id));
    for (const auto &group:m.groups) {
        out.append(char(group.tag));
        for (const auto &a:group.attributes)
            for (size_t i=0;i<a.values.size();++i) putValue(out,i?QByteArrayView():QByteArrayView(a.name),a.values[i]);
    }
    out.append(char(EndOfAttributes));
    return out;
}
Value integer(qint32 v) {QByteArray b;put32(b,quint32(v));return {Integer,b,{}};}
Value enumeration(qint32 v) {QByteArray b;put32(b,quint32(v));return {Enumeration,b,{}};}
Value boolean(bool v) {return {Boolean,QByteArray(1,char(v)),{}};}
Value string(quint8 tag,QByteArrayView text) {return {tag,text.toByteArray(),{}};}
Value range(qint32 low,qint32 high) {QByteArray b;put32(b,quint32(low));put32(b,quint32(high));return {Range,b,{}};}
Value collection(std::vector<Attribute> members) {return {BeginCollection,{},std::move(members)};}
}

namespace {
using namespace ipp;
struct Media {const char *name;int width,height;};
// In hundredths of a millimetre. The viewer prints on its own paper, so these
// only let programs here lay out their pages.
constexpr Media sizes[]={
    {"iso_a4_210x297mm",21000,29700},{"na_letter_8.5x11in",21590,27940},{"na_legal_8.5x14in",21590,35560},
    {"iso_a3_297x420mm",29700,42000},{"iso_a5_148x210mm",14800,21000},{"iso_b5_176x250mm",17600,25000},
    {"na_executive_7.25x10.5in",18415,26670},{"na_ledger_11x17in",27940,43180},
    {"na_number-10_4.125x9.5in",10477,24130},{"iso_dl_110x220mm",11000,22000},
};
// A sixth of an inch, as on many office printers. CUPS calls every size
// borderless when the margins are zero.
constexpr int margin=423;
constexpr int maxClients=8,maxJobs=32,maxActive=4,maxCopies=99;
constexpr qint64 idleClient=60000,incomingJob=60000,drainTime=2000,maxDrain=64LL<<20;
enum JobState {Pending=3,Processing=5,Canceled=7,Aborted=8,Completed=9};
const char *const sideNames[]={"one-sided","two-sided-long-edge","two-sided-short-edge"};
Attribute one(QByteArray name,Value v) {Attribute a{std::move(name),{}};a.values.push_back(std::move(v));return a;}
Attribute list(QByteArray name,quint8 tag,std::initializer_list<const char *> texts) {
    Attribute a{std::move(name),{}};
    for (const auto *t:texts) a.values.push_back(string(tag,t));
    return a;
}
Value keyword(QByteArrayView text) {return string(Keyword,text);}
Value text(const QString &value) {return string(Text,value.toUtf8().left(maxValue));}
std::vector<Attribute> sizeOf(const Media &m,bool margins) {
    std::vector<Attribute> members{one("media-size",collection({one("x-dimension",integer(m.width)),one("y-dimension",integer(m.height))}))};
    if (margins) for (const char *side:{"media-bottom-margin","media-left-margin","media-right-margin","media-top-margin"})
        members.push_back(one(side,integer(margin)));
    return members;
}
// The text of a name or text value, without its language.
QString textOf(const Value &v) {
    if (v.tag==Text || v.tag==Name) return QString::fromUtf8(v.bytes);
    if ((v.tag==TextWithLanguage || v.tag==NameWithLanguage) && v.bytes.size()>=4)
        return QString::fromUtf8(v.bytes.mid(4+qFromBigEndian<quint16>(v.bytes.constData())));
    return {};
}
const Value *single(const Group &group,QByteArrayView name,std::initializer_list<quint8> tags) {
    const auto *a=group.find(name);
    if (!a || a->values.size()!=1) return nullptr;
    for (const auto tag:tags) if (a->values[0].tag==tag) return &a->values[0];
    return nullptr;
}
}

struct IppPrinter::State {
    struct Client {
        QTcpSocket *socket=nullptr;
        QByteArray in;   // Received bytes that are not handled yet.
        enum Phase {Head,Body,ChunkSize,ChunkData,ChunkEnd,Trailer,Draining} phase=Head;
        bool keep=true;
        qint64 left=0;   // Body or chunk bytes still to come.
        QByteArray body;
        int trailers=0;
        qint64 touched=0,drained=0;
        bool trusted=false; // The request names the user and password.
    };
    struct Record {
        quint32 id=0;
        int state=Pending;
        QByteArray reason="none";
        QString title,user;
        int copies=1;
        quint8 sides=0;
        bool monochrome=false,incoming=false;
        QByteArray pdf;
        qint64 bytes=0,born=0,created=0,processing=0,completed=0;
    };
    IppPrinter *q;
    QTcpServer server;
    QTimer tick;
    QElapsedTimer clock;
    QString name="FluxDesk",info="FluxDesk",location="FluxDesk session";
    QByteArray path,uuid,user,password;
    quint16 port=0;
    qint64 limit=printLimit;
    bool live=false;
    quint32 nextId=1;
    std::deque<Record> jobs;
    std::map<QTcpSocket *,std::unique_ptr<Client>> clients;
    qint64 noted=-10000;  // When a refused request was last logged.
    int unnoted=0;

    explicit State(IppPrinter *owner) : q(owner) {
        clock.start();
        tick.setInterval(1000);
        QObject::connect(&tick,&QTimer::timeout,&server,[this]{expire();});
        QObject::connect(&server,&QTcpServer::newConnection,&server,[this]{incoming();});
    }
    qint64 now() const {return clock.elapsed();}
    qint64 upTime() const {return now()/1000+1;}
    qint64 bodyLimit() const {return maxAttributes+limit;}
    QByteArray host() const {return "127.0.0.1:"+QByteArray::number(port);}
    QByteArray printerUri() const {return "ipp://"+host()+path;}
    QByteArray deviceUri() const {return "ipp://"+user+':'+password+'@'+host()+path;}
    // HTTP Basic with the user and password of deviceUri(). Every byte is
    // compared, so the time taken does not tell how much of it was right.
    bool authorized(const QByteArray &field) const {
        const auto space=field.indexOf(' ');
        if (space<=0 || field.left(space).toLower()!="basic" || user.isEmpty()) return false;
        const auto decoded=QByteArray::fromBase64Encoding(field.mid(space+1).trimmed(),QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded) return false;
        const auto &given=decoded.decoded;
        const auto wanted=user+':'+password;
        uchar diff=given.size()!=wanted.size();
        for (qsizetype i=0;i<wanted.size();++i) diff|=uchar(wanted[i])^uchar(i<given.size()?given[i]:0);
        return !diff;
    }

    void close() {
        live=false;tick.stop();server.close();
        for (auto &[socket,c]:clients) {socket->disconnect();socket->abort();socket->deleteLater();}
        clients.clear();jobs.clear();
    }
    void incoming() {
        while (auto *socket=server.nextPendingConnection()) {
            if (!live || !socket->peerAddress().isLoopback() || clients.size()>=size_t(maxClients)) {
                socket->abort();socket->deleteLater();continue;
            }
            socket->setReadBufferSize(256*1024);
            auto c=std::make_unique<Client>();
            c->socket=socket;c->touched=now();
            clients[socket]=std::move(c);
            QObject::connect(socket,&QTcpSocket::readyRead,&server,[this,socket]{
                auto it=clients.find(socket);
                if (it!=clients.end()) readable(*it->second);
            });
            // Queued, since a socket may report this from inside a handler.
            QObject::connect(socket,&QTcpSocket::disconnected,&server,[this,socket]{drop(socket);},Qt::QueuedConnection);
        }
    }
    void drop(QTcpSocket *socket) {
        auto it=clients.find(socket);
        if (it==clients.end()) return;
        socket->disconnect();socket->deleteLater();
        clients.erase(it);
    }
    void expire() {
        const auto t=now();
        std::vector<QTcpSocket *> stale;
        for (auto &[socket,c]:clients)
            if (t-c->touched>(c->phase==Client::Draining?drainTime:idleClient)) stale.push_back(socket);
        for (auto *socket:stale) {socket->abort();drop(socket);}
        // A job created without its document gives up its place after a while.
        for (auto &j:jobs) if (j.incoming && j.state==Pending && t-j.born>incomingJob) end(j,Aborted,"aborted-by-system");
    }
    int active() const {
        return int(std::count_if(jobs.begin(),jobs.end(),[](const Record &j){return j.state==Pending || j.state==Processing;}));
    }
    Record *job(quint32 id) {
        for (auto &j:jobs) if (j.id==id) return &j;
        return nullptr;
    }
    void end(Record &j,int state,QByteArray reason) {
        j.state=state;j.reason=std::move(reason);j.completed=upTime();j.incoming=false;j.pdf.clear();j.pdf.squeeze();
    }
    Record &create() {
        // Forget the oldest finished jobs first. Active ones are limited.
        while (jobs.size()>=size_t(maxJobs)) {
            auto it=std::find_if(jobs.begin(),jobs.end(),[](const Record &j){return j.state>=Canceled;});
            if (it==jobs.end()) break;
            jobs.erase(it);
        }
        jobs.push_back({});
        auto &j=jobs.back();
        j.id=nextId++;j.born=now();j.created=upTime();
        return j;
    }
    void announce() {QTimer::singleShot(0,q,[p=q]{emit p->ready();});}
    // A refused request, at most one line in 10 seconds, so that a client that keeps trying cannot fill the log.
    void note(const QString &what) {
        if (now()-noted<10000) {++unnoted;return;}
        qCWarning(lcPrint).noquote()<<what+(unnoted?QString(" %1 more were refused since the last such line.").arg(unnoted):QString());
        noted=now();unnoted=0;
    }

    // HTTP --------------------------------------------------------------
    void readable(Client &c) {
        c.touched=now();
        if (c.phase==Client::Draining) {
            c.drained+=c.socket->readAll().size();
            if (c.drained>maxDrain) {c.socket->abort();drop(c.socket);}
            return;
        }
        c.in+=c.socket->readAll();
        process(c);
    }
    void respond(Client &c,int code,QByteArrayView reason,const QByteArray &body={},QByteArrayView type={},bool head=false) {
        QByteArray out="HTTP/1.1 "+QByteArray::number(code)+' ';
        out.append(reason);out+="\r\n";
        if (!type.isEmpty()) {out+="Content-Type: ";out.append(type);out+="\r\n";}
        if (code==401) out+="WWW-Authenticate: Basic realm=\"FluxDesk\"\r\n";
        out+="Content-Length: "+QByteArray::number(body.size())+"\r\n";
        out+=c.keep?"Connection: keep-alive\r\n":"Connection: close\r\n";
        out+="Cache-Control: no-store\r\n\r\n";
        if (!head) out+=body;
        c.socket->write(out);
    }
    // Refuse a request. Keep reading and dropping what still arrives for a
    // moment, so that the client sees the answer rather than a reset.
    void refuse(Client &c,int code,QByteArrayView reason) {
        // Clients ask without credentials first and send them after a 401, so that one is routine.
        if (code!=401) note(QString("The printer refused an HTTP request: %1 %2.").arg(code).arg(QString::fromLatin1(reason)));
        c.keep=false;
        respond(c,code,reason);
        c.phase=Client::Draining;c.in.clear();c.body.clear();c.touched=now();
    }
    void process(Client &c) {
        for (;;) {
            switch (c.phase) {
            case Client::Head: {
                const auto end=c.in.indexOf("\r\n\r\n");
                if (end<0) {
                    if (c.in.size()>maxHead) refuse(c,431,"Request Header Fields Too Large");
                    return;
                }
                if (end>maxHead) return refuse(c,431,"Request Header Fields Too Large");
                const auto head=c.in.left(end);
                c.in.remove(0,end+4);
                if (!begin(c,head)) return;
                continue;
            }
            case Client::Body: {
                const auto n=qMin<qint64>(c.left,c.in.size());
                c.body.append(c.in.constData(),n);c.in.remove(0,n);c.left-=n;
                if (c.left) return;
                if (!dispatch(c)) return;
                continue;
            }
            case Client::ChunkSize: {
                const auto end=c.in.indexOf("\r\n");
                if (end<0) {
                    if (c.in.size()>64) refuse(c,400,"Bad Request");
                    return;
                }
                auto line=c.in.left(end);c.in.remove(0,end+2);
                if (const auto extension=line.indexOf(';');extension>=0) line.truncate(extension);
                line=line.trimmed();
                bool ok=!line.isEmpty() && line.size()<=8;
                for (const char ch:line) ok=ok && ((ch>='0' && ch<='9') || (ch>='a' && ch<='f') || (ch>='A' && ch<='F'));
                const qint64 size=ok?line.toLongLong(nullptr,16):-1;
                if (size<0) return refuse(c,400,"Bad Request");
                if (!size) {c.phase=Client::Trailer;c.trailers=0;continue;}
                if (c.body.size()+size>bodyLimit()) return refuse(c,413,"Request Entity Too Large");
                c.left=size;c.phase=Client::ChunkData;
                continue;
            }
            case Client::ChunkData: {
                const auto n=qMin<qint64>(c.left,c.in.size());
                c.body.append(c.in.constData(),n);c.in.remove(0,n);c.left-=n;
                if (c.left) return;
                c.phase=Client::ChunkEnd;
                continue;
            }
            case Client::ChunkEnd:
                if (c.in.size()<2) return;
                if (!c.in.startsWith("\r\n")) return refuse(c,400,"Bad Request");
                c.in.remove(0,2);c.phase=Client::ChunkSize;
                continue;
            case Client::Trailer: {
                const auto end=c.in.indexOf("\r\n");
                if (end<0) {
                    if (c.in.size()>maxHead) refuse(c,431,"Request Header Fields Too Large");
                    return;
                }
                c.in.remove(0,end+2);
                if (!end) {
                    if (!dispatch(c)) return;
                    continue;
                }
                if (++c.trailers>32) return refuse(c,431,"Request Header Fields Too Large");
                continue;
            }
            case Client::Draining:
                c.in.clear();
                return;
            }
        }
    }
    static bool token(QByteArrayView name) {
        if (name.isEmpty()) return false;
        for (const char ch:name)
            if (!((ch>='a' && ch<='z') || (ch>='A' && ch<='Z') || (ch>='0' && ch<='9') || QByteArrayView("!#$%&'*+-.^_`|~").contains(ch)))
                return false;
        return true;
    }
    // The request line and headers. False when the request was refused.
    bool begin(Client &c,const QByteArray &head) {
        auto lines=head.split('\n');
        if (lines.size()>65) {refuse(c,431,"Request Header Fields Too Large");return false;}
        for (qsizetype i=0;i+1<lines.size();++i) {
            if (!lines[i].endsWith('\r')) {refuse(c,400,"Bad Request");return false;}
            lines[i].chop(1);
        }
        const auto request=lines.front().split(' ');
        if (request.size()!=3 || !token(request[0]) || !request[1].startsWith('/') || request[1].size()>1024 ||
            !visible(request[1]) || (request[2]!="HTTP/1.1" && request[2]!="HTTP/1.0")) {refuse(c,400,"Bad Request");return false;}
        const bool http10=request[2]=="HTTP/1.0";
        std::map<QByteArray,QByteArray> headers;
        for (qsizetype i=1;i<lines.size();++i) {
            const auto &line=lines[i];
            const auto colon=line.indexOf(':');
            if (colon<=0 || !token(line.left(colon))) {refuse(c,400,"Bad Request");return false;}
            const auto key=line.left(colon).toLower();
            const auto value=line.mid(colon+1).trimmed();
            for (const char ch:value) if (uchar(ch)<0x20 && ch!='\t') {refuse(c,400,"Bad Request");return false;}
            if (headers.count(key)) {
                if (key=="content-length" || key=="host" || key=="transfer-encoding") {refuse(c,400,"Bad Request");return false;}
                headers[key]+=", "+value;
            } else headers[key]=value;
        }
        auto field=[&](const char *key){auto it=headers.find(key);return it==headers.end()?QByteArray():it->second;};
        const auto connection=field("connection").toLower();
        c.keep=http10?connection.contains("keep-alive"):!connection.contains("close");
        // Only names of this computer. A web page cannot use the printer under
        // a name of its own, even if it learned the address.
        const auto named=field("host").toLower();
        const bool local=named==host() || named=="localhost:"+QByteArray::number(port) || named=="127.0.0.1" || named=="localhost";
        if (named.isEmpty()?!http10:!local) {refuse(c,400,"Bad Request");return false;}
        // The path is visible to every account here, for example in
        // "lpstat -v", but the user and password stay with the print service.
        // Only a short request without them gets an answer, and only if it
        // asks for the printer's attributes, as "lpadmin -m everywhere" does.
        c.trusted=authorized(field("authorization"));
        const auto &method=request[0];
        const auto target=request[1];
        const bool chunked=headers.count("transfer-encoding")>0;
        const auto length=field("content-length");
        if (method=="GET" || method=="HEAD") {
            if (chunked || (!length.isEmpty() && length!="0")) {refuse(c,400,"Bad Request");return false;}
            if (!c.trusted) {refuse(c,401,"Unauthorized");return false;}
            if (target!=path && target!=path+'/') {refuse(c,404,"Not Found");return false;}
            const auto page="<!doctype html><meta charset=\"utf-8\"><title>"+info.toHtmlEscaped().toUtf8()+"</title><p>"+
                info.toHtmlEscaped().toUtf8()+" sends documents to the other computer of a FluxDesk session.</p>";
            respond(c,200,"OK",page,"text/html; charset=utf-8",method=="HEAD");
            if (!c.keep) {c.phase=Client::Draining;c.socket->disconnectFromHost();return false;}
            return true;
        }
        if (method!="POST") {refuse(c,405,"Method Not Allowed");return false;}
        if (target!=path && !jobPath(target)) {refuse(c,404,"Not Found");return false;}
        if (field("content-type").split(';').front().trimmed().toLower()!="application/ipp") {refuse(c,415,"Unsupported Media Type");return false;}
        const auto encoding=field("content-encoding").toLower();
        if (!encoding.isEmpty() && encoding!="identity") {refuse(c,415,"Unsupported Media Type");return false;}
        c.body.clear();
        if (chunked) {
            if (field("transfer-encoding").toLower()!="chunked") {refuse(c,501,"Not Implemented");return false;}
            if (!length.isEmpty()) {refuse(c,400,"Bad Request");return false;}
            if (!c.trusted) {refuse(c,401,"Unauthorized");return false;}
            c.phase=Client::ChunkSize;
        } else {
            if (length.isEmpty()) {refuse(c,411,"Length Required");return false;}
            bool ok=length.size()<=12;
            for (const char ch:length) ok=ok && ch>='0' && ch<='9';
            if (!ok) {refuse(c,400,"Bad Request");return false;}
            c.left=length.toLongLong();
            if (c.left>bodyLimit()) {refuse(c,413,"Request Entity Too Large");return false;}
            if (!c.trusted && c.left>maxAttributes) {refuse(c,401,"Unauthorized");return false;}
            c.phase=Client::Body;
        }
        const auto expect=field("expect").toLower();
        if (!expect.isEmpty()) {
            if (expect!="100-continue") {refuse(c,417,"Expectation Failed");return false;}
            if (!http10) c.socket->write("HTTP/1.1 100 Continue\r\n\r\n");
        }
        return true;
    }
    static bool visible(QByteArrayView text) {
        for (const char ch:text) if (uchar(ch)<=0x20 || uchar(ch)>=0x7f) return false;
        return true;
    }
    // A job URI is the printer's with the job number after it.
    std::optional<quint32> jobPath(QByteArrayView target) const {
        if (!target.startsWith(path+'/')) return std::nullopt;
        const auto digits=target.sliced(path.size()+1);
        if (digits.isEmpty() || digits.size()>9) return std::nullopt;
        for (const char ch:digits) if (ch<'0' || ch>'9') return std::nullopt;
        const auto id=digits.toUInt();
        return id?std::optional<quint32>(id):std::nullopt;
    }
    bool dispatch(Client &c) {
        auto body=std::exchange(c.body,{});
        if (c.trusted || (body.size()>=8 && qFromBigEndian<quint16>(body.constData()+2)==GetPrinterAttributes)) {
            const int operation=body.size()>=8?qFromBigEndian<quint16>(body.constData()+2):0;
            const auto response=answer(std::move(body));
            if (const int status=qFromBigEndian<quint16>(response.constData()+2);status>=0x0400)
                note(QString("The printer refused IPP operation 0x%1 with status 0x%2.").arg(operation,4,16,QChar('0')).arg(status,4,16,QChar('0')));
            respond(c,200,"OK",response,"application/ipp");
        } else respond(c,401,"Unauthorized");
        if (!c.keep) {c.phase=Client::Draining;c.socket->disconnectFromHost();return false;}
        c.phase=Client::Head;
        return true;
    }

    // IPP ---------------------------------------------------------------
    static Message reply(const Message &request,quint16 status,const char *message=nullptr) {
        Message out;
        out.major=request.major==1?1:2;out.minor=request.major==1?1:0;
        out.code=status;out.id=request.id;
        Group op{OperationGroup,{one("attributes-charset",string(Charset,"utf-8")),one("attributes-natural-language",string(Language,"en"))}};
        if (message) op.attributes.push_back(one("status-message",string(Text,message)));
        out.groups.push_back(std::move(op));
        return out;
    }
    // The URI of a printer or job, when it names this printer. The path is
    // what matters. The host was checked with the HTTP request.
    std::optional<QByteArray> pathOf(const Value *uri) const {
        if (!uri) return std::nullopt;
        const QUrl url(QString::fromLatin1(uri->bytes),QUrl::StrictMode);
        if (!url.isValid() || (url.scheme()!="ipp" && url.scheme()!="ipps")) return std::nullopt;
        return url.path(QUrl::FullyEncoded).toLatin1();
    }
    QSet<QByteArray> requested(const Group &op,bool &all,bool &bad) const {
        QSet<QByteArray> names;
        const auto *a=op.find("requested-attributes");
        all=!a;bad=false;
        if (!a) return names;
        for (const auto &v:a->values) {
            if (v.tag!=Keyword) {bad=true;return {};}
            names.insert(v.bytes);
        }
        return names;
    }
    std::vector<Attribute> printerAttributes(const Group &op,bool &bad) const {
        bool all=false;
        auto wanted=requested(op,all,bad);
        all=all || wanted.contains("all") || wanted.contains("printer-description") || wanted.contains("job-template");
        auto want=[&](const char *n){return all || wanted.contains(n);};
        std::vector<Attribute> out;
        auto add=[&](Attribute a){if (want(a.name.constData())) out.push_back(std::move(a));};
        const bool letter=QLocale::system().measurementSystem()==QLocale::ImperialUSSystem;
        const auto &standard=sizes[letter?1:0];
        add(one("charset-configured",string(Charset,"utf-8")));
        add(one("charset-supported",string(Charset,"utf-8")));
        add(one("color-supported",boolean(true)));
        add(one("compression-supported",keyword("none")));
        add(one("copies-default",integer(1)));
        add(one("copies-supported",range(1,maxCopies)));
        add(one("document-format-default",string(MimeType,"application/pdf")));
        add(one("document-format-supported",string(MimeType,"application/pdf")));
        add(one("generated-natural-language-supported",string(Language,"en")));
        add(list("ipp-versions-supported",Keyword,{"1.1","2.0"}));
        add(list("job-creation-attributes-supported",Keyword,{"copies","media","media-col","print-color-mode","sides"}));
        add(one("job-ids-supported",boolean(true)));
        add(one("job-k-octets-supported",range(0,int(qMin<qint64>(limit/1024,0x7fffffff)))));
        for (const char *side:{"media-bottom-margin-supported","media-left-margin-supported","media-right-margin-supported","media-top-margin-supported"})
            add(one(side,integer(margin)));
        // Only on request, as other printers do. It repeats every size.
        if (wanted.contains("media-col-database")) {
            Attribute database{"media-col-database",{}};
            for (const auto &m:sizes) database.values.push_back(collection(sizeOf(m,true)));
            out.push_back(std::move(database));
        }
        add(one("media-col-default",collection(sizeOf(standard,true))));
        add(list("media-col-supported",Keyword,{"media-size","media-bottom-margin","media-left-margin","media-right-margin","media-top-margin"}));
        add(one("media-default",keyword(standard.name)));
        Attribute supported{"media-supported",{}},dimensions{"media-size-supported",{}};
        for (const auto &m:sizes) {
            supported.values.push_back(keyword(m.name));
            dimensions.values.push_back(collection({one("x-dimension",integer(m.width)),one("y-dimension",integer(m.height))}));
        }
        add(std::move(dimensions));add(std::move(supported));
        add(one("multiple-document-jobs-supported",boolean(false)));
        add(one("multiple-operation-time-out",integer(int(incomingJob/1000))));
        add(one("natural-language-configured",string(Language,"en")));
        Attribute operations{"operations-supported",{}};
        for (const auto code:{PrintJob,ValidateJob,CreateJob,SendDocument,CancelJob,GetJobAttributes,GetJobs,GetPrinterAttributes})
            operations.values.push_back(enumeration(code));
        add(std::move(operations));
        add(one("pdl-override-supported",keyword("attempted")));
        add(one("print-color-mode-default",keyword("auto")));
        add(list("print-color-mode-supported",Keyword,{"auto","color","monochrome"}));
        add(one("printer-device-id",string(Text,"MFG:FluxDesk;MDL:Remote Printer;CMD:PDF;")));
        add(one("printer-get-attributes-supported",keyword("document-format")));
        add(one("printer-info",text(info)));
        add(one("printer-is-accepting-jobs",boolean(live)));
        add(one("printer-location",text(location)));
        add(one("printer-make-and-model",string(Text,"FluxDesk Remote Printer")));
        add(one("printer-more-info",string(Uri,"http://"+host()+path)));
        add(one("printer-name",string(Name,name.toUtf8().left(maxValue))));
        add(one("printer-state",enumeration(active()?4:3)));
        add(one("printer-state-reasons",keyword("none")));
        add(one("printer-up-time",integer(int(upTime()))));
        add(one("printer-uri-supported",string(Uri,printerUri())));
        add(one("printer-uuid",string(Uri,"urn:uuid:"+uuid)));
        add(one("queued-job-count",integer(active())));
        add(one("sides-default",keyword(sideNames[0])));
        add(list("sides-supported",Keyword,{sideNames[0],sideNames[1],sideNames[2]}));
        add(one("uri-authentication-supported",keyword("basic")));
        add(one("uri-security-supported",keyword("none")));
        add(list("which-jobs-supported",Keyword,{"completed","not-completed","all"}));
        return out;
    }
    std::vector<Attribute> jobAttributes(const Record &j,const QSet<QByteArray> &wanted,bool all) const {
        all=all || wanted.contains("all") || wanted.contains("job-description") || wanted.contains("job-status") || wanted.contains("job-template");
        std::vector<Attribute> out;
        auto add=[&](Attribute a){if (all || wanted.contains(a.name)) out.push_back(std::move(a));};
        auto time=[](qint64 t){return t?integer(int(t)):Value{NoValue,{},{}};};
        add(one("copies",integer(j.copies)));
        add(one("job-id",integer(int(j.id))));
        add(one("job-impressions-completed",integer(0)));
        add(one("job-k-octets",integer(int((j.bytes+1023)/1024))));
        add(one("job-name",string(Name,j.title.toUtf8().left(maxValue))));
        add(one("job-originating-user-name",string(Name,j.user.toUtf8().left(maxValue))));
        add(one("job-printer-up-time",integer(int(upTime()))));
        add(one("job-printer-uri",string(Uri,printerUri())));
        add(one("job-state",enumeration(j.state)));
        add(one("job-state-reasons",keyword(j.incoming?QByteArray("job-incoming"):j.reason)));
        add(one("job-uri",string(Uri,printerUri()+'/'+QByteArray::number(j.id))));
        add(one("time-at-completed",time(j.completed)));
        add(one("time-at-creation",integer(int(j.created))));
        add(one("time-at-processing",time(j.processing)));
        return out;
    }
    // What a new job asks for. Values this printer cannot honor are replaced
    // and listed, or refused when the client wants them exactly.
    quint16 checkJob(const Message &request,Message &out,Record &settings) const {
        const auto &op=request.groups.front();
        if (const auto *a=op.find("document-format")) {
            const auto *v=single(op,"document-format",{MimeType});
            if (!v) return BadRequest;
            const auto format=v->bytes.toLower();
            if (format!="application/pdf" && format!="application/octet-stream") {
                out.groups.push_back({UnsupportedGroup,{*a}});
                return FormatNotSupported;
            }
        }
        if (op.find("compression")) {
            const auto *v=single(op,"compression",{Keyword});
            if (!v) return BadRequest;
            if (v->bytes!="none") return CompressionNotSupported;
        }
        if (op.find("job-name")) {
            const auto *v=single(op,"job-name",{Name,NameWithLanguage});
            if (!v) return BadRequest;
            settings.title=textOf(*v);
        }
        if (op.find("requesting-user-name")) {
            const auto *v=single(op,"requesting-user-name",{Name,NameWithLanguage});
            if (!v) return BadRequest;
            settings.user=textOf(*v);
        }
        const auto *fidelity=single(op,"ipp-attribute-fidelity",{Boolean});
        std::vector<Attribute> replaced;
        for (const auto &group:request.groups) {
            if (group.tag!=JobGroup) continue;
            for (const auto &a:group.attributes) {
                const auto *v=a.values.size()==1?&a.values[0]:nullptr;
                if (a.name=="copies") {
                    if (v && v->tag==Integer && v->number()>=1 && v->number()<=maxCopies) settings.copies=v->number();
                    else replaced.push_back(a);
                } else if (a.name=="sides") {
                    const auto it=v && v->tag==Keyword?std::find(std::begin(sideNames),std::end(sideNames),v->bytes):std::end(sideNames);
                    if (it!=std::end(sideNames)) settings.sides=quint8(it-std::begin(sideNames));
                    else replaced.push_back(a);
                } else if (a.name=="print-color-mode") {
                    const auto mode=v && v->tag==Keyword?v->bytes:QByteArray();
                    if (mode=="auto" || mode=="color") settings.monochrome=false;
                    else if (mode=="monochrome" || mode=="auto-monochrome" || mode=="process-monochrome" || mode=="bi-level") settings.monochrome=true;
                    else replaced.push_back(a);
                }
            }
        }
        if (replaced.empty()) return Ok;
        out.groups.push_back({UnsupportedGroup,std::move(replaced)});
        return fidelity && fidelity->number()?ValuesNotSupported:OkSubstituted;
    }
    // The document of a request, when it is a PDF within the limit.
    quint16 checkDocument(const QByteArray &data) const {
        if (data.size()>limit) return TooLarge;
        return data.startsWith("%PDF-")?Ok:FormatError;
    }
    Record *target(const Group &op,quint16 &status) {
        status=BadRequest;
        const auto *jobUri=single(op,"job-uri",{Uri});
        const auto *printer=single(op,"printer-uri",{Uri});
        std::optional<quint32> id;
        if (jobUri && !printer && !op.find("job-id")) {
            const auto p=pathOf(jobUri);
            if (p) id=jobPath(*p);
            if (!id) {status=NotFound;return nullptr;}
        } else if (printer && !jobUri) {
            const auto *number=single(op,"job-id",{Integer});
            if (pathOf(printer)!=path || !number) return nullptr;
            if (number->number()<1) {status=NotFound;return nullptr;}
            id=quint32(number->number());
        } else return nullptr;
        auto *j=job(*id);
        if (!j) status=NotFound;
        return j;
    }
    QByteArray answer(QByteArray body) {
        Message request;
        qsizetype at=0;
        if (!decode(body,request,&at)) {
            Message header;
            if (body.size()>=8) {header.major=quint8(body[0]);header.id=qint32(qFromBigEndian<quint32>(body.constData()+4));}
            return encode(reply(header,BadRequest,"Malformed request."));
        }
        if (request.major<1 || request.major>2) {
            auto out=reply(request,VersionNotSupported);
            out.major=1;out.minor=1;
            return encode(out);
        }
        if (request.id<=0 || request.groups.empty() || request.groups.front().tag!=OperationGroup)
            return encode(reply(request,BadRequest,"Missing operation attributes."));
        const auto &op=request.groups.front();
        if (op.attributes.size()<2 || op.attributes[0].name!="attributes-charset" || op.attributes[1].name!="attributes-natural-language" ||
            !single(op,"attributes-charset",{Charset}) || !single(op,"attributes-natural-language",{Language}))
            return encode(reply(request,BadRequest,"Missing charset or language."));
        const auto charset=op.attributes[0].values[0].bytes.toLower();
        if (charset!="utf-8" && charset!="us-ascii") return encode(reply(request,CharsetNotSupported));
        for (size_t i=1;i<request.groups.size();++i)
            if (request.groups[i].tag==OperationGroup) return encode(reply(request,BadRequest,"Two operation groups."));
        const bool printerOp=request.code==PrintJob || request.code==ValidateJob || request.code==CreateJob ||
                             request.code==GetPrinterAttributes || request.code==GetJobs;
        if (printerOp && (op.find("job-uri") || pathOf(single(op,"printer-uri",{Uri}))!=path))
            return encode(reply(request,BadRequest,"Unknown printer."));
        auto out=reply(request,Ok);
        switch (request.code) {
        case GetPrinterAttributes: {
            bool bad=false;
            auto attributes=printerAttributes(op,bad);
            if (bad) return encode(reply(request,BadRequest));
            out.groups.push_back({PrinterGroup,std::move(attributes)});
            return encode(out);
        }
        case ValidateJob: {
            Record settings;
            out.code=checkJob(request,out,settings);
            return encode(out);
        }
        case PrintJob: case CreateJob: {
            if (!live) return encode(reply(request,NotAccepting));
            Record settings;
            out.code=checkJob(request,out,settings);
            if (out.code!=Ok && out.code!=OkSubstituted) return encode(out);
            if (active()>=maxActive) return encode(reply(request,Busy,"Busy. Try again later."));
            if (request.code==PrintJob) {
                body.remove(0,at);
                if (body.isEmpty()) return encode(reply(request,BadRequest,"No document."));
                if (const auto problem=checkDocument(body)) return encode(reply(request,problem));
            }
            auto &j=create();
            j.title=settings.title;j.user=settings.user;j.copies=settings.copies;j.sides=settings.sides;j.monochrome=settings.monochrome;
            if (request.code==PrintJob) {j.bytes=body.size();j.pdf=std::move(body);announce();}
            else j.incoming=true;
            out.groups.push_back({JobGroup,jobAttributes(j,{"job-id","job-uri","job-state","job-state-reasons"},false)});
            return encode(out);
        }
        case SendDocument: {
            quint16 status=Ok;
            auto *j=target(op,status);
            if (!j) return encode(reply(request,status));
            const auto *last=single(op,"last-document",{Boolean});
            if (!last) return encode(reply(request,BadRequest,"Missing last-document."));
            if (!j->incoming || j->state!=Pending) return encode(reply(request,NotPossible,"The job does not take documents."));
            Record settings;
            const auto checked=checkJob(request,out,settings);
            if (checked!=Ok && checked!=OkSubstituted) {out.code=checked;return encode(out);}
            body.remove(0,at);
            if (!body.isEmpty()) {
                if (!j->pdf.isEmpty()) return encode(reply(request,MultipleDocuments));
                if (const auto problem=checkDocument(body)) {
                    end(*j,Aborted,"document-format-error");
                    return encode(reply(request,problem));
                }
                j->bytes=body.size();j->pdf=std::move(body);
            }
            if (last->number()) {
                if (j->pdf.isEmpty()) {
                    end(*j,Aborted,"aborted-by-system");
                    return encode(reply(request,BadRequest,"No document."));
                }
                j->incoming=false;
                announce();
            }
            out.groups.push_back({JobGroup,jobAttributes(*j,{"job-id","job-uri","job-state","job-state-reasons"},false)});
            return encode(out);
        }
        case CancelJob: {
            quint16 status=Ok;
            auto *j=target(op,status);
            if (!j) return encode(reply(request,status));
            if (j->state>=Canceled) return encode(reply(request,NotPossible,"The job has ended."));
            const bool taken=j->state==Processing;
            const auto id=j->id;
            end(*j,Canceled,"job-canceled-by-user");
            if (taken) QTimer::singleShot(0,q,[p=q,id]{emit p->cancelled(id);});
            return encode(out);
        }
        case GetJobAttributes: {
            quint16 status=Ok;
            auto *j=target(op,status);
            if (!j) return encode(reply(request,status));
            bool all=false,bad=false;
            const auto wanted=requested(op,all,bad);
            if (bad) return encode(reply(request,BadRequest));
            out.groups.push_back({JobGroup,jobAttributes(*j,wanted,all)});
            return encode(out);
        }
        case GetJobs: {
            QByteArray which="not-completed";
            if (op.find("which-jobs")) {
                const auto *v=single(op,"which-jobs",{Keyword});
                if (!v) return encode(reply(request,BadRequest));
                which=v->bytes;
                if (which!="not-completed" && which!="completed" && which!="all") return encode(reply(request,ValuesNotSupported));
            }
            int most=maxJobs;
            if (op.find("limit")) {
                const auto *v=single(op,"limit",{Integer});
                if (!v || v->number()<1) return encode(reply(request,BadRequest));
                most=v->number();
            }
            bool all=false,bad=false;
            auto wanted=requested(op,all,bad);
            if (bad) return encode(reply(request,BadRequest));
            if (all) {wanted={"job-id","job-uri"};all=false;}
            // Newest first, as CUPS lists them.
            for (auto it=jobs.rbegin();it!=jobs.rend() && most>0;++it) {
                const bool done=it->state>=Canceled;
                if ((which=="completed" && !done) || (which=="not-completed" && done)) continue;
                out.groups.push_back({JobGroup,jobAttributes(*it,wanted,false)});
                --most;
            }
            return encode(out);
        }
        default:
            return encode(reply(request,OperationNotSupported));
        }
    }
};

IppPrinter::IppPrinter(QObject *parent) : QObject(parent),s(std::make_unique<State>(this)) {}
IppPrinter::~IppPrinter() {s->close();}
void IppPrinter::describe(const QString &name,const QString &info,const QString &location) {
    if (s->live) return;
    s->name=name;s->info=info;s->location=location;
}
void IppPrinter::setDocumentLimit(qint64 bytes) {s->limit=qBound(qint64(1024),bytes,qint64(printLimit));}
bool IppPrinter::start() {
    if (s->live) return false;
    if (!s->server.listen(QHostAddress::LocalHost,0)) {
        qCWarning(lcPrint).noquote()<<"The printer could not listen on 127.0.0.1:"<<s->server.errorString();
        return false;
    }
    s->port=s->server.serverPort();
    // The path, user and password are the keys, so they come from the
    // system's random source. Letters and digits need no escaping in a URI.
    auto random=[](int length){
        static constexpr char alphabet[]="abcdefghijklmnopqrstuvwxyz0123456789";
        QByteArray key;
        for (int i=0;i<length;++i) key+=alphabet[QRandomGenerator::system()->bounded(36)];
        return key;
    };
    s->path="/ipp/print/"+random(32);
    s->user=random(16);s->password=random(32);
    s->uuid=QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    s->live=true;s->tick.start();
    return true;
}
void IppPrinter::stop() {s->close();}
bool IppPrinter::running() const {return s->live;}
QUrl IppPrinter::uri() const {return s->live?QUrl(QString::fromLatin1(s->deviceUri())):QUrl();}
bool IppPrinter::take(Job &job) {
    for (auto &j:s->jobs) {
        if (j.state!=Pending || j.incoming || j.pdf.isEmpty()) continue;
        j.state=Processing;j.reason="job-printing";j.processing=s->upTime();
        job.id=j.id;job.title=j.title;job.copies=j.copies;job.sides=j.sides;job.monochrome=j.monochrome;
        job.pdf=std::exchange(j.pdf,{});
        return true;
    }
    return false;
}
void IppPrinter::finish(quint32 id,bool delivered) {
    auto *j=s->job(id);
    if (j && j->state==Processing) s->end(*j,delivered?Completed:Aborted,delivered?"job-completed-successfully":"aborted-by-system");
}
}
