// Remote printing, see src/remoteprint.h. Covers the IPP codec with hostile
// input, the loopback printer over HTTP, the relay between two sessions with
// a fake viewer that must receive the exact bytes, the queue commands with a
// fake runner, cleanup after a crash and the Windows spool folder. With
// --ipptool, the CUPS test tool talks to the printer the way the system
// does, and libcups builds the PPD that "lpadmin -m everywhere" would build.
// Nothing is ever added to the printers of this computer.
#include "loopback.h"
#include "ipprinter.h"
#include "printqueue.h"
#include "remoteprint.h"
#include "toolchannel.h"
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QLockFile>
#include <QMutex>
#include <QNetworkInterface>
#include <QPainter>
#include <QMessageBox>
#include <QPdfWriter>
#include <QPrintPreviewDialog>
#include <QProcess>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QSysInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtConcurrentRun>
#include <QtEndian>
#include <cstdio>
#include <functional>
#include <memory>
#include <stdexcept>
#ifndef _WIN32
#include <dlfcn.h>
#endif

using namespace flux;
using namespace flux::ipp;
namespace {
void check(bool ok,const QString &what) {if (!ok) throw std::runtime_error(what.toStdString());}
void wait(int ms) {QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}
bool until(const std::function<bool()> &done,int ms=10000) {
    QElapsedTimer t;t.start();
    while (!done() && t.elapsed()<ms) wait(5);
    return done();
}
bool save(const QString &path,const QByteArray &data) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data)==data.size();
}
QByteArray load(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();
}
QByteArray pdfBytes(int size,quint32 seed) {
    QByteArray b("%PDF-1.7\n");
    QRandomGenerator rng(seed);
    while (b.size()<size-7) b.append(char(rng.bounded(256)));
    return b+"\n%%EOF\n";
}
QByteArray realPdf() {
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    {
        QPdfWriter writer(&buffer);
        writer.setTitle("FluxDesk printing test");
        QPainter painter(&writer);
        painter.drawText(QPointF(200,200),"FluxDesk printing test");
    }
    return buffer.data();
}

// IPP ---------------------------------------------------------------------
Attribute one(QByteArray name,Value v) {Attribute a{std::move(name),{}};a.values.push_back(std::move(v));return a;}
Message request(quint16 operation,const QString &uri,qint32 id=1) {
    Message m;m.code=operation;m.id=id;
    m.groups.push_back({OperationGroup,{one("attributes-charset",string(Charset,"utf-8")),
                                        one("attributes-natural-language",string(Language,"en")),
                                        one("printer-uri",string(Uri,uri.toUtf8()))}});
    return m;
}
const Attribute *find(const Message &m,quint8 group,QByteArrayView name) {
    for (const auto &g:m.groups) if (g.tag==group) if (const auto *a=g.find(name)) return a;
    return nullptr;
}
QByteArray tlv(quint8 tag,QByteArrayView name,QByteArrayView value) {
    QByteArray b;
    char n[2];
    b.append(char(tag));qToBigEndian(quint16(name.size()),n);b.append(n,2);b.append(name);
    qToBigEndian(quint16(value.size()),n);b.append(n,2);b.append(value);
    return b;
}
QByteArray head(quint16 operation=GetPrinterAttributes,quint8 major=2) {
    QByteArray b(8,0);
    b[0]=char(major);qToBigEndian(operation,b.data()+2);b[7]=1;
    return b;
}
QByteArray number(qint32 v) {QByteArray b(4,0);qToBigEndian(v,b.data());return b;}
QByteArray openingAttributes() {
    return tlv(Charset,"attributes-charset","utf-8")+tlv(Language,"attributes-natural-language","en");
}

// HTTP --------------------------------------------------------------------
struct Reply {
    int status=0;
    QByteArray headers,body;
    Message ipp;
    bool decoded=false;
};
// One whole response from the front of `in`. Skips 100 Continue.
bool parse(QByteArray &in,Reply &out) {
    for (;;) {
        const auto end=in.indexOf("\r\n\r\n");
        if (end<0) return false;
        const auto header=in.left(end);
        const int status=header.mid(9,3).toInt();
        if (status==100) {in.remove(0,end+4);continue;}
        qint64 length=0;
        for (auto line:header.split('\n'))
            if (line.trimmed().toLower().startsWith("content-length:")) length=line.trimmed().mid(15).trimmed().toLongLong();
        if (in.size()<end+4+length) return false;
        out.status=status;out.headers=header;out.body=in.mid(end+4,length);
        in.remove(0,end+4+length);
        out.decoded=decode(out.body,out.ipp);
        return true;
    }
}
// The credentials of a device URI, as the print service sends them.
QByteArray authorization(const QUrl &uri) {
    if (uri.userName().isEmpty()) return {};
    return "Authorization: Basic "+(uri.userName()+':'+uri.password()).toLatin1().toBase64()+"\r\n";
}
QByteArray post(const QUrl &uri,const QByteArray &body,bool chunked=true,const QByteArray &extra={}) {
    QByteArray r="POST "+uri.path().toLatin1()+" HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(uri.port())+
                 "\r\nContent-Type: application/ipp\r\n"+authorization(uri)+extra;
    if (!chunked) return r+"Content-Length: "+QByteArray::number(body.size())+"\r\n\r\n"+body;
    r+="Transfer-Encoding: chunked\r\nExpect: 100-continue\r\n\r\n";
    for (qsizetype at=0;at<body.size();at+=50000) {
        const auto piece=body.mid(at,50000);
        r+=QByteArray::number(piece.size(),16)+"\r\n"+piece+"\r\n";
    }
    return r+"0\r\n\r\n";
}
// On the window thread, where the printer answers, so the event loop runs.
Reply exchange(QTcpSocket &socket,const QByteArray &raw,int ms=10000) {
    QByteArray in;
    Reply reply;
    socket.write(raw);
    QElapsedTimer t;t.start();
    while (t.elapsed()<ms) {
        wait(2);
        in+=socket.readAll();
        if (parse(in,reply)) return reply;
        if (socket.state()!=QAbstractSocket::ConnectedState) break;
    }
    in+=socket.readAll();
    parse(in,reply);
    return reply;
}
bool connectTo(QTcpSocket &socket,quint16 port) {
    socket.connectToHost(QHostAddress::LocalHost,port);
    return until([&]{return socket.state()==QAbstractSocket::ConnectedState;},5000);
}
Reply call(const QUrl &uri,const Message &m,const QByteArray &document={},bool chunked=true) {
    QTcpSocket socket;
    check(connectTo(socket,quint16(uri.port())),"Cannot reach the printer");
    return exchange(socket,post(uri,encode(m)+document,chunked));
}
Reply raw(quint16 port,const QByteArray &bytes) {
    QTcpSocket socket;
    check(connectTo(socket,port),"Cannot reach the printer");
    return exchange(socket,bytes,5000);
}
// Like lpadmin, from another thread that may block.
Reply blockingCall(const QUrl &uri,const Message &m) {
    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost,quint16(uri.port()));
    if (!socket.waitForConnected(5000)) return {};
    socket.write(post(uri,encode(m),false));
    QByteArray in;
    Reply reply;
    QElapsedTimer t;t.start();
    while (t.elapsed()<10000 && !parse(in,reply)) {socket.waitForReadyRead(100);in+=socket.readAll();}
    return reply;
}
int jobState(const QUrl &uri,const Message &query) {
    const auto reply=call(uri,query);
    const auto *state=find(reply.ipp,JobGroup,"job-state");
    return state && state->values.size()==1?state->values[0].number():-1;
}
Message attributesRequest(const QUrl &uri) {
    auto m=request(GetPrinterAttributes,uri.toString());
    m.groups[0].attributes.push_back({"requested-attributes",{string(Keyword,"all"),string(Keyword,"media-col-database")}});
    return m;
}

// The system, as far as these tests need it -------------------------------
struct FakeSystem {
    QMutex mutex;
    QList<QueueCommand> commands;
    std::function<int(const QueueCommand &,QByteArray *)> behavior;
    QueueRunner runner() {
        return [this](const QueueCommand &c,QByteArray *output){
            std::function<int(const QueueCommand &,QByteArray *)> act;
            {QMutexLocker lock(&mutex);commands.append(c);act=behavior;}
            return act?act(c,output):0;
        };
    }
    QList<QueueCommand> seen() {QMutexLocker lock(&mutex);return commands;}
    void clear() {QMutexLocker lock(&mutex);commands.clear();}
};
// What lpadmin -m everywhere does first: ask the printer what it can do.
int fakeLpadmin(const QueueCommand &c,QByteArray *output) {
    const auto at=c.arguments.indexOf("-v");
    if (!c.arguments.contains("everywhere") || at<0 || at+1>=c.arguments.size()) return 0;
    // Without the user and password of the URI, as the real lpadmin asks.
    const QUrl uri(c.arguments.at(at+1));
    const auto reply=blockingCall(uri.adjusted(QUrl::RemoveUserInfo),attributesRequest(uri));
    const auto *formats=find(reply.ipp,PrinterGroup,"document-format-supported");
    const bool pdf=formats && std::any_of(formats->values.begin(),formats->values.end(),[](const Value &v){return v.bytes=="application/pdf";});
    if (reply.status==200 && reply.ipp.code==Ok && pdf && find(reply.ipp,PrinterGroup,"media-supported")) return 0;
    if (output) *output="lpadmin: Unable to query printer: Bad response";
    return 1;
}
// The script of a PowerShell command, or nothing. Safe on any thread.
QString scriptOf(const QueueCommand &c) {
    if (!c.arguments.contains("-Command") || !c.input.endsWith("\n\n") || c.input.count('\n')!=2) return {};
    // Characters beyond ASCII come by number, in brackets.
    auto script=QString::fromLatin1(c.input);
    static const QRegularExpression number(R"('\+\[char\](\d+)\+')"),brackets(R"(\(('(?:[^']|'')*')\))");
    for (auto m=number.match(script);m.hasMatch();m=number.match(script))
        script.replace(m.capturedStart(),m.capturedLength(),QChar(char16_t(m.captured(1).toUInt())));
    return script.replace(brackets,"\\1").replace(";  ","\n");
}
QString decodedScript(const QueueCommand &c) {
    const auto script=scriptOf(c);
    check(!script.isEmpty(),"PowerShell gets no script that can be read");
    return script;
}
// A CUPS queue that needs no account of this system, so it works anywhere.
QueueSpec testQueue(const QString &name) {
    QueueSpec spec;
    spec.kind=QueueSpec::Cups;spec.tag=randomTag();spec.name="FluxDesk-"+name+"-"+spec.tag;
    spec.description=QString::fromUtf8("FluxDesk – ")+name;spec.uri="ipp://127.0.0.1:1/ipp/print/x";spec.user="tester";
    return spec;
}
QString recordKey(const QString &tag) {return "printerQueues/"+tag;}
QString lockPath(const QString &tag) {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("printers/"+tag+".lock");
}

// Tests -------------------------------------------------------------------
void codec() {
    Message m;
    m.code=PrintJob;m.id=7;
    m.groups.push_back({OperationGroup,{one("attributes-charset",string(Charset,"utf-8")),one("attributes-natural-language",string(Language,"en")),
        one("printer-uri",string(Uri,"ipp://127.0.0.1:631/ipp/print/x")),
        one("job-name",string(NameWithLanguage,QByteArray("\0\x02" "en" "\0\x05" "hello",11)))}});
    Group job{JobGroup,{}};
    job.attributes.push_back(one("copies",integer(3)));
    job.attributes.push_back({"sides",{string(Keyword,"one-sided"),string(Keyword,"two-sided-long-edge")}});
    job.attributes.push_back(one("media-col",collection({one("media-size",collection({one("x-dimension",integer(21000)),one("y-dimension",integer(29700))})),
                                                         one("media-type",string(Keyword,"stationery"))})));
    job.attributes.push_back(one("page-ranges",range(1,5)));
    job.attributes.push_back(one("ipp-attribute-fidelity",boolean(false)));
    job.attributes.push_back(one("printer-resolution",Value{Resolution,QByteArray("\0\0\x01\x2c\0\0\x01\x2c\x03",9),{}}));
    job.attributes.push_back(one("job-hold-until",Value{NoValue,{},{}}));
    m.groups.push_back(job);
    const auto bytes=encode(m)+QByteArray("%PDF-1.4 data");
    Message back;
    qsizetype at=0;
    check(decode(bytes,back,&at),"A well-formed message did not decode");
    check(bytes.mid(at)=="%PDF-1.4 data","The document starts in the wrong place");
    check(encode(back)==bytes.left(at),"A message changed in a round trip");
    const auto *media=back.groups[1].find("media-col");
    check(media && media->values[0].members.size()==2 && media->values[0].members[0].values[0].members[1].values[0].number()==29700,
          "A collection lost its members");
    // Every message cut short of its end fails.
    for (qsizetype n=0;n<at;++n) check(!decode(bytes.left(n),back),QString("A message cut at %1 bytes decoded").arg(n));

    const auto ok=head()+"\x01"+openingAttributes();
    const QByteArray value4(4,0);
    const QByteArray begin=tlv(BeginCollection,"c",{}),member=tlv(MemberName,{},"m"),end=tlv(EndCollection,{},{});
    QByteArray deep=begin;
    for (int i=0;i<4;++i) deep+=member+tlv(BeginCollection,{},{});
    deep+=member+tlv(Integer,{},value4);
    for (int i=0;i<5;++i) deep+=end;
    QByteArray many=tlv(Integer,"n",value4);
    for (int i=0;i<maxItems;++i) many+=tlv(Integer,{},value4);
    QByteArray huge;
    for (int i=0;i<70;++i) huge+=tlv(OctetString,QByteArray("o")+QByteArray::number(i),QByteArray(1000,'x'));
    const std::vector<std::pair<const char *,QByteArray>> malformed{
        {"no end tag",ok},
        {"an integer of three bytes",ok+tlv(Integer,"i",QByteArray(3,0))+"\x03"},
        {"a boolean of two",ok+tlv(Boolean,"b",QByteArray(1,2))+"\x03"},
        {"an extra value first",head()+"\x01"+tlv(Integer,{},value4)+"\x03"},
        {"a value before any group",head()+tlv(Keyword,"k","x")+"\x03"},
        {"a name with a space",ok+tlv(Keyword,"bad name","x")+"\x03"},
        {"a name of 256 bytes",ok+tlv(Keyword,QByteArray(256,'a'),"x")+"\x03"},
        {"a repeated attribute",ok+tlv(Keyword,"a","x")+tlv(Keyword,"a","y")+"\x03"},
        {"a value over 1023 bytes",ok+tlv(Text,"t",QByteArray(1024,'a'))+"\x03"},
        {"text that is not UTF-8",ok+tlv(Text,"t","\xff\xfe")+"\x03"},
        {"text with a zero byte",ok+tlv(Text,"t",QByteArray("a\0b",3))+"\x03"},
        {"a keyword with a space",ok+tlv(Keyword,"k","two words")+"\x03"},
        {"a member name outside a collection",ok+tlv(MemberName,{},"m")+"\x03"},
        {"an end outside a collection",ok+tlv(EndCollection,{},{})+"\x03"},
        {"a collection without its end",ok+begin+member+tlv(Integer,{},value4)+"\x03"},
        {"a member without a value",ok+begin+member+end+"\x03"},
        {"a member with its own name",ok+begin+tlv(Integer,"named",value4)+end+"\x03"},
        {"a repeated member",ok+begin+member+tlv(Integer,{},value4)+member+tlv(Integer,{},value4)+end+"\x03"},
        {"a member name with a space",ok+begin+tlv(MemberName,{},"bad name")+tlv(Integer,{},value4)+end+"\x03"},
        {"a collection with a value",ok+tlv(BeginCollection,"c","x")+member+tlv(Integer,{},value4)+end+"\x03"},
        {"collections five deep",ok+deep+"\x03"},
        {"too many values",ok+many+"\x03"},
        {"over 64 KiB of attributes",ok+huge+"\x03"},
        {"an extension tag",ok+tlv(0x7f,"x",value4)+"\x03"},
        {"a reserved tag",ok+tlv(0x40,"x","a")+"\x03"},
        {"a range that runs backwards",ok+tlv(Range,"r",number(5)+number(1))+"\x03"},
        {"a resolution in unknown units",ok+tlv(Resolution,"r",number(300)+number(300)+QByteArray(1,9))+"\x03"},
        {"an out-of-band value with bytes",ok+tlv(NoValue,"x","a")+"\x03"},
        {"text with a language that does not add up",ok+tlv(TextWithLanguage,"t",QByteArray("\0\x02" "en" "\0\x09" "abc",9))+"\x03"},
        {"a value longer than the message",ok+QByteArray("\x44\0\x01k\x7f\xff",6)+"x"},
        {"a name longer than the message",ok+QByteArray("\x44\x7f\xff",3)+"k"},
        {"seventeen groups",head()+QByteArray(17,'\x01')+"\x03"},
        {"nothing",QByteArray()},
    };
    for (const auto &[what,bytes]:malformed) check(!decode(bytes,back),QString("Decoded ")+what);
    // Random damage never crashes, and whatever still decodes stays stable.
    QRandomGenerator rng(2026);
    const auto good=bytes.left(at);
    for (int round=0;round<5000;++round) {
        auto bad=good;
        for (int n=1+int(rng.bounded(4));n>0;--n) {
            const int pos=int(rng.bounded(int(bad.size())));
            switch (rng.bounded(4)) {
            case 0: bad[pos]=char(rng.bounded(256));break;
            case 1: bad.insert(pos,char(rng.bounded(256)));break;
            case 2: bad.remove(pos,1+int(rng.bounded(8)));break;
            default: bad.truncate(pos);break;
            }
            if (bad.isEmpty()) break;
        }
        Message damaged,again;
        if (!decode(bad,damaged)) continue;
        const auto encoded=encode(damaged);
        check(decode(encoded,again) && encode(again)==encoded,"A damaged message that decoded did not encode stably");
    }
}

void server() {
    IppPrinter printer;
    printer.describe("FluxDesk-test",QString::fromUtf8("FluxDesk – Alice <b>"),"Test");
    check(printer.start(),"The printer did not start");
    const auto uri=printer.uri();
    const auto port=quint16(uri.port());
    check(uri.scheme()=="ipp" && uri.host()=="127.0.0.1" && uri.path().startsWith("/ipp/print/") && uri.path().size()==43,
          "Unexpected address "+uri.toString());
    // Another printer gets another key.
    IppPrinter second;
    check(second.start() && second.uri().path()!=uri.path(),"Two printers share a path");
    second.stop();

    auto reply=call(uri,attributesRequest(uri),{},false);
    check(reply.status==200 && reply.decoded && reply.ipp.code==Ok && reply.ipp.id==1,"Get-Printer-Attributes failed");
    check(reply.headers.contains("Content-Type: application/ipp"),"The answer is not IPP");
    for (const char *name:{"charset-configured","document-format-supported","media-supported","media-col-database","media-col-default",
                           "printer-uri-supported","operations-supported","printer-more-info","printer-up-time","sides-supported"})
        check(find(reply.ipp,PrinterGroup,name),QString("Missing ")+name);
    const auto bare=uri.adjusted(QUrl::RemoveUserInfo);
    check(find(reply.ipp,PrinterGroup,"printer-uri-supported")->values[0].bytes==bare.toString().toLatin1(),"The printer names another address");
    check(find(reply.ipp,PrinterGroup,"operations-supported")->values.size()==8,"Unexpected operations");
    check(uri.userName().size()==16 && uri.password().size()==32 && uri.toString().contains(uri.password()) &&
          QRegularExpression("^[a-z0-9]+$").match(uri.userName()+uri.password()).hasMatch() && second.uri().password()!=uri.password(),
          "The device URI has no usable random credentials");

    // Without the user and password only a short Get-Printer-Attributes is
    // answered, as "lpadmin -m everywhere" sends it. The rest gets 401.
    reply=call(bare,attributesRequest(uri),{},false);
    check(reply.status==200 && reply.ipp.code==Ok,"An unauthenticated query for the attributes was refused");
    auto wrongUser=uri,wrongPassword=uri,longer=uri;
    wrongUser.setUserName(QString(uri.userName()).replace(0,1,uri.userName().startsWith('a')?"b":"a"));
    wrongPassword.setPassword(QString(uri.password()).replace(31,1,uri.password().endsWith('a')?"b":"a"));
    longer.setPassword(uri.password()+"a");
    auto anyPrint=request(PrintJob,uri.toString());
    struct Attempt {const char *what;QUrl target;Message m;QByteArray document;bool chunked;};
    const std::vector<Attempt> attempts{
             {"a chunked Print-Job",bare,anyPrint,pdfBytes(1000,4),true},{"a long Print-Job",bare,anyPrint,pdfBytes(70000,4),false},
             {"a short Print-Job",bare,anyPrint,pdfBytes(1000,4),false},{"Create-Job",bare,request(CreateJob,uri.toString()),{},false},
             {"Get-Jobs",bare,request(GetJobs,uri.toString()),{},false},{"a wrong user",wrongUser,request(GetJobs,uri.toString()),{},false},
             {"a wrong password",wrongPassword,request(GetJobs,uri.toString()),{},false},{"a longer password",longer,request(GetJobs,uri.toString()),{},false}};
    for (const auto &[what,target,m,document,chunked]:attempts) {
        QTcpSocket socket;
        check(connectTo(socket,port),"Cannot reach the printer");
        reply=exchange(socket,post(target,encode(m)+document,chunked));
        check(reply.status==401 && reply.headers.contains("WWW-Authenticate: Basic realm=\"FluxDesk\""),
              QString("%1 without the right credentials got %2").arg(what).arg(reply.status));
    }
    {
        const auto path=uri.path().toLatin1(),host="Host: 127.0.0.1:"+QByteArray::number(port)+"\r\n";
        const auto body=encode(request(GetJobs,uri.toString()));
        const auto good=(uri.userName()+':'+uri.password()).toLatin1().toBase64();
        for (const auto &header:{QByteArray("Bearer ")+good,QByteArray("Basic"),QByteArray("Basic !!")+good,QByteArray("Basic ")+good+"==x",
                                 QByteArray("Basic ")+QByteArray(uri.userName().toLatin1()+':').toBase64()}) {
            reply=raw(port,"POST "+path+" HTTP/1.1\r\n"+host+"Authorization: "+header+"\r\nContent-Type: application/ipp\r\nContent-Length: "+
                           QByteArray::number(body.size())+"\r\n\r\n"+body);
            check(reply.status==401,"A malformed authorization was taken: "+QString::fromLatin1(header));
        }
        check(raw(port,"GET "+path+" HTTP/1.1\r\n"+host+"\r\n").status==401,"The information page needs no password");
        reply=raw(port,"POST "+path+" HTTP/1.1\r\n"+host+"Authorization: basic "+good+"\r\nContent-Type: application/ipp\r\nContent-Length: "+
                       QByteArray::number(body.size())+"\r\n\r\n"+body);
        check(reply.status==200 && reply.ipp.code==Ok,"The right credentials were refused");
    }
    auto filtered=request(GetPrinterAttributes,uri.toString());
    filtered.groups[0].attributes.push_back(one("requested-attributes",string(Keyword,"printer-name")));
    reply=call(uri,filtered);
    check(reply.ipp.code==Ok && reply.ipp.groups.size()==2 && reply.ipp.groups[1].attributes.size()==1,"requested-attributes was ignored");
    reply=call(uri,request(GetPrinterAttributes,uri.toString()));
    check(reply.ipp.code==Ok && !find(reply.ipp,PrinterGroup,"media-col-database"),"media-col-database came without being asked for");

    // Print-Job, the way CUPS sends it: chunked, after 100 Continue.
    int ready=0;
    QList<quint32> cancelled;
    QObject::connect(&printer,&IppPrinter::ready,[&]{++ready;});
    QObject::connect(&printer,&IppPrinter::cancelled,[&](quint32 id){cancelled.append(id);});
    auto print=request(PrintJob,uri.toString());
    print.groups[0].attributes.push_back(one("job-name",string(Name,"Report")));
    print.groups[0].attributes.push_back(one("document-format",string(MimeType,"application/pdf")));
    print.groups.push_back({JobGroup,{one("copies",integer(2)),one("sides",string(Keyword,"two-sided-short-edge"))}});
    const auto pdf=pdfBytes(200000,1);
    reply=call(uri,print,pdf);
    check(reply.status==200 && reply.ipp.code==Ok && find(reply.ipp,JobGroup,"job-id"),"Print-Job failed");
    const auto first=quint32(find(reply.ipp,JobGroup,"job-id")->values[0].number());
    check(until([&]{return ready==1;}),"No document was announced");
    IppPrinter::Job taken;
    check(printer.take(taken) && taken.id==first && taken.pdf==pdf && taken.title=="Report" && taken.copies==2 && taken.sides==2,
          "The document or its settings changed");
    check(!printer.take(taken),"A document was taken twice");
    auto state=request(GetJobAttributes,uri.toString());
    state.groups[0].attributes.push_back(one("job-id",integer(int(first))));
    check(jobState(uri,state)==5,"A taken job is not processing");
    printer.finish(first,true);
    check(jobState(uri,state)==9,"A delivered job is not completed");

    // Create-Job, then Send-Document with the document.
    reply=call(uri,request(CreateJob,uri.toString()));
    check(reply.ipp.code==Ok,"Create-Job failed");
    const auto created=find(reply.ipp,JobGroup,"job-id")->values[0].number();
    auto send=request(SendDocument,uri.toString());
    send.groups[0].attributes.push_back(one("job-id",integer(created)));
    send.groups[0].attributes.push_back(one("last-document",boolean(true)));
    const auto second2=pdfBytes(70000,2);
    check(call(uri,send,second2).ipp.code==Ok,"Send-Document failed");
    check(until([&]{return ready==2;}) && printer.take(taken) && taken.pdf==second2,"The sent document did not arrive");
    // Cancelled by the client while it is on its way.
    reply=call(uri,print,pdf);
    check(until([&]{return ready==3;}) && printer.take(taken),"The third document did not arrive");
    auto cancel=request(CancelJob,uri.toString());
    cancel.groups[0].attributes.push_back(one("job-id",integer(int(taken.id))));
    check(call(uri,cancel).ipp.code==Ok && until([&]{return cancelled==QList<quint32>{taken.id};}),"Cancel-Job did not reach the sender");
    check(call(uri,cancel).ipp.code==NotPossible,"A cancelled job was cancelled again");
    auto jobs=request(GetJobs,uri.toString());
    jobs.groups[0].attributes.push_back(one("which-jobs",string(Keyword,"completed")));
    reply=call(uri,jobs);
    check(reply.ipp.code==Ok && reply.ipp.groups.size()==3,"Get-Jobs does not list the finished jobs");

    // Values that are replaced, or refused when they must be exact.
    auto validate=request(ValidateJob,uri.toString());
    validate.groups.push_back({JobGroup,{one("copies",integer(500))}});
    reply=call(uri,validate);
    check(reply.ipp.code==OkSubstituted && find(reply.ipp,UnsupportedGroup,"copies"),"500 copies were accepted");
    validate.groups[0].attributes.push_back(one("ipp-attribute-fidelity",boolean(true)));
    check(call(uri,validate).ipp.code==ValuesNotSupported,"Fidelity was ignored");

    // Requests that are refused.
    auto withFormat=[&](const char *format){
        auto m=request(PrintJob,uri.toString());
        m.groups[0].attributes.push_back(one("document-format",string(MimeType,format)));
        return m;
    };
    auto compressed=request(PrintJob,uri.toString());
    compressed.groups[0].attributes.push_back(one("compression",string(Keyword,"gzip")));
    auto version=request(GetPrinterAttributes,uri.toString());version.major=3;
    auto zero=request(GetPrinterAttributes,uri.toString(),0);
    auto elsewhere=request(GetPrinterAttributes,"ipp://127.0.0.1:1/ipp/print/other");
    auto swapped=request(GetPrinterAttributes,uri.toString());
    std::swap(swapped.groups[0].attributes[0],swapped.groups[0].attributes[1]);
    auto latin=request(GetPrinterAttributes,uri.toString());
    latin.groups[0].attributes[0]=one("attributes-charset",string(Charset,"iso-8859-1"));
    auto unknownJob=request(SendDocument,uri.toString());
    unknownJob.groups[0].attributes.push_back(one("job-id",integer(9999)));
    unknownJob.groups[0].attributes.push_back(one("last-document",boolean(true)));
    auto noLast=request(SendDocument,uri.toString());
    noLast.groups[0].attributes.push_back(one("job-id",integer(created)));
    auto badWhich=request(GetJobs,uri.toString());
    badWhich.groups[0].attributes.push_back(one("which-jobs",string(Keyword,"bogus")));
    auto badRequested=request(GetPrinterAttributes,uri.toString());
    badRequested.groups[0].attributes.push_back(one("requested-attributes",integer(1)));
    const std::vector<std::tuple<const char *,Message,QByteArray,quint16>> refused{
        {"a JPEG",withFormat("image/jpeg"),pdf,FormatNotSupported},
        {"text that claims to be a PDF",withFormat("application/pdf"),"hello",FormatError},
        {"gzip",compressed,pdf,CompressionNotSupported},
        {"version 3",version,{},VersionNotSupported},
        {"request number zero",zero,{},BadRequest},
        {"another printer",elsewhere,{},BadRequest},
        {"the language first",swapped,{},BadRequest},
        {"another charset",latin,{},CharsetNotSupported},
        {"an unknown job",unknownJob,pdf,NotFound},
        {"no last-document",noLast,pdf,BadRequest},
        {"which-jobs bogus",badWhich,{},ValuesNotSupported},
        {"requested-attributes that are no keywords",badRequested,{},BadRequest},
        {"a Print-Job without a document",request(PrintJob,uri.toString()),{},BadRequest},
        {"Pause-Printer",request(0x10,uri.toString()),{},OperationNotSupported},
    };
    for (const auto &[what,m,document,status]:refused) {
        reply=call(uri,m,document);
        check(reply.status==200 && reply.decoded && reply.ipp.code==status,
              QString("Unexpected answer to %1: %2").arg(what).arg(reply.ipp.code,4,16,QChar('0')));
    }
    reply=raw(port,post(uri,head()+QByteArray("\x01\x44\0\x05",4),false));
    check(reply.status==200 && reply.decoded && reply.ipp.code==BadRequest,"A malformed body was not refused in IPP");

    // HTTP that is refused before IPP.
    const auto path=uri.path().toLatin1();
    const auto host="Host: 127.0.0.1:"+QByteArray::number(port)+"\r\n"+authorization(uri);
    const auto body=encode(attributesRequest(uri));
    const auto length="Content-Length: "+QByteArray::number(body.size())+"\r\n";
    const std::vector<std::tuple<const char *,QByteArray,int>> http{
        {"another path","POST /ipp/print/guess HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\n"+length+"\r\n"+body,404},
        {"a path below the job numbers","POST "+path+"/x HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\n"+length+"\r\n"+body,404},
        {"a web page's host name","POST "+path+" HTTP/1.1\r\nHost: attacker.example:"+QByteArray::number(port)+
                                  "\r\nContent-Type: application/ipp\r\n"+length+"\r\n"+body,400},
        {"no host","POST "+path+" HTTP/1.1\r\nContent-Type: application/ipp\r\n"+length+"\r\n"+body,400},
        {"a form","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: text/plain\r\n"+length+"\r\n"+body,415},
        {"gzip encoding","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\nContent-Encoding: gzip\r\n"+length+"\r\n"+body,415},
        {"no length","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\n\r\n",411},
        {"two lengths","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n"+length+"\r\n"+body,400},
        {"a length that is too large","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\nContent-Length: 999999999\r\n\r\n",413},
        {"a negative length","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\nContent-Length: -5\r\n\r\n",400},
        {"a chunk size that is no number","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n",400},
        {"an odd expectation","POST "+path+" HTTP/1.1\r\n"+host+"Content-Type: application/ipp\r\nExpect: tea\r\n"+length+"\r\n"+body,417},
        {"PUT","PUT "+path+" HTTP/1.1\r\n"+host+length+"\r\n"+body,405},
        {"a bare line feed","POST "+path+" HTTP/1.1\n"+host+"Content-Type: application/ipp\r\n"+length+"\r\n"+body,400},
        {"a folded header","POST "+path+" HTTP/1.1\r\n"+host+" folded\r\nContent-Type: application/ipp\r\n"+length+"\r\n"+body,400},
        {"headers over 8 KiB","POST "+path+" HTTP/1.1\r\n"+host+"X-Fill: "+QByteArray(9000,'a')+"\r\n\r\n",431},
        {"a GET elsewhere","GET /ipp/print/other HTTP/1.1\r\n"+host+"\r\n",404},
    };
    for (const auto &[what,bytes,status]:http) {
        reply=raw(port,bytes);
        check(reply.status==status,QString("Unexpected HTTP status %1 for %2").arg(reply.status).arg(what));
    }
    reply=raw(port,"GET "+path+" HTTP/1.1\r\n"+host+"\r\n");
    check(reply.status==200 && reply.body.contains("FluxDesk") && reply.body.contains("&lt;b&gt;") && !reply.body.contains("<b>"),
          "The information page is missing or unescaped");
    // Two requests in one write on a connection that stays open.
    {
        QTcpSocket socket;
        check(connectTo(socket,port),"Cannot reach the printer");
        const auto single=post(uri,body,false);
        socket.write(single+single);
        QByteArray in;
        Reply a,b;
        check(until([&]{in+=socket.readAll();return in.count("HTTP/1.1 200")==2;}) && parse(in,a) && parse(in,b) &&
              a.ipp.code==Ok && b.ipp.code==Ok,"Pipelined requests were not both answered");
    }
    // A body over the limit, sent in chunks, is cut off.
    IppPrinter small;
    small.setDocumentLimit(64*1024);
    check(small.start(),"The small printer did not start");
    reply=call(small.uri(),request(PrintJob,small.uri().toString()),pdfBytes(300*1024,3));
    check(reply.status==413,"A document over the limit was taken in");
    reply=call(small.uri(),request(PrintJob,small.uri().toString()),pdfBytes(200*1024,3),false);
    check(reply.status==413,"A declared length over the limit was taken in");
    reply=call(small.uri(),request(PrintJob,small.uri().toString()),pdfBytes(100*1024,3),false);
    check(reply.status==200 && reply.ipp.code==TooLarge,"A document over the limit was accepted");
    // Four unfinished jobs at a time.
    for (int i=0;i<4;++i) check(call(small.uri(),request(CreateJob,small.uri().toString())).ipp.code==Ok,"Create-Job failed");
    check(call(small.uri(),request(CreateJob,small.uri().toString())).ipp.code==Busy,"A fifth job was accepted");
    small.stop();
    // Eight connections at a time. The ninth is closed at once.
    {
        wait(200);
        std::vector<std::unique_ptr<QTcpSocket>> sockets;
        for (int i=0;i<8;++i) {
            sockets.push_back(std::make_unique<QTcpSocket>());
            check(connectTo(*sockets.back(),port),"Cannot open a connection");
        }
        wait(200);
        for (const auto &socket:sockets) check(socket->state()==QAbstractSocket::ConnectedState,"One of eight connections was closed");
        QTcpSocket ninth;
        ninth.connectToHost(QHostAddress::LocalHost,port);
        check(until([&]{return ninth.state()==QAbstractSocket::UnconnectedState;},5000),"A ninth connection stayed open");
    }
    // Only the loopback address listens.
    if (const auto only=onlyLoopbackListens(port)) check(*only,"The printer listens beyond the loopback address");
    else for (const auto &address:QNetworkInterface::allAddresses()) {
        if (address.isLoopback() || address.protocol()!=QAbstractSocket::IPv4Protocol) continue;
        QTcpSocket outside;
        outside.connectToHost(address,port);
        check(!outside.waitForConnected(1000) || !until([&]{return outside.state()==QAbstractSocket::ConnectedState;},500),
              "The printer answers on "+address.toString());
        break;
    }
    printer.stop();
    check(!printer.running() && printer.uri().isEmpty(),"The printer kept running");
}

struct Wire {
    PrintRelay host{true},viewer{false};
    QObject context;
    int largest=0,messages=0;
    bool cut=false,oversize=false;
    QList<QByteArray> toViewer,toHost;
    Wire() {
        // Messages arrive later and in order, as over a connection.
        QObject::connect(&host,&PrintRelay::send,&context,[this](QByteArray m){deliver(m,true);});
        QObject::connect(&viewer,&PrintRelay::send,&context,[this](QByteArray m){deliver(m,false);});
    }
    void deliver(const QByteArray &m,bool down) {
        // The session adds the byte of the Files tool.
        largest=std::max(largest,int(m.size())+1);++messages;
        if (m.size()+1>printer::maxMessage || !m.startsWith(printer::prefix)) oversize=true;
        (down?toViewer:toHost).append(m);
        if (cut) return;
        QMetaObject::invokeMethod(&context,[this,m,down]{(down?viewer:host).receive(m);},Qt::QueuedConnection);
    }
};

#ifndef _WIN32
void relay(const std::shared_ptr<FakeSystem> &system) {
    system->behavior=fakeLpadmin;
    system->clear();
    Wire wire;
    wire.host.setFactory([system]{return cupsPrinter(system->runner());});
    QString asked;
    std::vector<std::pair<QByteArray,PrintOptions>> received;
    QStringList hostNotices,viewerNotices;
    QObject::connect(&wire.host,&PrintRelay::asked,&wire.context,[&](const QString &v){asked=v;});
    QObject::connect(&wire.host,&PrintRelay::notice,&wire.context,[&](const QString &n){hostNotices.append(n);});
    QObject::connect(&wire.viewer,&PrintRelay::notice,&wire.context,[&](const QString &n){viewerNotices.append(n);});
    QObject::connect(&wire.viewer,&PrintRelay::document,&wire.context,[&](const QByteArray &pdf,const PrintOptions &o){received.push_back({pdf,o});});
    wire.viewer.offer(QString::fromUtf8("Alice’s Mac\u202e"));
    check(until([&]{return !asked.isEmpty();}),"The host was never asked");
    check(asked==QString::fromUtf8("Alice’s Mac"),"The viewer's name was not cleaned: "+asked);
    wire.host.approve();
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Active;},15000),"The viewer never saw the printer. "+hostNotices.join(' '));
    const auto commands=system->seen();
    check(commands.size()==1 && commands[0].program.endsWith("lpadmin") && commands[0].arguments.contains("everywhere"),
          "The queue was not added with lpadmin -m everywhere");
    const auto &arguments=commands[0].arguments;
    const auto name=arguments.at(1);
    const QUrl uri(arguments.at(arguments.indexOf("-v")+1));
    check(uri.host()=="127.0.0.1" && uri.path().size()==43 && uri.password().size()==32,"The queue sends to "+uri.path());
    check(wire.viewer.printerName()==QString::fromUtf8("FluxDesk – Alice’s Mac"),"The viewer shows "+wire.viewer.printerName());
    const auto tag=name.right(8);
    check(QSettings().contains(recordKey(tag)) && QFileInfo::exists(lockPath(tag)),"The queue has no record for the cleanup");

    // A program prints. The exact bytes and settings reach the viewer.
    auto job=request(PrintJob,uri.toString());
    job.groups[0].attributes.push_back(one("requesting-user-name",string(Name,"tester")));
    job.groups[0].attributes.push_back(one("job-name",string(Name,"Quarterly report")));
    job.groups[0].attributes.push_back(one("document-format",string(MimeType,"application/pdf")));
    job.groups.push_back({JobGroup,{one("copies",integer(2)),one("sides",string(Keyword,"two-sided-long-edge")),
                                    one("print-color-mode",string(Keyword,"monochrome"))}});
    const auto pdf=pdfBytes(300000,7);
    auto reply=call(uri,job,pdf);
    check(reply.ipp.code==Ok,"Print-Job failed");
    check(until([&]{return received.size()==1;},20000),"The document never reached the viewer");
    check(received[0].first==pdf,"The viewer received other bytes");
    const auto &options=received[0].second;
    check(options.title=="Quarterly report" && options.copies==2 && options.sides==1 && options.monochrome,"The settings changed on the way");
    auto state=request(GetJobAttributes,uri.toString());
    state.groups[0].attributes.push_back(one("job-id",find(reply.ipp,JobGroup,"job-id")->values[0]));
    check(until([&]{return jobState(uri,state)==9;}),"The delivered job is not completed");

    // A real PDF with Create-Job and Send-Document renders as one page there.
    const auto real=realPdf();
    reply=call(uri,request(CreateJob,uri.toString()));
    auto send=request(SendDocument,uri.toString());
    send.groups[0].attributes.push_back(one("job-id",find(reply.ipp,JobGroup,"job-id")->values[0]));
    send.groups[0].attributes.push_back(one("last-document",boolean(true)));
    check(call(uri,send,real).ipp.code==Ok,"Send-Document failed");
    check(until([&]{return received.size()==2;},20000) && received[1].first==real,"The second document did not arrive intact");
    check(received[1].second.title=="Document" && received[1].second.copies==1,"A job without settings got some");
    check(renderPdf(received[1].first).size()==1,"The received PDF does not render");
    check(!wire.oversize && wire.largest<=printer::maxMessage,QString("A message of %1 bytes exceeds the session limit").arg(wire.largest));
    check(wire.largest>32768,"Documents did not travel in full blocks");

    // The viewer stops. The host removes the queue with the jobs in it.
    wire.viewer.stop();
    check(until([&]{return wire.host.phase()==PrintRelay::Phase::Off;}),"The host kept the printer");
    check(until([&]{const auto s=system->seen();return s.size()==2 && s[1].arguments==QStringList{"-x",name};}),"The queue was not removed");
    check(until([&]{return !QSettings().contains(recordKey(tag)) && !QFileInfo::exists(lockPath(tag));}),"The record outlived the queue");
    // A VM proxy can accept TCP even after the listener is gone. Prove
    // the host released the very same address and port by reclaiming it.
    QTcpServer probe;
    const bool released=probe.listen(QHostAddress::LocalHost,quint16(uri.port()));
    check(released,"The printer port is still in use: "+probe.errorString());
    probe.close();

    // The host removes it. The viewer is told.
    asked.clear();system->clear();
    wire.viewer.offer("Bob");
    check(until([&]{return asked=="Bob";}),"A second offer was not asked");
    wire.host.approve();
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Active;},15000),"The second printer never came");
    wire.host.stop();
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Off;}),"The viewer kept sharing");
    check(until([&]{const auto s=system->seen();return s.size()==2 && s[1].arguments.first()=="-x";}),"The host's stop left the queue");

    // The session ends. Nothing more is said, and the queue goes anyway.
    asked.clear();system->clear();
    wire.viewer.offer("Dave");
    check(until([&]{return !asked.isEmpty();}),"A fourth offer was not asked");
    wire.host.approve();
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Active;},15000),"The fourth printer never came");
    const auto sent=wire.toViewer.size();
    wire.host.end();wire.viewer.end();
    wait(50);
    check(wire.toViewer.size()==sent,"The host spoke after the session ended");
    check(until([&]{const auto s=system->seen();return s.size()==2 && s[1].arguments.first()=="-x";}),"The end of the session left the queue");
    // Neither side takes part any more.
    wire.viewer.offer("Eve");
    check(wire.viewer.phase()==PrintRelay::Phase::Off,"An ended viewer offered again");

    // Declined. Another offer right after it is turned down without a question.
    Wire again;
    again.host.setFactory([system]{return cupsPrinter(system->runner());});
    int questions=0;
    QStringList notices;
    QObject::connect(&again.host,&PrintRelay::asked,&again.context,[&]{++questions;});
    QObject::connect(&again.viewer,&PrintRelay::notice,&again.context,[&](const QString &n){notices.append(n);});
    again.viewer.offer("Carol");
    check(until([&]{return questions==1;}),"The offer was not asked");
    again.host.decline();
    check(until([&]{return again.viewer.phase()==PrintRelay::Phase::Off && notices.size()==1;}),"The viewer never heard no");
    again.viewer.offer("Carol");
    check(until([&]{return again.viewer.phase()==PrintRelay::Phase::Off && notices.size()==2;}),"A repeated offer was not turned down");
    check(questions==1 && notices[1].contains("did not add"),"A repeated offer asked again");
}
#endif

// The Windows printer end to end. The fake runner stands in for PowerShell,
// and the test writes what Microsoft Print to PDF would write.
void spoolRelay(const std::shared_ptr<FakeSystem> &system) {
    system->behavior={};
    system->clear();
    // Files are only ever deleted in the spool folder.
    QDir folder(spoolFolder());
    check(folder.mkpath(".") && folder.entryList(QDir::Files).isEmpty(),"The spool folder is not empty");
    Wire wire;
    wire.host.setFactory([system]{return spoolPrinter(system->runner(),spoolFolder());});
    std::vector<std::pair<QByteArray,PrintOptions>> received;
    QObject::connect(&wire.host,&PrintRelay::asked,&wire.context,[&]{wire.host.approve();});
    QObject::connect(&wire.viewer,&PrintRelay::document,&wire.context,[&](const QByteArray &pdf,const PrintOptions &o){received.push_back({pdf,o});});
    wire.viewer.offer("Windows viewer");
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Active;}),"The Windows printer never came");
    check(wire.viewer.printerName()==QString::fromUtf8("FluxDesk – Windows viewer"),"The viewer shows "+wire.viewer.printerName());
    static const QRegularExpression portLine("\\$port='([^']*)'");
    const auto port=QDir::fromNativeSeparators(portLine.match(decodedScript(system->seen().value(0))).captured(1));
    check(QFileInfo(port).absolutePath()==folder.absolutePath() && port.endsWith(".pdf"),"The port is "+port);
    const auto pdf=pdfBytes(120000,9);
    check(save(port,pdf),"Cannot write as the driver");
    check(until([&]{return received.size()==1;},20000) && received[0].first==pdf && received[0].second.title=="Printed document",
          "The driver's document did not reach the viewer intact");
    check(until([&]{return folder.entryList(QDir::Files).isEmpty();}),"The spool file stayed after it was sent");
    check(!wire.oversize && wire.largest<=printer::maxMessage,"A message exceeds the session limit");
    // The viewer stops. Printer, port and an unsent document go.
    save(port+".9.part","%PDF-1.7 unsent");
    wire.viewer.stop();
    check(until([&]{const auto s=system->seen();return s.size()==2 && scriptOf(s[1]).contains("Remove-Printer");}),"The Windows printer stayed");
    check(until([&]{return folder.entryList(QDir::Files).isEmpty();}),"An unsent document outlived the printer");
}

#ifndef _WIN32
// lpadmin refuses, for example for a standard account on macOS.
void cupsRefusal(const std::shared_ptr<FakeSystem> &system) {
    system->clear();
    system->behavior=[](const QueueCommand &c,QByteArray *output){
        if (c.arguments.value(0)=="-p") {if (output) *output="lpadmin: Forbidden";return 1;}
        return 0;
    };
    Wire wire;
    wire.host.setFactory([system]{return cupsPrinter(system->runner());});
    QStringList hostNotices,viewerNotices;
    QObject::connect(&wire.host,&PrintRelay::asked,&wire.context,[&]{wire.host.approve();});
    QObject::connect(&wire.host,&PrintRelay::notice,&wire.context,[&](const QString &n){hostNotices.append(n);});
    QObject::connect(&wire.viewer,&PrintRelay::notice,&wire.context,[&](const QString &n){viewerNotices.append(n);});
    wire.viewer.offer("Frank");
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Off && !viewerNotices.isEmpty();},15000),"The viewer never heard of the failure");
    check(viewerNotices.last().contains("could not add"),"The viewer heard "+viewerNotices.last());
    check(hostNotices.join(' ').contains("administrator"),"The host was not told why: "+hostNotices.join(' '));
    // The half-made queue is removed, with its record.
    check(until([&]{const auto s=system->seen();return s.size()==2 && s[1].arguments.value(0)=="-x";}),"A failed queue was not removed");
    const auto tag=system->seen()[0].arguments.at(1).right(8);
    check(until([&]{return !QSettings().contains(recordKey(tag));}),"A failed queue kept its record");
    system->behavior={};
}
#endif
// Windows turns down an account without administrator rights.
void windowsRefusal(const std::shared_ptr<FakeSystem> &system) {
    system->clear();
    system->behavior=[](const QueueCommand &c,QByteArray *){return scriptOf(c).contains("Add-Printer ")?int(QueueForbidden):0;};
    QTemporaryDir folder;
    Wire wire;
    wire.host.setFactory([system,path=folder.path()]{return spoolPrinter(system->runner(),path);});
    QStringList hostNotices,viewerNotices;
    QObject::connect(&wire.host,&PrintRelay::asked,&wire.context,[&]{wire.host.approve();});
    QObject::connect(&wire.host,&PrintRelay::notice,&wire.context,[&](const QString &n){hostNotices.append(n);});
    QObject::connect(&wire.viewer,&PrintRelay::notice,&wire.context,[&](const QString &n){viewerNotices.append(n);});
    wire.viewer.offer("Henry");
    check(until([&]{return wire.viewer.phase()==PrintRelay::Phase::Off && !viewerNotices.isEmpty();},15000),"The viewer never heard of the refusal");
    check(hostNotices.join(' ').contains("administrator rights"),"The host was not told why: "+hostNotices.join(' '));
    check(until([&]{const auto s=system->seen();return s.size()==2 && scriptOf(s[1]).contains("Remove-Printer");}),"A refused printer was not cleaned up");
    system->behavior={};
}
// A system that cannot add printers says so at once, without a question.
void unavailable() {
    PrintRelay host(true);
    QList<QByteArray> answers;
    QObject::connect(&host,&PrintRelay::send,[&](const QByteArray &m){answers.append(m);});
    bool askedAnyway=false;
    QObject::connect(&host,&PrintRelay::asked,[&]{askedAnyway=true;});
    host.receive("Jo"+QByteArray("Grace"));
    check(answers==QList<QByteArray>{QByteArray("Jn\x01",3)} && !askedAnyway,"A host without printers asked anyway");
}

void hostile() {
    // Both sides ignore what they did not ask for, in every state.
    PrintRelay host(true),viewer(false);
    QList<QByteArray> fromHost,fromViewer;
    QObject::connect(&host,&PrintRelay::send,[&](const QByteArray &m){fromHost.append(m);});
    QObject::connect(&viewer,&PrintRelay::send,[&](const QByteArray &m){fromViewer.append(m);});
    bool asked=false;
    QObject::connect(&host,&PrintRelay::asked,[&]{asked=true;});
    host.setFactory([]{return std::unique_ptr<PrintBackend>();});
    for (const auto &m:{QByteArray("Jo"),QByteArray("Jo")+QByteArray(65,'a'),QByteArray("Jo\xff\xfe"),QByteArray("Jo\0x",4),
                        QByteArray("o"),QByteArray("J"),QByteArray("Jz"),QByteArray("Ja"),QByteArray("Jn\x01",3),QByteArray("Jj\0\x01\0\0",6)})
        host.receive(m);
    check(!asked && host.phase()==PrintRelay::Phase::Off && fromHost.isEmpty(),"The host acted on a malformed message");
    for (const auto &m:{QByteArray("Ja")+"Printer",QByteArray("Jn\0",3),QByteArray("Jz"),QByteArray("Jj\0\x02\x01\x01Title",9),QByteArray("Jo")+"Bob"})
        viewer.receive(m);
    check(viewer.phase()==PrintRelay::Phase::Off && fromViewer.isEmpty(),"The viewer acted without an offer");
    // A document that nobody asked for is turned down.
    QByteArray offer("O");
    offer+=QByteArray("\x11\x22\x33\x44\x55\x66\x77\x88",8);
    QByteArray size(8,0);qToBigEndian(qint64(100),size.data());
    offer+=size+"document.pdf";
    viewer.receive("J"+offer);
    check(fromViewer.size()==1 && fromViewer[0].startsWith("JX\x11\x22"),"An unasked document was not declined");
    // Offered: the answer must be well formed.
    fromViewer.clear();
    viewer.offer("Ann");
    check(fromViewer.size()==1 && fromViewer[0]=="JoAnn","The offer is malformed");
    for (const auto &m:{QByteArray("Ja"),QByteArray("Ja\xff"),QByteArray("Ja")+QByteArray(129,'a'),QByteArray("Jn"),QByteArray("Jn\0\0",4),QByteArray("Jzz")})
        viewer.receive(m);
    check(viewer.phase()==PrintRelay::Phase::Offered,"A malformed answer changed the state");
    viewer.receive("Ja"+QByteArray("Printer \xe2\x80\xae evil"));
    check(viewer.phase()==PrintRelay::Phase::Active && viewer.printerName()=="Printer evil","The printer name was not cleaned");
    // Settings out of range fall back to plain ones.
    viewer.receive(QByteArray("Jj\x03\xe8\x09\x07",6)+"Title");
    // Random messages in every state never crash.
    QRandomGenerator rng(19);
    for (int i=0;i<20000;++i) {
        QByteArray m("J");
        const int n=int(rng.bounded(64));
        for (int k=0;k<n;++k) m.append(char(rng.bounded(256)));
        if (i%3==0 && m.size()>1) m[1]="oaznjODWAHFXSR"[rng.bounded(14)];
        (i%2?host:viewer).receive(m);
        if (i%5000==0) viewer.stop();
    }
    host.end();viewer.end();
}

// A viewer that withdraws and offers again is turned down like after a no,
// and the pause grows with each refusal of the session.
void backoff() {
    check(printer::offerPause(0)==0 && printer::offerPause(1)==20000 && printer::offerPause(2)==40000 && printer::offerPause(4)==160000 &&
          printer::offerPause(5)==300000 && printer::offerPause(1000)==300000,"Unexpected pauses");
    PrintRelay host(true);
    host.setFactory([]{return std::unique_ptr<PrintBackend>();});
    int asked=0;
    QList<QByteArray> answers;
    QObject::connect(&host,&PrintRelay::asked,[&]{++asked;});
    QObject::connect(&host,&PrintRelay::send,[&](const QByteArray &m){answers.append(m);});
    for (int i=0;i<500;++i) {host.receive("JoEve");host.receive("Jz");}
    check(asked==1 && answers.count(QByteArray("Jn\0",3))==499,QString("Withdrawing and offering again asked %1 questions").arg(asked));
}
// A host that sends documents one after another. Each has `copies` copies.
class Documents final : public PrintBackend {
public:
    Documents(int count,QByteArray pdf,int copies=1) : left(count),copies(copies),pdf(std::move(pdf)) {}
    void start(const QString &) override {QTimer::singleShot(0,this,[this]{emit ready({});});}
    QString printerName() const override {return "Documents";}
    bool next(Job &job) override {
        if (!left) return false;
        --left;job.id=++count;job.pdf=pdf;job.options.title=QString("Document %1").arg(count);job.options.copies=copies;
        return true;
    }
    void finish(quint32,bool) override {if (left) QTimer::singleShot(0,this,[this]{emit waiting();});}
private:
    int left,copies;
    QByteArray pdf;
    quint32 count=0;
};
// The viewer takes ten documents a minute. The host hears of the others.
void flood() {
    Wire wire;
    wire.host.setFactory([]{return std::make_unique<Documents>(printer::maxDocuments+3,pdfBytes(3000,11));});
    int received=0;
    QStringList hostNotices,viewerNotices;
    QObject::connect(&wire.host,&PrintRelay::asked,&wire.context,[&]{wire.host.approve();});
    QObject::connect(&wire.host,&PrintRelay::notice,&wire.context,[&](const QString &n){hostNotices.append(n);});
    QObject::connect(&wire.viewer,&PrintRelay::notice,&wire.context,[&](const QString &n){viewerNotices.append(n);});
    QObject::connect(&wire.viewer,&PrintRelay::document,&wire.context,[&]{++received;});
    wire.viewer.offer("Flood");
    check(until([&]{return hostNotices.filter("did not reach").size()==3;},20000),"The host did not hear of the refused documents");
    wait(200);
    check(received==printer::maxDocuments && viewerNotices.filter("turned down").size()==3,
          QString("The viewer took %1 documents in a minute").arg(received));
    check(printsUnasked(12,1) && printsUnasked(1,12) && printsUnasked(6,2) && !printsUnasked(13,1) && !printsUnasked(1,13) &&
          !printsUnasked(12,99) && !printsUnasked(0,1) && !printsUnasked(1,0),"Printing without asking is not limited to 12 sheets");
}
class FakeChannel final : public ToolChannel {
public:
    using ToolChannel::ToolChannel;
    void sendTool(const QByteArray &) override {}
    void toolConsumed() override {}
    void revokeTools() override {}
    void state(quint32 abilities) {shared=abilities;emit abilitiesChanged(abilities);}
};
void panels() {
    // The viewer offers nothing to a host that does not state the ability.
    QWidget window;
    FakeChannel channel;
    PrintPanel viewer(false,&channel,&window),host(true,nullptr,&window);
    QList<QByteArray> sent;
    QObject::connect(&viewer,&PrintPanel::send,[&](const QByteArray &m){sent.append(m);});
    QObject::connect(&host,&PrintPanel::send,[&](const QByteArray &m){sent.append(m);});
    window.show();
    check(!viewer.isVisible() && !host.isVisible(),"Printing showed up without the ability");
    channel.state(RemotePrinting);
    check(viewer.isVisible() && !host.isVisible(),"The offer did not show up with the ability");
    channel.state(0);
    check(!viewer.isVisible(),"The offer stayed without the ability");
    viewer.end();
    channel.state(RemotePrinting);
    check(!viewer.isVisible() && sent.isEmpty(),"An ended panel came back or sent something");
}

// One preview at a time, two documents wait, the rest are skipped. Closing
// the preview opens the next one, and the end of the session drops them.
void previews() {
    QWidget window;
    FakeChannel channel;
    PrintPanel viewer(false,&channel,&window);
    PrintRelay host(true);
    QObject context;
    host.setFactory([]{return std::make_unique<Documents>(5,realPdf(),99);});
    QObject::connect(&host,&PrintRelay::asked,&context,[&]{QTimer::singleShot(0,&context,[&]{host.approve();});});
    QObject::connect(&viewer,&PrintPanel::send,&context,[&](const QByteArray &m){
        QMetaObject::invokeMethod(&context,[&host,m]{host.receive(m);},Qt::QueuedConnection);});
    QObject::connect(&host,&PrintRelay::send,&context,[&](const QByteArray &m){
        QMetaObject::invokeMethod(&context,[&viewer,m]{viewer.receive(m);},Qt::QueuedConnection);});
    QStringList notices;
    QObject::connect(&viewer,&PrintPanel::notice,&context,[&](const QString &n){notices.append(n);});
    channel.state(RemotePrinting);
    auto *button=viewer.findChild<QPushButton *>("remotePrinting");
    check(button,"No button to offer the printers");
    button->click();
    QMessageBox *box=nullptr;
    check(until([&]{return (box=viewer.findChild<QMessageBox *>())!=nullptr;}),"No question before sharing");
    box->button(QMessageBox::Yes)->click();
    auto open=[]{
        QList<QPrintPreviewDialog *> found;
        for (auto *w:QApplication::topLevelWidgets()) if (auto *d=qobject_cast<QPrintPreviewDialog *>(w);d && d->isVisible()) found.append(d);
        return found;
    };
    check(until([&]{return notices.filter("skipped").size()==2 && open().size()==1;},20000),"Previews piled up: "+notices.join(' '));
    check(notices.filter("opens once").size()==2,"Documents did not wait: "+notices.join(' '));
    open().first()->close();
    check(until([&]{return notices.filter("is ready").size()==2 && open().size()==1;}),"Closing a preview did not open the next");
    viewer.end();
    open().first()->close();
    wait(500);
    check(open().isEmpty() && notices.filter("is ready").size()==2,"A waiting document opened after the session ended");
}

void commands() {
#ifndef _WIN32
    const auto spec=cupsQueue(QString::fromUtf8("Alice's Mac\u202eevil"),"ipp://127.0.0.1:5000/ipp/print/abc","1a2b3c4d");
    check(!spec.user.isEmpty(),"No usable account name here");
    check(spec.name=="FluxDesk-Alices-Macevil-1a2b3c4d","Unexpected queue name "+spec.name);
    check(spec.description==QString::fromUtf8("FluxDesk – Alices Macevil"),"Unexpected description "+spec.description);
    const auto add=addCommands(spec);
    check(add.size()==1 && add[0].program.endsWith("lpadmin") && add[0].arguments==QStringList{
        "-p",spec.name,"-E","-v","ipp://127.0.0.1:5000/ipp/print/abc","-m","everywhere","-D",spec.description,"-L","FluxDesk session",
        "-o","printer-is-shared=false","-o","printer-error-policy=abort-job","-u","allow:"+spec.user},"Unexpected lpadmin arguments");
    check(removeCommands(spec).size()==1 && removeCommands(spec)[0].arguments==QStringList{"-x",spec.name},"Unexpected removal");
    const QRegularExpression valid("^FluxDesk-[A-Za-z0-9-]{1,24}-1a2b3c4d$");
    for (const auto &viewer:{QString(),QString("   "),QString("../../etc/passwd"),QString("a,b@c;d"),QString(300,'x'),
                             QString::fromUtf8("\xf0\x9f\x98\x80"),QString("-- -x"),QString("Printer\nName")}) {
        const auto s=cupsQueue(viewer,"ipp://127.0.0.1:1/x","1a2b3c4d");
        check(valid.match(s.name).hasMatch() && !s.description.contains('\n') && s.description.size()<=44,
              "A hostile viewer name made "+s.name);
    }
    check(cupsQueue("Alice","ipp://127.0.0.1:1/x","../bad").name.isEmpty(),"A bad tag made a queue name");
    check(queueProblem(spec,1,"lpadmin: Forbidden").contains("administrator") && queueProblem(spec,-1,{}).contains("lpadmin") &&
          queueProblem(spec,1,"lpadmin: Unable to query printer").contains("Unable to query"),"Unexpected CUPS problem texts");
#endif
    check(randomTag().size()==8 && randomTag()!=randomTag(),"Tags are not random");

    const auto w=windowsQueue(QString::fromUtf8("Bob’s PC"),"C:/Users/O'Brien/AppData/Local/FluxDesk/Printing","1a2b3c4d");
    check(w.name==QString::fromUtf8("FluxDesk – Bob’s PC"),"Unexpected Windows name "+w.name);
    check(QDir::fromNativeSeparators(w.port)=="C:/Users/O'Brien/AppData/Local/FluxDesk/Printing/fluxdesk-1a2b3c4d.pdf","Unexpected port "+w.port);
    const auto adding=windowsCommands(w,true),removing=windowsCommands(w,false);
    check(adding==addCommands(w) && removing==removeCommands(w),"The Windows commands are not used");
    check(adding.size()==1 && adding[0].program.endsWith("\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",Qt::CaseInsensitive) &&
          adding[0].arguments.contains("-NonInteractive") && adding[0].arguments.contains("-NoProfile"),"PowerShell is not started safely");
    const auto script=decodedScript(adding[0]);
    check(script.contains(QString::fromUtf8("$name='FluxDesk – Bob’s PC'")),"The printer name is not quoted: "+script);
    check(script.contains("O''Brien") && script.contains("fluxdesk-1a2b3c4d.pdf'"),"The port is not quoted: "+script);
    check(script.contains("Add-PrinterPort -Name $port") && script.contains("-DriverName 'Microsoft Print To PDF' -PortName $port") &&
          script.contains("exit 3") && script.contains("exit 5") && script.contains("Remove-PrinterPort"),"Unexpected script "+script);
    // Get-Printer, Get-PrinterPort and their Remove- versions take -Name as
    // a pattern. Printers and ports are matched by exact name instead.
    const auto cleanup=decodedScript(removing[0]);
    for (const auto &text:{script,cleanup})
        check(text.contains("Get-Printer | Where-Object { $_.Name -ceq $name }") && text.contains("Get-PrinterPort | Where-Object { $_.Name -ceq $port }") &&
              !QRegularExpression("(Get|Remove)-Printer(Port)? -Name|-PrinterName").match(text).hasMatch(),"A printer is found by pattern: "+text);
    check(script.contains("if (Get-Printer | Where-Object { $_.Name -eq $name }) { exit 3 }") && script.contains("Find-Printer | Remove-Printer"),
          "Unexpected script "+script);
    check(cleanup.contains("Get-PrintJob -PrinterObject $printer | Remove-PrintJob; $printer | Remove-Printer") &&
          cleanup.contains("Find-Port | Remove-PrinterPort"),"Unexpected removal "+cleanup);
    // Wildcards and quotes never reach a name.
    const auto wild=windowsQueue(QString::fromUtf8("[a-z]*?`'\"x\u0007"),"C:/Users/Dana/AppData/Local/FluxDesk/Printing","1a2b3c4d");
    check(wild.name==QString::fromUtf8("FluxDesk – a-zx"),"Unexpected Windows name "+wild.name);
    check(decodedScript(windowsCommands(wild,false)[0]).contains(QString::fromUtf8("$name='FluxDesk – a-zx'")),"The name is not passed literally");
    check(windowsQueue("Bob","","1a2b3c4d").name.isEmpty(),"A printer without a folder got a name");

    check(queueProblem(w,QueueForbidden,{}).contains("administrator") && queueProblem(w,QueueExists,{}).contains("already exists") &&
          queueProblem(w,-1,{}).contains("PowerShell"),"Unexpected Windows problem texts");
}

void records(const std::shared_ptr<FakeSystem> &system) {
    system->behavior={};
    system->clear();
    // While a queue lives, the cleanup at start leaves it alone.
    const auto live=testQueue("Live");
    {
        PrintQueue queue(system->runner());
        bool done=false,ok=false;
        QObject::connect(&queue,&PrintQueue::added,[&](bool good,const QString &){done=true;ok=good;});
        queue.add(live);
        check(QSettings().contains(recordKey(live.tag)) && QFileInfo::exists(lockPath(live.tag)),"No record before the queue was added");
        check(until([&]{return done;}) && ok && queue.active(),"The queue was not added");
        check(removeStaleQueues(system->runner())==0 && QSettings().contains(recordKey(live.tag)),"The cleanup removed a live queue");
    }
    check(until([&]{return !QSettings().contains(recordKey(live.tag)) && !QFileInfo::exists(lockPath(live.tag));}),"A removed queue kept its record");

    // A crash leaves a record. The next start removes the queue and it.
    system->clear();
    const auto crashed=randomTag();
    QSettings().setValue(recordKey(crashed),QVariantMap{{"kind",1},{"name","FluxDesk-Crash-"+crashed},{"port",""},{"attempts",0}});
    // Its lock names a process that no longer runs.
    QDir().mkpath(QFileInfo(lockPath(crashed)).path());
    save(lockPath(crashed),QString("999999\n%1\n%2\n").arg(QCoreApplication::applicationName(),QSysInfo::machineHostName()).toUtf8());
    check(removeStaleQueues(system->runner())==1,"A crashed queue was not removed");
    check(system->seen().size()==1 && system->seen()[0].arguments==QStringList{"-x","FluxDesk-Crash-"+crashed},"Unexpected cleanup command");
    check(!QSettings().contains(recordKey(crashed)) && !QFileInfo::exists(lockPath(crashed)),"The crashed queue's record stayed");

    // A queue that is already gone counts as removed.
    system->clear();
    const auto gone=randomTag();
    QSettings().setValue(recordKey(gone),QVariantMap{{"kind",1},{"name","FluxDesk-Gone-"+gone},{"attempts",0}});
    system->behavior=[](const QueueCommand &,QByteArray *output){if (output) *output="lpadmin: The printer or class does not exist.";return 1;};
    check(removeStaleQueues(system->runner())==1 && !QSettings().contains(recordKey(gone)),"A queue that is gone kept its record");

    // A removal that keeps failing is tried at five starts, then forgotten.
    const auto stuck=randomTag();
    QSettings().setValue(recordKey(stuck),QVariantMap{{"kind",1},{"name","FluxDesk-Stuck-"+stuck},{"attempts",0}});
    system->behavior=[](const QueueCommand &,QByteArray *output){if (output) *output="lpadmin: Bad file descriptor";return 1;};
    for (int start=1;start<5;++start) {
        check(removeStaleQueues(system->runner())==0 && QSettings().value(recordKey(stuck)).toMap().value("attempts").toInt()==start,
              "Failed attempts are not counted");
    }
    check(removeStaleQueues(system->runner())==1 && !QSettings().contains(recordKey(stuck)),"A stuck record was never given up");

    // Records that this code never writes are dropped without a command.
    system->clear();system->behavior={};
    QSettings().setValue(recordKey("ABCDEF12"),QVariantMap{{"kind",1},{"name","FluxDesk-x"}});
    QSettings().setValue(recordKey("1234567"),QVariantMap{{"kind",1},{"name","FluxDesk-y"}});
    QSettings().setValue(recordKey("aaaaaaaa"),QVariantMap{{"kind",1},{"name",""}});
    removeStaleQueues(system->runner());
    check(system->seen().isEmpty() && QSettings().allKeys().filter("printerQueues").isEmpty(),"A strange record ran a command or stayed");

    // A Windows printer left behind takes its unsent documents with it.
    QDir folder(spoolFolder());
    folder.mkpath(".");
    const auto windows=windowsQueue("Win",folder.path(),randomTag());
    save(QDir::fromNativeSeparators(windows.port),"%PDF-1.7 unsent");
    save(QDir::fromNativeSeparators(windows.port)+".3.part","%PDF-1.7 unsent");
    save(folder.filePath("unrelated.pdf"),"%PDF-1.7 keep");
    QSettings().setValue(recordKey(windows.tag),QVariantMap{{"kind",2},{"name",windows.name},{"port",windows.port},{"attempts",0}});
    check(removeStaleQueues(system->runner())==1,"The Windows printer was not removed");
    check(system->seen().size()==1 && decodedScript(system->seen()[0]).contains("Remove-Printer"),"The Windows removal did not run");
    check(folder.entryList(QDir::Files)==QStringList{"unrelated.pdf"},"Unsent documents stayed, or other files went");
    folder.remove("unrelated.pdf");

    // Another program of this account can write records. Only exactly what
    // this code writes runs a command, and no file outside the spool folder
    // or of another name is deleted.
    system->clear();
    QTemporaryDir outside;
    const auto tag=randomTag();
    const auto victim=outside.filePath("fluxdesk-"+tag+".pdf");
    save(victim,"keep");
    save(folder.filePath("keep.pdf"),"keep");
    const auto port=[&](const QString &t){return windowsQueue("x",spoolFolder(),t).port;};
    const auto name=QString::fromUtf8("FluxDesk – Win");
    const auto dotted=randomTag();
    const std::vector<std::pair<QString,QVariantMap>> planted{
        {tag,{{"kind",2},{"name",name},{"port",QDir::toNativeSeparators(victim)}}},
        {randomTag(),{{"kind",2},{"name","*"},{"port",port(tag)}}},
        {randomTag(),{{"kind",2},{"name",QString::fromUtf8("FluxDesk – [a-z]*")},{"port",port(tag)}}},
        {randomTag(),{{"kind",2},{"name",name},{"port",folder.filePath("keep.pdf")}}},
        {dotted,{{"kind",2},{"name",name},{"port",folder.filePath("../Elsewhere/fluxdesk-"+dotted+".pdf")}}},
        {randomTag(),{{"kind",1},{"name","Office"}}},
        {randomTag(),{{"kind",1},{"name","FluxDesk-Office-Printer"}}},
    };
    for (const auto &[key,record]:planted) QSettings().setValue(recordKey(key),record);
    removeStaleQueues(system->runner());
    check(system->seen().isEmpty() && QSettings().allKeys().filter("printerQueues").isEmpty(),"A planted record ran a command or stayed");
    purgeSpool(victim);purgeSpool(folder.filePath("keep.pdf"));
    check(QFileInfo::exists(victim) && QFileInfo::exists(folder.filePath("keep.pdf")),"A file outside the printer's own was deleted");
    folder.remove("keep.pdf");
    check(spoolPort(port(tag),tag,spoolFolder()) && !spoolPort(port(tag),randomTag(),spoolFolder()) && !spoolPort(victim,tag,spoolFolder()) &&
          !spoolPort(folder.filePath("../Elsewhere/fluxdesk-"+tag+".pdf"),tag,spoolFolder()) &&
          !spoolPort(port(tag),tag,{}) && !spoolPort({},tag,spoolFolder()),"The spool port check is wrong");
    check(recordedQueue(tag,{{"kind",2},{"name",name},{"port",port(tag)}}).name==name &&
          recordedQueue(tag,{{"kind",1},{"name","FluxDesk-Win-"+tag}}).name=="FluxDesk-Win-"+tag &&
          recordedQueue(tag,{{"kind",1},{"name","FluxDesk-Win-"+tag},{"port",port(tag)}}).name.isEmpty(),"Good records are refused, or a bad one taken");

    // A queue that goes while it is still being added is removed after that.
    system->clear();
    system->behavior=[](const QueueCommand &c,QByteArray *){if (c.arguments.value(0)=="-p") QThread::msleep(300);return 0;};
    const auto hasty=testQueue("Hasty");
    {
        PrintQueue queue(system->runner());
        queue.add(hasty);
    }
    check(until([&]{return system->seen().size()==2;}),"A queue removed while being added stayed");
    check(system->seen()[0].arguments.value(0)=="-p" && system->seen()[1].arguments.value(0)=="-x","The removal ran before the addition");
    check(until([&]{return !QSettings().contains(recordKey(hasty.tag));}),"The hasty queue kept its record");
    system->behavior={};
}

void spool() {
    QDir dir(spoolFolder());
    dir.mkpath(".");
    const auto port=dir.filePath("fluxdesk-1a2b3c4d.pdf");
    save(port+".7.part","%PDF-1.7 from an earlier run");
    auto folder=std::make_unique<SpoolFolder>(port);
    int ready=0;
    QStringList skipped;
    QObject::connect(folder.get(),&SpoolFolder::ready,[&]{++ready;});
    QObject::connect(folder.get(),&SpoolFolder::skipped,[&](const QString &why){skipped.append(why);});
    folder->start();
    check(!QFileInfo::exists(port+".7.part"),"A leftover document was not purged");
    // The driver writes in pieces. Nothing goes before the PDF is whole.
    const auto pdf=pdfBytes(50000,5);
    {
        QFile file(port);
        check(file.open(QIODevice::WriteOnly) && file.write(pdf.left(20000))==20000 && file.flush(),"Cannot write the spool file");
        wait(1600);
        check(ready==0,"A partial document was sent");
        check(file.write(pdf.mid(20000))==pdf.size()-20000,"Cannot finish the spool file");
    }
    check(until([&]{return ready==1;}),"The finished document was not picked up");
    QByteArray got;
    check(folder->take(got) && got==pdf && !folder->take(got),"The document changed or came twice");
    check(dir.entryList(QDir::Files).isEmpty(),"The spool file stayed");
    const auto next=pdfBytes(40000,6);
    save(port,next);
    check(until([&]{return ready==2;}) && folder->take(got) && got==next,"The next document was not picked up");
    folder->setLimit(1000);
    save(port,QByteArray(5000,'x'));
    check(until([&]{return skipped.size()==1;}) && dir.entryList(QDir::Files).isEmpty(),"A large file was not skipped");
    save(port,"%PDF-1.7 unsent");
    folder.reset();
    check(dir.entryList(QDir::Files).isEmpty(),"Unsent documents outlived the printer");
}

// Real sessions, over local TLS and over QUIC. The ability comes only with
// file sharing, and the largest printing message, a full document block,
// crosses intact both ways while one byte more is refused.
struct Plain final : Capture {
    QImage image{320,180,QImage::Format_RGB32};
    Plain() {image.fill(Qt::darkCyan);}
    bool acquire(int) override {image.setPixel(0,0,qRgb(QRandomGenerator::global()->bounded(256),0,0));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> plain(const flux::Display &,int,Sound) {return std::make_unique<Plain>();}
struct Session {
    Link host{&plain,{},[](const flux::Display &,Input){}};
    Link viewer;
    quint32 abilities=0;
    int tools=-1;
    bool ended=false;
    QList<QByteArray> atHost,atViewer;
    Session(bool quic,int permitted) {
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QObject::connect(&host,&Link::invitation,&viewer,&Link::join);
        QObject::connect(&viewer,&Link::abilitiesChanged,&viewer,[this](quint32 a){abilities=a;});
        QObject::connect(&viewer,&Link::toolsChanged,&viewer,[this](int mask){tools=mask;});
        QObject::connect(&viewer,&Link::finished,&viewer,[this]{ended=true;});
        QObject::connect(&host,&Link::finished,&host,[this]{ended=true;});
        QObject::connect(&viewer,&Link::toolReceived,&viewer,[this](const QByteArray &m){atViewer.append(m);viewer.toolConsumed();});
        QObject::connect(&host,&Link::toolReceived,&host,[this](const QByteArray &m){atHost.append(m);host.toolConsumed();});
        Config cfg;
        cfg.mode=Mode::Weave;cfg.fps=30;cfg.options.tools=permitted;
        cfg.screens.append({"original","Original",{0,0,320,180},{320,180}});
        if (quic) {cfg.relays=RelayAccess::Disabled;host.hostInternet(cfg);}
        else host.host(cfg,QHostAddress::LocalHost,0);
    }
    ~Session() {viewer.stop();host.stop();}
};
void sessions(bool quic) {
    const auto label=QString(quic?" over QUIC":" over TLS");
    {
        Session session(quic,Chat);
        check(until([&]{return session.tools==Chat && session.abilities;},20000),"No session without files"+label);
        check(!(session.abilities&RemotePrinting),"Printing was offered without file sharing"+label);
    }
    Session session(quic,Chat|Files);
    check(until([&]{return session.tools==(Chat|Files) && session.abilities;},20000),"No session with files"+label);
    check(bool(session.abilities&RemotePrinting)==canAddPrinters(),"The ability does not match this system"+label);
    wait(300); // The grant reaches the host, and files take their own lane.
    const auto offer=QByteArray(1,char(Files))+printer::prefix+"oAlice";
    session.viewer.sendTool(offer);
    QByteArray block(1,char(Files));
    block+=printer::prefix;block+='D';block+=QByteArray(8,'\x11');
    QRandomGenerator rng(4);
    for (int i=0;i<32768;++i) block+=char(rng.bounded(256));
    check(block.size()==32779 && block.size()<=printer::maxMessage,"The largest message has another size");
    session.host.sendTool(block);
    session.viewer.sendTool(block);
    session.host.sendTool(block+QByteArray(printer::maxMessage-block.size()+1,'x'));
    check(until([&]{return session.atHost.size()==2 && session.atViewer.size()==1;},20000),"Printing messages did not arrive"+label);
    check(session.atHost[0]==offer && session.atHost[1]==block && session.atViewer[0]==block,"Printing messages changed"+label);
    wait(500);
    check(session.atViewer.size()==1 && !session.ended,"A message over the limit arrived or ended the session"+label);
}

#ifndef _WIN32
// What lpadmin -m everywhere does with the printer's answer, through libcups.
QString ppdCheck(const QUrl &uri) {
    void *cups=nullptr;
    for (const char *name:{"/usr/lib/libcups.2.dylib","libcups.so.2"}) if ((cups=dlopen(name,RTLD_NOW|RTLD_LOCAL))) break;
    if (!cups) return "skipped, libcups is not available";
    using Connect=void *(*)(const char *,int,void *,int,int,int,int,int *);
    using NewRequest=void *(*)(int);
    using AddString=void *(*)(void *,int,int,const char *,const char *,const char *);
    using AddStrings=void *(*)(void *,int,int,const char *,int,const char *,const char *const *);
    using DoRequest=void *(*)(void *,void *,const char *);
    using CreatePpd=char *(*)(char *,size_t,void *);
    using Free=void (*)(void *);
    const auto connect=reinterpret_cast<Connect>(dlsym(cups,"httpConnect2"));
    const auto newRequest=reinterpret_cast<NewRequest>(dlsym(cups,"ippNewRequest"));
    const auto addString=reinterpret_cast<AddString>(dlsym(cups,"ippAddString"));
    const auto addStrings=reinterpret_cast<AddStrings>(dlsym(cups,"ippAddStrings"));
    const auto doRequest=reinterpret_cast<DoRequest>(dlsym(cups,"cupsDoRequest"));
    const auto createPpd=reinterpret_cast<CreatePpd>(dlsym(cups,"_ppdCreateFromIPP"));
    const auto deleteIpp=reinterpret_cast<Free>(dlsym(cups,"ippDelete"));
    const auto close=reinterpret_cast<Free>(dlsym(cups,"httpClose"));
    if (!connect || !newRequest || !addString || !addStrings || !doRequest || !createPpd || !deleteIpp || !close)
        return "skipped, this libcups does not export _ppdCreateFromIPP";
    // libcups blocks, and the printer answers on this thread.
    auto ppd=QtConcurrent::run([=]{
        const auto host=QByteArray("127.0.0.1"),printer=uri.toString().toUtf8(),path=uri.path().toUtf8();
        auto *http=connect(host.constData(),uri.port(),nullptr,0,0,1,30000,nullptr);
        if (!http) return QByteArray();
        auto *request=newRequest(GetPrinterAttributes);
        addString(request,OperationGroup,Uri,"printer-uri",nullptr,printer.constData());
        const char *const wanted[]={"all","media-col-database"};
        addStrings(request,OperationGroup,Keyword,"requested-attributes",2,nullptr,wanted);
        auto *response=doRequest(http,request,path.constData());
        char file[1024]={};
        const auto *made=response?createPpd(file,sizeof file,response):nullptr;
        if (response) deleteIpp(response);
        close(http);
        if (!made) return QByteArray();
        auto text=load(QString::fromLocal8Bit(made));
        QFile::remove(QString::fromLocal8Bit(made));
        return text;
    });
    check(until([&]{return ppd.isFinished();},30000),"libcups did not finish");
    const auto text=ppd.result();
    check(!text.isEmpty(),"libcups could not make a PPD from the printer's answer");
    for (const char *line:{"*cupsFilter2: \"application/vnd.cups-pdf application/pdf 10 -\"","*ColorDevice: True","*OpenUI *Duplex",
                           "*OpenUI *ColorModel","*PageSize A4:","*PageSize Letter:"})
        check(text.contains(line),QString("The PPD lacks ")+line+"\n"+QString::fromUtf8(text));
    check(!text.contains("Borderless") && !text.contains("*cupsManualCopies"),"The PPD has borderless sizes or manual copies");
    check(text.contains("*DefaultPageSize: A4") || text.contains("*DefaultPageSize: Letter"),"The PPD has no usual default size");
    return "passed";
}
#endif

int ipptool(const QString &tool) {
    QString folder;
    for (const char *dir:{"/usr/share/cups/ipptool","/usr/local/share/cups/ipptool","/opt/homebrew/share/cups/ipptool"})
        if (QFileInfo::exists(QString(dir)+"/print-job.test")) {folder=dir;break;}
    if (folder.isEmpty()) {std::puts("Skipped: the ipptool test files are missing.");return 77;}
    IppPrinter printer;
    printer.describe("FluxDesk-ipptool",QString::fromUtf8("FluxDesk – ipptool"),"Test");
    check(printer.start(),"The printer did not start");
    QTemporaryDir dir;
    const auto document=realPdf();
    const auto file=dir.filePath("document.pdf");
    check(save(file,document),"Cannot write the test document");
    QStringList arguments{"-T","20","-t","-f",file,printer.uri().toString()};
    // job-uri in get-job-attributes.test is the printer's own, so it is left out.
    for (const char *test:{"get-printer-attributes","validate-job","print-job","create-job","get-jobs","cancel-current-job"})
        arguments.append(folder+"/"+test+".test");
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(tool,arguments);
    check(until([&]{return process.state()==QProcess::NotRunning;},120000),"ipptool did not finish");
    const auto output=process.readAll();
    std::fwrite(output.constData(),1,size_t(output.size()),stdout);
    check(process.exitStatus()==QProcess::NormalExit && process.exitCode()==0,"ipptool reported a failure");
    // cancel-current-job takes the newest job. The one from print-job remains.
    IppPrinter::Job job;
    check(printer.take(job) && job.pdf==document,"The document from ipptool changed on the way");
    check(!printer.take(job),"The cancelled job was still printed");
#ifndef _WIN32
    std::printf("PPD check: %s\n",qPrintable(ppdCheck(printer.uri())));
#endif
    return 0;
}
}

#ifndef _WIN32
// The real print service: adds a CUPS queue through PrintQueue's own commands, prints
// with lp, and removes the queue again. Opt-in with --real-queue and FLUX_PRINT_QUEUE=1,
// because it changes the printer list of this computer for about a minute.
int realQueue() {
    if (qEnvironmentVariableIntValue("FLUX_PRINT_QUEUE")!=1) {std::puts("Skipped: set FLUX_PRINT_QUEUE=1.");return 77;}
    IppPrinter printer;
    printer.describe("FluxDesk-test",QString::fromUtf8("FluxDesk – test"),"Test");
    check(printer.start(),"The printer did not start");
    const auto spec=cupsQueue("Real queue test",printer.uri().toString(),randomTag());
    PrintQueue queue;
    bool added=false,ok=false;QString problem;
    QObject::connect(&queue,&PrintQueue::added,[&](bool done,QString why){added=true;ok=done;problem=why;});
    queue.add(spec);
    check(until([&]{return added;},60000),"Adding the queue did not finish");
    struct Guard {PrintQueue &q;~Guard(){q.remove();}} guard{queue};
    check(ok,"The queue was not added: "+problem);
    // Every account here can list the queue's address, but not its password.
    const QUrl device(spec.uri);
    const auto password=device.password().toLatin1();
    QProcess lpstat;
    lpstat.start("lpstat",{"-v",spec.name});
    check(until([&]{return lpstat.state()==QProcess::NotRunning;},10000),"lpstat did not finish");
    const auto listed=lpstat.readAll();
    check(password.size()==32 && listed.contains(device.path().toLatin1()) && !listed.contains(password),"lpstat -v shows the password");
    std::printf("lpstat -v: %s",QByteArray(listed).replace(device.path().toLatin1(),"/ipp/print/<path>").constData());
    QFile ppd("/etc/cups/ppd/"+spec.name+".ppd");
    if (ppd.open(QIODevice::ReadOnly)) check(!ppd.readAll().contains(password),"The PPD holds the password");
    const auto bare=device.adjusted(QUrl::RemoveUserInfo);
    check(call(bare,request(PrintJob,bare.toString()),realPdf()).status==401,"The printer took a job without the password");
    std::puts("A job without the password was refused with 401.");
    QTemporaryDir dir;
    const auto file=dir.filePath("document.pdf");
    check(save(file,realPdf()),"Cannot write the test document");
    QProcess lp;
    lp.setProcessChannelMode(QProcess::MergedChannels);
    lp.start("lp",{"-d",spec.name,"-t","FluxDesk real queue test",file});
    check(until([&]{return lp.state()==QProcess::NotRunning;},30000) && lp.exitCode()==0,"lp failed: "+QString::fromUtf8(lp.readAll()));
    IppPrinter::Job job;
    bool taken=false; // take() hands a document out once, and until() asks one more time.
    check(until([&]{return taken=taken || printer.take(job);},120000),"No document arrived from CUPS");
    printer.finish(job.id,true);
    check(job.pdf.startsWith("%PDF-") && job.pdf.contains("%%EOF"),"CUPS sent something other than a PDF");
    // Jobs only reach the printer with the password, so CUPS sent it.
    std::printf("A %lld-byte PDF titled \"%s\" arrived through CUPS with the password.\n",qlonglong(job.pdf.size()),qPrintable(job.title));
    queue.remove();
    QProcess status;
    check(until([&]{
        if (status.state()!=QProcess::NotRunning) return false;
        status.start("lpstat",{"-p",spec.name});
        return until([&]{return status.state()==QProcess::NotRunning;},10000) && status.exitCode()!=0;
    },30000),"The queue is still listed after removal");
    std::puts("The queue was removed.");
    return 0;
}
#endif

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setOrganizationName("FluxDesk");app.setApplicationName("PrinterTest");
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir settings;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,settings.path());
    try {
        const auto args=app.arguments();
        if (const auto at=args.indexOf("--ipptool");at>=0) return ipptool(args.value(at+1,"ipptool"));
#ifndef _WIN32
        if (args.contains("--real-queue")) return realQueue();
#endif
        if (args.contains("--session")) {
            sessions(false);std::puts("Session over TLS: passed");
            sessions(true);std::puts("Session over QUIC: passed");
            return 0;
        }
        auto system=std::make_shared<FakeSystem>();
        codec();std::puts("IPP codec: passed");
        server();std::puts("Loopback printer: passed");
        commands();std::puts("Queue commands: passed");
        records(system);std::puts("Records and cleanup: passed");
#ifndef _WIN32
        relay(system);std::puts("Relay to a fake viewer through CUPS: passed");
#endif
        spoolRelay(system);std::puts("Relay to a fake viewer through the Windows printer: passed");
#ifndef _WIN32
        cupsRefusal(system);
#endif
        windowsRefusal(system);unavailable();std::puts("Refusals: passed");
        hostile();std::puts("Hostile relay messages: passed");
        backoff();flood();previews();std::puts("Floods of offers and documents: passed");
        panels();std::puts("Ability gate: passed");
        spool();std::puts("Windows spool folder: passed");
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
    } catch (const std::exception &e) {
        std::fprintf(stderr,"FAIL: %s\n",e.what());
        return 1;
    }
    return 0;
}
