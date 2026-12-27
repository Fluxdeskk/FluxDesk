#include "davshare.h"
#include "log.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMimeDatabase>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimeZone>
#include <QTimer>
#include <QUuid>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined(Q_OS_UNIX)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace flux {
namespace {
using namespace drive;
// The viewer offers a folder (H). The host accepts (A) or declines (N), and
// either side ends the share (Z). Requests (Q) and the bodies of uploads (B,
// then E) go to the viewer. Responses (R) and their bodies (B) come back. K
// confirms the body bytes received so far and opens the window. X abandons.
enum Op : quint8 {Stat=1,List,Read,Write,Remove,MakeDir,Move,Copy};
constexpr char protocol=1;
constexpr int maxRequests=32,maxClients=32,maxHeader=16384,maxSmallBody=65536,maxLocks=1000,maxDepth=64;
constexpr qint64 maxListing=8<<20,highWater=1<<20,idleClient=120000;
// Messages waiting for the pacer. A host that keeps to maxRequests never
// fills this, so more means a flood that would otherwise grow without end.
constexpr qsizetype backlog=512;

void put16(QByteArray &b,quint16 v) {char c[2];qToBigEndian(v,c);b.append(c,2);}
void put32(QByteArray &b,quint32 v) {char c[4];qToBigEndian(v,c);b.append(c,4);}
void put64(QByteArray &b,quint64 v) {char c[8];qToBigEndian(v,c);b.append(c,8);}
quint16 get16(const QByteArray &b,int at) {return qFromBigEndian<quint16>(b.constData()+at);}
quint32 get32(const QByteArray &b,int at) {return qFromBigEndian<quint32>(b.constData()+at);}
qint64 get64(const QByteArray &b,int at) {return qint64(qFromBigEndian<quint64>(b.constData()+at));}
QByteArray head(char type,quint32 id) {QByteArray b;b.reserve(48);b.append(type);put32(b,id);return b;}
QByteArray counted(char type,quint32 id,qint64 n) {auto b=head(type,id);put64(b,quint64(n));return b;}

// One name in a path, safe on every system a peer may use.
bool validName(const QString &name) {
    if (name.isEmpty() || name=="." || name==".." || !name.isValidUtf16() || name.toUtf8().size()>255) return false;
    if (name.endsWith('.') || name.endsWith(' ')) return false;
    for (const QChar c:name)
        if (c.unicode()<0x20 || c.unicode()==0x7f || QStringView(u"/\\:*?\"<>|").contains(c)) return false;
    // Windows opens a device for these, whatever the extension.
    const auto base=name.section('.',0,0).trimmed().toUpper();
    if (QStringList{"CON","PRN","AUX","NUL","CONIN$","CONOUT$"}.contains(base)) return false;
    return !(base.size()==4 && (base.startsWith("COM") || base.startsWith("LPT")) &&
             (base[3].isDigit() || QStringView(u"\u00b9\u00b2\u00b3").contains(base[3])));
}
// The names of a path from the peer. Empty for the shared folder itself.
std::optional<QStringList> namesOf(const QJsonValue &value) {
    if (!value.isString()) return std::nullopt;
    const auto path=value.toString();
    if (path.isEmpty()) return QStringList{};
    if (path.size()>4096) return std::nullopt;
    const auto names=path.split('/');
    if (names.size()>maxDepth) return std::nullopt;
    for (const auto &name:names) if (!validName(name)) return std::nullopt;
    return names;
}
// What Finder and Explorer write beside files they show. Kept off the
// viewer's disk: a write succeeds and the file never appears.
bool junk(const QString &name) {
    return name.startsWith("._") || !name.compare(".DS_Store",Qt::CaseInsensitive) ||
           !name.compare("Thumbs.db",Qt::CaseInsensitive) || !name.compare("desktop.ini",Qt::CaseInsensitive);
}
bool linked(const QFileInfo &info) {return info.isSymLink() || info.isJunction();}
std::filesystem::path native(const QString &path) {
    const auto utf8=path.toUtf8();
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t *>(utf8.constData()),size_t(utf8.size())));
}
QString join(const QString &folder,const QString &name) {return folder.endsWith('/')?folder+name:folder+'/'+name;}
QString longName(const QString &path) {
#ifdef Q_OS_WIN
    auto wide=QDir::toNativeSeparators(path);
    wide=wide.startsWith("\\\\")?"\\\\?\\UNC\\"+wide.mid(2):"\\\\?\\"+wide;
    std::wstring buffer(32768,L'\0');
    const auto n=GetLongPathNameW(reinterpret_cast<const wchar_t *>(wide.utf16()),buffer.data(),DWORD(buffer.size()));
    if (!n || n>=buffer.size()) return {};
    const auto full=QString::fromWCharArray(buffer.data(),int(n));
    return full.mid(full.lastIndexOf('\\')+1);
#else
    return QFileInfo(path).fileName();
#endif
}

// Paces messages so the peer's tool channel never refuses one. The session
// ends when more than about a thousand tool messages arrive in a second.
class Pacer {
public:
    explicit Pacer(std::function<void(QByteArray)> deliver) : deliver(std::move(deliver)) {
        timer.setSingleShot(true);
        QObject::connect(&timer,&QTimer::timeout,[this]{drain(true);});
        clock.start();
    }
    void push(QByteArray message) {queue.push_back(std::move(message));drain(false);}
    void clear() {queue.clear();timer.stop();}
    qsizetype size() const {return qsizetype(queue.size());}
    void setRate(int perSecond) {rate=std::clamp(perSecond,1,100000);}
    void belong(QObject *owner) {timer.setParent(owner);}
    std::function<void()> room; // Called when a wait emptied the queue.
private:
    static constexpr double burst=32;
    void drain(bool waited) {
        if (busy) return;
        busy=true;
        const double now=double(clock.nsecsElapsed())/1e9;
        tokens=std::min(burst,tokens+(now-last)*rate);last=now;
        while (!queue.empty() && tokens>=1) {
            tokens-=1;
            auto message=std::move(queue.front());queue.pop_front();
            deliver(std::move(message));
        }
        busy=false;
        if (!queue.empty()) timer.start(std::max(1,int(std::ceil((1-tokens)*1000/rate))));
        else if (waited && room) room();
    }
    std::function<void(QByteArray)> deliver;
    std::deque<QByteArray> queue;
    QTimer timer;
    QElapsedTimer clock;
    double tokens=burst,last=0;
    int rate=Pace().rate;
    bool busy=false;
};
QJsonObject describe(const QFileInfo &info,const QString &name) {
    QJsonObject entry{{"n",name},{"d",info.isDir()},{"s",info.isDir()?0.0:double(info.size())},
                      {"m",double(info.lastModified().toMSecsSinceEpoch())}};
    auto born=info.birthTime();
    if (!born.isValid()) born=info.metadataChangeTime();
    if (born.isValid()) entry["c"]=double(born.toMSecsSinceEpoch());
    return entry;
}
}

// ---------------------------------------------------------------- Viewer side

struct DriveFolder::State {
    DriveFolder *q;
    QString root,label;
    bool writable,hidden=false,offered=false,live=false,over=false;
    int timeout=30000;
    Pacer out;
    Pace pace;
    struct Stream {std::unique_ptr<QFile> file;QByteArray bytes;qint64 length=0,sent=0,acked=0,touched=0;};
    struct Upload {std::unique_ptr<QSaveFile> file;QString path;qint64 expected=-1,received=0,touched=0;bool existed=false;};
    std::function<QString(const QString &)> resolve=longName;
    std::map<quint32,Stream> streams;
    std::map<quint32,Upload> uploads;
    QTimer watchdog,answer;
    QElapsedTimer clock;
    struct Place {
        QString path;QFileInfo info;
        bool exists=false,link=false,concealed=false,parentMissing=false;
        bool found() const {return exists && !link && !concealed;}
    };

    State(DriveFolder *owner,const QString &folder,bool write)
        : q(owner),writable(write),out([owner](QByteArray b){emit owner->send(std::move(b));}) {
        const QFileInfo info(folder);
        if (info.isDir() && !linked(info)) root=info.canonicalFilePath();
        label=info.fileName().left(64);
        if (!validName(label)) label="Shared folder";
        clock.start();
        // They go along to another thread.
        watchdog.setParent(owner);answer.setParent(owner);out.belong(owner);
        out.room=[this]{pump();};
        watchdog.setInterval(1000);
        QObject::connect(&watchdog,&QTimer::timeout,[this]{expire();});
        answer.setSingleShot(true);
        QObject::connect(&answer,&QTimer::timeout,[this]{
            finish("No answer from the other computer. Both computers need a version with drive sharing.",true);
        });
    }
    ~State() {
        if (live) qCInfo(lcFiles).noquote()<<QString("Stopped sharing the folder \"%1\" as a drive: the session or its file tools ended.").arg(label);
        for (auto &[id,u]:uploads) u.file->cancelWriting();
    }
    qint64 now() const {return clock.elapsed();}
    bool inside(const QString &path) const {
        return QDir::cleanPath(path)==path && (path==root || path.startsWith(root.endsWith('/')?root:root+'/'));
    }
    Place locate(const QStringList &names) const {
        Place p{root,QFileInfo(root)};
        p.exists=true;
        for (int i=0;i<names.size();++i) {
            const bool last=i+1==names.size();
            p.path=join(p.path,names[i]);p.info=QFileInfo(p.path);
            // Never pass through or act on a link, wherever it points.
            if (linked(p.info) || !inside(p.path)) {p.link=true;return p;}
            if (!p.info.exists()) {p.exists=false;p.parentMissing=!last;return p;}
            // A short name such as SSH~1 must not slip past the rule for .ssh.
            // FIFOs, sockets and devices stay out of sight, as in listings.
            const auto real=resolve(p.path);
            if (real.isEmpty() || (!p.info.isFile() && !p.info.isDir()) ||
                (!hidden && (real.startsWith('.') || names[i].startsWith('.') || p.info.isHidden()))) {p.concealed=true;return p;}
            if (!last && !p.info.isDir()) {p.exists=false;p.parentMissing=true;return p;}
        }
        return p;
    }
    QJsonObject self(const Place &p,const QStringList &names) const {
        auto entry=describe(p.info,names.isEmpty()?label:names.last());
        if (p.info.isDir()) {
            const QStorageInfo storage(p.path);
            if (storage.isValid() && storage.bytesAvailable()>=0) {
                entry["qa"]=double(storage.bytesAvailable());
                entry["qu"]=double(std::max<qint64>(0,storage.bytesTotal()-storage.bytesFree()));
            }
        }
        return entry;
    }
    void finish(const QString &why,bool failed=false) {
        if (over) return;
        const auto line=QString("Stopped sharing the folder \"%1\" as a drive: %2").arg(label,why);
        if (failed) qCWarning(lcFiles).noquote()<<line;
        else qCInfo(lcFiles).noquote()<<line;
        over=true;live=false;
        out.clear();watchdog.stop();answer.stop();
        for (auto &[id,u]:uploads) u.file->cancelWriting();
        uploads.clear();streams.clear();
        emit q->ended(why);
    }
    void reply(quint32 id,int status,const QJsonObject &info={}) {
        auto m=head('R',id);put16(m,quint16(status));
        if (!info.isEmpty()) m+=QJsonDocument(info).toJson(QJsonDocument::Compact);
        out.push(m);
    }
    void stream(quint32 id,int status,QJsonObject info,std::unique_ptr<QFile> file,QByteArray bytes,qint64 length) {
        info["length"]=double(length);
        reply(id,status,info);
        if (!length) return;
        streams[id]={std::move(file),std::move(bytes),length,0,0,now()};
        pump();
    }
    void pump() {
        if (!live) return;
        int flying=0;
        for (const auto &[id,stream]:streams) flying+=int((stream.sent-stream.acked+piece-1)/piece);
        bool progress=true;
        while (progress && flying<pace.inFlight && out.size()<32) {
            progress=false;
            for (auto it=streams.begin();it!=streams.end() && flying<pace.inFlight;) {
                auto &stream=it->second;
                if (stream.sent>=stream.length || stream.sent-stream.acked>=qint64(pace.window)*piece) {++it;continue;}
                const auto n=std::min<qint64>(piece,stream.length-stream.sent);
                QByteArray data=stream.file?stream.file->read(n):stream.bytes.mid(stream.sent,n);
                if (data.size()!=n) {out.push(head('X',it->first));it=streams.erase(it);continue;}
                auto m=head('B',it->first);put64(m,quint64(stream.sent));m+=data;
                out.push(m);stream.sent+=n;++flying;progress=true;++it;
            }
        }
    }
    void expire() {
        const auto limit=now()-timeout;
        for (auto it=streams.begin();it!=streams.end();)
            if (it->second.touched<limit) {out.push(head('X',it->first));it=streams.erase(it);} else ++it;
        for (auto it=uploads.begin();it!=uploads.end();)
            if (it->second.touched<limit) {
                it->second.file->cancelWriting();out.push(head('X',it->first));it=uploads.erase(it);
            } else ++it;
    }
    // Listing a folder never shows links, odd names or anything that is
    // neither a file nor a folder.
    QByteArray listing(const QString &folder) const {
        QJsonArray items;
        const auto entries=QDir(folder).entryInfoList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System,
                                                      QDir::Name|QDir::IgnoreCase);
        for (const auto &info:entries) {
            const auto name=info.fileName();
            if (linked(info) || (!info.isFile() && !info.isDir()) || !validName(name)) continue;
            if (!hidden && (name.startsWith('.') || info.isHidden())) continue;
            items.append(describe(info,name));
            if (items.size()>=maxEntries) break;
        }
        return QJsonDocument(items).toJson(QJsonDocument::Compact);
    }
    static bool removeTree(const QString &path,int depth=0) {
        if (depth>maxDepth) return false;
        for (const auto &info:QDir(path).entryInfoList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System)) {
            // A link is removed itself. What it points to stays.
            if (linked(info)) {
                if (!QFile::remove(info.filePath()) && !QDir().rmdir(info.filePath())) return false;
            } else if (info.isDir()) {
                if (!removeTree(info.filePath(),depth+1)) return false;
            } else if (!QFile::remove(info.filePath())) return false;
        }
        return QDir().rmdir(path);
    }
    static bool measure(const QString &path,int depth,qint64 &entries,qint64 &bytes) {
        if (depth>maxDepth) return false;
        for (const auto &info:QDir(path).entryInfoList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System)) {
            if (linked(info) || (!info.isFile() && !info.isDir())) continue;
            if (++entries>maxEntries) return false;
            if (info.isDir() ? !measure(info.filePath(),depth+1,entries,bytes) : (bytes+=info.size())>maxFile) return false;
        }
        return true;
    }
    static bool copyTree(const QString &from,const QString &to,bool members) {
        if (!QDir().mkdir(to)) return false;
        if (!members) return true;
        for (const auto &info:QDir(from).entryInfoList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System)) {
            if (linked(info) || (!info.isFile() && !info.isDir())) continue;
            const auto target=join(to,info.fileName());
            if (info.isDir() ? !copyTree(info.filePath(),target,true) : !QFile::copy(info.filePath(),target)) return false;
        }
        return true;
    }
    bool hiddenName(const QString &name) const {return !hidden && name.startsWith('.');}

    void request(quint32 id,quint8 op,const QJsonObject &o) {
        if (streams.count(id) || uploads.count(id)) return;
        if (streams.size()+uploads.size()>=size_t(maxRequests)) return reply(id,503);
        const auto names=namesOf(o.value("path"));
        if (!names) return reply(id,400);
        const auto p=locate(*names);
        switch (op) {
        case Stat:
            if (!p.found()) return reply(id,404);
            return reply(id,200,{{"self",self(p,*names)}});
        case List: case Read: {
            if (!p.found()) return reply(id,404);
            if (op==List || p.info.isDir()) {
                if (!p.info.isDir()) return stream(id,200,{{"self",self(p,*names)}},nullptr,"[]",2);
                auto body=listing(p.path);
                const auto length=body.size();
                return stream(id,200,{{"self",self(p,*names)}},nullptr,std::move(body),length);
            }
            const auto size=p.info.size();
            if (size>maxFile) return reply(id,403);
            qint64 start=0,length=size;
            int status=200;
            if (o.value("range").isArray()) {
                const auto range=o.value("range").toArray();
                if (range.size()!=2 || !range[0].isDouble() || !range[1].isDouble()) return reply(id,400);
                const auto a=qint64(range[0].toDouble()),b=qint64(range[1].toDouble());
                if (a<0) {
                    if (b<=0 || !size) return reply(id,416,{{"self",self(p,*names)}});
                    start=std::max<qint64>(0,size-b);
                } else {
                    if (a>=size) return reply(id,416,{{"self",self(p,*names)}});
                    start=a;
                    if (b>=0 && b<size-1) length=b-a+1;
                }
                if (b>=0 && a>=0 && b<a) return reply(id,400);
                if (a<0 || b<0 || b>=size-1) length=size-start;
                status=206;
            }
            auto file=std::make_unique<QFile>();
#ifdef Q_OS_UNIX
            // Opening a FIFO waits for a writer, and this is the window's thread.
            // Whatever was swapped in since the check, only a plain file is read.
            const int fd=::open(QFile::encodeName(p.path).constData(),O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
            struct stat opened;
            if (fd<0) return reply(id,403);
            if (::fstat(fd,&opened)!=0 || !S_ISREG(opened.st_mode) || !file->open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)) {
                ::close(fd);return reply(id,403);
            }
#else
            file->setFileName(p.path);
            if (!file->open(QIODevice::ReadOnly)) return reply(id,403);
#endif
            if (file->isSequential() || !file->seek(start)) return reply(id,403);
            return stream(id,status,{{"self",self(p,*names)},{"offset",double(start)}},std::move(file),{},length);
        }
        case Write: {
            if (!writable) return reply(id,403);
            if (names->isEmpty()) return reply(id,405);
            if (p.parentMissing) return reply(id,409);
            if (p.link || p.concealed || hiddenName(names->last())) return reply(id,403);
            // A lock on a name that does not exist yet creates an empty file.
            if (o.value("create").toBool()) {
                if (p.exists) return reply(id,200);
                QFile empty(p.path);
                if (!empty.open(QIODevice::WriteOnly|QIODevice::NewOnly)) return reply(id,409);
                empty.close();
                emit q->changed(names->join('/'));
                return reply(id,201);
            }
            if (p.exists && p.info.isDir()) return reply(id,405);
            const auto size=o.value("size").toDouble(-2);
            if (size<-1 || size!=std::floor(size)) return reply(id,400);
            if (size>double(maxFile)) return reply(id,507);
            const QStorageInfo storage(QFileInfo(p.path).absolutePath());
            if (size>0 && storage.isValid() && storage.bytesAvailable()>=0 && storage.bytesAvailable()<qint64(size)+(1<<20))
                return reply(id,507);
            auto file=std::make_unique<QSaveFile>(p.path);
            file->setDirectWriteFallback(false);
            if (!file->open(QIODevice::WriteOnly)) {
                qCWarning(lcFiles).noquote()<<"The shared drive could not create"<<QDir::toNativeSeparators(p.path)+":"<<file->errorString();
                return reply(id,403);
            }
            uploads[id]={std::move(file),names->join('/'),qint64(size),0,now(),p.exists};
            // The host sends the body once this arrives.
            return out.push(counted('K',id,0));
        }
        case Remove: {
            if (!writable || names->isEmpty()) return reply(id,403);
            if (!p.found()) return reply(id,404);
            const bool ok=p.info.isDir()?removeTree(p.path):QFile::remove(p.path);
            if (ok) emit q->changed(names->join('/'));
            else qCWarning(lcFiles).noquote()<<"The shared drive could not remove"<<QDir::toNativeSeparators(p.path)+".";
            return reply(id,ok?204:500);
        }
        case MakeDir: {
            if (!writable) return reply(id,403);
            if (names->isEmpty()) return reply(id,405);
            if (p.parentMissing) return reply(id,409);
            if (p.link || p.concealed || hiddenName(names->last())) return reply(id,403);
            if (p.exists) return reply(id,405);
            if (!QDir().mkdir(p.path)) return reply(id,500);
            emit q->changed(names->join('/'));
            return reply(id,201);
        }
        case Move: case Copy: {
            if (!writable || names->isEmpty()) return reply(id,403);
            if (!p.found()) return reply(id,404);
            const auto target=namesOf(o.value("to"));
            if (!target) return reply(id,400);
            if (target->isEmpty()) return reply(id,403);
            const auto to=locate(*target);
            if (to.parentMissing) return reply(id,409);
            if (to.link || to.concealed || hiddenName(target->last())) return reply(id,403);
            if (to.path==p.path || (p.info.isDir() && to.path.startsWith(p.path+'/'))) return reply(id,403);
            // On a system that ignores case, a new spelling is the same entry.
            const bool same=to.exists && QFileInfo(to.path)==QFileInfo(p.path);
            if (same && op==Copy) return reply(id,403);
            const bool existed=to.exists && !same;
            if (existed) {
                if (!o.value("overwrite").toBool(true)) return reply(id,412);
                if (!(to.info.isDir()?removeTree(to.path):QFile::remove(to.path))) return reply(id,500);
            }
            bool ok=false;
            if (op==Move) {
                std::error_code error;
                std::filesystem::rename(native(p.path),native(to.path),error);
                ok=!error;
            } else if (p.info.isDir()) {
                const bool members=o.value("depth").toInt(1)!=0;
                qint64 entries=0,bytes=0;
                if (members && !measure(p.path,0,entries,bytes)) return reply(id,507);
                ok=copyTree(p.path,to.path,members);
                if (!ok) removeTree(to.path);
            } else ok=QFile::copy(p.path,to.path);
            if (ok) {emit q->changed(names->join('/'));emit q->changed(target->join('/'));}
            else qCWarning(lcFiles).noquote()<<"The shared drive could not"<<(op==Move?"move":"copy")<<QDir::toNativeSeparators(p.path)
                                             <<"to"<<QDir::toNativeSeparators(to.path)+".";
            return reply(id,!ok?500:existed?204:201);
        }
        default:
            return reply(id,400);
        }
    }
    void upload(quint32 id,qint64 offset,const QByteArray &data) {
        auto it=uploads.find(id);
        if (it==uploads.end()) return;
        auto &u=it->second;
        const auto fail=[&](int status){u.file->cancelWriting();uploads.erase(it);reply(id,status);};
        if (offset!=u.received || data.isEmpty() || data.size()>piece || u.received+data.size()>maxFile ||
            (u.expected>=0 && u.received+data.size()>u.expected)) return fail(400);
        if (u.file->write(data)!=data.size()) {
            qCWarning(lcFiles).noquote()<<"The shared drive could not write"<<QDir::toNativeSeparators(u.file->fileName())+":"<<u.file->errorString();
            return fail(507);
        }
        u.received+=data.size();u.touched=now();
        out.push(counted('K',id,u.received));
    }
    void complete(quint32 id,qint64 total) {
        auto it=uploads.find(id);
        if (it==uploads.end()) return;
        auto u=std::move(it->second);
        uploads.erase(it);
        if (total!=u.received || (u.expected>=0 && total!=u.expected)) {u.file->cancelWriting();return reply(id,400);}
        if (!u.file->commit()) {
            qCWarning(lcFiles).noquote()<<"The shared drive could not save"<<QDir::toNativeSeparators(u.file->fileName())+":"<<u.file->errorString();
            return reply(id,409);
        }
        emit q->changed(u.path);
        reply(id,u.existed?204:201);
    }
};

DriveFolder::DriveFolder(const QString &root,bool writable):s(std::make_unique<State>(this,root,writable)) {}
DriveFolder::~DriveFolder()=default;
void DriveFolder::start() {
    if (s->offered || s->over) return;
    if (s->root.isEmpty()) return s->finish("The shared folder is unavailable.",true);
    s->offered=true;
    QByteArray offer("H");offer.append(protocol);offer.append(char(s->writable?1:0));offer+=s->label.toUtf8();
    s->answer.start(120000);
    s->out.push(offer);
}
void DriveFolder::stop() {
    if (s->over) return;
    s->out.clear();
    // Bypass the pacer, which is about to be emptied, so the host hears it.
    if (s->offered) emit send("Z");
    s->finish("You stopped sharing the folder.");
}
bool DriveFolder::active() const {return s->live;}
QString DriveFolder::name() const {return s->label;}
bool DriveFolder::writable() const {return s->writable;}
void DriveFolder::setHiddenFiles(bool shown) {s->hidden=shown;}
void DriveFolder::setPace(Pace pace) {s->pace=pace;s->out.setRate(pace.rate);}
void DriveFolder::setTimeout(int milliseconds) {s->timeout=std::max(100,milliseconds);}
void DriveFolder::setLongNames(std::function<QString(const QString &path)> resolve) {s->resolve=resolve?std::move(resolve):longName;}
void DriveFolder::receive(const QByteArray &m) {
    if (s->over || m.isEmpty() || m.size()>maxMessage) return;
    const char type=m[0];
    if (!s->offered) return;
    if (type=='A' && m.size()==2 && !s->live) {
        s->live=true;s->answer.stop();s->watchdog.start();
        qCInfo(lcFiles).noquote()<<"The other computer shows"<<QDir::toNativeSeparators(s->root)
                                 <<QString("as the drive \"%1\" (%2).").arg(s->label,s->writable?"writable":"read-only");
        emit accepted();return;
    }
    if (type=='N' && m.size()==1 && !s->live) return s->finish("The other computer declined the drive.");
    if (type=='Z' && m.size()==1) return s->finish("The other computer removed the drive.");
    if (!s->live || m.size()<5) return;
    if (s->out.size()>=backlog) {
        s->out.clear();
        emit send("Z");
        return s->finish("The other computer sent more requests than the drive can answer.",true);
    }
    const auto id=get32(m,1);
    if (type=='Q' && m.size()>=6) {
        const auto document=QJsonDocument::fromJson(m.mid(6));
        if (!document.isObject()) return s->reply(id,400);
        return s->request(id,quint8(m[5]),document.object());
    }
    if (type=='B' && m.size()>13) return s->upload(id,get64(m,5),m.mid(13));
    if (type=='E' && m.size()==13) return s->complete(id,get64(m,5));
    if (type=='K' && m.size()==13) {
        auto it=s->streams.find(id);
        if (it==s->streams.end()) return;
        const auto bytes=get64(m,5);
        auto &stream=it->second;
        if (bytes<stream.acked || bytes>stream.sent) {s->out.push(head('X',id));s->streams.erase(it);return;}
        stream.acked=bytes;stream.touched=s->now();
        if (stream.acked==stream.length) s->streams.erase(it);
        return s->pump();
    }
    if (type=='X' && m.size()==5) {
        s->streams.erase(id);
        auto it=s->uploads.find(id);
        if (it!=s->uploads.end()) {it->second.file->cancelWriting();s->uploads.erase(it);}
        s->pump();
    }
}

// Folders that are still busy when the app ends get a moment, as an upload that
// was not finished leaves a file that has to go.
static QList<QPointer<QThread>> &workers() {static QList<QPointer<QThread>> all;return all;}
static void awaitWorkers() {
    const QDeadlineTimer end(2000);
    for (const auto &thread:std::exchange(workers(),{})) if (thread) {thread->quit();thread->wait(end);}
}
DriveShare::DriveShare(const QString &root,bool writable,QObject *parent)
    : QObject(parent),folder(new DriveFolder(root,writable)),label(folder->name()),mayWrite(folder->writable()) {
    auto *thread=new QThread;
    thread->setObjectName("Shared folder");
    connect(folder,&DriveFolder::send,this,&DriveShare::send);
    connect(folder,&DriveFolder::changed,this,&DriveShare::changed);
    connect(folder,&DriveFolder::accepted,this,[this]{if (!over) {live=true;emit accepted();}});
    connect(folder,&DriveFolder::ended,this,&DriveShare::finish);
    folder->moveToThread(thread);
    connect(thread,&QThread::finished,folder,&QObject::deleteLater);
    connect(thread,&QThread::finished,thread,&QObject::deleteLater);
    static const bool once=[]{qAddPostRoutine(&awaitWorkers);return true;}();
    Q_UNUSED(once);
    workers().removeIf([](const QPointer<QThread> &old){return !old;});
    workers().append(thread);
    thread->start();
}
DriveShare::~DriveShare() {
    // It may be in the middle of something long. Nobody waits for that.
    folder->disconnect(this);folder->left=true;
    QMetaObject::invokeMethod(folder,[]{QThread::currentThread()->quit();});
}
void DriveShare::start() {
    if (offered || over) return;
    offered=true;
    QMetaObject::invokeMethod(folder,&DriveFolder::start);
}
void DriveShare::stop() {
    if (over) return;
    // The host hears it at once, whatever the folder is doing.
    folder->disconnect(this);folder->left=true;
    if (offered) emit send("Z");
    QMetaObject::invokeMethod(folder,&DriveFolder::stop);
    finish("You stopped sharing the folder.");
}
void DriveShare::finish(const QString &why) {
    if (std::exchange(over,true)) return;
    live=false;
    emit ended(why);
}
void DriveShare::receive(const QByteArray &m) {
    if (over || !offered || m.isEmpty() || m.size()>maxMessage) return;
    // While the disk is busy, what the host wants waits here.
    if (folder->waiting.fetch_add(1)>=backlog) {
        folder->disconnect(this);folder->left=true;
        emit send("Z");
        QMetaObject::invokeMethod(folder,&DriveFolder::stop);
        return finish("The other computer sent more requests than the drive can answer.");
    }
    QMetaObject::invokeMethod(folder,[f=folder,m]{
        --f->waiting;
        if (!f->left) f->receive(m);
    });
}
void DriveShare::setHiddenFiles(bool shown) {QMetaObject::invokeMethod(folder,[f=folder,shown]{f->setHiddenFiles(shown);});}
void DriveShare::setPace(Pace pace) {QMetaObject::invokeMethod(folder,[f=folder,pace]{f->setPace(pace);});}
void DriveShare::setTimeout(int milliseconds) {QMetaObject::invokeMethod(folder,[f=folder,milliseconds]{f->setTimeout(milliseconds);});}
void DriveShare::setLongNames(std::function<QString(const QString &path)> resolve) {
    QMetaObject::invokeMethod(folder,[f=folder,resolve=std::move(resolve)]() mutable {f->setLongNames(std::move(resolve));});
}

// ------------------------------------------------------------------ Host side

struct DriveServer::State {
    struct Lock {QString token,path,owner;bool deep=false;qint64 expires=0;};
    struct Client {
        QTcpSocket *socket=nullptr;
        QByteArray buffer;
        enum Phase {Idle,Body,Waiting,Upload,Streaming,Discard} phase=Idle;
        qint64 touched=0;
        // The request.
        QByteArray method,target;
        QHash<QByteArray,QByteArray> headers;
        QStringList path;
        bool http10=false,keep=true,close=false,expect=false,slash=false;
        // Its body.
        bool chunked=false,bodyDone=true;
        qint64 left=0,total=0;
        int chunk=0;
        QByteArray small;
        // Its answer from the viewer.
        quint32 id=0;
        quint8 op=0;
        qint64 sent=0,acked=0,length=0,received=0;
        bool ready=false,ended=false,headSent=false,collect=false,pendingAck=false;
        QJsonObject self;
        QByteArray listing;
        int mode=0;
        QList<QPair<QString,QString>> props;
        QStringList to;
        Lock lock;
        void begin() {
            method.clear();target.clear();headers.clear();path.clear();small.clear();listing.clear();
            props.clear();to.clear();self={};lock={};
            http10=close=expect=slash=chunked=ready=ended=headSent=collect=pendingAck=false;
            keep=bodyDone=true;left=total=sent=acked=length=received=0;chunk=mode=0;id=0;op=0;
        }
    };
    DriveServer *q;
    QString label;
    bool writable=false,valid=false,live=false,over=false;
    bool wrongSignIn=false; // Logged once per drive.
    QTcpServer server;
    QString prefix,user,password;
    QByteArray key; // user:password, empty when no sign-in is asked.
    quint16 port=0;
    int timeout=30000;
    Pacer out;
    Pace pace;
    quint32 next=0;
    std::vector<Lock> locks;
    std::map<QTcpSocket *,std::unique_ptr<Client>> clients;
    std::map<quint32,Client *> waiting;
    QTimer watchdog;
    QElapsedTimer clock;

    explicit State(DriveServer *owner) : q(owner),out([owner](QByteArray b){emit owner->send(std::move(b));}) {
        clock.start();
        out.room=[this]{for (auto &[socket,c]:clients) if (c->phase==Client::Upload) pumpUpload(*c);};
        watchdog.setInterval(1000);
        QObject::connect(&watchdog,&QTimer::timeout,[this]{expire();});
        QObject::connect(&server,&QTcpServer::newConnection,[this]{incoming();});
    }
    qint64 now() const {return clock.elapsed();}
    QString base() const {return "/"+prefix;}

    void finish(const QString &why) {
        if (over) return;
        if (live) qCInfo(lcFiles).noquote()<<QString("Stopped serving the shared drive \"%1\": %2").arg(label,why);
        over=true;live=false;
        out.clear();watchdog.stop();server.close();
        waiting.clear();locks.clear();
        for (auto &[socket,c]:clients) {socket->disconnect();socket->abort();socket->deleteLater();}
        clients.clear();
        emit q->ended(why);
    }
    void incoming() {
        while (auto *socket=server.nextPendingConnection()) {
            if (!socket->peerAddress().isLoopback() || clients.size()>=size_t(maxClients) || !live) {
                socket->abort();socket->deleteLater();continue;
            }
            socket->setReadBufferSize(256*1024);
            auto client=std::make_unique<Client>();
            client->socket=socket;client->touched=now();
            clients[socket]=std::move(client);
            QObject::connect(socket,&QTcpSocket::readyRead,&server,[this,socket]{if (auto *c=find(socket)) readable(*c);});
            QObject::connect(socket,&QTcpSocket::bytesWritten,&server,[this,socket]{if (auto *c=find(socket)) written(*c);});
            // Queued, since disconnecting can report this from inside a handler.
            QObject::connect(socket,&QTcpSocket::disconnected,&server,[this,socket]{drop(socket);},Qt::QueuedConnection);
        }
    }
    Client *find(QTcpSocket *socket) {
        auto it=clients.find(socket);
        return it==clients.end()?nullptr:it->second.get();
    }
    void drop(QTcpSocket *socket) {
        auto it=clients.find(socket);
        if (it==clients.end()) return;
        auto &c=*it->second;
        if (c.id) {waiting.erase(c.id);out.push(head('X',c.id));}
        socket->deleteLater();
        clients.erase(it);
    }
    void expire() {
        const auto t=now();
        std::erase_if(locks,[t](const Lock &l){return l.expires<=t;});
        std::vector<QTcpSocket *> stale;
        for (auto &[socket,c]:clients) {
            const bool remote=c->phase==Client::Waiting || c->phase==Client::Upload || c->phase==Client::Streaming;
            if (remote && t-c->touched>timeout) {
                if (!c->headSent) abandon(*c,504);
                else {abandon(*c,0);stale.push_back(socket);}
            } else if (!remote && t-c->touched>idleClient) stale.push_back(socket);
        }
        for (auto *socket:stale) socket->abort();
    }

    // HTTP --------------------------------------------------------------
    void readable(Client &c) {
        switch (c.phase) {
        case Client::Idle: {
            const auto room=maxHeader+4-c.buffer.size();
            if (room>0) c.buffer+=c.socket->read(room);
            return parse(c);
        }
        case Client::Body: return readSmall(c);
        case Client::Upload: return pumpUpload(c);
        case Client::Discard: return discard(c);
        default: return;
        }
    }
    void written(Client &c) {
        if (c.pendingAck && c.socket->bytesToWrite()<highWater/2) {
            c.pendingAck=false;
            out.push(counted('K',c.id,c.received));
        }
    }
    void parse(Client &c) {
        if (c.phase!=Client::Idle) return;
        const auto end=c.buffer.indexOf("\r\n\r\n");
        if (end<0) {
            if (c.buffer.size()>maxHeader) fail(c,431,true);
            return;
        }
        c.begin();c.touched=now();
        // Every line keeps its CR, and the split leaves one empty piece at the end.
        const auto lines=c.buffer.left(end+2).split('\n');
        c.buffer.remove(0,end+4);
        const auto request=lines.front().trimmed().split(' ');
        if (request.size()!=3 || !(request[2]=="HTTP/1.1" || request[2]=="HTTP/1.0")) return fail(c,400,true);
        c.method=request[0];c.target=request[1];c.http10=request[2]=="HTTP/1.0";
        for (qsizetype i=1;i+1<lines.size();++i) {
            auto line=lines[i];
            if (!line.endsWith('\r')) return fail(c,400,true);
            line.chop(1);
            const auto colon=line.indexOf(':');
            if (line.isEmpty() || line[0]==' ' || line[0]=='\t' || colon<=0) return fail(c,400,true);
            const auto name=line.left(colon).trimmed().toLower();
            const auto value=line.mid(colon+1).trimmed();
            if (c.headers.size()>=100) return fail(c,431,true);
            c.headers[name]=c.headers.contains(name)?c.headers[name]+", "+value:value;
        }
        const auto connection=c.headers.value("connection").toLower();
        c.keep=c.http10?connection.contains("keep-alive"):!connection.contains("close");
        // Answer only names of this computer, so a web page cannot use the
        // server under another host name.
        const auto host=c.headers.value("host").toLower();
        if ((!c.http10 && host.isEmpty()) || (!host.isEmpty() && host!="127.0.0.1:"+QByteArray::number(port) &&
                                              host!="localhost:"+QByteArray::number(port))) return fail(c,400,true);
        // The address shows in the mount table, which every user of a Mac can
        // read, so it is no key. Every request signs in, even OPTIONS.
        if (!signedIn(c.headers.value("authorization"))) {
            // Clients first ask without a sign-in to learn that one is needed. Only a wrong one counts.
            if (c.headers.contains("authorization") && !std::exchange(wrongSignIn,true))
                qCWarning(lcFiles).noquote()<<"Refused a"<<QString::fromLatin1(c.method)<<"request to the shared drive"
                                           <<QString("\"%1\" with a wrong sign-in. Later refusals are not logged.").arg(label);
            return respond(c,401,{{"WWW-Authenticate","Basic realm=\"FluxDesk drive\", charset=\"UTF-8\""}},{},true);
        }
        const auto encoding=c.headers.value("transfer-encoding").toLower();
        if (!encoding.isEmpty()) {
            if (encoding!="chunked") return fail(c,501,true);
            if (c.headers.contains("content-length")) return fail(c,400,true);
            c.chunked=true;c.bodyDone=false;
        } else if (c.headers.contains("content-length")) {
            bool ok=false;
            c.left=c.headers.value("content-length").toLongLong(&ok);
            if (!ok || c.left<0) return fail(c,400,true);
            c.bodyDone=!c.left;
        }
        c.expect=c.headers.value("expect").toLower()=="100-continue";
        // Some clients ask about the server itself before they open the drive.
        if (c.method=="OPTIONS") {
            if (!c.bodyDone) return fail(c,413,true);
            return respond(c,200,{{"DAV","1, 2"},{"MS-Author-Via","DAV"},{"Allow",allowed()}});
        }
        if (const int problem=pathOf(c.target,c.path,c.slash)) return fail(c,problem,!c.bodyDone);
        if (c.method=="PUT") return beginPut(c);
        if (!c.bodyDone) {
            if (!c.chunked && c.left>maxSmallBody) return fail(c,413,true);
            c.phase=Client::Body;
            return readSmall(c);
        }
        dispatch(c);
    }
    bool signedIn(const QByteArray &header) const {
        if (key.isEmpty()) return true;
        const auto space=header.indexOf(' ');
        if (space<0 || header.left(space).toLower()!="basic") return false;
        const auto decoded=QByteArray::fromBase64Encoding(header.mid(space+1).trimmed(),QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded) return false;
        // Compare every byte, so the time of a refusal tells nothing.
        const auto &given=decoded.decoded;
        quint8 differ=given.size()!=key.size();
        for (qsizetype i=0;i<key.size();++i) differ|=quint8(key[i]^(i<given.size()?given[i]:0));
        return !differ;
    }
    static QByteArray allowed() {return "OPTIONS, PROPFIND, PROPPATCH, GET, HEAD, PUT, DELETE, MKCOL, COPY, MOVE, LOCK, UNLOCK";}
    // The names in a request target, or an HTTP status when it is unusable.
    int pathOf(QByteArray target,QStringList &names,bool &slash) const {
        names.clear();slash=false;
        if (target.startsWith("http://")) {
            const auto path=target.indexOf('/',7);
            const auto authority=target.mid(7,path<0?-1:path-7).toLower();
            if (authority!="127.0.0.1:"+QByteArray::number(port) && authority!="localhost:"+QByteArray::number(port)) return 502;
            target=path<0?QByteArray("/"):target.mid(path);
        }
        if (const auto query=target.indexOf('?');query>=0) target.truncate(query);
        const auto root=base().toLatin1();
        if (target!=root && !target.startsWith(root+'/')) return 404;
        auto rest=target.mid(root.size());
        slash=rest.endsWith('/');
        if (rest.startsWith('/')) rest.remove(0,1);
        if (rest.endsWith('/')) rest.chop(1);
        if (rest.isEmpty()) return 0;
        const auto parts=rest.split('/');
        if (parts.size()>maxDepth) return 400;
        for (const auto &raw:parts) {
            // Decode each name on its own, so an encoded slash never splits one.
            const auto bytes=QByteArray::fromPercentEncoding(raw);
            const auto name=QString::fromUtf8(bytes);
            if (raw.isEmpty() || name.toUtf8()!=bytes || !validName(name)) return 400;
            names.append(name);
        }
        // Two paths of a move must fit in one message to the viewer.
        return names.join('/').size()>4096?414:0;
    }
    // Moves up to `most` bytes of the request body into `into`. False when
    // the body is malformed. Reads from the socket only as far as needed.
    bool takeBody(Client &c,qint64 most,QByteArray &into) {
        const auto fill=[&](qint64 want){
            if (c.buffer.size()<want) c.buffer+=c.socket->read(want-c.buffer.size());
            return c.buffer.size()>=want;
        };
        while (!c.bodyDone && into.size()<most) {
            if (!c.chunked || c.chunk==1) {
                if (!c.left) {
                    if (c.chunked) {c.chunk=2;continue;}
                    c.bodyDone=true;break;
                }
                if (c.buffer.isEmpty() && !fill(std::min<qint64>(c.left,most-into.size()))) {
                    if (c.buffer.isEmpty()) break;
                }
                const auto n=std::min<qint64>({c.left,most-into.size(),qint64(c.buffer.size())});
                into+=c.buffer.left(n);c.buffer.remove(0,n);c.left-=n;c.total+=n;
                if (c.total>maxFile) return false;
                continue;
            }
            if (c.chunk==0 || c.chunk==3) {
                auto eol=c.buffer.indexOf("\r\n");
                while (eol<0 && c.buffer.size()<1024) {
                    const auto more=c.socket->read(1);
                    if (more.isEmpty()) break;
                    c.buffer+=more;eol=c.buffer.indexOf("\r\n");
                }
                if (eol<0) {
                    if (c.buffer.size()>=1024) return false;
                    break;
                }
                const auto line=c.buffer.left(eol);c.buffer.remove(0,eol+2);
                if (c.chunk==3) {
                    // Trailer fields end with an empty line. Ignore them.
                    if (line.isEmpty()) c.bodyDone=true;
                    continue;
                }
                bool ok=false;
                const auto size=line.split(';').front().trimmed().toLongLong(&ok,16);
                if (!ok || size<0 || size>maxFile) return false;
                if (size) {c.left=size;c.chunk=1;} else c.chunk=3;
                continue;
            }
            // The line break after a chunk.
            if (!fill(2)) break;
            if (!c.buffer.startsWith("\r\n")) return false;
            c.buffer.remove(0,2);c.chunk=0;
        }
        return true;
    }
    void readSmall(Client &c) {
        QByteArray part;
        if (!takeBody(c,maxSmallBody+1-c.small.size(),part)) return fail(c,400,true);
        c.small+=part;
        if (c.small.size()>maxSmallBody) return fail(c,413,true);
        if (!c.bodyDone) return;
        c.phase=Client::Idle;
        dispatch(c);
    }
    void discard(Client &c) {
        for (;;) {
            QByteArray part;
            if (!takeBody(c,piece,part)) return fail(c,400,true);
            if (part.isEmpty()) break;
        }
        if (c.bodyDone) respond(c,201);
    }
    void writeHead(Client &c,int status,const QList<QPair<QByteArray,QByteArray>> &headers,qint64 length) {
        c.close=c.close || !c.keep;
        QByteArray h="HTTP/1.1 "+QByteArray::number(status)+' '+reason(status)+"\r\n";
        for (const auto &[name,value]:headers) h+=name+": "+value+"\r\n";
        if (length>=0) h+="Content-Length: "+QByteArray::number(length)+"\r\n";
        if (c.close) h+="Connection: close\r\n";
        c.socket->write(h+"\r\n");
        c.headSent=true;
    }
    void respond(Client &c,int status,const QList<QPair<QByteArray,QByteArray>> &headers={},const QByteArray &body={},bool close=false) {
        c.close=c.close || close;
        writeHead(c,status,headers,status==204?-1:body.size());
        if (c.method!="HEAD" && status!=204) c.socket->write(body);
        done(c);
    }
    void fail(Client &c,int status,bool close) {
        if (c.id) {waiting.erase(c.id);out.push(head('X',c.id));c.id=0;}
        respond(c,status,{},{},close);
    }
    // The viewer did not answer properly. Zero aborts without a response.
    void abandon(Client &c,int status) {
        if (c.id) {waiting.erase(c.id);out.push(head('X',c.id));c.id=0;}
        if (status && !c.headSent) return respond(c,status,{},{},true);
        c.close=true;
        c.phase=Client::Idle;
        c.socket->abort();
    }
    void done(Client &c) {
        if (c.id) waiting.erase(c.id);
        c.id=0;c.phase=Client::Idle;c.touched=now();
        if (c.close) {c.socket->disconnectFromHost();return;}
        if (!c.buffer.isEmpty() || c.socket->bytesAvailable())
            QTimer::singleShot(0,&server,[this,socket=c.socket]{if (auto *client=find(socket)) readable(*client);});
    }
    static QByteArray reason(int status) {
        static const std::map<int,QByteArray> phrases{
            {100,"Continue"},{200,"OK"},{201,"Created"},{204,"No Content"},{206,"Partial Content"},{207,"Multi-Status"},
            {400,"Bad Request"},{401,"Unauthorized"},{403,"Forbidden"},{404,"Not Found"},{405,"Method Not Allowed"},{409,"Conflict"},
            {412,"Precondition Failed"},{413,"Content Too Large"},{414,"URI Too Long"},{415,"Unsupported Media Type"},
            {416,"Range Not Satisfiable"},{423,"Locked"},{431,"Request Header Fields Too Large"},
            {500,"Internal Server Error"},{501,"Not Implemented"},{502,"Bad Gateway"},{503,"Service Unavailable"},
            {504,"Gateway Timeout"},{507,"Insufficient Storage"}};
        const auto it=phrases.find(status);
        return it==phrases.end()?QByteArray("Status"):it->second;
    }

    // Locks --------------------------------------------------------------
    static bool covers(const Lock &l,const QString &path,bool below) {
        if (l.path==path) return true;
        if (l.deep && (l.path.isEmpty() || path.startsWith(l.path+'/'))) return true;
        return below && (path.isEmpty() || l.path.startsWith(path+'/'));
    }
    // A lock in the way of a change unless the request names its token.
    bool blocked(const QString &path,bool below,const QByteArray &condition) {
        const auto t=now();
        std::erase_if(locks,[t](const Lock &l){return l.expires<=t;});
        return std::any_of(locks.begin(),locks.end(),[&](const Lock &l){
            return covers(l,path,below) && !condition.contains(l.token.toLatin1());
        });
    }
    const Lock *lockOn(const QString &path) const {
        const auto t=now();
        for (const auto &l:locks) if (l.expires>t && covers(l,path,false)) return &l;
        return nullptr;
    }
    void unlockBelow(const QString &path) {
        std::erase_if(locks,[&](const Lock &l){return path.isEmpty() || l.path==path || l.path.startsWith(path+'/');});
    }
    static qint64 seconds(const QByteArray &header) {
        for (const auto &part:header.split(',')) {
            const auto value=part.trimmed();
            if (value.startsWith("Second-")) {
                bool ok=false;
                const auto n=value.mid(7).toLongLong(&ok);
                if (ok && n>0) return std::min<qint64>(n,3600);
            }
            if (value=="Infinite") return 3600;
        }
        return 600;
    }

    // XML ---------------------------------------------------------------
    QString href(const QStringList &names,bool folder) const {
        QString path=base()+'/';
        for (const auto &name:names) path+=QString::fromLatin1(QUrl::toPercentEncoding(name))+'/';
        if (!folder && !names.isEmpty()) path.chop(1);
        return path;
    }
    static QString httpDate(double ms) {
        return QLocale::c().toString(QDateTime::fromMSecsSinceEpoch(qint64(ms),QTimeZone::UTC),"ddd, dd MMM yyyy HH:mm:ss 'GMT'");
    }
    static QString isoDate(double ms) {return QDateTime::fromMSecsSinceEpoch(qint64(ms),QTimeZone::UTC).toString(Qt::ISODate);}
    static QString etag(const QJsonObject &e) {
        return QString("\"%1-%2\"").arg(qint64(e["s"].toDouble()),0,16).arg(qint64(e["m"].toDouble()),0,16);
    }
    static QString mime(const QString &name) {
        static const QMimeDatabase types;
        return types.mimeTypeForFile(name,QMimeDatabase::MatchExtension).name();
    }
    static bool usable(const QJsonObject &e,bool root) {
        const auto size=e["s"].toDouble(-1);
        return e["n"].isString() && (root || validName(e["n"].toString())) && e["d"].isBool() &&
               size>=0 && size<=double(maxFile) && e["m"].isDouble();
    }
    void writeLock(QXmlStreamWriter &w,const Lock &l) const {
        w.writeStartElement("DAV:","activelock");
        w.writeStartElement("DAV:","locktype");w.writeEmptyElement("DAV:","write");w.writeEndElement();
        w.writeStartElement("DAV:","lockscope");w.writeEmptyElement("DAV:","exclusive");w.writeEndElement();
        w.writeTextElement("DAV:","depth",l.deep?"infinity":"0");
        if (!l.owner.isEmpty()) {w.writeStartElement("DAV:","owner");w.writeTextElement("DAV:","href",l.owner);w.writeEndElement();}
        w.writeTextElement("DAV:","timeout","Second-"+QString::number(std::max<qint64>(0,(l.expires-now())/1000)));
        w.writeStartElement("DAV:","locktoken");w.writeTextElement("DAV:","href",l.token);w.writeEndElement();
        w.writeStartElement("DAV:","lockroot");
        w.writeTextElement("DAV:","href",href(l.path.isEmpty()?QStringList{}:l.path.split('/'),l.path.isEmpty()));
        w.writeEndElement();
        w.writeEndElement();
    }
    QByteArray lockBody(const Lock &l) const {
        QByteArray xml;
        QXmlStreamWriter w(&xml);
        w.writeStartDocument();w.writeNamespace("DAV:","D");
        w.writeStartElement("DAV:","prop");w.writeStartElement("DAV:","lockdiscovery");
        writeLock(w,l);
        w.writeEndElement();w.writeEndElement();w.writeEndDocument();
        return xml;
    }
    // One <response> of a PROPFIND. Asked-for properties this server does
    // not know come back with 404, as WebDAV requires.
    void writeEntry(QXmlStreamWriter &w,const QStringList &names,const QJsonObject &e,int mode,
                    const QList<QPair<QString,QString>> &asked) const {
        const bool folder=e["d"].toBool();
        const auto key=names.join('/');
        w.writeStartElement("DAV:","response");
        w.writeTextElement("DAV:","href",href(names,folder));
        using Writer=std::function<void()>;
        std::vector<std::pair<QString,Writer>> known{
            {"displayname",[&]{w.writeTextElement("DAV:","displayname",e["n"].toString());}},
            {"getlastmodified",[&]{w.writeTextElement("DAV:","getlastmodified",httpDate(e["m"].toDouble()));}},
            {"creationdate",[&]{w.writeTextElement("DAV:","creationdate",isoDate(e["c"].toDouble(e["m"].toDouble())));}},
            {"resourcetype",[&]{
                if (!folder) return w.writeEmptyElement("DAV:","resourcetype");
                w.writeStartElement("DAV:","resourcetype");w.writeEmptyElement("DAV:","collection");w.writeEndElement();
            }},
            {"supportedlock",[&]{
                w.writeStartElement("DAV:","supportedlock");w.writeStartElement("DAV:","lockentry");
                w.writeStartElement("DAV:","lockscope");w.writeEmptyElement("DAV:","exclusive");w.writeEndElement();
                w.writeStartElement("DAV:","locktype");w.writeEmptyElement("DAV:","write");w.writeEndElement();
                w.writeEndElement();w.writeEndElement();
            }},
            {"lockdiscovery",[&]{
                const auto *lock=lockOn(key);
                if (!lock) return w.writeEmptyElement("DAV:","lockdiscovery");
                w.writeStartElement("DAV:","lockdiscovery");writeLock(w,*lock);w.writeEndElement();
            }}};
        if (!folder) {
            known.push_back({"getcontentlength",[&]{w.writeTextElement("DAV:","getcontentlength",QString::number(qint64(e["s"].toDouble())));}});
            known.push_back({"getetag",[&]{w.writeTextElement("DAV:","getetag",etag(e));}});
            known.push_back({"getcontenttype",[&]{w.writeTextElement("DAV:","getcontenttype",mime(e["n"].toString()));}});
        }
        if (e["qa"].isDouble()) {
            // Not part of allprop, as RFC 4331 asks.
            if (mode==2) {
                known.push_back({"quota-available-bytes",[&]{w.writeTextElement("DAV:","quota-available-bytes",QString::number(qint64(e["qa"].toDouble())));}});
                known.push_back({"quota-used-bytes",[&]{w.writeTextElement("DAV:","quota-used-bytes",QString::number(qint64(e["qu"].toDouble())));}});
            }
        }
        QList<QPair<QString,QString>> missing;
        w.writeStartElement("DAV:","propstat");w.writeStartElement("DAV:","prop");
        if (mode==2) {
            for (const auto &[space,name]:asked) {
                const auto it=std::find_if(known.begin(),known.end(),[&](const auto &k){return space=="DAV:" && k.first==name;});
                if (it==known.end()) missing.append({space,name});
                else it->second();
            }
        } else for (const auto &[name,write]:known) {
            if (mode==1) w.writeEmptyElement("DAV:",name);else write();
        }
        w.writeEndElement();
        w.writeTextElement("DAV:","status","HTTP/1.1 200 OK");
        w.writeEndElement();
        if (!missing.isEmpty()) {
            w.writeStartElement("DAV:","propstat");w.writeStartElement("DAV:","prop");
            for (const auto &[space,name]:missing) w.writeEmptyElement(space,name);
            w.writeEndElement();
            w.writeTextElement("DAV:","status","HTTP/1.1 404 Not Found");
            w.writeEndElement();
        }
        w.writeEndElement();
    }
    static bool readPropfind(const QByteArray &body,int &mode,QList<QPair<QString,QString>> &props) {
        mode=0;props.clear();
        if (body.trimmed().isEmpty()) return true;
        QXmlStreamReader x(body);
        int level=0;
        bool inProp=false;
        while (!x.atEnd()) {
            x.readNext();
            if (x.isDTD() || x.isEntityReference()) return false;
            if (x.isStartElement()) {
                ++level;
                if (level==2 && x.namespaceUri()==u"DAV:") {
                    if (x.name()==u"propname") mode=1;
                    else if (x.name()==u"prop") {mode=2;inProp=true;}
                } else if (level==3 && inProp && props.size()<64)
                    props.append({x.namespaceUri().toString(),x.name().toString()});
            } else if (x.isEndElement()) {
                if (level==2) inProp=false;
                --level;
            }
        }
        return !x.hasError();
    }
    static bool readNames(const QByteArray &body,QList<QPair<QString,QString>> &props) {
        QXmlStreamReader x(body);
        int level=0;
        while (!x.atEnd()) {
            x.readNext();
            if (x.isDTD() || x.isEntityReference()) return false;
            if (x.isStartElement()) {
                if (++level==4 && props.size()<64) props.append({x.namespaceUri().toString(),x.name().toString()});
            } else if (x.isEndElement()) --level;
        }
        return !x.hasError();
    }
    static bool readLock(const QByteArray &body,bool &shared,QString &owner) {
        QXmlStreamReader x(body);
        bool inOwner=false;
        while (!x.atEnd()) {
            x.readNext();
            if (x.isDTD() || x.isEntityReference()) return false;
            if (x.isStartElement()) {
                if (x.name()==u"shared") shared=true;
                if (x.name()==u"owner") inOwner=true;
            } else if (x.isEndElement() && x.name()==u"owner") inOwner=false;
            else if (x.isCharacters() && inOwner && owner.size()<256) owner+=x.text().toString().trimmed();
        }
        owner=owner.left(256);
        return !x.hasError();
    }

    // Methods ------------------------------------------------------------
    void ask(Client &c,quint8 op,QJsonObject o={}) {
        if (waiting.size()>=size_t(maxRequests)) return fail(c,503,!c.bodyDone);
        c.id=++next;
        if (!c.id) c.id=++next;
        c.op=op;c.phase=Client::Waiting;c.touched=now();
        waiting[c.id]=&c;
        if (!o.contains("path")) o["path"]=c.path.join('/');
        auto m=head('Q',c.id);m.append(char(op));m+=QJsonDocument(o).toJson(QJsonDocument::Compact);
        if (m.size()>maxMessage) {waiting.erase(c.id);c.id=0;return respond(c,414,{},{},!c.bodyDone);}
        out.push(m);
    }
    void dispatch(Client &c) {
        const auto &m=c.method;
        const auto key=c.path.join('/');
        const bool waste=!c.path.isEmpty() && junk(c.path.last());
        const auto condition=c.headers.value("if");
        if (m=="PROPFIND") {
            const auto depth=c.headers.value("depth","1").toLower();
            if (depth!="0" && depth!="1") return respond(c,403,{{"Content-Type","application/xml; charset=utf-8"}},
                "<?xml version=\"1.0\" encoding=\"utf-8\"?><D:error xmlns:D=\"DAV:\"><D:propfind-finite-depth/></D:error>");
            if (!readPropfind(c.small,c.mode,c.props)) return respond(c,400);
            if (waste) return respond(c,404);
            return ask(c,depth=="1"?List:Stat);
        }
        if (m=="GET" || m=="HEAD") {
            if (waste) return respond(c,404);
            if (m=="HEAD") return ask(c,Stat);
            QJsonObject o;
            if (const auto spec=c.headers.value("range");!spec.isEmpty())
                if (const auto range=parseRange(spec)) o["range"]=QJsonArray{double(range->first),double(range->second)};
            return ask(c,Read,o);
        }
        if (m=="DELETE") {
            if (!writable || c.path.isEmpty()) return respond(c,403);
            if (waste) return respond(c,204);
            if (blocked(key,true,condition)) return respond(c,423);
            return ask(c,Remove);
        }
        if (m=="MKCOL") {
            if (!writable) return respond(c,403);
            if (!c.small.isEmpty()) return respond(c,415);
            if (c.path.isEmpty()) return respond(c,405);
            if (waste) return respond(c,403);
            if (blocked(key,false,condition)) return respond(c,423);
            return ask(c,MakeDir);
        }
        if (m=="MOVE" || m=="COPY") {
            if (!writable || c.path.isEmpty()) return respond(c,403);
            bool slash=false;
            const auto destination=c.headers.value("destination");
            if (destination.isEmpty()) return respond(c,400);
            if (const int problem=pathOf(destination,c.to,slash)) return respond(c,problem==404?502:problem);
            if (c.to.isEmpty()) return respond(c,403);
            const bool overwrite=c.headers.value("overwrite","T").trimmed().toUpper()!="F";
            const auto depth=c.headers.value("depth","infinity").toLower();
            if (m=="MOVE" && depth!="infinity") return respond(c,400);
            if (waste) return respond(c,junk(c.to.last())?201:404);
            if (junk(c.to.last())) return respond(c,403);
            const auto target=c.to.join('/');
            if ((m=="MOVE" && blocked(key,true,condition)) || blocked(target,true,condition)) return respond(c,423);
            return ask(c,m=="MOVE"?Move:Copy,{{"to",target},{"overwrite",overwrite},{"depth",depth=="0"?0:1}});
        }
        if (m=="LOCK") {
            if (!writable) return respond(c,403);
            const auto t=now();
            if (c.small.trimmed().isEmpty()) {
                // Refresh a lock this client holds.
                for (auto &l:locks) if (l.expires>t && covers(l,key,false) && condition.contains(l.token.toLatin1())) {
                    l.expires=t+seconds(c.headers.value("timeout"))*1000;
                    return respond(c,200,{{"Content-Type","application/xml; charset=utf-8"}},lockBody(l));
                }
                return respond(c,412);
            }
            bool shared=false;
            QString owner;
            if (!readLock(c.small,shared,owner)) return respond(c,400);
            if (shared) return respond(c,412);
            const bool deep=c.headers.value("depth","infinity").toLower()!="0";
            if (blocked(key,deep,{})) return respond(c,423);
            if (locks.size()>=size_t(maxLocks)) return respond(c,503);
            c.lock={"opaquelocktoken:"+QUuid::createUuid().toString(QUuid::WithoutBraces),key,owner,deep,
                    t+seconds(c.headers.value("timeout"))*1000};
            if (waste) return grant(c,201);
            return ask(c,Write,{{"create",true},{"size",0}});
        }
        if (m=="UNLOCK") {
            auto token=c.headers.value("lock-token").trimmed();
            if (token.startsWith('<') && token.endsWith('>')) token=token.mid(1,token.size()-2);
            const auto t=now();
            const auto it=std::find_if(locks.begin(),locks.end(),[&](const Lock &l){
                return l.expires>t && l.token.toLatin1()==token && covers(l,key,false);
            });
            if (it==locks.end()) return respond(c,409);
            locks.erase(it);
            return respond(c,204);
        }
        if (m=="PROPPATCH") {
            if (!readNames(c.small,c.props)) return respond(c,400);
            if (!writable) return respond(c,403);
            if (blocked(key,false,condition)) return respond(c,423);
            if (waste) return proppatched(c);
            return ask(c,Stat);
        }
        respond(c,405,{{"Allow",allowed()}});
    }
    static std::optional<std::pair<qint64,qint64>> parseRange(const QByteArray &value) {
        if (!value.startsWith("bytes=")) return std::nullopt;
        const auto spec=value.mid(6).trimmed();
        const auto dash=spec.indexOf('-');
        if (spec.contains(',') || dash<0) return std::nullopt;
        bool ok=true;
        const auto a=spec.left(dash).trimmed(),b=spec.mid(dash+1).trimmed();
        if (a.isEmpty()) {
            const auto n=b.toLongLong(&ok);
            if (!ok || n<=0) return std::nullopt;
            return std::pair<qint64,qint64>{-1,n};
        }
        const auto start=a.toLongLong(&ok);
        if (!ok || start<0) return std::nullopt;
        if (b.isEmpty()) return std::pair<qint64,qint64>{start,-1};
        const auto end=b.toLongLong(&ok);
        if (!ok || end<start) return std::nullopt;
        return std::pair<qint64,qint64>{start,end};
    }
    void beginPut(Client &c) {
        if (!writable) return fail(c,403,!c.bodyDone);
        if (c.path.isEmpty() || c.slash) return fail(c,405,!c.bodyDone);
        if (!c.chunked && c.left>maxFile) return fail(c,507,true);
        if (junk(c.path.last())) {c.phase=Client::Discard;return discard(c);}
        if (blocked(c.path.join('/'),false,c.headers.value("if"))) return fail(c,423,!c.bodyDone);
        ask(c,Write,{{"size",c.chunked?-1.0:double(c.left)}});
    }
    int uploading() const {
        int flying=0;
        for (const auto &[socket,c]:clients) if (c->phase==Client::Upload) flying+=int((c->sent-c->acked+piece-1)/piece);
        return flying;
    }
    void pumpUpload(Client &c) {
        if (c.phase!=Client::Upload || !c.ready) return;
        // Only with room for a whole piece, as programs also hand over smaller ones.
        while (!c.bodyDone && c.sent-c.acked+piece<=qint64(pace.window)*piece && uploading()<pace.inFlight && out.size()<32) {
            QByteArray data;
            if (!takeBody(c,piece,data)) return abandon(c,400);
            if (data.isEmpty()) break;
            auto m=head('B',c.id);put64(m,quint64(c.sent));m+=data;
            out.push(m);c.sent+=data.size();c.touched=now();
        }
        if (c.bodyDone && !c.ended) {c.ended=true;out.push(counted('E',c.id,c.sent));}
    }
    void grant(Client &c,int status) {
        locks.push_back(c.lock);
        respond(c,status,{{"Lock-Token","<"+c.lock.token.toLatin1()+">"},{"Content-Type","application/xml; charset=utf-8"}},
                lockBody(c.lock));
    }
    void proppatched(Client &c) {
        QByteArray xml;
        QXmlStreamWriter w(&xml);
        w.writeStartDocument();w.writeNamespace("DAV:","D");w.writeStartElement("DAV:","multistatus");
        w.writeStartElement("DAV:","response");
        w.writeTextElement("DAV:","href",href(c.path,c.slash));
        w.writeStartElement("DAV:","propstat");w.writeStartElement("DAV:","prop");
        for (const auto &[space,name]:c.props) w.writeEmptyElement(space,name);
        w.writeEndElement();w.writeTextElement("DAV:","status","HTTP/1.1 200 OK");w.writeEndElement();
        w.writeEndElement();w.writeEndElement();w.writeEndDocument();
        respond(c,207,{{"Content-Type","application/xml; charset=utf-8"}},xml);
    }
    void propfound(Client &c) {
        QByteArray xml;
        QXmlStreamWriter w(&xml);
        w.writeStartDocument();w.writeNamespace("DAV:","D");w.writeStartElement("DAV:","multistatus");
        writeEntry(w,c.path,c.self,c.mode,c.props);
        if (c.op==List && c.self["d"].toBool()) {
            const auto items=QJsonDocument::fromJson(c.listing).array();
            int count=0;
            for (const auto &item:items) {
                const auto e=item.toObject();
                if (!usable(e,false) || ++count>maxEntries) continue;
                writeEntry(w,c.path+QStringList{e["n"].toString()},e,c.mode,c.props);
            }
        }
        w.writeEndElement();w.writeEndDocument();
        respond(c,207,{{"Content-Type","application/xml; charset=utf-8"}},xml);
    }
    void index(Client &c) {
        QString html="<!doctype html><meta charset=utf-8><title>"+c.self["n"].toString().toHtmlEscaped()+"</title><ul>";
        for (const auto &item:QJsonDocument::fromJson(c.listing).array()) {
            const auto e=item.toObject();
            if (!usable(e,false)) continue;
            const auto folder=e["d"].toBool();
            html+="<li><a href=\""+href(c.path+QStringList{e["n"].toString()},folder).toHtmlEscaped()+"\">"+
                  e["n"].toString().toHtmlEscaped()+(folder?"/":"")+"</a>";
        }
        respond(c,200,{{"Content-Type","text/html; charset=utf-8"}},(html+"</ul>").toUtf8());
    }
    QList<QPair<QByteArray,QByteArray>> fileHeaders(const QJsonObject &e) const {
        return {{"Content-Type",mime(e["n"].toString()).toLatin1()},{"ETag",etag(e).toLatin1()},
                {"Last-Modified",httpDate(e["m"].toDouble()).toLatin1()},{"Accept-Ranges","bytes"}};
    }

    // Messages from the viewer ------------------------------------------
    void response(quint32 id,int status,const QJsonObject &info) {
        const auto it=waiting.find(id);
        if (it==waiting.end()) return;
        auto &c=*it->second;
        c.touched=now();
        const auto &m=c.method;
        if (m=="PUT") {
            // An error can come before or during the body. The viewer has
            // then dropped the upload, so stop reading the client's body.
            if (status>=300) return respond(c,status,{},{},!c.bodyDone);
            if (!c.ended) return abandon(c,502);
            return respond(c,status);
        }
        if (c.phase!=Client::Waiting) return abandon(c,502);
        c.self=info.value("self").toObject();
        if (status<200 || status>=300) {
            if (status==416) return respond(c,416,{{"Content-Range","bytes */"+QByteArray::number(qint64(c.self["s"].toDouble()))}});
            return respond(c,status==405 && m=="GET"?405:status);
        }
        if (c.op==Stat || c.op==List || c.op==Read) {
            if (!usable(c.self,c.path.isEmpty())) return abandon(c,502);
        }
        if (c.op==List || c.op==Read) {
            const auto length=info.value("length").toDouble(-1);
            const bool listing=c.op==List || c.self["d"].toBool();
            if (length<0 || length!=std::floor(length) || length>double(listing?maxListing:maxFile)) return abandon(c,502);
            c.length=qint64(length);c.received=0;c.collect=listing;
            if (!listing) {
                auto headers=fileHeaders(c.self);
                const auto size=qint64(c.self["s"].toDouble());
                if (status==206) {
                    const auto offset=qint64(info.value("offset").toDouble(-1));
                    if (offset<0 || offset+c.length>size) return abandon(c,502);
                    headers.append({"Content-Range","bytes "+QByteArray::number(offset)+'-'+
                                    QByteArray::number(offset+c.length-1)+'/'+QByteArray::number(size)});
                } else if (c.length!=size) return abandon(c,502);
                writeHead(c,status==206?206:200,headers,c.length);
            }
            if (!c.length) return listing?(c.op==List?propfound(c):index(c)):done(c);
            c.phase=Client::Streaming;
            return;
        }
        if (m=="PROPFIND") return propfound(c);
        if (m=="HEAD") {
            if (c.self["d"].toBool()) return respond(c,200,{{"Content-Type","text/html; charset=utf-8"}});
            writeHead(c,200,fileHeaders(c.self),qint64(c.self["s"].toDouble()));
            return done(c);
        }
        if (m=="PROPPATCH") return proppatched(c);
        if (m=="LOCK") return grant(c,status==201?201:200);
        if (m=="DELETE") unlockBelow(c.path.join('/'));
        if (m=="MOVE") {unlockBelow(c.path.join('/'));unlockBelow(c.to.join('/'));}
        respond(c,status==201 || status==204?status:204);
    }
    void body(quint32 id,qint64 offset,const QByteArray &data) {
        const auto it=waiting.find(id);
        if (it==waiting.end()) return;
        auto &c=*it->second;
        if (c.phase!=Client::Streaming || offset!=c.received || data.size()>piece || c.received+data.size()>c.length)
            return abandon(c,502);
        c.touched=now();c.received+=data.size();
        if (c.collect) c.listing+=data;
        else c.socket->write(data);
        // The last one at once: nothing follows that would have to wait, and until then the other computer keeps the file open.
        if (c.collect || c.received==c.length || c.socket->bytesToWrite()<highWater) out.push(counted('K',id,c.received));
        else c.pendingAck=true;
        if (c.received<c.length) return;
        if (c.collect) return c.op==List?propfound(c):index(c);
        done(c);
    }
    void acknowledged(quint32 id,qint64 bytes) {
        const auto it=waiting.find(id);
        if (it==waiting.end()) return;
        auto &c=*it->second;
        if (c.method!="PUT") return abandon(c,502);
        if (!c.ready) {
            if (bytes || c.phase!=Client::Waiting) return abandon(c,502);
            c.ready=true;c.phase=Client::Upload;c.touched=now();
            if (c.expect) c.socket->write("HTTP/1.1 100 Continue\r\n\r\n");
            return pumpUpload(c);
        }
        if (bytes<c.acked || bytes>c.sent) return abandon(c,502);
        c.acked=bytes;c.touched=now();
        for (auto &[socket,other]:clients) if (other->phase==Client::Upload) pumpUpload(*other);
    }
};

bool DriveServer::readOffer(const QByteArray &message,QString *name,bool *writable) {
    if (message.size()<3 || message.size()>3+256 || message[0]!='H' || quint8(message[1])<1) return false;
    auto label=QString::fromUtf8(message.mid(3)).left(64);
    if (!validName(label) || label.toUtf8()!=message.mid(3)) label="Shared folder";
    if (name) *name=label;
    if (writable) *writable=quint8(message[2])&1;
    return true;
}
QByteArray DriveServer::decline() {return "N";}
DriveServer::DriveServer(const QByteArray &offer,QObject *parent) : QObject(parent),s(std::make_unique<State>(this)) {
    s->valid=readOffer(offer,&s->label,&s->writable);
}
DriveServer::~DriveServer() {
    if (s->live) qCInfo(lcFiles).noquote()<<QString("Stopped serving the shared drive \"%1\": the session or its file tools ended.").arg(s->label);
    s->over=true;
    for (auto &[socket,c]:s->clients) {socket->disconnect();socket->abort();delete socket;}
    s->clients.clear();
}
bool DriveServer::start() {
    if (!s->valid || s->live || s->over) return false;
    if (!s->server.listen(QHostAddress::LocalHost,0)) {
        qCWarning(lcFiles).noquote()<<QString("Could not serve the shared drive \"%1\" on 127.0.0.1:").arg(s->label)<<s->server.errorString();
        return false;
    }
    s->port=s->server.serverPort();
    const auto random=[](int n){
        static constexpr char alphabet[]="abcdefghijklmnopqrstuvwxyz0123456789";
        QString text;
        for (int i=0;i<n;++i) text+=QChar(alphabet[QRandomGenerator::system()->bounded(36)]);
        return text;
    };
    s->prefix=random(32);
#ifndef Q_OS_WIN
    // Anything on this computer that knows these can use the drive while the
    // share lasts. They never go on a command line, which every user can see.
    s->user="flux"+random(8);s->password=random(32);
    s->key=(s->user+':'+s->password).toLatin1();
#endif
    s->live=true;
    s->watchdog.start();
    // The address carries a random path that is the only key on Windows, so only the port is logged.
    qCInfo(lcFiles).noquote()<<QString("Serving the shared drive \"%1\" (%2) on 127.0.0.1:%3.").arg(s->label,s->writable?"writable":"read-only")
                                 .arg(s->port);
    QByteArray accept("A");accept.append(protocol);
    s->out.push(accept);
    return true;
}
void DriveServer::stop() {
    if (s->over) return;
    const bool tell=s->live;
    s->out.clear();
    if (tell) emit send("Z");
    s->finish("The drive was removed.");
}
bool DriveServer::running() const {return s->live;}
QUrl DriveServer::url() const {
    if (!s->live) return {};
    return QUrl(QString("http://127.0.0.1:%1/%2/").arg(s->port).arg(s->prefix));
}
QString DriveServer::name() const {return s->label;}
bool DriveServer::writable() const {return s->writable;}
QString DriveServer::user() const {return s->live?s->user:QString();}
QString DriveServer::password() const {return s->live?s->password:QString();}
QString DriveServer::mountHint() const {
    const auto address=url().toString();
#if defined(Q_OS_MACOS)
    return QString("In Finder choose Go > Connect to Server, enter %1 and sign in as %2 with the password %3 .")
        .arg(address,s->user,s->password);
#elif defined(Q_OS_WIN)
    return QString("In File Explorer open \\\\127.0.0.1@%1\\DavWWWRoot\\%2 , or run: net use * %3 . "
                   "This needs the WebClient service, and Windows copies files of up to 50 MB by default.")
        .arg(s->port).arg(s->prefix,address);
#else
    return QString("Open dav://127.0.0.1:%1/%2/ in your file manager, or run: gio mount dav://127.0.0.1:%1/%2/ , "
                   "and sign in as %3 with the password %4 .").arg(s->port).arg(s->prefix).arg(s->user,s->password);
#endif
}
bool DriveServer::openInFileManager() {
    if (!s->live) return false;
#if defined(Q_OS_WIN)
    if (QProcess::startDetached("explorer.exe",{QString("\\\\127.0.0.1@%1\\DavWWWRoot\\%2").arg(s->port).arg(s->prefix)})) return true;
    qCWarning(lcFiles).noquote()<<QString("Could not start File Explorer to open the shared drive \"%1\".").arg(s->label);
    return false;
#else
    // The sign-in goes through a pipe, since every user can read the command
    // line of a process. The values have only letters, digits and punctuation
    // from this code.
    auto *tool=new QProcess(this);
    QObject::connect(tool,&QProcess::errorOccurred,tool,&QObject::deleteLater);
    QObject::connect(tool,&QProcess::finished,tool,[tool,label=s->label,secret=s->password](int code,QProcess::ExitStatus status){
        const auto program=QFileInfo(tool->program()).fileName();
        if (status==QProcess::NormalExit && !code) {
            qCInfo(lcFiles).noquote()<<QString("Mounted the shared drive \"%1\" with %2.").arg(label,program);
            return;
        }
        // The sign-in went in through the pipe. Keep it out of the log even if the tool repeats it.
        auto said=QString::fromLocal8Bit(tool->readAllStandardError()).simplified().left(300);
        if (!secret.isEmpty()) said.replace(secret,"…");
        qCWarning(lcFiles).noquote()<<QString("%1 could not mount the shared drive \"%2\" (%3): %4").arg(program,label,
            status==QProcess::CrashExit?QString("crashed"):QString("exit code %1").arg(code),said.isEmpty()?QString("no message"):said);
    });
#if defined(Q_OS_MACOS)
    QObject::connect(tool,&QProcess::finished,tool,&QObject::deleteLater);
    tool->start("/usr/bin/osascript",{});
    const auto input=QString("mount volume \"%1\" as user name \"%2\" with password \"%3\"\n").arg(url().toString(),s->user,s->password);
#else
    // gio asks for the user name, then the password. The file manager opens
    // the mounted drive, or asks for both itself when the mount failed.
    const auto dav=QString("dav://127.0.0.1:%1/%2/").arg(s->port).arg(s->prefix);
    QObject::connect(tool,&QProcess::finished,tool,[tool,dav]{QProcess::startDetached("gio",{"open",dav});tool->deleteLater();});
    tool->start("gio",{"mount",dav});
    const auto input=s->user+'\n'+s->password+'\n';
#endif
    if (!tool->waitForStarted(5000)) {
        qCWarning(lcFiles).noquote()<<"Could not start"<<tool->program()<<"to mount the shared drive:"<<tool->errorString();
#if !defined(Q_OS_MACOS)
        return QProcess::startDetached("xdg-open",{dav});
#else
        return false;
#endif
    }
    tool->write(input.toUtf8());
    tool->closeWriteChannel();
    return true;
#endif
}
void DriveServer::setPace(Pace pace) {s->pace=pace;s->out.setRate(pace.rate);}
void DriveServer::setTimeout(int milliseconds) {s->timeout=std::max(100,milliseconds);}
void DriveServer::receive(const QByteArray &m) {
    if (!s->live || m.isEmpty() || m.size()>maxMessage) return;
    const char type=m[0];
    if (type=='Z' && m.size()==1) return s->finish("The other computer stopped sharing the folder.");
    if (m.size()<5) return;
    const auto id=get32(m,1);
    if (type=='R' && m.size()>=7) {
        QJsonObject info;
        if (m.size()>7) {
            const auto document=QJsonDocument::fromJson(m.mid(7));
            if (!document.isObject()) return;
            info=document.object();
        }
        return s->response(id,get16(m,5),info);
    }
    if (type=='B' && m.size()>13) return s->body(id,get64(m,5),m.mid(13));
    if (type=='K' && m.size()==13) return s->acknowledged(id,get64(m,5));
    if (type=='X' && m.size()==5) {
        const auto it=s->waiting.find(id);
        if (it!=s->waiting.end()) {auto &c=*it->second;c.id=0;s->waiting.erase(it);s->abandon(c,502);}
    }
}
}
