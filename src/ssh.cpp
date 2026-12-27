#include "ssh.h"
#include "log.h"
#include <QJsonDocument>
#include <QThreadPool>
#include <mutex>

extern "C" {
void *fx_ssh_open(const uint8_t *settings,size_t size,uintptr_t user,void (*callback)(uintptr_t,quint32,quint32,const uint8_t *,size_t));
void fx_ssh_close(void *);
int fx_ssh_order(const void *,const uint8_t *order,size_t size);
int fx_ssh_type(const void *,quint32 id,const uint8_t *data,size_t size);
void fx_ssh_resize(const void *,quint32 id,quint16 columns,quint16 lines,quint16 width,quint16 height);
int fx_ssh_picture(const void *,quint32 id,void *to,void (*take)(void *,const flux::TermPicture::Info *,const flux::TermPicture::Cell *,
                                                                 const flux::TermPicture::Mark *,size_t));
void fx_ssh_act(const void *,quint32 id,int act,int a,int b,int c);
void fx_ssh_text(const void *,quint32 id,int what,int line,int column,void *to,void (*take)(void *,const uint8_t *,size_t));
int fx_ssh_find(const void *,quint32 id,const uint8_t *text,size_t size,int up);
void fx_ssh_keygen(const uint8_t *order,size_t size,void *to,void (*take)(void *,const uint8_t *,size_t));
}

namespace flux {
static_assert(sizeof(TermPicture::Cell)==16 && sizeof(TermPicture::Mark)==8 && sizeof(TermPicture::Info)==40);
// Where the connection's thread leaves its events. It outlives the session
// here until that thread has ended.
struct SshSession::Relay {
    std::mutex mutex;
    SshSession *owner=nullptr;
};
namespace {
QByteArray compact(const QJsonObject &object) {return QJsonDocument(object).toJson(QJsonDocument::Compact);}
const uint8_t *bytes(const QByteArray &data) {return reinterpret_cast<const uint8_t *>(data.constData());}
void take(void *to,const uint8_t *data,size_t size) {
    *static_cast<QByteArray *>(to)=QByteArray(reinterpret_cast<const char *>(data),qsizetype(size));
}
}
SshSession::SshSession(QObject *parent):QObject(parent) {}
SshSession::~SshSession() {close();}
void SshSession::receive(uintptr_t user,quint32 kind,quint32 id,const uint8_t *data,size_t size) {
    auto *relay=reinterpret_cast<Relay *>(user);
    const auto news=kind==1?QByteArray(reinterpret_cast<const char *>(data),qsizetype(size)):QByteArray();
    std::lock_guard lock(relay->mutex);
    auto *owner=relay->owner;
    if (!owner) return;
    QMetaObject::invokeMethod(owner,[owner,kind,id,news]{
        if (kind==1) owner->hear(QJsonDocument::fromJson(news).object());
        else emit owner->pictured(id);
    },Qt::QueuedConnection);
}
bool SshSession::open(const QJsonObject &settings) {
    close();
    relay=std::make_unique<Relay>();
    relay->owner=this;
    auto data=compact(settings);
    ssh=fx_ssh_open(bytes(data),size_t(data.size()),reinterpret_cast<uintptr_t>(relay.get()),&SshSession::receive);
    data.fill(0); // It can hold a password.
    if (!ssh) relay.reset();
    return ssh;
}
void SshSession::close() {
    if (!ssh) return;
    {
        std::lock_guard lock(relay->mutex);
        relay->owner=nullptr;
    }
    // Saying goodbye takes a moment, which no window should wait for.
    QThreadPool::globalInstance()->start([old=std::exchange(ssh,nullptr),kept=std::shared_ptr<Relay>(std::move(relay))]{fx_ssh_close(old);});
}
bool SshSession::order(const QJsonObject &what) const {
    if (!ssh) return false;
    auto data=compact(what);
    const bool done=fx_ssh_order(ssh,bytes(data),size_t(data.size()));
    data.fill(0);
    return done;
}
void SshSession::hear(const QJsonObject &e) {
    const auto kind=e["event"].toString();
    const auto id=quint32(e["id"].toInteger()),shell=quint32(e["shell"].toInteger());
    if (kind=="state") {
        const auto state=e["state"].toString(),text=e["text"].toString();
        // The log names no host or account, only what became of a connection.
        if (state=="ready") qCInfo(lcRemote).noquote()<<"An SSH connection is open:"<<e["facts"]["exchange"].toString()+","<<e["facts"]["cipher"].toString()+".";
        else if (state=="lost" || state=="closed") qCInfo(lcRemote).noquote()<<"An SSH connection"<<(state=="lost"?"was lost and will be tried again.":"ended or did not open.");
        emit stateChanged(state,text,e["facts"].toObject());
    } else if (kind=="question") emit question(e);
    else if (kind=="note") emit note(e["text"].toString());
    else if (kind=="silent") emit silent(e["silent"].toBool());
    else if (kind=="banner") emit banner(e["text"].toString());
    else if (kind=="shell") emit shellChanged(shell,e["value"].toObject());
    else if (kind=="title") emit titleChanged(shell,e["value"].toString());
    else if (kind=="bell") emit bell(shell);
    else if (kind=="clipboard") emit copied(e["value"].toString());
    else if (kind=="tunnel") emit tunnelChanged(id,e);
    else if (kind=="files") emit filesDone(id,e);
    else if (kind=="progress") emit filesProgress(id,e);
    else if (kind=="run") emit ran(id,e);
}
void SshSession::answer(const QJsonObject &question,QJsonObject reply) {
    reply["do"]="answer";reply["id"]=question["id"];
    order(reply);
}
void SshSession::reconnect() {order({{"do","reconnect"}});}
void SshSession::stay() {order({{"do","stay"}});}
quint32 SshSession::openShell(QSize cells,QSize cell,const QString &command) {
    const auto id=next++;
    order({{"do","shell"},{"id",qint64(id)},{"columns",cells.width()},{"lines",cells.height()},
           {"width",cell.width()},{"height",cell.height()},{"command",command}});
    return id;
}
void SshSession::endShell(quint32 id) {order({{"do","end-shell"},{"id",qint64(id)}});}
bool SshSession::type(quint32 id,const QByteArray &data) {
    return ssh && !data.isEmpty() && fx_ssh_type(ssh,id,bytes(data),size_t(data.size()));
}
void SshSession::resizeShell(quint32 id,QSize cells,QSize cell) {
    if (ssh) fx_ssh_resize(ssh,id,quint16(cells.width()),quint16(cells.height()),quint16(cell.width()),quint16(cell.height()));
}
bool SshSession::picture(quint32 id,TermPicture &to) const {
    return ssh && fx_ssh_picture(ssh,id,&to,[](void *p,const TermPicture::Info *info,const TermPicture::Cell *cells,
                                               const TermPicture::Mark *marks,size_t count) {
        auto &to=*static_cast<TermPicture *>(p);
        to.info=*info;
        to.cells.assign(cells,cells+size_t(info->columns)*info->lines);
        to.marks.assign(marks,marks+count);
    });
}
void SshSession::act(quint32 id,Act what,int a,int b,int c) {if (ssh) fx_ssh_act(ssh,id,int(what),a,b,c);}
QString SshSession::text(quint32 id,Text what,QPoint cell) const {
    QByteArray text;
    if (ssh) fx_ssh_text(ssh,id,int(what),cell.y(),cell.x(),&text,&take);
    return QString::fromUtf8(text);
}
bool SshSession::find(quint32 id,const QString &text,bool up) {
    const auto data=text.toUtf8();
    return ssh && !data.isEmpty() && fx_ssh_find(ssh,id,bytes(data),size_t(data.size()),up);
}
void SshSession::setPalette(const QVector<QRgb> &colors) {
    QJsonArray list;
    for (const auto c:colors) list.append(qint64(c&0xffffff));
    order({{"do","palette"},{"colors",list}});
}
void SshSession::shareClipboard(bool on) {order({{"do","clipboard"},{"on",on}});}
quint32 SshSession::openTunnel(QJsonObject tunnel,quint32 id) {
    if (!id) id=next++;
    tunnel["do"]="tunnel";tunnel["id"]=qint64(id);
    order(tunnel);
    return id;
}
void SshSession::endTunnel(quint32 id) {order({{"do","end-tunnel"},{"id",qint64(id)}});}
quint32 SshSession::files(QJsonObject request) {
    const auto id=next++;
    request["do"]="files";request["id"]=qint64(id);
    order(request);
    return id;
}
quint32 SshSession::run(const QString &command,const QString &input) {
    const auto id=next++;
    order({{"do","run"},{"id",qint64(id)},{"command",command},{"input",input}});
    return id;
}
void SshSession::stopRun(quint32 id) {order({{"do","end-run"},{"id",qint64(id)}});}
void SshSession::stopFiles(quint32 id) {order({{"do","files"},{"id",qint64(id)},{"act","cancel"}});}
QJsonObject SshSession::createKey(const QString &path,const QString &passphrase,const QString &comment) {
    auto data=compact({{"path",path},{"passphrase",passphrase},{"comment",comment}});
    QByteArray reply;
    fx_ssh_keygen(bytes(data),size_t(data.size()),&reply,&take);
    data.fill(0);
    return QJsonDocument::fromJson(reply).object();
}
}
