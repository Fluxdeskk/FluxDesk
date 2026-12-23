#include "archivequeue.h"
#include "language.h"
#include "log.h"
#include "managed.h"
#include "parts.h"
#include "team.h"
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QRegularExpression>
#include <QSettings>
#include <QUuid>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace flux {
namespace {
constexpr qint64 mib=1024*1024;
const QString key="archive/queue";
QList<QPointer<ArchiveQueue>> &queues() {static QList<QPointer<ArchiveQueue>> all;return all;}
QJsonArray stored() {return QJsonDocument::fromJson(QSettings().value(key).toByteArray()).array();}
void keep(const QJsonArray &list) {
    QSettings prefs;
    if (list.isEmpty()) prefs.remove(key);
    else prefs.setValue(key,QJsonDocument(list).toJson(QJsonDocument::Compact));
}
qint64 now() {return QDateTime::currentSecsSinceEpoch();}
QString originOf(const Team *team) {return team->origin().adjusted(QUrl::StripTrailingSlash).toString();}
QString fileName(const QJsonObject &item) {return QFileInfo(item["path"].toString()).fileName();}
// Scheme, host and port of the workspace that receives an item. Never a path.
QString server(const QJsonObject &item) {
    return QUrl(item["origin"].toString()).toString(QUrl::RemoveUserInfo|QUrl::RemovePath|QUrl::RemoveQuery|QUrl::RemoveFragment);
}
QString shown(const QJsonObject &item) {return QDir::toNativeSeparators(item["path"].toString());}
QJsonObject archiveOf(const Team *team) {return team->directory()["features"].toObject()["archive"].toObject();}
// The file that was queued: same size and modification time. Anything else is not uploaded.
bool unchanged(const QJsonObject &item) {
    const QFileInfo file(item["path"].toString());
    return file.isFile() && file.size()==item["size"].toInteger() && file.lastModified().toMSecsSinceEpoch()==item["modified"].toInteger();
}
// The server accepts a printable single line of up to 120 code points as a name.
QString label(const QString &name) {
    QList<char32_t> points;
    for (const auto c:name.toUcs4()) {
        const auto kind=QChar::category(char32_t(c));
        const bool hidden=kind==QChar::Other_Control || kind==QChar::Other_Format || kind==QChar::Other_Surrogate ||
            kind==QChar::Other_PrivateUse || kind==QChar::Other_NotAssigned || kind==QChar::Separator_Line ||
            kind==QChar::Separator_Paragraph || (kind==QChar::Separator_Space && c!=' ');
        points.append(hidden?U' ':char32_t(c));
    }
    auto text=QString::fromUcs4(points.constData(),points.size()).simplified();
    const auto kept=text.toUcs4();
    if (kept.size()>120) text=QString::fromUcs4(reinterpret_cast<const char32_t *>(kept.constData()),120).trimmed();
    return text.isEmpty()?tr("Recording"):text;
}
}
ArchiveQueue *ArchiveQueue::of(Team *team) {
    if (auto *queue=team->findChild<ArchiveQueue *>(QString(),Qt::FindDirectChildrenOnly)) return queue;
    return new ArchiveQueue(team);
}
ArchiveQueue::ArchiveQueue(Team *client) : QObject(client),team(client) {
    queues().removeIf([](const QPointer<ArchiveQueue> &queue){return queue.isNull();});
    queues().append(this);
    retry.setSingleShot(true);
    connect(&retry,&QTimer::timeout,this,&ArchiveQueue::kick);
    connect(team,&Team::changed,this,&ArchiveQueue::kick);
    QTimer::singleShot(0,this,&ArchiveQueue::kick);
}
ArchiveQueue::~ArchiveQueue() {*stopped=true;}
bool ArchiveQueue::offered(const Team *team) {
    if (!team || !team->signedIn()) return false;
    const auto archive=archiveOf(team);
    return archive["enabled"].toBool() && archive["collect"].toBool() && archive["upload"].toBool();
}
bool ArchiveQueue::collecting(const Team *team) {return offered(team) && QSettings().value("archiveRecordings",false).toBool();}
QString ArchiveQueue::notice() {
    QStringList titles;
    for (const auto &queue:std::as_const(queues()))
        if (queue && collecting(queue->team)) titles<<queue->team->title();
    titles.removeDuplicates();
    return titles.isEmpty()?QString():tr("Your workspace keeps recordings: each one you save is uploaded to its archive (%1).").arg(titles.join(", "));
}
void ArchiveQueue::recorded(const QString &path) {
    const QFileInfo file(path);
    const auto kind=file.suffix().toLower();
    for (const auto &queue:std::as_const(queues()))
        if (queue && collecting(queue->team) && archiveOf(queue->team)["kinds"].toArray().contains(kind))
            queue->add(file.absoluteFilePath(),kind,qBound<qint64>(0,file.lastModified().toSecsSinceEpoch(),now()));
}
QWidget *ArchiveQueue::controls(Team *team) {
    if (!offered(team)) return nullptr;
    auto *queue=of(team);
    auto *box=new QWidget;
    auto *v=new QVBoxLayout(box);v->setContentsMargins(0,0,0,0);v->setSpacing(6);
    auto *upload=new ui::Switch({});
    v->addWidget(parts::option(tr("Upload each new recording to the %1 archive").arg(team->title()),{},upload));
    upload->setObjectName("archiveRecordings");
    upload->setChecked(QSettings().value("archiveRecordings",false).toBool());
    upload->setToolTip(tr("Your workspace collects the recordings of your group. People with archive access can download them."));
    if (Managed::locked("archiveRecordings")) {upload->setEnabled(false);upload->setToolTip(tr("Set by your workspace."));}
    auto *state=new QLabel;state->setObjectName("note");state->setWordWrap(true);state->setTextFormat(Qt::PlainText);
    auto show=[queue,state]{state->setText(queue->status());state->setVisible(!state->text().isEmpty());};
    QObject::connect(upload,&QCheckBox::toggled,queue,[queue](bool on){
        QSettings().setValue("archiveRecordings",on);
        if (!on) queue->stop();
    });
    QObject::connect(queue,&ArchiveQueue::changed,state,show);
    v->addWidget(state);show();
    return box;
}
int ArchiveQueue::backoff(int failures) {return int(qMin<qint64>(3600,qint64(30)<<qBound(1,failures,8)));}
bool ArchiveQueue::owns(const QJsonObject &entry) const {
    return team && team->signedIn() && entry["origin"].toString()==originOf(team) && entry["member"].toInt()==team->directory()["me"].toInt();
}
void ArchiveQueue::save(const QJsonObject &entry) {
    auto list=stored();
    for (int i=0;i<list.size();++i) if (list.at(i).toObject()["key"]==entry["key"]) list[i]=entry;
    keep(list);
}
void ArchiveQueue::drop(const QString &id,QString why) {
    auto list=stored();
    for (int i=list.size()-1;i>=0;--i) if (list.at(i).toObject()["key"].toString()==id) list.removeAt(i);
    keep(list);
    if (!why.isEmpty()) emit message(why);
    emit changed();
}
int ArchiveQueue::pending() const {
    int count=0;
    for (const auto &value:stored()) count+=owns(value.toObject());
    return count;
}
QString ArchiveQueue::status() const {
    if (!progress.isEmpty()) return progress;
    qint64 due=0;QString error;int count=0;
    for (const auto &value:stored()) {
        const auto entry=value.toObject();
        if (!owns(entry)) continue;
        ++count;
        if (entry["next"].toInteger()>now() && (!due || entry["next"].toInteger()<due)) {due=entry["next"].toInteger();error=entry["error"].toString();}
    }
    if (!count) return {};
    return (count==1?tr("1 recording waits for the workspace archive"):tr("%1 recordings wait for the workspace archive").arg(count))+
        (due?" · "+tr("next attempt at %1").arg(QDateTime::fromSecsSinceEpoch(due).toString("HH:mm"))+(error.isEmpty()?QString():" · "+error):QString());
}
void ArchiveQueue::add(const QString &path,const QString &kind,qint64 recorded) {
    if (!collecting(team)) return;
    const QFileInfo file(path);
    auto list=stored();
    // Items of a workspace this device no longer signs in to would wait forever.
    for (auto i=list.size()-1;i>=0;--i) if (now()-list.at(i).toObject()["added"].toInteger()>7*86400) list.removeAt(i);
    for (const auto &value:std::as_const(list))
        if (value.toObject()["path"].toString()==file.absoluteFilePath() && owns(value.toObject())) return;
    if (list.size()>=maxItems) {
        qCWarning(lcRecording).noquote()<<"The archive queue is full with"<<list.size()<<"recordings."<<QDir::toNativeSeparators(file.absoluteFilePath())
                                        <<"stays on this device only.";
        return emit message(tr("Too many recordings wait for the workspace archive. %1 stays on this device only.").arg(file.fileName()));
    }
    list.append(QJsonObject{{"key",QUuid::createUuid().toString(QUuid::WithoutBraces)},{"origin",originOf(team)},
        {"member",team->directory()["me"].toInt()},{"path",file.absoluteFilePath()},{"kind",kind},{"recorded",recorded},
        {"size",file.size()},{"modified",file.lastModified().toMSecsSinceEpoch()},{"added",now()},{"next",0},{"failures",0}});
    keep(list);
    emit message(tr("Uploading %1 to the %2 archive.").arg(file.fileName(),team->title()));
    emit changed();
    kick();
}
void ArchiveQueue::kick() {
    if (!item.isEmpty() || !team || !team->signedIn()) return;
    const auto time=now();
    qint64 wait=0;
    for (const auto &value:stored()) {
        const auto entry=value.toObject();
        const auto id=entry["key"].toString();
        if (!owns(entry)) continue;
        // Turning off uploads here or collection in the workspace ends the queue. Nothing is sent later by surprise.
        if (!collecting(team)) {
            qCInfo(lcRecording).noquote()<<"Removed"<<shown(entry)<<"from the archive queue for"<<server(entry)+": archive uploads are off.";
            drop(id,tr("Automatic archive uploads stopped. %1 stays on this device only.").arg(fileName(entry)));continue;
        }
        if (time-entry["added"].toInteger()>7*86400) {
            qCWarning(lcRecording).noquote()<<"Gave up archiving"<<shown(entry)<<"to"<<server(entry)<<"after a week in the queue.";
            drop(id,tr("%1 could not be archived within a week and stays on this device only.").arg(fileName(entry)));continue;
        }
        if (!unchanged(entry)) {
            qCWarning(lcRecording).noquote()<<"Gave up archiving"<<shown(entry)<<"to"<<server(entry)<<"because it changed or moved.";
            drop(id,tr("%1 changed or moved and was not archived.").arg(fileName(entry)));continue;
        }
        if (const auto due=entry["next"].toInteger();due>time) {wait=wait?qMin(wait,due-time):due-time;continue;}
        item=entry;
        ++run;
        emit changed();
        if (entry["sha256"].toString().isEmpty()) return hash();
        return entry["id"].toString().isEmpty()?begin():resume();
    }
    if (wait) retry.start(int(qMin<qint64>(wait,3600))*1000);
}
void ArchiveQueue::stop() {
    ++run;
    if (team && !item.value("id").toString().isEmpty()) team->send("archive-abort",{{"id",item.value("id")}},team,[](int,QJsonObject,QString){});
    item={};progress.clear();
    emit changed();
    kick();
}
void ArchiveQueue::hash() {
    progress=tr("Checking %1 before the upload").arg(fileName(item));
    emit changed();
    // Hashing a long recording takes seconds, so it runs off the GUI thread.
    auto *watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,epoch=run]{
        const auto digest=watcher->result();
        watcher->deleteLater();
        if (epoch!=run) return;
        if (digest.isEmpty() || !unchanged(item)) return failed(-1,tr("The recording changed or became unavailable."));
        item["sha256"]=digest;save(item);
        begin();
    });
    watcher->setFuture(QtConcurrent::run([source=item["path"].toString(),size=item["size"].toInteger(),stop=stopped]{
        QFile file(source);QCryptographicHash sum(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly)) return QString();
        qint64 total=0;
        while (!file.atEnd()) {
            const auto block=file.read(4*mib);
            if (*stop || (block.isEmpty() && file.error()!=QFile::NoError)) return QString();
            sum.addData(block);total+=block.size();
        }
        return total==size?QString::fromLatin1(sum.result().toHex()):QString();
    }));
}
void ArchiveQueue::begin() {
    offset=0;
    const QJsonObject body{{"name",label(fileName(item))},{"size",item["size"]},{"sha256",item["sha256"]},{"kind",item["kind"]},
                           {"recorded",item["recorded"]},{"automatic",true}};
    team->send("archive-begin",body,this,[this,epoch=run](int status,QJsonObject reply,QString error){
        static const QRegularExpression upload("^[0-9a-f]{24}$");
        if (epoch!=run) return;
        if (error.isEmpty() && !upload.match(reply["id"].toString()).hasMatch()) {status=-2;error=tr("Invalid archive response.");}
        if (!error.isEmpty()) return failed(status,error);
        item["id"]=reply["id"].toString();save(item);
        chunk=qBound(1,reply["chunk"].toInt(int(mib)),int(mib));
        next();
    },30000);
}
void ArchiveQueue::resume() {
    team->send("archive-resume",{{"id",item["id"]}},this,[this,epoch=run](int status,QJsonObject reply,QString error){
        if (epoch!=run) return;
        // A workspace that forgot the upload, or holds another file under it, gets the recording from the start.
        if (status==404) return failed(status,error,true);
        if (error.isEmpty() && (reply["size"].toInteger()!=item["size"].toInteger() || reply["sha256"].toString()!=item["sha256"].toString())) {
            team->send("archive-abort",{{"id",item["id"]}},team,[](int,QJsonObject,QString){});
            return failed(-2,tr("The workspace holds a different upload."),true);
        }
        const auto received=reply["received"].toInteger(-1);
        if (error.isEmpty() && (received<0 || received>item["size"].toInteger())) {status=-2;error=tr("Invalid archive response.");}
        if (!error.isEmpty()) return failed(status,error);
        offset=received;
        chunk=qBound(1,reply["chunk"].toInt(int(mib)),int(mib));
        next();
    });
}
void ArchiveQueue::next() {
    const auto size=item["size"].toInteger();
    if (offset>=size) return finish();
    progress=tr("Uploading %1 to the workspace archive · %2%").arg(fileName(item)).arg(offset*100/qMax<qint64>(size,1));
    emit changed();
    const qint64 length=qMin<qint64>(chunk,size-offset);
    auto *watcher=new QFutureWatcher<QByteArray>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,length,epoch=run]{
        const auto data=watcher->result();
        watcher->deleteLater();
        if (epoch!=run || !team) return;
        if (data.isEmpty() || !unchanged(item)) return failed(-1,tr("The recording changed or became unavailable."));
        team->send("archive-chunk",{{"id",item["id"]},{"offset",offset},{"data",QString::fromLatin1(data)}},this,
                   [this,length,epoch](int status,QJsonObject reply,QString error){
            if (epoch!=run) return;
            if (error.isEmpty() && reply["received"].toInteger()!=offset+length) {status=-2;error=tr("Invalid archive response.");}
            if (!error.isEmpty()) return failed(status,error,status==404);
            offset+=length;
            next();
        },120000);
    });
    watcher->setFuture(QtConcurrent::run([source=item["path"].toString(),at=offset,length]{
        QFile file(source);
        if (!file.open(QIODevice::ReadOnly) || !file.seek(at)) return QByteArray();
        const auto data=file.read(length);
        return data.size()==length?data.toBase64():QByteArray();
    }));
}
void ArchiveQueue::finish() {
    progress=tr("Verifying %1 in the workspace archive").arg(fileName(item));
    emit changed();
    // The server hashes and syncs the whole file before it answers.
    team->send("archive-finish",{{"id",item["id"]}},this,[this,epoch=run](int status,QJsonObject reply,QString error){
        if (epoch!=run) return;
        if (error.isEmpty() && reply["item"].toObject()["sha256"].toString()!=item["sha256"].toString()) {status=-2;error=tr("Invalid archive response.");}
        if (!error.isEmpty()) return failed(status,error,status==404);
        qCInfo(lcRecording).noquote()<<"Archived"<<shown(item)<<QString("(%1) at %2. The workspace verified the upload.")
                                         .arg(Log::size(item["size"].toInteger()),server(item));
        const auto id=item["key"].toString(),text=tr("Archived %1 in %2. The workspace verified the upload.").arg(fileName(item),team->title());
        ++run;item={};progress.clear();
        drop(id,text);
        kick();
    },600000);
}
void ArchiveQueue::failed(int status,QString error,bool restart) {
    auto entry=item;
    ++run;item={};progress.clear();
    if (entry.isEmpty()) return;
    // Refusals that a retry cannot change end the upload. Everything else waits and tries again.
    const bool final=status==-1 || status==400 || status==403 || status==413 || status==415;
    const int failures=entry["failures"].toInt()+1;
    const auto why=QString("%1 (%2)").arg(error,status>0?QString("HTTP %1").arg(status):status==-2?QString("invalid response"):
                                              status==-1?QString("local file"):QString("no response"));
    if (final || failures>=maxFailures) {
        qCWarning(lcRecording).noquote()<<"Gave up archiving"<<shown(entry)<<"to"<<server(entry)<<"after"<<failures<<"failed attempt(s):"<<why;
        drop(entry["key"].toString(),tr("%1 was not archived: %2").arg(fileName(entry),error));
        return kick();
    }
    if (restart) entry.remove("id");
    entry["failures"]=failures;entry["next"]=now()+backoff(failures);entry["error"]=error.left(160);
    qCWarning(lcRecording).noquote()<<"Could not archive"<<shown(entry)<<"to"<<server(entry)+":"<<why
                                    <<QString("Trying again in %1 (attempt %2 of %3).").arg(Log::duration(backoff(failures)*1000LL)).arg(failures+1).arg(maxFailures);
    save(entry);
    emit changed();
    retry.start(backoff(failures)*1000);
}
}
