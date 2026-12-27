// A folder of the viewer served as WebDAV on the host, both halves in one
// process. Covers ordinary use, streaming limits, locks, hostile paths from
// either side, a read-only share and lying or silent peers.
#include "loopback.h"
#include "davshare.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QFileInfo>
#include <QProcess>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QXmlStreamReader>
#include <QtEndian>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <filesystem>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>
#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace flux;
namespace {
void check(bool ok,const QString &what) {if (!ok) throw std::runtime_error(what.toStdString());}
// The sign-in of each drive by its port. Requests built here use it.
QHash<quint16,QByteArray> keys;
void enroll(const DriveServer &server) {
    if (!server.password().isEmpty())
        keys[quint16(server.url().port())]="Basic "+(server.user()+':'+server.password()).toUtf8().toBase64();
}
QByteArray auth(quint16 port) {return keys.contains(port)?"Authorization: "+keys[port]+"\r\n":QByteArray();}
void wait(int ms) {QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}
bool until(const std::function<bool()> &done,int ms=10000) {
    QElapsedTimer t;t.start();
    while (!done() && t.elapsed()<ms) wait(5);
    return done();
}
QByteArray noise(qint64 size,quint32 seed) {
    QByteArray b(size,Qt::Uninitialized);
    QRandomGenerator rng(seed);
    for (qint64 i=0;i<size;++i) b[i]=char(rng.bounded(256));
    return b;
}
bool save(const QString &path,const QByteArray &data) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data)==data.size();
}
QByteArray load(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();
}

// Both halves with a transport that also measures what crosses it.
struct Pair {
    std::unique_ptr<DriveShare> share;
    std::unique_ptr<DriveServer> server;
    QObject context;
    std::map<quint32,qint64> sentUp,ackedUp,down; // `down`: what the reader of a file has not confirmed yet.
    std::map<quint32,qint64> seen;
    bool reading() const {return std::any_of(down.begin(),down.end(),[](const auto &one){return one.second>0;});}
    qint64 maxUnacked=0;
    int pieces=0,cancels=0;
    bool mute=false;   // Drop everything the viewer sends once set.
    QString shareEnded,serverEnded;
    Pair(const QString &root,bool writable) : share(std::make_unique<DriveShare>(root,writable)) {
        QObject::connect(share.get(),&DriveShare::ended,&context,[this](QString why){shareEnded=why;});
        QObject::connect(share.get(),&DriveShare::send,&context,[this](QByteArray m){
            if (mute) return;
            if (!server) {
                QString name;bool rw=false;
                check(DriveServer::readOffer(m,&name,&rw),"The first message is not an offer");
                server=std::make_unique<DriveServer>(m);
                QObject::connect(server.get(),&DriveServer::ended,&context,[this](QString why){serverEnded=why;});
                QObject::connect(server.get(),&DriveServer::send,&context,[this](QByteArray m){
                    if (m.size()>13 && m[0]=='B') {
                        const auto id=qFromBigEndian<quint32>(m.constData()+1);
                        ++pieces;sentUp[id]+=m.size()-13;
                        maxUnacked=std::max(maxUnacked,sentUp[id]-ackedUp[id]);
                    }
                    if (m.size()==5 && m[0]=='X') {++cancels;down.erase(qFromBigEndian<quint32>(m.constData()+1));}
                    if (m.size()==13 && m[0]=='K') if (const auto it=down.find(qFromBigEndian<quint32>(m.constData()+1));it!=down.end())
                        it->second=it->second-qint64(qFromBigEndian<quint64>(m.constData()+5))+std::exchange(seen[it->first],qint64(qFromBigEndian<quint64>(m.constData()+5)));
                    check(m.size()<=drive::maxMessage,"Host message over the tool channel limit");
                    if (share) share->receive(m);
                },Qt::QueuedConnection);
                check(server->start(),"Server did not start");
                enroll(*server);
                return;
            }
            if (m.size()>13 && m[0]=='B') down[qFromBigEndian<quint32>(m.constData()+1)]+=m.size()-13;
            if (m.size()==13 && m[0]=='K') {
                const auto id=qFromBigEndian<quint32>(m.constData()+1);
                ackedUp[id]=std::max(ackedUp[id],qint64(qFromBigEndian<quint64>(m.constData()+5)));
            }
            check(m.size()<=drive::maxMessage,"Viewer message over the tool channel limit");
            server->receive(m);
        },Qt::QueuedConnection);
        share->start();
        check(until([this]{return share->active();}),"The host never accepted the drive");
    }
};

struct Reply {int status=0;QByteArray body;QHash<QByteArray,QByteArray> headers;};
Reply http(QNetworkAccessManager &net,const QByteArray &verb,const QUrl &url,const QByteArray &body={},
           const QList<QPair<QByteArray,QByteArray>> &headers={}) {
    QNetworkRequest request(url);
    if (keys.contains(quint16(url.port()))) request.setRawHeader("Authorization",keys[quint16(url.port())]);
    for (const auto &[name,value]:headers) request.setRawHeader(name,value);
    QNetworkReply *reply=verb=="HEAD"?net.head(request):net.sendCustomRequest(request,verb,body);
    QEventLoop loop;
    QObject::connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
    QTimer::singleShot(30000,&loop,&QEventLoop::quit);
    if (!reply->isFinished()) loop.exec();
    check(reply->isFinished(),"No answer to "+verb+" "+url.toString());
    Reply out{reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(),reply->readAll(),{}};
    for (const auto &[name,value]:reply->rawHeaderPairs()) out.headers[name.toLower()]=value;
    reply->deleteLater();
    return out;
}
QByteArray exchange(QTcpSocket &socket,const std::function<bool(const QByteArray &)> &enough,int ms=15000) {
    QByteArray all=socket.readAll();
    if (!enough(all) && socket.state()==QAbstractSocket::ConnectedState) {
        QEventLoop loop;
        QObject::connect(&socket,&QTcpSocket::readyRead,&loop,[&]{all+=socket.readAll();if (enough(all)) loop.quit();});
        QObject::connect(&socket,&QTcpSocket::disconnected,&loop,&QEventLoop::quit);
        QTimer::singleShot(ms,&loop,&QEventLoop::quit);
        loop.exec();
    }
    return all+socket.readAll();
}
bool open(QTcpSocket &socket,quint16 port) {
    socket.connectToHost(QHostAddress::LocalHost,port);
    return socket.waitForConnected(5000);
}
int statusOf(const QByteArray &response) {
    return response.startsWith("HTTP/1.1 ")?response.mid(9,3).toInt():0;
}
// Send one request that asks the server to close, and read until it does.
QByteArray raw(quint16 port,const QByteArray &request) {
    QTcpSocket socket;
    check(open(socket,port),"Cannot reach the drive");
    socket.write(request);
    return exchange(socket,[](const QByteArray &){return false;});
}
QByteArray simple(const QByteArray &method,const QByteArray &target,quint16 port,const QByteArray &extra={}) {
    return method+' '+target+" HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(port)+"\r\nConnection: close\r\n"+auth(port)+extra+"\r\n";
}

struct Prop {QString name,space,text;bool collection=false;};
struct Entry {QString href;std::map<int,std::vector<Prop>> found;};
std::vector<Entry> multistatus(const QByteArray &xml) {
    std::vector<Entry> out;
    QXmlStreamReader x(xml);
    QStringList stack;
    std::vector<Prop> props;
    int status=0;
    while (!x.atEnd()) {
        x.readNext();
        if (x.isStartElement()) {
            const auto name=x.name().toString();
            if (name=="response") {check(x.namespaceUri()==u"DAV:","Response outside the DAV: namespace");out.push_back({});}
            if (name=="propstat") {props.clear();status=0;}
            if (!stack.isEmpty() && stack.back()=="prop") props.push_back({name,x.namespaceUri().toString(),{}});
            if (name=="collection" && !stack.isEmpty() && stack.back()=="resourcetype" && !props.empty()) props.back().collection=true;
            stack.push_back(name);
        } else if (x.isCharacters() && !x.isWhitespace()) {
            const auto text=x.text().toString();
            // Text anywhere inside one property, such as the token of a lock.
            const auto at=stack.lastIndexOf("propstat");
            if (stack.size()>=2 && stack.back()=="href" && stack[stack.size()-2]=="response") out.back().href+=text;
            else if (at>=0 && stack.size()>at+2 && stack[at+1]=="prop" && !props.empty()) props.back().text+=text;
            else if (!stack.isEmpty() && stack.back()=="status") status=text.section(' ',1,1).toInt();
        } else if (x.isEndElement()) {
            if (stack.back()=="propstat" && !out.empty()) out.back().found[status]=props;
            stack.pop_back();
        }
    }
    check(!x.hasError(),"Malformed multistatus: "+x.errorString());
    return out;
}
const Entry &entry(const std::vector<Entry> &entries,const QString &href) {
    for (const auto &e:entries) if (e.href==href) return e;
    throw std::runtime_error(("No response for "+href).toStdString());
}
const Prop *prop(const Entry &e,const QString &name,int status=200) {
    const auto it=e.found.find(status);
    if (it==e.found.end()) return nullptr;
    for (const auto &p:it->second) if (p.name==name) return &p;
    return nullptr;
}
QByteArray request(char type,quint32 id,quint8 op,const QJsonObject &o) {
    QByteArray m(1,type);char c[4];qToBigEndian(id,c);m.append(c,4);m.append(char(op));
    return m+QJsonDocument(o).toJson(QJsonDocument::Compact);
}
QByteArray reply(quint32 id,quint16 status,const QJsonObject &o) {
    QByteArray m(1,'R');char c[4];qToBigEndian(id,c);m.append(c,4);
    char s[2];qToBigEndian(status,s);m.append(s,2);
    return m+QJsonDocument(o).toJson(QJsonDocument::Compact);
}
}

#ifdef Q_OS_MACOS
// The system's own WebDAV client, the one Finder uses, against the drive. Opt-in with
// FLUX_DRIVE_MOUNT=1 because it mounts a volume, in a temporary folder, for a minute.
// Every file operation runs in another process so this one can keep serving.
struct Run {int code=-1;QByteArray out;};
Run run(const QString &program,const QStringList &args,int ms=30000,const QString &input={}) {
    QProcess p;
    if (!input.isEmpty()) p.setStandardInputFile(input);
    p.start(program,args);
    if (!until([&]{return p.state()==QProcess::NotRunning;},ms)) {p.kill();p.waitForFinished(2000);return {};}
    return {p.exitStatus()==QProcess::NormalExit ? p.exitCode() : -1,p.readAllStandardOutput()+p.readAllStandardError()};
}
int mountCheck() {
    QTemporaryDir work;
    check(work.isValid(),"No temporary folder");
    const QString root=work.filePath("Shared"),mount=work.filePath("mnt");
    QDir().mkpath(root+"/sub");QDir().mkpath(mount);
    const QByteArray big=noise(3*1024*1024+17,11);
    check(save(root+"/hello.txt","Hello, Finder!\n") && save(root+"/big.bin",big) && save(root+"/sub/inner.txt","inner") &&
          save(work.filePath("upload.bin"),noise(2*1024*1024+5,12)),"Fixture files");
    Pair pair(root,true);
    const QString url=pair.server->url().toString();
    bool mounted=false;
    auto unmount=[&]{
        if (!mounted) return;
        if (run("/sbin/umount",{mount}).code!=0) run("/sbin/umount",{"-f",mount});
        mounted=false;
    };
    struct Guard {std::function<void()> f;~Guard(){f();}} guard{unmount};
    // The sign-in reaches mount_webdav as its input, never on its command
    // line: user, password, proxy user, proxy password and certificate, each
    // as length and bytes. A file in this private folder, not a pipe, since
    // the agent rewinds it to overwrite it. The mount table shows only the
    // address.
    const auto port=quint16(pair.server->url().port());
    const auto password=pair.server->password().toUtf8();
    QByteArray secret;
    for (const auto &text:{pair.server->user().toUtf8(),password,QByteArray(),QByteArray(),QByteArray()}) {
        char n[4];qToBigEndian(quint32(text.size()),n);secret+=QByteArray(n,4)+text;
    }
    const auto keyFile=work.filePath("signin");
    check(save(keyFile,secret) && QFile::setPermissions(keyFile,QFile::ReadOwner|QFile::WriteOwner),"Sign-in file");
    auto r=run("/sbin/mount_webdav",{"-S","-a","0","-v","FluxDesk test",url,mount},60000,keyFile);
    QFile::remove(keyFile);
    check(r.code==0,"mount_webdav failed: "+QString::fromUtf8(r.out));
    mounted=true;
    int checks=0;
    const auto table=run("/sbin/mount",{}).out;
    for (auto line:table.split('\n'))
        if (line.contains(mount.toUtf8())) std::printf("mount table: %s\n",line.replace(pair.server->url().path().toUtf8(),"/<prefix>/").constData());
    check(table.contains(mount.toUtf8()) && !table.contains(password) && !table.contains(QByteArray(secret).toBase64()),"Password in the mount table");
    check(statusOf(raw(port,"PROPFIND "+pair.server->url().path().toUtf8()+" HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(port)+
                       "\r\nDepth: 1\r\nConnection: close\r\n\r\n"))==401,"The address alone opened the drive");++checks;
    r=run("/bin/ls",{"-1",mount});
    auto names=QString::fromUtf8(r.out).split('\n',Qt::SkipEmptyParts);names.sort();
    check(r.code==0 && names==QStringList({"big.bin","hello.txt","sub"}),"Listing through the mount: "+names.join(", "));++checks;
    r=run("/bin/cat",{mount+"/hello.txt"});
    check(r.code==0 && r.out=="Hello, Finder!\n","Reading a small file");++checks;
    r=run("/usr/bin/cmp",{mount+"/big.bin",root+"/big.bin"},120000);
    check(r.code==0,"Reading a 3 MiB file: "+QString::fromUtf8(r.out));++checks;
    r=run("/bin/cat",{mount+"/sub/inner.txt"});
    check(r.code==0 && r.out=="inner","Reading in a subfolder");++checks;
    r=run("/bin/cp",{work.filePath("upload.bin"),mount+"/upload.bin"},120000);
    check(r.code==0 && load(root+"/upload.bin")==load(work.filePath("upload.bin")),"Writing a 2 MiB file: "+QString::fromUtf8(r.out));++checks;
    r=run("/bin/mv",{mount+"/upload.bin",mount+"/sub/moved.bin"});
    check(r.code==0 && !QFile::exists(root+"/upload.bin") && QFile::exists(root+"/sub/moved.bin"),"Moving a file: "+QString::fromUtf8(r.out));++checks;
    r=run("/bin/mkdir",{mount+"/made"});
    check(r.code==0 && QFileInfo(root+"/made").isDir(),"Creating a folder: "+QString::fromUtf8(r.out));++checks;
    r=run("/bin/rm",{mount+"/sub/moved.bin"});
    check(r.code==0 && !QFile::exists(root+"/sub/moved.bin"),"Removing a file: "+QString::fromUtf8(r.out));++checks;
    r=run("/bin/rmdir",{mount+"/made"});
    check(r.code==0 && !QFile::exists(root+"/made"),"Removing a folder: "+QString::fromUtf8(r.out));++checks;
    // Finder copies extended attributes as ._ files. Whatever the drive does with them,
    // the copy itself must arrive intact.
    check(save(work.filePath("tagged.txt"),"tagged") && run("/usr/bin/xattr",{"-w","org.fluxdesk.test","1",work.filePath("tagged.txt")}).code==0,"Tagged file");
    r=run("/bin/cp",{work.filePath("tagged.txt"),mount+"/tagged.txt"});
    check(load(root+"/tagged.txt")=="tagged","Copying a file with extended attributes ("+QString::number(r.code)+"): "+QString::fromUtf8(r.out));++checks;
    const auto leftovers=QDir(root).entryList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot);
    unmount();
    check(!run("/sbin/mount",{}).out.contains(mount.toUtf8()),"The volume is still mounted");++checks;
    std::printf("drive mount check: %d checks passed with mount_webdav; files left in the folder: %s\n",checks,
                qPrintable(leftovers.join(", ")));
    return 0;
}
#endif

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
#ifdef Q_OS_MACOS
    if (qEnvironmentVariableIntValue("FLUX_DRIVE_MOUNT")==1) {
        try {return mountCheck();} catch (const std::exception &e) {std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
    }
#endif
    try {
        QTemporaryDir work;
        check(work.isValid(),"No temporary folder");
        const QString root=work.filePath("Shared"),outside=work.filePath("Outside");
        QDir().mkpath(root+"/sub");QDir().mkpath(outside);
        const QByteArray hello="Hello, drive!\n",big=noise(5*1024*1024+123,7);
        check(save(root+"/hello.txt",hello) && save(root+"/big.bin",big) && save(root+"/sub/inner.txt","inner") &&
              save(root+"/.secret","hidden") && save(outside+"/passwd.txt","outside"),"Fixture files");
        // QFile::link creates a Shell shortcut on Windows, not a directory link.
        std::error_code linkError;
        std::filesystem::create_directory_symlink(QDir(outside).filesystemPath(),
                                                  QFileInfo(root+"/escape").filesystemFilePath(),linkError);
        const bool linkable=!linkError;

        Pair pair(root,true);
        const QUrl url=pair.server->url();
        const auto port=quint16(url.port());
        const QString base=url.path();
        check(url.host()=="127.0.0.1" && base.size()==34 && base.startsWith('/') && base.endsWith('/'),"Unexpected address "+url.toString());
        check(pair.server->name()=="Shared" && pair.server->writable(),"Offer details");
        check(!pair.server->mountHint().isEmpty() && pair.server->mountHint().contains(QString::number(port)),"Mount hint");
        QNetworkAccessManager net;
        net.setProxy(QNetworkProxy::NoProxy);
        auto at=[&](const QString &path){return QUrl(url.toString()+path);};
        int checks=0;

        auto options=http(net,"OPTIONS",url);
        check(options.status==200 && options.headers.value("dav").contains("2"),
              "OPTIONS gave "+QString::number(options.status)+" DAV: "+options.headers.value("dav"));++checks;

        // Every request signs in. The address alone, which macOS shows every
        // user in its mount table, opens nothing.
        if (!pair.server->password().isEmpty()) {
            const auto user=pair.server->user(),password=pair.server->password();
            check(user.size()>=8 && password.size()>=32 && pair.server->mountHint().contains(password),"Sign-in details");
            const auto host="Host: 127.0.0.1:"+QByteArray::number(port)+"\r\nConnection: close\r\n";
            const auto basic=[](const QString &text){return "Authorization: Basic "+text.toUtf8().toBase64()+"\r\n";};
            for (const QByteArray &line:{QByteArray(),basic(user+':'+password.chopped(1)),basic(user+"x:"+password),
                                         basic(user+':'+password+'x'),basic(":"),basic(password),basic(user+':'+password.toUpper()),
                                         QByteArray("Authorization: Basic !!!\r\n"),QByteArray("Authorization: Basic\r\n"),
                                         "Authorization: Bearer "+(user+':'+password).toUtf8().toBase64()+"\r\n"})
                for (const QByteArray &target:{base.toUtf8(),base.toUtf8()+"hello.txt",QByteArray("/")})
                    for (const QByteArray &verb:{QByteArray("OPTIONS"),QByteArray("PROPFIND"),QByteArray("GET")}) {
                        const auto answer=raw(port,verb+' '+target+" HTTP/1.1\r\n"+host+line+"\r\n");
                        check(statusOf(answer)==401 && answer.contains("WWW-Authenticate: Basic realm=") && !answer.contains("Hello"),
                              "Unsigned "+verb+' '+target+" gave "+QString::number(statusOf(answer)));
                    }
            check(statusOf(raw(port,"PUT "+base.toUtf8()+"unsigned.txt HTTP/1.1\r\n"+host+"Content-Length: 5\r\n\r\nabcde"))==401 &&
                  !QFile::exists(root+"/unsigned.txt"),"Unsigned PUT");
            check(statusOf(raw(port,simple("OPTIONS",base.toUtf8(),port)))==200,"Signed OPTIONS");
            ++checks;
        }

        // Listings: hidden names and links stay out of sight.
        auto rootOnly=http(net,"PROPFIND",url,{},{{"Depth","0"}});
        check(rootOnly.status==207,"PROPFIND depth 0 status "+QString::number(rootOnly.status));
        auto entries=multistatus(rootOnly.body);
        check(entries.size()==1,"Depth 0 lists one resource");
        const auto *type=prop(entry(entries,base),"resourcetype");
        check(type && type->collection,"Root is a collection");
        check(prop(entry(entries,base),"displayname")->text=="Shared","Root display name");
        auto children=http(net,"PROPFIND",url,{},{{"Depth","1"}});
        entries=multistatus(children.body);
        QStringList hrefs;
        for (const auto &e:entries) hrefs<<e.href;
        hrefs.sort();
        check(hrefs==QStringList({base,base+"big.bin",base+"hello.txt",base+"sub/"}),"Listing was "+hrefs.join(", "));
        check(prop(entry(entries,base+"hello.txt"),"getcontentlength")->text=="14","Size of hello.txt");
        check(prop(entry(entries,base+"big.bin"),"getcontentlength")->text==QString::number(big.size()),"Size of big.bin");
        check(prop(entry(entries,base+"sub/"),"resourcetype")->collection,"sub is a collection");
        const auto *tag=prop(entry(entries,base+"hello.txt"),"getetag");
        check(tag && tag->text.startsWith('"'),"ETag in listing");
        ++checks;
        auto named=http(net,"PROPFIND",at("hello.txt"),
            "<?xml version=\"1.0\"?><D:propfind xmlns:D=\"DAV:\" xmlns:X=\"urn:example\"><D:prop>"
            "<D:getcontentlength/><X:colour/></D:prop></D:propfind>",{{"Depth","0"},{"Content-Type","application/xml"}});
        entries=multistatus(named.body);
        check(named.status==207 && prop(entries.front(),"getcontentlength") && prop(entries.front(),"colour",404) &&
              prop(entries.front(),"colour",404)->space=="urn:example" && !prop(entries.front(),"displayname"),"Named properties");
        auto quota=http(net,"PROPFIND",url,"<propfind xmlns=\"DAV:\"><prop><quota-available-bytes/><quota-used-bytes/></prop></propfind>",
                        {{"Depth","0"}});
        check(prop(multistatus(quota.body).front(),"quota-available-bytes"),"Quota");
        check(http(net,"PROPFIND",url,{},{{"Depth","infinity"}}).status==403,"Infinite depth refused");
        check(http(net,"PROPFIND",at("missing.txt"),{},{{"Depth","0"}}).status==404,"PROPFIND of a missing file");
        check(http(net,"PROPFIND",url,"<!DOCTYPE x [<!ENTITY a \"aaaa\">]><propfind xmlns=\"DAV:\"><prop>&a;</prop></propfind>",
                   {{"Depth","0"}}).status==400,"Document type refused");
        ++checks;

        // Reading, including ranges and a file of several megabytes.
        auto got=http(net,"GET",at("hello.txt"));
        check(got.status==200 && got.body==hello && got.headers.value("content-type").startsWith("text/plain") &&
              !got.headers.value("etag").isEmpty() && got.headers.value("last-modified").endsWith("GMT"),"GET hello.txt");
        auto whole=http(net,"GET",at("big.bin"));
        check(whole.status==200 && whole.body==big,"GET big.bin");
        auto part=http(net,"GET",at("big.bin"),{},{{"Range","bytes=1000-1999"}});
        check(part.status==206 && part.body==big.mid(1000,1000) &&
              part.headers.value("content-range")=="bytes 1000-1999/"+QByteArray::number(big.size()),"Range");
        auto tail=http(net,"GET",at("big.bin"),{},{{"Range","bytes=-500"}});
        check(tail.status==206 && tail.body==big.right(500),"Suffix range");
        auto rest=http(net,"GET",at("big.bin"),{},{{"Range","bytes=5242000-"}});
        check(rest.status==206 && rest.body==big.mid(5242000),"Open range");
        check(http(net,"GET",at("big.bin"),{},{{"Range","bytes=99999999-"}}).status==416,"Range past the end");
        auto header=http(net,"HEAD",at("big.bin"));
        check(header.status==200 && header.body.isEmpty() && header.headers.value("content-length")==QByteArray::number(big.size()),"HEAD");
        auto index=http(net,"GET",url);
        check(index.status==200 && index.body.contains("hello.txt") && !index.body.contains(".secret"),"Folder index");
        ++checks;

        // A large upload is streamed in pieces within the window.
        const auto upload=noise(8*1024*1024+7,11);
        pair.maxUnacked=0;pair.pieces=0;
        auto put=http(net,"PUT",at("upload.bin"),upload,{{"Content-Type","application/octet-stream"}});
        check(put.status==201 && load(root+"/upload.bin")==upload,"PUT of 8 MiB, status "+QString::number(put.status));
        check(pair.pieces>=upload.size()/drive::piece,"Upload pieces "+QString::number(pair.pieces));
        check(pair.maxUnacked<=qint64(drive::Pace().window)*drive::piece,"Upload outran the window: "+QString::number(pair.maxUnacked));
        // Between two new versions it goes as fast as files do.
        const auto film=noise(24*1024*1024,12);
        pair.share->setPace(drive::wide);pair.server->setPace(drive::wide);pair.maxUnacked=0;
        QElapsedTimer took;took.start();
        check(http(net,"PUT",at("film.bin"),film,{{"Content-Type","application/octet-stream"}}).status==201 && load(root+"/film.bin")==film,"PUT at full speed");
        const auto there=took.restart();
        check(http(net,"GET",at("film.bin")).body==film,"GET at full speed");
        const auto back=took.elapsed();
        check(pair.maxUnacked<=qint64(drive::wide.window)*drive::piece,"A fast upload outran its window: "+QString::number(pair.maxUnacked));
        qInfo().noquote()<<QString("24 MiB took %1 ms there and %2 ms back").arg(there).arg(back);
        check(there<2600 && back<2600,"The drive is no faster than 300 messages a second");
        check(until([&]{return !pair.reading();},3000),"A file that was read stays open on the other computer");
        // A program that reads more slowly than the file arrives, such as a player or one with a slow disk.
        {
            QTcpSocket slow;slow.setReadBufferSize(256*1024);slow.connectToHost(QHostAddress(QHostAddress::LocalHost),quint16(url.port()));
            const auto target=at("film.bin");
            check(until([&]{return slow.state()==QAbstractSocket::ConnectedState;}),"no connection");
            slow.write("GET "+target.path(QUrl::FullyEncoded).toLatin1()+" HTTP/1.1\r\nHost: "+target.authority().toLatin1()+"\r\nAuthorization: "+keys[quint16(url.port())]+"\r\n\r\n");
            qint64 got=0;
            check(until([&]{wait(4);got+=slow.read(256*1024).size();return got>film.size();},30000),"a slow program does not get the file");
            check(until([&]{return !pair.reading();},3000),"A file that was read slowly stays open on the other computer");
        }
        // The last piece can be here before the other side has closed the file, and Windows deletes none that is open.
        check(until([&]{return !QFile::exists(root+"/film.bin") || QFile::remove(root+"/film.bin");},5000),"The film stays");
        pair.share->setPace({});pair.server->setPace({});
        check(http(net,"PUT",at("upload.bin"),"replaced").status==204 && load(root+"/upload.bin")=="replaced","Replace");
        check(http(net,"PUT",at("empty.txt"),"").status==201 && QFileInfo(root+"/empty.txt").size()==0,"Empty file");
        check(http(net,"PUT",at("sub"),"x").status==405,"PUT over a folder");
        check(http(net,"PUT",at("nowhere/file.txt"),"x").status==409,"PUT without a parent");
        ++checks;

        // Folders, copies and moves.
        check(http(net,"MKCOL",at("newdir")).status==201 && QFileInfo(root+"/newdir").isDir(),"MKCOL");
        check(http(net,"MKCOL",at("newdir")).status==405,"MKCOL twice");
        check(http(net,"MKCOL",at("missing/child")).status==409,"MKCOL without a parent");
        const QByteArray destination=(url.toString()+"copy.txt").toUtf8();
        check(http(net,"COPY",at("hello.txt"),{},{{"Destination",destination}}).status==201 && load(root+"/copy.txt")==hello,"COPY");
        check(http(net,"COPY",at("hello.txt"),{},{{"Destination",destination},{"Overwrite","F"}}).status==412,"COPY without overwrite");
        check(http(net,"COPY",at("big.bin"),{},{{"Destination",destination},{"Overwrite","T"}}).status==204 && load(root+"/copy.txt")==big,"COPY over");
        check(http(net,"MOVE",at("copy.txt"),{},{{"Destination",(url.path()+"newdir/moved.txt").toUtf8()}}).status==201 &&
              !QFile::exists(root+"/copy.txt") && load(root+"/newdir/moved.txt")==big,"MOVE");
        check(http(net,"COPY",at("sub/"),{},{{"Destination",(url.toString()+"sub2/").toUtf8()}}).status==201 &&
              load(root+"/sub2/inner.txt")=="inner","COPY of a folder");
        check(http(net,"MOVE",at("sub2"),{},{{"Destination",(url.toString()+"sub2/inside").toUtf8()}}).status==403,"MOVE into itself");
        check(http(net,"MOVE",at("hello.txt"),{},{{"Destination","http://example.com/elsewhere"}}).status==502,"MOVE to another server");
        check(http(net,"DELETE",at("sub2")).status==204 && !QFile::exists(root+"/sub2"),"DELETE folder");
        check(http(net,"DELETE",at("nothing.txt")).status==404,"DELETE missing");
        check(http(net,"DELETE",url).status==403,"DELETE the share");
        ++checks;

        // Locks as Finder and Explorer use them.
        const QByteArray lockinfo="<?xml version=\"1.0\"?><D:lockinfo xmlns:D=\"DAV:\"><D:lockscope><D:exclusive/></D:lockscope>"
                                  "<D:locktype><D:write/></D:locktype><D:owner><D:href>tester</D:href></D:owner></D:lockinfo>";
        auto locked=http(net,"LOCK",at("hello.txt"),lockinfo,{{"Timeout","Second-600"},{"Content-Type","application/xml"}});
        const auto token=locked.headers.value("lock-token");
        check(locked.status==200 && token.startsWith("<opaquelocktoken:") && locked.body.contains("tester"),"LOCK");
        check(http(net,"PUT",at("hello.txt"),"intruder").status==423 && load(root+"/hello.txt")==hello,"PUT without the token");
        check(http(net,"DELETE",at("hello.txt")).status==423,"DELETE without the token");
        check(http(net,"LOCK",at("hello.txt"),lockinfo).status==423,"Second lock");
        check(http(net,"PUT",at("hello.txt"),"owner",{{"If","("+token+")"}}).status==204 && load(root+"/hello.txt")=="owner","PUT with the token");
        check(http(net,"LOCK",at("hello.txt"),{},{{"If","("+token+")"},{"Timeout","Second-60"}}).status==200,"Refresh");
        auto listed=multistatus(http(net,"PROPFIND",at("hello.txt"),{},{{"Depth","0"}}).body);
        check(prop(listed.front(),"lockdiscovery") && prop(listed.front(),"lockdiscovery")->text.contains("opaquelocktoken"),"Lock discovery");
        check(http(net,"UNLOCK",at("hello.txt"),{},{{"Lock-Token","<opaquelocktoken:wrong>"}}).status==409,"UNLOCK with a wrong token");
        check(http(net,"UNLOCK",at("hello.txt"),{},{{"Lock-Token",token}}).status==204,"UNLOCK");
        check(http(net,"PUT",at("hello.txt"),hello).status==204,"PUT after unlock");
        auto fresh=http(net,"LOCK",at("fresh.txt"),lockinfo);
        check(fresh.status==201 && QFile::exists(root+"/fresh.txt") && QFileInfo(root+"/fresh.txt").size()==0,"LOCK creates a file");
        check(http(net,"UNLOCK",at("fresh.txt"),{},{{"Lock-Token",fresh.headers.value("lock-token")}}).status==204,"UNLOCK new file");
        auto patched=http(net,"PROPPATCH",at("hello.txt"),
            "<?xml version=\"1.0\"?><D:propertyupdate xmlns:D=\"DAV:\" xmlns:Z=\"urn:schemas-microsoft-com:\"><D:set><D:prop>"
            "<Z:Win32LastModifiedTime>Sat, 20 Dec 2026 10:00:00 GMT</Z:Win32LastModifiedTime></D:prop></D:set></D:propertyupdate>");
        check(patched.status==207 && prop(multistatus(patched.body).front(),"Win32LastModifiedTime"),"PROPPATCH");
        check(http(net,"PROPPATCH",at("absent.txt"),"<propertyupdate xmlns=\"DAV:\"/>").status==404,"PROPPATCH missing");
        ++checks;

        // What Finder writes beside files never reaches the viewer's disk.
        check(http(net,"PUT",at("._hello.txt"),"resource fork").status==201 && !QFile::exists(root+"/._hello.txt"),"Junk PUT");
        check(http(net,"PROPFIND",at("._hello.txt"),{},{{"Depth","0"}}).status==404,"Junk PROPFIND");
        check(http(net,"PUT",at(".DS_Store"),"x").status==201 && !QFile::exists(root+"/.DS_Store"),"Junk .DS_Store");
        check(http(net,"DELETE",at("._hello.txt")).status==204,"Junk DELETE");
        ++checks;

        // Windows also opens .ssh as SSH~1. A stand-in for its resolver plays
        // that here, with real folders under the short names.
        {
            QDir().mkpath(root+"/SSH~1");QDir().mkpath(root+"/DOCUME~1");
            check(save(root+"/SSH~1/id_ed25519","key") && save(root+"/DOCUME~1/note.txt","note") && save(root+"/lost.txt","x"),"Short names");
            pair.share->setLongNames([](const QString &path){
                const auto name=QFileInfo(path).fileName();
                return name=="SSH~1"?QString(".ssh"):name=="DOCUME~1"?QString("Documents"):name=="lost.txt"?QString():name;
            });
            check(http(net,"GET",at("SSH~1/id_ed25519")).status==404,"Reading through the short name of .ssh");
            check(http(net,"PROPFIND",at("SSH~1/"),{},{{"Depth","1"}}).status==404,"Listing through a short name");
            check(http(net,"PUT",at("SSH~1/authorized_keys"),"x").status==403 && !QFile::exists(root+"/SSH~1/authorized_keys"),
                  "Writing through a short name");
            check(http(net,"MOVE",at("hello.txt"),{},{{"Destination",(url.toString()+"SSH~1/taken.txt").toUtf8()}}).status==403 &&
                  QFile::exists(root+"/hello.txt"),"Moving into a short name");
            check(http(net,"DELETE",at("SSH~1")).status==404 && QFile::exists(root+"/SSH~1/id_ed25519"),"Removing through a short name");
            check(http(net,"GET",at("DOCUME~1/note.txt")).body=="note","Short name of a visible folder");
            check(http(net,"GET",at("lost.txt")).status==404,"An entry without a long name");
            pair.share->setLongNames({});
            QDir(root+"/SSH~1").removeRecursively();QDir(root+"/DOCUME~1").removeRecursively();QFile::remove(root+"/lost.txt");
        }
        ++checks;
#ifdef Q_OS_UNIX
        // Opening a FIFO waits for a writer and would hold the viewer's window.
        if (::mkfifo(QFile::encodeName(root+"/pipe").constData(),0600)==0) {
            // Frees a reader stuck in open, so a failure ends instead of hanging.
            std::thread writer([path=QFile::encodeName(root+"/pipe")]{
                std::this_thread::sleep_for(std::chrono::milliseconds(2500));
                if (const int fd=::open(path.constData(),O_RDWR|O_NONBLOCK);fd>=0) ::close(fd);
            });
            QElapsedTimer clock;clock.start();
            const auto got=http(net,"GET",at("pipe"));
            const auto waited=clock.elapsed();
            writer.join();
            check(got.status==404 && waited<2000,"Reading a FIFO gave "+QString::number(got.status)+" after "+QString::number(waited)+" ms");
            check(http(net,"PROPFIND",at("pipe"),{},{{"Depth","0"}}).status==404 &&
                  !http(net,"PROPFIND",url,{},{{"Depth","1"}}).body.contains("pipe"),"A FIFO in sight");
            check(http(net,"PUT",at("pipe"),"x").status==403 && QFileInfo(root+"/pipe").exists() && !QFileInfo(root+"/pipe").isFile(),
                  "Writing over a FIFO");
            QFile::remove(root+"/pipe");
            ++checks;
        }
#endif
        // A host that floods the viewer with requests ends the share instead
        // of growing the queue of answers without end.
        {
            DriveShare flooded(root,false);
            std::vector<QByteArray> sent;
            QString why;
            QObject::connect(&flooded,&DriveShare::send,&flooded,[&](QByteArray m){sent.push_back(m);});
            QObject::connect(&flooded,&DriveShare::ended,&flooded,[&](QString text){why=text;});
            flooded.start();
            flooded.receive(QByteArray("A\1",2));
            check(until([&]{return flooded.active();}),"The flooded drive did not begin");
            for (quint32 id=1;id<=5000 && why.isEmpty();++id) flooded.receive(request('Q',id,1,{{"path",""}}));
            check(until([&]{return !why.isEmpty();}),"A flood of requests went on");
            check(!flooded.active() && !why.isEmpty() && !sent.empty() && sent.back()=="Z" && sent.size()<1000,
                  "A flood of requests was queued: "+QString::number(sent.size())+" messages sent");
        }
        ++checks;

        // Hostile requests on the host.
        const auto prefix=base.toUtf8();
        check(statusOf(raw(port,simple("GET",prefix+"../hello.txt",port)))==400,"Dot segments");
        check(statusOf(raw(port,simple("GET",prefix+"%2e%2e/%2e%2e/etc/passwd",port)))==400,"Encoded dot segments");
        check(statusOf(raw(port,simple("GET",prefix+"sub%2Finner.txt",port)))==400,"Encoded slash");
        check(statusOf(raw(port,simple("GET",prefix+"/etc/hosts",port)))==400,"Empty segment");
        check(statusOf(raw(port,simple("GET",prefix+"a%00b",port)))==400,"NUL in a name");
        check(statusOf(raw(port,simple("GET",prefix+"CON.txt",port)))==400,"Device name");
        QByteArray deep;
        for (int i=0;i<40;++i) deep+=QByteArray(120,'d')+'/';
        check(statusOf(raw(port,simple("GET",prefix+deep+"f",port)))==414,"Overlong path");
        check(statusOf(raw(port,simple("GET",prefix+".secret",port)))==404,"Hidden file");
        check(statusOf(raw(port,simple("GET","/wrongprefixwrongprefixwrongprefix/hello.txt",port)))==404,"Wrong prefix");
        check(statusOf(raw(port,simple("GET","/",port)))==404,"Server root");
        check(statusOf(raw(port,"GET "+prefix+"hello.txt HTTP/1.1\r\nHost: evil.example\r\nConnection: close\r\n\r\n"))==400,"Foreign host name");
        check(statusOf(raw(port,"GET "+prefix+"hello.txt HTTP/1.1\r\nConnection: close\r\n\r\n"))==400,"Missing host");
        check(statusOf(raw(port,"GET http://evil.example"+prefix+"hello.txt HTTP/1.1\r\nHost: 127.0.0.1:"+
                           QByteArray::number(port)+"\r\nConnection: close\r\n"+auth(port)+"\r\n"))==502,"Absolute target elsewhere");
        check(statusOf(raw(port,"GET "+prefix+"hello.txt HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(port)+
                           "\r\nX: "+QByteArray(20000,'a')+"\r\n\r\n"))==431,"Oversized header");
        check(statusOf(raw(port,"BREW "+prefix+" HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(port)+"\r\nConnection: close\r\n"+auth(port)+"\r\n"))==405,"Unknown method");
        check(statusOf(raw(port,"nonsense\r\n\r\n"))==400,"Garbage request line");
        if (linkable) {
            check(statusOf(raw(port,simple("GET",prefix+"escape/passwd.txt",port)))==404,"Link not followed");
            check(statusOf(raw(port,simple("PUT",prefix+"escape/new.txt",port,"Content-Length: 3\r\n")+"abc"))==403 &&
                  !QFile::exists(outside+"/new.txt"),"No write through a link");
            check(statusOf(raw(port,simple("DELETE",prefix+"escape",port)))==404 && QFile::exists(outside+"/passwd.txt"),"Link not deleted");
        }
        ++checks;

        // Chunked bodies and Expect: 100-continue, as WebDAV clients send them.
        check(statusOf(raw(port,simple("PUT",prefix+"chunked.txt",port,"Transfer-Encoding: chunked\r\n")+
                           "5\r\nHello\r\n7;ext=1\r\n, world\r\n0\r\nTrailer: x\r\n\r\n"))==201 &&
              load(root+"/chunked.txt")=="Hello, world","Chunked PUT");
        {
            QTcpSocket socket;
            check(open(socket,port),"Connect for 100-continue");
            socket.write(simple("PUT",prefix+"continued.txt",port,"Content-Length: 4\r\nExpect: 100-continue\r\n"));
            const auto interim=exchange(socket,[](const QByteArray &b){return b.contains("\r\n\r\n");});
            check(interim.startsWith("HTTP/1.1 100 Continue"),"No 100 Continue");
            socket.write("data");
            const auto final=exchange(socket,[](const QByteArray &){return false;});
            check(statusOf(final)==201 && load(root+"/continued.txt")=="data","PUT after 100 Continue");
        }
        {
            // Two requests on one connection, the second after the first finishes.
            QTcpSocket socket;
            check(open(socket,port),"Connect for keep-alive");
            const auto host="Host: 127.0.0.1:"+QByteArray::number(port)+"\r\n"+auth(port);
            socket.write("GET "+prefix+"hello.txt HTTP/1.1\r\n"+host+"\r\nGET "+prefix+"sub/inner.txt HTTP/1.1\r\n"+host+"Connection: close\r\n\r\n");
            const auto both=exchange(socket,[](const QByteArray &){return false;});
            check(both.count("HTTP/1.1 200 OK")==2 && both.endsWith("inner"),"Keep-alive with two requests");
        }
        ++checks;

        // A client that goes away mid-download abandons the request.
        {
            const int before=pair.cancels;
            QTcpSocket socket;
            check(open(socket,port),"Connect for cancel");
            socket.write("GET "+prefix+"big.bin HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(port)+"\r\n"+auth(port)+"\r\n");
            exchange(socket,[](const QByteArray &b){return b.size()>100000;});
            socket.abort();
            check(until([&]{return pair.cancels>before;}),"No cancellation after the client left");
            check(http(net,"GET",at("hello.txt")).body==hello,"Drive works after a cancellation");
        }
        ++checks;

        // Only this computer can reach the server.
        bool tried=false;
        if (const auto only=onlyLoopbackListens(port)) {check(*only,"Listens beyond the loopback address");tried=true;}
        else for (const auto &address:QNetworkInterface::allAddresses()) {
            if (address.isLoopback() || address.protocol()!=QAbstractSocket::IPv4Protocol) continue;
            QTcpSocket socket;
            socket.connectToHost(address,port);
            check(!socket.waitForConnected(1500),"Reachable on "+address.toString());
            tried=true;break;
        }
        ++checks;

        // Hostile messages from the host side never escape the folder.
        {
            std::vector<QByteArray> answers;
            QObject sink;
            QObject::connect(pair.share.get(),&DriveShare::send,&sink,[&](QByteArray m){answers.push_back(m);});
            const auto ask=[&](quint32 id,quint8 op,QJsonObject o){
                answers.clear();
                pair.share->receive(request('Q',id,op,o));
                until([&]{return std::any_of(answers.begin(),answers.end(),[](const QByteArray &m){return m.startsWith('R');});},3000);
                for (const auto &m:answers) if (m.startsWith('R') && m.size()>=7) return int(qFromBigEndian<quint16>(m.constData()+5));
                return 0;
            };
            for (const auto &path:{QString("../x"),QString("/etc/passwd"),QString("a\\b"),QString("CON"),QString("sub//inner.txt"),
                                   QString("sub/../../x"),QString("x\x01y"),QString("C:"),QString(4097,'a')})
                check(ask(900001,3,{{"path",path}})==400,"Viewer accepted the path "+path.left(20));
            check(ask(900002,3,{{"path",42}})==400,"Viewer accepted a numeric path");
            check(ask(900003,99,{{"path","hello.txt"}})==400,"Unknown operation");
            check(ask(900004,7,{{"path","hello.txt"},{"to","../escaped.txt"}})==400 && !QFile::exists(work.filePath("escaped.txt")),"MOVE out");
            if (linkable) check(ask(900005,8,{{"path","hello.txt"},{"to","escape/copied.txt"}})==403 &&
                                !QFile::exists(outside+"/copied.txt"),"COPY through a link");
            for (const QByteArray &m:{QByteArray(),QByteArray("Q"),QByteArray("Q\0\0\0\1\3{",7),QByteArray("Q\0\0\0\2\3not json",14),
                                     QByteArray("B\0\0\0\7garbage",12),QByteArray("K\0\0\0\7",5),QByteArray("E\0\0\0\7\0\0\0\0\0\0\0\0",13),
                                     QByteArray(drive::maxMessage+1,'Q'),QByteArray("X\0\0\0\7",5),QByteArray("A\1",2),QByteArray("N")})
                pair.share->receive(m);
            QRandomGenerator rng(3);
            for (int i=0;i<300;++i) {pair.share->receive(noise(2+rng.bounded(200),i));pair.server->receive(noise(2+rng.bounded(200),i+1000));}
            for (const QByteArray &m:{QByteArray("R\0\0\0\x63\0\xc8{}",9),QByteArray("B\0\0\0\x63\0\0\0\0\0\0\0\0xyz",16),
                                     QByteArray("K\0\0\0\x63\0\0\0\0\0\0\0\0",13),QByteArray(drive::maxMessage+1,'R')})
                pair.server->receive(m);
            wait(100);
            check(pair.share->active() && pair.server->running(),"A malformed message ended the share");
            check(http(net,"GET",at("hello.txt")).body==hello,"Drive works after malformed messages");
        }
        ++checks;

        // A viewer that lies about sizes and offsets gets no further.
        {
            QByteArray offer("H");offer.append(char(1));offer.append(char(1));offer.append("Liar");
            DriveServer liar(offer);
            std::vector<QByteArray> asked;
            QObject::connect(&liar,&DriveServer::send,&liar,[&](QByteArray m){asked.push_back(m);});
            check(liar.start() && liar.name()=="Liar","Lone server");
            enroll(liar);
            const auto liarPort=quint16(liar.url().port());
            const auto liarBase=liar.url().path().toUtf8();
            const auto nextQuery=[&]{
                until([&]{return std::any_of(asked.begin(),asked.end(),[](const QByteArray &m){return m.startsWith('Q');});},3000);
                for (const auto &m:asked) if (m.startsWith('Q')) {
                    const auto id=qFromBigEndian<quint32>(m.constData()+1);
                    asked.clear();
                    return id;
                }
                return 0u;
            };
            const QJsonObject self{{"n","x.bin"},{"d",false},{"s",10},{"m",0}};
            for (int round=0;round<3;++round) {
                QTcpSocket socket;
                check(open(socket,liarPort),"Connect to the lone server");
                socket.write(simple("GET",liarBase+"x.bin",liarPort));
                const auto id=nextQuery();
                check(id,"No request reached the viewer");
                if (round==0) liar.receive(reply(id,200,{{"self",self},{"length",999999999999.0}}));
                else {
                    liar.receive(reply(id,200,{{"self",self},{"length",10}}));
                    QByteArray piece("B");char c[4];qToBigEndian(id,c);piece.append(c,4);
                    char o[8];qToBigEndian<quint64>(round==1?5:0,o);piece.append(o,8);
                    piece.append(round==1?QByteArray("abcde"):QByteArray(20,'z'));
                    liar.receive(piece);
                }
                const auto response=exchange(socket,[](const QByteArray &){return false;},5000);
                if (round==0) check(statusOf(response)==502,"An absurd length was accepted");
                // The connection ends at once. Never a byte of the bad body,
                // and never a complete answer.
                else check(!response.contains("abcde") && !response.contains("zzz") &&
                           response.size()-response.indexOf("\r\n\r\n")-4<10,"Bad body passed on");
            }
            check(liar.running(),"The lone server stopped");
            liar.stop();
            check(!liar.running() && liar.url().isEmpty(),"Stop");
        }
        ++checks;

        // A silent viewer: the host answers 504 once the timeout passes.
        pair.server->setTimeout(400);
        pair.mute=true;
        auto silent=http(net,"GET",at("hello.txt"));
        check(silent.status==504,"Silent viewer gave "+QString::number(silent.status));
        pair.mute=false;
        pair.server->setTimeout(30000);
        ++checks;

        // A read-only share refuses every change.
        {
            Pair viewOnly(root,false);
            const auto ro=viewOnly.server->url().toString();
            QNetworkAccessManager other;
            other.setProxy(QNetworkProxy::NoProxy);
            check(!viewOnly.server->writable(),"Read-only offer");
            check(http(other,"GET",QUrl(ro+"hello.txt")).body==hello,"Read-only GET");
            check(http(other,"PUT",QUrl(ro+"new.txt"),"x").status==403 && !QFile::exists(root+"/new.txt"),"Read-only PUT");
            check(http(other,"MKCOL",QUrl(ro+"made")).status==403,"Read-only MKCOL");
            check(http(other,"DELETE",QUrl(ro+"hello.txt")).status==403 && QFile::exists(root+"/hello.txt"),"Read-only DELETE");
            check(http(other,"MOVE",QUrl(ro+"hello.txt"),{},{{"Destination",(ro+"moved.txt").toUtf8()}}).status==403,"Read-only MOVE");
            check(http(other,"LOCK",QUrl(ro+"hello.txt"),lockinfo).status==403,"Read-only LOCK");
            viewOnly.share->stop();
            check(until([&]{return !viewOnly.server->running();}) && !viewOnly.serverEnded.isEmpty(),"Viewer stop reaches the host");
        }
        ++checks;

        // Ending from the host side.
        pair.server->stop();
        check(until([&]{return !pair.share->active();}) && !pair.shareEnded.isEmpty(),"Host stop reaches the viewer");
        QTcpSocket gone;
        gone.connectToHost(QHostAddress::LocalHost,port);
        check(!gone.waitForConnected(1000) || exchange(gone,[](const QByteArray &){return false;},1000).isEmpty(),"Server still listening");
        ++checks;

        // A folder that does not exist ends at once.
        DriveShare missing(work.filePath("absent"),true);
        QString why;
        QObject::connect(&missing,&DriveShare::ended,&missing,[&](QString text){why=text;});
        missing.start();
        until([&]{return !why.isEmpty();});
        check(!why.isEmpty() && !missing.active(),"Missing folder");
        check(!DriveServer::readOffer("H",nullptr,nullptr) && !DriveServer::readOffer("X\1\1a",nullptr,nullptr),"Offer parsing");
        check(DriveServer::decline()=="N","Decline");

        printf("Drive sharing: %d groups passed, %s link checks, %s other-address check, 8 MiB upload in %d pieces\n",
               checks,linkable?"with":"without",tried?"with":"without",int(upload.size()/drive::piece)+1);
    } catch (const std::exception &e) {
        fprintf(stderr,"FAILED: %s\n",e.what());
        return 1;
    }
    return 0;
}
