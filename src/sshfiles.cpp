#include "sshwindow.h"
#include "language.h"
#include "design.h"
#include "managed.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QUrl>
#include <QTableWidget>
#include <QVBoxLayout>

namespace flux {
namespace {
// Sorts by what a column means instead of by its text. Folders stay on top.
class Item final : public QTableWidgetItem {
public:
    Item(const QString &text,QVariant key,bool folder):QTableWidgetItem(text),key(std::move(key)),folder(folder) {}
    bool operator<(const QTableWidgetItem &other) const override {
        const auto &o=static_cast<const Item &>(other);
        const bool down=tableWidget() && tableWidget()->horizontalHeader()->sortIndicatorOrder()==Qt::DescendingOrder;
        if (folder!=o.folder) return down?!folder:folder;
        if (key.typeId()==QMetaType::QString) return QString::localeAwareCompare(key.toString().toLower(),o.key.toString().toLower())<0;
        return key.toLongLong()<o.key.toLongLong();
    }
private:
    QVariant key;
    bool folder;
};
// Says what an empty folder means, and that files can be dropped on it.
class FileTable final : public QTableWidget {
public:
    using QTableWidget::QTableWidget;
    QString empty;
protected:
    void paintEvent(QPaintEvent *e) override {
        QTableWidget::paintEvent(e);
        if (rowCount() || empty.isEmpty()) return;
        QPainter p(viewport());p.setPen(ui::colors().muted);
        p.drawText(viewport()->rect().adjusted(16,0,-16,0),Qt::AlignCenter|Qt::TextWordWrap,empty);
    }
};
QPushButton *button(const QString &text,const QString &tip,std::optional<ui::Icon> icon={}) {
    auto *b=new QPushButton(text);b->setAutoDefault(false);b->setToolTip(tip);b->setAccessibleName(text.isEmpty()?tip:text);
    if (icon) b->setIcon(ui::glyph(*icon));
    return b;
}
}
QString SshFiles::join(const QString &folder,const QString &name) {return folder.endsWith('/')?folder+name:folder+"/"+name;}
QString SshFiles::modeText(int mode) {
    if (mode<0) return {};
    QString text;
    for (int i=8;i>=0;--i) text+=mode>>i&1?QChar("xwr"[i%3]):QChar('-');
    return text;
}
SshFiles::SshFiles(SshSession *session,QWidget *parent):QWidget(parent),link(session) {
    setObjectName("sshFiles");setAcceptDrops(true);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(6);
    auto *top=new QHBoxLayout;top->setSpacing(4);v->addLayout(top);
    up=button({},tr("Open the folder above"),ui::Icon::ArrowUp);home=button(tr("Home"),tr("Open your home folder there"));
    refresh=button({},tr("Refresh"),ui::Icon::Refresh);
    place=new QLineEdit;place->setAccessibleName(tr("Folder"));place->setPlaceholderText(tr("Folder"));
    top->addWidget(up);top->addWidget(home);top->addWidget(place,1);top->addWidget(refresh);
    table=new FileTable(0,5);table->setObjectName("sshFileTable");table->setAccessibleName(tr("Files"));
    table->setHorizontalHeaderLabels({tr("Name"),tr("Size"),tr("Changed"),tr("Permissions"),tr("Owner")});
    table->verticalHeader()->hide();table->verticalHeader()->setDefaultSectionSize(26);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    table->setColumnWidth(1,78);table->setColumnWidth(2,150);table->setColumnWidth(3,88);table->setColumnWidth(4,70);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setShowGrid(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setSortingEnabled(true);table->sortByColumn(0,Qt::AscendingOrder);
    table->setContextMenuPolicy(Qt::CustomContextMenu);table->installEventFilter(this);
    table->setMinimumWidth(200);
    v->addWidget(table,1);
    auto *row=new QHBoxLayout;row->setSpacing(4);v->addLayout(row);
    get=button(tr("Download"),tr("Copy what is selected to your Downloads folder, or the one you chose last"));
    put=button(tr("Upload…"),tr("Copy files to this folder. You can also drop them here."));
    make=button(tr("New folder"),tr("Create a folder here"));
    hidden=new QCheckBox(tr("Hidden files"));hidden->setChecked(QSettings().value("sshHidden",false).toBool());
    filter=new QLineEdit;filter->setPlaceholderText(tr("Filter"));filter->setClearButtonEnabled(true);filter->setAccessibleName(tr("Filter files"));filter->addAction(ui::glyph(ui::Icon::Search),QLineEdit::LeadingPosition);
    row->addWidget(get);row->addWidget(put);row->addWidget(make);row->addStretch();
    auto *narrow=new QHBoxLayout;narrow->addWidget(filter,1);narrow->addWidget(hidden);v->insertLayout(1,narrow);
    auto *foot=new QHBoxLayout;v->addLayout(foot);
    status=new QLabel;status->setObjectName("note");status->setTextFormat(Qt::PlainText);status->setWordWrap(true);
    status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);foot->addWidget(status,1);
    bar=new QProgressBar;bar->setMaximumWidth(150);bar->setTextVisible(false);bar->setRange(0,1000);bar->hide();foot->addWidget(bar);
    stop=button(tr("Stop"),tr("Stop copying"));stop->hide();foot->addWidget(stop);
    reveal=button(tr("Show in folder"),tr("Open the folder with the downloaded files"));reveal->hide();foot->addWidget(reveal);
    connect(reveal,&QPushButton::clicked,this,[this]{QDesktopServices::openUrl(QUrl::fromLocalFile(target));});
    // A workspace can turn file sharing off on this computer.
    if (Managed::denied("fileSharing")) {
        for (auto *b:{get,put}) {b->setEnabled(false);b->setToolTip(tr("Set by your workspace."));}
        setAcceptDrops(false);
    }
    connect(up,&QPushButton::clicked,this,[this]{
        const auto parent=path.section('/',0,-2);
        open(parent.isEmpty()?"/":parent);
    });
    connect(home,&QPushButton::clicked,this,[this]{open();});
    connect(refresh,&QPushButton::clicked,this,&SshFiles::reload);
    connect(place,&QLineEdit::returnPressed,this,[this]{open(place->text().trimmed());});
    connect(get,&QPushButton::clicked,this,[this]{download();});
    connect(put,&QPushButton::clicked,this,[this]{
        const auto folder=path;
        auto *pick=new QFileDialog(this,tr("Upload files"));
        pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(QFileDialog::ExistingFiles);
        connect(pick,&QFileDialog::filesSelected,this,[this,folder](const QStringList &files){upload(files,folder);});
        pick->open();
    });
    connect(make,&QPushButton::clicked,this,&SshFiles::newFolder);
    connect(stop,&QPushButton::clicked,this,[this]{if (link && copying) link->stopFiles(copying);});
    connect(hidden,&QCheckBox::toggled,this,[this](bool on){QSettings().setValue("sshHidden",on);fill();});
    connect(filter,&QLineEdit::textChanged,this,&SshFiles::fill);
    connect(table,&QTableWidget::cellDoubleClicked,this,[this](int r,int){activate(r);});
    connect(table,&QWidget::customContextMenuRequested,this,&SshFiles::menu);
    connect(session,&SshSession::filesDone,this,&SshFiles::done);
    connect(session,&SshSession::filesProgress,this,[this](quint32 id,const QJsonObject &p){
        if (id!=copying) return;
        const auto total=p["total"].toInteger(),now=p["done"].toInteger();
        bar->setRange(0,total?1000:0);
        if (total) bar->setValue(int(now*1000/total));
        const QLocale l;
        status->setText(tr("%1 %2 · %3 of %4").arg(sending?tr("Uploading"):tr("Downloading"),p["name"].toString(),l.formattedDataSize(now),l.formattedDataSize(total)));
    });
    setOnline(false);
}
void SshFiles::setOnline(bool on) {
    online=on;
    for (QWidget *w:{static_cast<QWidget *>(up),static_cast<QWidget *>(home),static_cast<QWidget *>(refresh),static_cast<QWidget *>(place),static_cast<QWidget *>(make)}) w->setEnabled(on);
    const bool share=!Managed::denied("fileSharing");
    get->setEnabled(on && share);put->setEnabled(on && share);
}
void SshFiles::open(const QString &where) {
    if (!link || !online) return;
    status->setText(tr("Opening…"));
    if (!copying) reveal->hide();
    listing=link->files({{"act","list"},{"path",where}});
}
void SshFiles::done(quint32 id,const QJsonObject &reply) {
    const auto error=reply["error"].toString();
    if (id==listing) {
        listing=0;
        if (!error.isEmpty()) {status->setText(error);if (!path.isEmpty()) place->setText(path);return;}
        path=reply["path"].toString();place->setText(path);
        rows.clear();
        for (const auto &value:reply["rows"].toArray()) {
            const auto o=value.toObject();
            rows.append({o["name"].toString(),o["kind"].toString(),o["owner"].toString(),o["size"].isNull()?-1:o["size"].toInteger(),o["time"].toInteger(),o["mode"].toInt(-1)});
        }
        fill();
        return;
    }
    if (id==copying) {
        copying=0;bar->hide();stop->hide();put->setEnabled(online);get->setEnabled(online);
        const auto skipped=reply["skipped"].toArray();
        const int files=reply["files"].toInt();
        auto text=error.isEmpty()?(sending?(files==1?tr("Uploaded 1 file, %2."):tr("Uploaded %1 files, %2.")):(files==1?tr("Downloaded 1 file, %2."):tr("Downloaded %1 files, %2."))).replace("%1",QString::number(files)).replace("%2",
                                      QLocale().formattedDataSize(reply["bytes"].toInteger())):error;
        reveal->setVisible(error.isEmpty() && !sending && files);
        if (!skipped.isEmpty()) {
            text+=tr(" %1 left out.").arg(skipped.size());
            QStringList list;
            for (const auto &s:skipped) list.append(s.toString());
            QMessageBox box(QMessageBox::Information,tr("Some items were left out"),tr("%1 of the items could not be copied.").arg(skipped.size()),QMessageBox::Ok,this);
            box.setDetailedText(list.join('\n'));box.setTextFormat(Qt::PlainText);
            box.exec();
        }
        emit copied(files);
        if (sending) {after=text;reload();}
        status->setText(text);
        return;
    }
    if (id==acting) {
        acting=0;
        if (error.isEmpty()) reload();
        else {reload();status->setText(error);SshHosts::warn(this,tr("Files"),error);}
    }
}
void SshFiles::fill() {
    const QSignalBlocker block(table);
    table->setSortingEnabled(false);table->setRowCount(0);
    const auto text=filter->text().trimmed();
    const QLocale l;
    int shown=0;
    for (int i=0;i<rows.size();++i) {
        const auto &r=rows[i];
        if ((!hidden->isChecked() && r.name.startsWith('.')) || (!text.isEmpty() && !r.name.contains(text,Qt::CaseInsensitive))) continue;
        const int at=table->rowCount();table->insertRow(at);++shown;
        const auto add=[&](int column,const QString &value,const QVariant &key){auto *item=new Item(value,key,r.folder());table->setItem(at,column,item);return item;};
        auto *name=add(0,r.name,r.name);
        name->setData(Qt::UserRole,i);name->setToolTip(SshHosts::plainTip(r.name));
        name->setIcon(ui::glyph(r.folder()?ui::Icon::Folder:r.kind.contains("link")?ui::Icon::Link:ui::Icon::File));
        add(1,r.folder() || r.size<0?QString():l.formattedDataSize(r.size),r.size)->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
        add(2,r.time?l.toString(QDateTime::fromSecsSinceEpoch(r.time),QLocale::ShortFormat):QString(),r.time);
        add(3,modeText(r.mode),r.mode);add(4,r.owner,r.owner);
    }
    table->setSortingEnabled(true);
    static_cast<FileTable *>(table)->empty=!text.isEmpty()?tr("No file here matches \"%1\".").arg(text):
        rows.isEmpty()?tr("This folder is empty.\nDrop files here to upload them."):tr("Only hidden files are here.");
    table->viewport()->update();
    // What was just copied stays visible until the next step.
    if (!after.isEmpty()) {status->setText(after);after.clear();return;}
    if (!copying) status->setText((shown==1?tr("1 item"):tr("%1 items").arg(shown))+(shown<rows.size()?tr(" · %1 not shown").arg(rows.size()-shown):QString()));
}
QList<SshFiles::Row> SshFiles::chosen() const {
    QList<Row> list;
    for (const auto &index:table->selectionModel()->selectedRows()) list.append(rows.value(table->item(index.row(),0)->data(Qt::UserRole).toInt()));
    return list;
}
QStringList SshFiles::paths(const QList<Row> &list) const {
    QStringList all;
    for (const auto &r:list) all.append(join(path,r.name));
    return all;
}
void SshFiles::activate(int row) {
    if (row<0 || !table->item(row,0)) return;
    const auto r=rows.value(table->item(row,0)->data(Qt::UserRole).toInt());
    if (r.folder()) {filter->clear();open(join(path,r.name));}
    else if (get->isEnabled()) download();
}
void SshFiles::run(const QJsonObject &request,const QString &doing) {
    if (!link || !online) return;
    status->setText(doing);
    acting=link->files(request);
}
void SshFiles::download(bool choose) {
    const auto list=chosen();
    const auto items=QJsonArray::fromStringList(paths(list));
    if (!link || copying || Managed::denied("fileSharing")) return;
    if (list.isEmpty()) return status->setText(tr("Select what to download first."));
    auto folder=QSettings().value("sshDownloads").toString();
    if (folder.isEmpty() || !QDir(folder).exists()) folder=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (choose || folder.isEmpty() || !QDir(folder).exists()) {
        auto *pick=new QFileDialog(this,tr("Download to"),folder);
        pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(QFileDialog::Directory);pick->setOption(QFileDialog::ShowDirsOnly);
        connect(pick,&QFileDialog::fileSelected,this,[this,items](const QString &chosen){
            if (chosen.isEmpty()) return;
            QSettings().setValue("sshDownloads",chosen);fetch(items,chosen);
        });
        return pick->open();
    }
    fetch(items,folder);
}
void SshFiles::fetch(const QJsonArray &items,const QString &folder) {
    if (!link || copying) return;
    target=folder;reveal->hide();
    sending=false;
    copying=link->files({{"act","download"},{"items",items},{"to",target}});
    status->setText(tr("Downloading…"));bar->setRange(0,0);bar->show();stop->show();get->setEnabled(false);put->setEnabled(false);
}
void SshFiles::upload(const QStringList &files,QString folder) {
    if (folder.isEmpty()) folder=path;
    if (!link || copying || files.isEmpty() || folder.isEmpty() || Managed::denied("fileSharing")) return;
    sending=true;
    copying=link->files({{"act","upload"},{"items",QJsonArray::fromStringList(files)},{"path",folder}});
    status->setText(tr("Uploading…"));bar->setRange(0,0);bar->show();stop->show();get->setEnabled(false);put->setEnabled(false);
}
void SshFiles::removeChosen() {
    const auto list=chosen();
    if (list.isEmpty()) return;
    // Named now. Another folder may be open by the time the person answers.
    const auto items=QJsonArray::fromStringList(paths(list));
    const bool folders=std::any_of(list.begin(),list.end(),[](const Row &r){return r.kind=="folder";});
    QMessageBox box(QMessageBox::Warning,tr("Delete"),(list.size()==1?tr("Delete %1?").arg(list.first().name):tr("Delete these %1 items?").arg(list.size()))+
        (folders?tr(" Everything in the folders goes too."):"")+" "+tr("The other computer has no trash for this, so it cannot be undone."),QMessageBox::Cancel,this);
    box.setTextFormat(Qt::PlainText);
    auto *go=box.addButton(tr("Delete"),QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);box.exec();
    if (box.clickedButton()==go) run({{"act","remove"},{"items",items}},tr("Deleting…"));
}
void SshFiles::renameChosen() {
    const auto list=chosen();
    if (list.size()!=1) return;
    const auto folder=path;
    bool ok=false;
    const auto name=QInputDialog::getText(this,tr("Rename"),tr("New name"),QLineEdit::Normal,list.first().name,&ok).trimmed();
    if (!ok || name.isEmpty() || name==list.first().name) return;
    if (name.contains('/')) return status->setText(tr("A name cannot contain a slash."));
    run({{"act","rename"},{"path",join(folder,list.first().name)},{"to",join(folder,name)}},tr("Renaming…"));
}
void SshFiles::newFolder() {
    const auto folder=path;
    bool ok=false;
    const auto name=QInputDialog::getText(this,tr("New folder"),tr("Name"),QLineEdit::Normal,{},&ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (name.contains('/')) return status->setText(tr("A name cannot contain a slash."));
    run({{"act","mkdir"},{"path",join(folder,name)}},tr("Creating the folder…"));
}
void SshFiles::changeMode() {
    const auto list=chosen();
    if (list.isEmpty()) return;
    const auto items=QJsonArray::fromStringList(paths(list));
    bool ok=false;
    const auto text=QInputDialog::getText(this,tr("Permissions"),tr("Permissions as digits, such as 644 for a file or 755 for a folder or program"),QLineEdit::Normal,
                                          list.first().mode<0?QString():QString::number(list.first().mode,8),&ok).trimmed();
    if (!ok) return;
    const int mode=text.toInt(&ok,8);
    if (!ok || text.size()<3 || text.size()>4) return status->setText(tr("Enter three or four digits from 0 to 7."));
    run({{"act","chmod"},{"items",items},{"mode",mode}},tr("Changing permissions…"));
}
void SshFiles::menu(QPoint at) {
    const auto list=chosen();
    QMenu m(this);
    if (list.size()==1 && list.first().folder()) m.addAction(tr("Open"),this,[this]{activate(table->currentRow());});
    m.addAction(tr("Download"),this,[this]{download();})->setEnabled(!list.isEmpty() && get->isEnabled());
    m.addAction(tr("Download to…"),this,[this]{download(true);})->setEnabled(!list.isEmpty() && get->isEnabled());
    m.addAction(tr("Copy path"),this,[this,list]{QApplication::clipboard()->setText(paths(list).join('\n'));})->setEnabled(!list.isEmpty());
    m.addSeparator();
    m.addAction(tr("Rename…"),this,&SshFiles::renameChosen)->setEnabled(list.size()==1);
    m.addAction(tr("Permissions…"),this,&SshFiles::changeMode)->setEnabled(!list.isEmpty());
    m.addAction(tr("Delete…"),this,&SshFiles::removeChosen)->setEnabled(!list.isEmpty());
    m.addSeparator();
    m.addAction(tr("New folder…"),this,&SshFiles::newFolder);
    m.addAction(tr("Upload…"),put,&QPushButton::click)->setEnabled(put->isEnabled());
    m.exec(table->viewport()->mapToGlobal(at));
}
bool SshFiles::eventFilter(QObject *object,QEvent *event) {
    if (object==table && event->type()==QEvent::KeyPress) {
        const auto key=static_cast<QKeyEvent *>(event)->key();
        if (key==Qt::Key_Return || key==Qt::Key_Enter) {activate(table->currentRow());return true;}
        if (key==Qt::Key_Backspace) {up->click();return true;}
        if (key==Qt::Key_Delete) {removeChosen();return true;}
        if (key==Qt::Key_F2) {renameChosen();return true;}
        if (key==Qt::Key_F5) {reload();return true;}
    }
    return QWidget::eventFilter(object,event);
}
// Names come first. A narrow panel leaves out what matters least.
void SshFiles::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    table->setColumnHidden(4,width()<620);table->setColumnHidden(3,width()<540);table->setColumnHidden(2,width()<400);
}
void SshFiles::dropping(bool on) {
    if (table->property("dropping").toBool()==on) return;
    table->setProperty("dropping",on);
    table->style()->unpolish(table);table->style()->polish(table);
}
void SshFiles::dragEnterEvent(QDragEnterEvent *e) {
    if (!online || copying || !e->mimeData()->hasUrls()) return;
    e->acceptProposedAction();dropping(true);
}
void SshFiles::dragLeaveEvent(QDragLeaveEvent *) {dropping(false);}
void SshFiles::dragMoveEvent(QDragMoveEvent *e) {if (online && !copying && e->mimeData()->hasUrls()) e->acceptProposedAction();}
void SshFiles::dropEvent(QDropEvent *e) {
    dropping(false);
    QStringList files;
    for (const auto &url:e->mimeData()->urls()) if (url.isLocalFile()) files.append(url.toLocalFile());
    if (files.isEmpty()) return;
    e->acceptProposedAction();
    upload(files);
}
}
