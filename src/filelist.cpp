#include "filelist.h"
#include "language.h"
#include "log.h"
#include <QFileDialog>
#include <QMimeData>
#include <QDropEvent>
#include <QPointer>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QTimer>
#include <QDrag>
#include <QApplication>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QtEndian>

namespace flux {
namespace {
constexpr auto dragType="application/x-fluxdesk-shared-file";
class FileMime final : public QMimeData {
public:
    QPointer<QListWidget> origin;
};
class FileRows final : public QListWidget {
public:
    FileRows() {
        setDragDropMode(DragOnly);
        setDefaultDropAction(Qt::CopyAction);
    }
protected:
    QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override {
        if (items.size()!=1) return nullptr;
        auto *data=new FileMime;
        data->origin=items.first()->listWidget();
        data->setData(dragType,items.first()->data(Qt::UserRole).toByteArray()+char(row(items.first())));
        return data;
    }
    void startDrag(Qt::DropActions) override {
        const auto items=selectedItems();
        auto *data=items.size()==1?mimeData(items):nullptr;
        if (!data) return;
        // From the event loop: the session may end during the drag, and this
        // list with it.
        QTimer::singleShot(0,qApp,[data,picture=viewport()->grab(visualItemRect(items.first())),list=QPointer<QWidget>(this)]{
            if (!list) {delete data;return;}
            auto *drag=new QDrag(list);
            drag->setMimeData(data);drag->setPixmap(picture);
            drag->exec(Qt::CopyAction,Qt::CopyAction);
        });
    }
    QStringList mimeTypes() const override {return {dragType};}
    Qt::DropActions supportedDropActions() const override {return Qt::CopyAction;}
};
constexpr int maxItems=96,maxName=240;
constexpr qint64 limit=1024LL*1024*1024;
bool valid(const QString &name) {
    static const QRegularExpression bad(R"([\\/:*?"<>|\p{C}])");
    return !name.trimmed().isEmpty() && !name.startsWith('.') && name.toUtf8().size()<=maxName && !name.contains(bad);
}
bool localFile(const QFileInfo &info) {
    return info.isAbsolute() && info.isFile() && info.isReadable() && !info.isHidden() &&
           !info.isSymLink() && !info.isShortcut() && !info.isAlias() && !info.isJunction() &&
           !info.absoluteFilePath().startsWith("//") && !info.canonicalFilePath().isEmpty() &&
           info.size()>=0 && info.size()<=limit && valid(info.fileName());
}
QString label(QString name,qint64 size) {
    return name+"   ·   "+QLocale().formattedDataSize(size);
}
}
FileList::FileList(QWidget *parent):QDialog(parent) {
    setWindowTitle(tr("FluxDesk · Browse shared files"));resize(630,390);
    auto *col=new QVBoxLayout(this);col->setContentsMargins(20,20,20,20);col->setSpacing(12);
    auto *help=new QLabel(tr("Choose up to 96 files. Only their names and sizes are shared. Drag a row onto a session to send or request that file. Withdraw the list to stop sharing it."));
    help->setWordWrap(true);col->addWidget(help);
    auto *row=new QHBoxLayout;col->addLayout(row,1);
    auto section=[row](QString title,QListWidget *&list){
        auto *v=new QVBoxLayout;row->addLayout(v,1);v->addWidget(new QLabel(title));
        list=new FileRows;v->addWidget(list,1);return v;
    };
    auto *left=section(tr("Shared by you"),mine),*right=section(tr("Shared by your peer"),peer);
    auto *choose=new QPushButton(tr("Share file list…"));left->addWidget(choose);
    mine->setFocusPolicy(Qt::NoFocus);
    withdraw=new QPushButton(tr("Withdraw list"));left->addWidget(withdraw);
    ask=new QPushButton(tr("Request selected file"));right->addWidget(ask);
    sendRequested=new QPushButton(tr("Offer requested file"));col->addWidget(sendRequested);
    message=new QLabel(tr("Review each request before sending a file."));message->setTextFormat(Qt::PlainText);message->setWordWrap(true);
    col->addWidget(message);
    for (auto *b:{choose,ask,withdraw,sendRequested}) b->setAutoDefault(false);
    ask->setEnabled(false);clear();
    connect(choose,&QPushButton::clicked,this,[this]{
        auto *dialog=new QFileDialog(this,tr("Share filenames and sizes"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setFileMode(QFileDialog::ExistingFiles);
        connect(dialog,&QFileDialog::filesSelected,this,&FileList::publish);dialog->open();
    });
    connect(withdraw,&QPushButton::clicked,this,[this]{
        emit send("L");clear();tell(tr("Your list was withdrawn. Existing transfers continue."));
    });
    connect(peer,&QListWidget::currentRowChanged,this,[this](int i){ask->setEnabled(i>=0);});
    connect(ask,&QPushButton::clicked,this,[this]{
        if (peerId.size()!=8 || peer->currentRow()<0) return;
        emit send('Q'+peerId+char(peer->currentRow()));
        tell(tr("Request sent. Wait for a file offer in Files."));
    });
    connect(mine,&QListWidget::currentRowChanged,this,[this](int i){
        sendRequested->setEnabled(requested>=0 && i==requested);
    });
    connect(sendRequested,&QPushButton::clicked,this,[this]{
        if (requested<0 || requested!=mine->currentRow()) return;
        const Selection item{this,ownId,requested,{},0,true};
        requested=-1;sendRequested->setEnabled(false);
        resolve(item,this,[this,item](const QString &path){
            if (!current(item)) return;
            if (path.isEmpty()) {
                emit send("L");clear();return tell(tr("File changed. Review and share your file list again."));
            }
            hide();emit offer(path);
        });
    });
}
void FileList::tell(QString text) {message->setText(text);if (!isVisible()) emit notice(text);}
void FileList::clear() {
    requested=-1;mine->clear();entries.clear();ownId.clear();
    withdraw->setEnabled(false);sendRequested->setEnabled(false);
}
void FileList::revoke() {clear();peerId.clear();peer->clear();setEnabled(false);hide();}
void FileList::publish(const QStringList &paths) {
    if (!isEnabled() || paths.isEmpty()) return;
    if (paths.size()>maxItems) return tell(tr("Select up to 96 files."));
    QList<Entry> chosen;
    QByteArray body(9,0);body[0]='L';
    qToBigEndian(QRandomGenerator::system()->generate64(),body.data()+1);
    QStringList names;
    for (const auto &path:paths) {
        QFileInfo info(path);
        if (!localFile(info) || names.contains(info.fileName(),Qt::CaseInsensitive)) {
            qCWarning(lcFiles).noquote()<<"Could not share the file list:"<<QDir::toNativeSeparators(path)<<(localFile(info)?
                "has the same name as another file.":"is not a visible regular file up to 1 GiB with a portable name.");
            return tell(tr("Choose visible, regular files up to 1 GiB with unique portable names. Links are excluded."));
        }
        auto name=info.fileName().toUtf8();
        names.append(info.fileName());
        chosen.append({info.canonicalFilePath(),info.size(),info.lastModified()});
        char size[4];qToBigEndian(quint32(info.size()),size);
        body.append(size,4);body+=char(name.size());body+=name;
    }
    clear();entries=chosen;ownId=body.mid(1,8);
    for (int i=0;i<names.size();++i) {
        mine->addItem(label(names[i],entries[i].size));
        mine->item(i)->setData(Qt::UserRole,ownId);
    }
    withdraw->setEnabled(true);emit send(body);tell(tr("Shared the names and sizes. Each file needs a separate offer."));
}
void FileList::receive(const QByteArray &body) {
    if (!isEnabled() || body.isEmpty()) return;
    if (body[0]=='Q') {
        if (body.size()!=10 || ownId!=body.mid(1,8) || quint8(body[9])>=entries.size() || requested>=0) return;
        requested=quint8(body[9]);mine->setCurrentRow(requested);sendRequested->setEnabled(true);
        return tell(tr("Peer requested %1. Choose Offer requested file to approve, or withdraw the list.").arg(mine->item(requested)->text()));
    }
    if (body=="L") {peer->clear();peerId.clear();return tell(tr("Peer withdrew the list."));}
    if (body[0]!='L' || body.size()<15) return;
    QStringList labels,names;
    QList<qint64> sizes;
    for (int pos=9;pos<body.size();) {
        if (pos+5>body.size() || labels.size()>=maxItems) return;
        qint64 size=qFromBigEndian<quint32>(body.constData()+pos);
        int len=quint8(body[pos+4]);pos+=5;
        if (!len || len>maxName || pos+len>body.size() || size>limit) return;
        auto raw=body.mid(pos,len);pos+=len;
        auto name=QString::fromUtf8(raw);
        if (name.toUtf8()!=raw || !valid(name)) return;
        labels.append(label(name,size));names.append(name);sizes.append(size);
    }
    peerId=body.mid(1,8);peer->clear();peer->addItems(labels);peer->setCurrentRow(0);
    for (int i=0;i<labels.size();++i) {
        peer->item(i)->setData(Qt::UserRole,peerId);
        peer->item(i)->setData(Qt::UserRole+1,names[i]);
        peer->item(i)->setData(Qt::UserRole+2,sizes[i]);
    }
    tell(tr("Peer shared a list. Choose Files → Browse to request an item."));
}
FileList::Selection FileList::selection(const QDropEvent *event) {
    const auto *data=event->mimeData();
    if (!data->hasFormat(dragType)) return {};
    auto *rows=qobject_cast<QListWidget *>(event->source());
    if (const auto *mime=dynamic_cast<const FileMime *>(data)) rows=mime->origin;
    auto *list=rows?qobject_cast<FileList *>(rows->window()):nullptr;
    if (!list || !list->isEnabled() || (rows!=list->mine && rows!=list->peer)) return {};
    const auto bytes=data->data(dragType);
    if (bytes.size()!=9) return {};
    const int row=quint8(bytes[8]);
    auto *entry=rows->item(row);
    if (!entry || entry->data(Qt::UserRole).toByteArray()!=bytes.left(8)) return {};
    return {list,bytes.left(8),row,entry->data(Qt::UserRole+1).toString(),
            entry->data(Qt::UserRole+2).toLongLong(),rows==list->mine};
}
bool FileList::current(const Selection &item) const {
    return isEnabled() && item.list==this && item.row>=0 && item.id.size()==8 &&
        (item.local ? item.id==ownId && item.row<entries.size() :
         item.id==peerId && item.row<peer->count() &&
         peer->item(item.row)->data(Qt::UserRole+1).toString()==item.name &&
         peer->item(item.row)->data(Qt::UserRole+2).toLongLong()==item.size);
}
bool FileList::request(const Selection &item) {
    if (item.local || !current(item)) return false;
    emit send('Q'+peerId+char(item.row));
    tell(tr("Requested %1. Waiting for the sender to approve.").arg(item.name));
    return true;
}
void FileList::resolve(const Selection &item,QObject *context,std::function<void(QString)> done) {
    if (!item.local || !current(item)) return done({});
    const auto entry=entries[item.row];
    auto *watcher=new QFutureWatcher<QString>(context);
    connect(watcher,&QFutureWatcherBase::finished,context,[source=QPointer<FileList>(this),watcher,item,done]{
        watcher->deleteLater();
        done(source && source->current(item)?watcher->result():QString());
    });
    watcher->setFuture(QtConcurrent::run([entry]{
        const QFileInfo info(entry.path);
        const bool same=localFile(info) && info.canonicalFilePath()==entry.path && info.size()==entry.size &&
                        info.lastModified()==entry.modified;
        if (!same) qCWarning(lcFiles).noquote()<<"Did not offer the shared file"<<QDir::toNativeSeparators(entry.path)
                                               <<"because it changed or became unavailable since it was listed.";
        return same?entry.path:QString();
    }));
}
}
