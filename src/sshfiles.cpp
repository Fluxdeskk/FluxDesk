#include "sshwindow.h"
#include "language.h"
#include "design.h"
#include "managed.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCollator>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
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
#include <QRegularExpression>
#include <QSettings>
#include <QShortcut>
#include <QStandardPaths>
#include <QStyle>
#include <QUrl>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QtConcurrentRun>
#include <algorithm>

namespace flux {
namespace {
// Sorts by what a column means instead of by its text. Folders stay on top.
class Item final : public QTableWidgetItem {
public:
    Item(const QString &text,qint64 number,bool folder):QTableWidgetItem(text),number(number),folder(folder) {}
    Item(const QString &text,const QCollatorSortKey &words,bool folder):QTableWidgetItem(text),words(words),folder(folder) {}
    bool operator<(const QTableWidgetItem &other) const override {
        const auto &o=static_cast<const Item &>(other);
        const bool down=tableWidget() && tableWidget()->horizontalHeader()->sortIndicatorOrder()==Qt::DescendingOrder;
        if (folder!=o.folder) return down?!folder:folder;
        return words && o.words?words->compare(*o.words)<0:number<o.number;
    }
private:
    // Made once for each row, as comparing the words themselves takes much longer.
    std::optional<QCollatorSortKey> words;
    qint64 number=0;
    bool folder;
};
// Says what an empty folder means, and that files can be dropped on it.
class FileTable final : public QTableWidget {
public:
    using QTableWidget::QTableWidget;
    QString empty;
    int shown=0; // Rows that are not hidden.
    bool from=false; // The other computer's files.
    std::function<QString()> folder;
    std::function<QByteArray()> computer;
protected:
    // Rows for the other side, and files of this computer for any program.
    QMimeData *mimeData(const QList<QTableWidgetItem *> &items) const override {
        auto *data=new QMimeData;
        QStringList paths;
        for (const auto *item:items) if (item->column()==0) paths<<SshFiles::join(folder(),item->text());
        data->setData(FilePane::mime(),from?"there":"here");data->setData("application/x-fluxdesk-paths",paths.join('\n').toUtf8());
        if (from) data->setData(FilePane::whose(),computer());
        QList<QUrl> urls;
        if (!from) for (const auto &p:paths) urls<<QUrl::fromLocalFile(p);
        if (!urls.isEmpty()) data->setUrls(urls);
        return data;
    }
    Qt::DropActions supportedDropActions() const override {return Qt::CopyAction;}
    void paintEvent(QPaintEvent *e) override {
        QTableWidget::paintEvent(e);
        if (shown || empty.isEmpty()) return;
        QPainter p(viewport());p.setPen(ui::colors().muted);
        p.drawText(viewport()->rect().adjusted(16,0,-16,0),Qt::AlignCenter|Qt::TextWordWrap,empty);
    }
};
QPushButton *button(const QString &text,const QString &tip,std::optional<ui::Icon> icon={}) {
    auto *b=new QPushButton(text);b->setAutoDefault(false);b->setToolTip(tip);b->setAccessibleName(text.isEmpty()?tip:text);
    if (icon) b->setIcon(ui::glyph(*icon));
    return b;
}
// What copies leave behind until they are complete. See `part` in files.rs.
// Other files can end the same way.
bool unfinished(const QString &name) {
    if (!name.startsWith('.') || !name.endsWith(".fluxpart")) return false;
    static const QRegularExpression whole(R"(^\..*\.[0-9a-f]{16}-[0-9a-f]+-[0-9a-f]+\.fluxpart$)",QRegularExpression::DotMatchesEverythingOption);
    return whole.match(name).hasMatch();
}
QString leaf(const QString &path) {return path.section('/',-1,-1,QString::SectionSkipEmpty);}
QList<FilePane::Row> look(const QString &path) {
    QList<FilePane::Row> rows;
#ifdef Q_OS_WIN
    if (path=="/") {
        for (const auto &drive:QDir::drives()) rows.append({drive.absoluteFilePath().chopped(1),"folder",{},-1,0,-1});
        return rows;
    }
#endif
    const auto list=QDir(path).entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot,QDir::NoSort);
    for (const auto &f:list) {
        const bool link=f.isSymLink();
        FilePane::Row r{f.fileName(),f.isDir()?(link?"folder-link":"folder"):link?"file-link":f.isFile()?"file":"other",{},f.isDir()?-1:f.size(),f.lastModified().toSecsSinceEpoch(),-1};
#ifndef Q_OS_WIN
        r.owner=f.owner();r.mode=0;
        const auto p=f.permissions();
        int bit=8;
        for (const auto one:{QFile::ReadOwner,QFile::WriteOwner,QFile::ExeOwner,QFile::ReadGroup,QFile::WriteGroup,QFile::ExeGroup,QFile::ReadOther,QFile::WriteOther,QFile::ExeOther}) {
            if (p&one) r.mode|=1<<bit;
            --bit;
        }
#else
        // A dot hides nothing there, so the attribute counts instead.
        if (f.isHidden()) r.owner="hidden";
#endif
        rows.append(r);
    }
    return rows;
}
}
const char *FilePane::mime() {return "application/x-fluxdesk-rows";}
const char *FilePane::whose() {return "application/x-fluxdesk-computer";}
QByteArray FilePane::computer() const {
    for (const QWidget *w=this;w;w=w->parentWidget()) if (const auto *in=qobject_cast<const SshWindow *>(w)) {
        const auto &h=in->host();
        return h.device.isEmpty()?(h.address()+' '+h.jumps).toUtf8():h.device;
    }
    return {};
}
FilePane::FilePane(bool there,const QString &title,QWidget *parent):QWidget(parent),there(there) {
    setObjectName(there?"paneThere":"paneHere");setAcceptDrops(true);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(6);
    auto *head=new QHBoxLayout;head->setSpacing(6);v->addLayout(head);
    head->addWidget(parts::icon(there?ui::Icon::MonitorPair:ui::Icon::Home,16));
    auto *what=new parts::Elided(title,"sectionTitle");head->addWidget(what,1);
    auto *top=new QHBoxLayout;top->setSpacing(4);v->addLayout(top);
    up=button({},tr("Open the folder above"),ui::Icon::ArrowUp);home=button({},there?tr("Open your home folder there"):tr("Open your home folder"),ui::Icon::Home);
    refresh=button({},tr("Refresh"),ui::Icon::Refresh);
    place=new QLineEdit;place->setAccessibleName(there?tr("Folder there"):tr("Folder here"));place->setPlaceholderText(tr("Folder"));
    top->addWidget(up);top->addWidget(home);top->addWidget(place,1);top->addWidget(refresh);
    filter=new QLineEdit;filter->setPlaceholderText(tr("Filter"));filter->setClearButtonEnabled(true);filter->setAccessibleName(tr("Filter files"));
    filter->addAction(ui::glyph(ui::Icon::Search),QLineEdit::LeadingPosition);filter->setMinimumWidth(60);
    hidden=new QCheckBox(tr("Hidden files"));hidden->setChecked(QSettings().value(there?"sshHidden":"sshHiddenHere",false).toBool());
    auto *narrow=new QHBoxLayout;narrow->addWidget(filter,1);narrow->addWidget(hidden);v->addLayout(narrow);
    auto *files=new FileTable(0,5);table=files;table->setObjectName(there?"sshFileTable":"sshHereTable");table->setAccessibleName(there?tr("Files there"):tr("Files here"));
    files->from=there;files->folder=[this]{return where;};files->computer=[this]{return computer();};
    table->setHorizontalHeaderLabels({tr("Name"),tr("Size"),tr("Changed"),tr("Permissions"),tr("Owner")});
    table->verticalHeader()->hide();table->verticalHeader()->setDefaultSectionSize(ui::dp(26));
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    // Room for the longest date of this language.
    const int date=table->fontMetrics().horizontalAdvance(QLocale().toString(QDateTime(QDate(2028,12,28),QTime(22,58)),QLocale::ShortFormat))+ui::dp(24);
    table->setColumnWidth(1,ui::dp(92));table->setColumnWidth(2,qMax(date,ui::dp(140)));table->setColumnWidth(3,ui::dp(88));table->setColumnWidth(4,ui::dp(70));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setShowGrid(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setDragEnabled(true);table->setDragDropMode(QAbstractItemView::DragOnly);
    table->setSortingEnabled(true);table->sortByColumn(0,Qt::AscendingOrder);
    table->setContextMenuPolicy(Qt::CustomContextMenu);table->installEventFilter(this);
    table->setMinimumWidth(ui::dp(190));table->setMinimumHeight(ui::dp(90));
    v->addWidget(table,1);
    auto *row=new parts::Wrap(4);v->addLayout(row);
    copy=button(there?tr("Copy to this computer"):tr("Copy to the other"),(there?tr("Copy what is selected to the folder of this computer (F5)"):tr("Copy what is selected to the folder there (F5)")),
                {});
    copy->setObjectName("primary");
    make=button(tr("New folder"),tr("Create a folder here (F7)"));add=button(tr("Upload…"),tr("Choose files of this computer to copy to this folder"));
    add->setVisible(there);
    row->addWidget(copy);row->addWidget(make);row->addWidget(add);
    status=new QLabel;status->setObjectName("note");status->setTextFormat(Qt::PlainText);status->setWordWrap(true);
    status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);v->addWidget(status);
    connect(up,&QPushButton::clicked,this,[this]{if (!above().isEmpty()) emit wanted(above());});
    connect(home,&QPushButton::clicked,this,[this]{emit wanted({});});
    connect(refresh,&QPushButton::clicked,this,[this]{emit wanted(where);});
    connect(place,&QLineEdit::returnPressed,this,[this]{emit wanted(place->text().trimmed());});
    connect(copy,&QPushButton::clicked,this,[this]{emit wish(Wish::Copy);});
    connect(make,&QPushButton::clicked,this,[this]{emit wish(Wish::Make);});
    connect(add,&QPushButton::clicked,this,[this]{emit wish(Wish::Add);});
    connect(hidden,&QCheckBox::toggled,this,[this](bool on){QSettings().setValue(this->there?"sshHidden":"sshHiddenHere",on);refill();});
    connect(filter,&QLineEdit::textChanged,this,&FilePane::sift);
    connect(table,&QTableWidget::cellDoubleClicked,this,[this](int r,int){activate(r);});
    connect(table,&QWidget::customContextMenuRequested,this,&FilePane::menu);
    connect(table,&QTableWidget::itemSelectionChanged,this,[this]{copy->setEnabled(online && copies && !table->selectionModel()->selectedRows().isEmpty());});
    // Reached from anywhere in this half.
    const auto key=[this](const QKeySequence &keys,auto run){auto *s=new QShortcut(keys,this,nullptr,nullptr,Qt::WidgetWithChildrenShortcut);connect(s,&QShortcut::activated,this,run);};
    key(QKeySequence("Ctrl+L"),[this]{place->setFocus();place->selectAll();});
    key(QKeySequence("Ctrl+F"),[this]{filter->setFocus();filter->selectAll();});
    key(QKeySequence("Ctrl+R"),[this]{refresh->click();});
    key(QKeySequence("Ctrl+H"),[this]{hidden->toggle();});
    key(QKeySequence("Alt+Up"),[this]{up->click();});
    key(QKeySequence(Qt::Key_F5),[this]{emit wish(Wish::Copy);});
    key(QKeySequence(Qt::Key_F7),[this]{emit wish(Wish::Make);});
    // From a field back to the list.
    key(QKeySequence(Qt::Key_Escape),[this]{filter->clear();place->setText(where);enter();});
    setOnline(!there);
}
void FilePane::setOnline(bool on) {
    online=on;
    for (QWidget *w:std::initializer_list<QWidget *>{home,refresh,place,make}) w->setEnabled(on);
    up->setEnabled(on && !above().isEmpty());
    add->setEnabled(on && copies);
    emit table->itemSelectionChanged();
}
void FilePane::setCopies(bool on,const QString &why) {
    copies=on;
    for (auto *b:{copy,add}) if (!on) b->setToolTip(why);
    setAcceptDrops(on);table->setDragEnabled(on);
    setOnline(online);
}
void FilePane::say(const QString &text) {status->setText(text);}
void FilePane::enter() {
    table->setFocus();
    if (const int at=table->currentRow();at>=0 && !table->isRowHidden(at)) return;
    for (int r=0;r<table->rowCount();++r) if (!table->isRowHidden(r)) return table->setCurrentCell(r,0,QItemSelectionModel::NoUpdate);
}
QString FilePane::above() const {
    if (where.isEmpty() || where=="/") return {};
#ifdef Q_OS_WIN
    if (!there) return where.size()<=3?QString("/"):QFileInfo(where).absolutePath();
#endif
    const auto path=where.endsWith('/')?where.chopped(1):where;
    const auto up=path.section('/',0,-2);
    return up.isEmpty()?QString("/"):up;
}
void FilePane::fill(const QString &path,const QList<Row> &list) {
    const bool moved=path!=where;
    // By name, and only in the same folder. The rows of the old list say
    // nothing about the new one, and what is chosen can be deleted next.
    picked=moved?QSet<QString>():names();
    QString current;
    if (const int r=table->currentRow();!moved && r>=0 && table->item(r,0)) current=table->item(r,0)->text();
    // Up again: the folder one came from is the one to be at.
    else if (moved && where.startsWith(path)) current=where.mid(path.size()).section('/',0,0,QString::SectionSkipEmpty);
    where=path;rows=list;
    place->setText(QDir::toNativeSeparators(path));
    if (there) place->setText(path);
    if (moved) {const QSignalBlocker block(filter);filter->clear();}
    up->setEnabled(online && !above().isEmpty());
    build();
    if (!current.isEmpty()) for (int r=0;r<table->rowCount();++r) if (table->item(r,0)->text()==current) {
        table->setCurrentCell(r,0,QItemSelectionModel::NoUpdate);table->scrollToItem(table->item(r,0));
    }
}
QSet<QString> FilePane::names() const {
    QSet<QString> all;
    for (const auto &index:table->selectionModel()->selectedRows()) if (auto *item=table->item(index.row(),0);item && !table->isRowHidden(index.row())) all.insert(item->text());
    return all;
}
void FilePane::refill() {picked=names();build();}
void FilePane::build() {
    {
        const QSignalBlocker block(table);
        QList<int> all;
        for (int i=0;i<rows.size();++i) if (!unfinished(rows[i].name) && (hidden->isChecked() || !(rows[i].name.startsWith('.') || rows[i].owner=="hidden"))) all.append(i);
        // On a Mac, the locale of the system asks it again for every date and
        // number. One of the same language knows them.
        const QLocale ours,plain(ours.language(),ours.script(),ours.territory());
        const auto day=ours.dateTimeFormat(QLocale::ShortFormat);
        const auto &sizes=ours.decimalPoint()==plain.decimalPoint()?plain:ours;
        // The C locale has no order for words on every system.
        QCollator order(ours.language()==QLocale::C?QLocale(QLocale::English):ours.collation());
        const auto words=[&](const QString &text){return order.sortKey(text.toLower());};
        QHash<QString,QCollatorSortKey> owners;
        const auto folder=ui::glyph(ui::Icon::Folder),linked=ui::glyph(ui::Icon::Link),file=ui::glyph(ui::Icon::File);
        table->setSortingEnabled(false);table->setRowCount(0);table->setRowCount(int(all.size()));
        for (int at=0;at<all.size();++at) {
            const auto &r=rows[all[at]];
            const auto add=[&](int column,Item *item){table->setItem(at,column,item);return item;};
            auto *name=add(0,new Item(r.name,words(r.name),r.folder()));
            name->setData(Qt::UserRole,all[at]);name->setToolTip(SshHosts::plainTip(r.name));
            name->setIcon(r.folder()?folder:r.kind.contains("link")?linked:file);
            add(1,new Item(r.folder() || r.size<0?QString():sizes.formattedDataSize(r.size),r.size,r.folder()))->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
            add(2,new Item(r.time?plain.toString(QDateTime::fromSecsSinceEpoch(r.time),day):QString(),r.time,r.folder()));
            add(3,new Item(SshFiles::modeText(r.mode),r.mode,r.folder()));
            auto owner=owners.constFind(r.owner);
            if (owner==owners.constEnd()) owner=owners.insert(r.owner,words(r.owner));
            add(4,new Item(r.owner,*owner,r.folder()));
        }
        table->setSortingEnabled(true);
        if (!picked.isEmpty()) for (int r=0;r<table->rowCount();++r) if (picked.contains(table->item(r,0)->text()))
            table->selectionModel()->select(table->model()->index(r,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);
    }
    sift();
}
// Hides what does not match the filter. The rows stay, as making thousands of
// them again takes longer than it does to type the next letter.
void FilePane::sift() {
    const auto text=filter->text().trimmed();
    int shown=0;
    {
        const QSignalBlocker block(table);
        // What disappears is not chosen anymore, and what comes back is not yet.
        QItemSelection stays;
        bool less=false;
        const auto chosen=table->selectionModel()->selectedRows();
        QSet<int> before;
        for (const auto &index:chosen) if (!table->isRowHidden(index.row())) before.insert(index.row());
        for (int r=0;r<table->rowCount();++r) {
            const bool fits=text.isEmpty() || table->item(r,0)->text().contains(text,Qt::CaseInsensitive);
            if (table->isRowHidden(r)==fits) table->setRowHidden(r,!fits);
            shown+=fits;
            if (fits && before.contains(r)) stays.select(table->model()->index(r,0),table->model()->index(r,0));
            less|=!fits && before.contains(r);
        }
        if (less || before.size()!=chosen.size()) table->selectionModel()->select(stays,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
    }
    const auto parts=std::count_if(rows.begin(),rows.end(),[](const Row &r){return unfinished(r.name);});
    const auto all=rows.size()-parts;
    static_cast<FileTable *>(table)->shown=shown;
    static_cast<FileTable *>(table)->empty=!text.isEmpty()?tr("No file here matches \"%1\".").arg(text):
        !all?tr("This folder is empty.\nDrop files here to copy them."):tr("Only hidden files are here.");
    table->viewport()->update();
    emit table->itemSelectionChanged();
    status->setText((shown==1?tr("1 item"):tr("%1 items").arg(shown))+(shown<all?tr(" · %1 not shown").arg(all-shown):QString()));
}
QList<FilePane::Row> FilePane::chosen() const {
    QList<Row> list;
    // All rows can be selected at once, also those that the filter hides.
    for (const auto &index:table->selectionModel()->selectedRows()) if (auto *item=table->item(index.row(),0);item && !table->isRowHidden(index.row()))
        list.append(rows.value(item->data(Qt::UserRole).toInt()));
    return list;
}
QStringList FilePane::paths(const QList<Row> &list) const {
    QStringList all;
    // Drives have no folder around them.
    for (const auto &r:list) all.append(!there && where=="/" && r.name.endsWith(':')?r.name+"/":SshFiles::join(where,r.name));
    return all;
}
void FilePane::activate(int row) {
    if (row<0 || !table->item(row,0)) return;
    const auto r=rows.value(table->item(row,0)->data(Qt::UserRole).toInt());
    if (r.folder()) emit wanted(paths({r}).first());
    else emit wish(Wish::Copy);
}
void FilePane::menu(QPoint at) {
    const auto list=chosen();
    auto *m=new QMenu(this);m->setAttribute(Qt::WA_DeleteOnClose);
    const auto entry=[&](const QString &text,Wish what,bool on){auto *a=m->addAction(text,this,[this,what]{emit wish(what);});a->setEnabled(on && online);return a;};
    if (list.size()==1 && list.first().folder()) m->addAction(tr("Open"),this,[this]{activate(table->currentRow());});
    entry(there?tr("Copy to this computer"):tr("Copy to the other"),Wish::Copy,copies && !list.isEmpty());
    if (there) entry(tr("Copy to another folder…"),Wish::CopyTo,copies && !list.isEmpty());
    m->addAction(tr("Copy path"),this,[this,list]{QApplication::clipboard()->setText(paths(list).join('\n'));})->setEnabled(!list.isEmpty());
    m->addSeparator();
    entry(tr("Rename…"),Wish::Rename,list.size()==1);
    if (there) entry(tr("Permissions…"),Wish::Mode,!list.isEmpty());
    entry(tr("Delete…"),Wish::Remove,!list.isEmpty());
    m->addSeparator();
    entry(tr("New folder…"),Wish::Make,true);
    m->popup(table->viewport()->mapToGlobal(at));
}
bool FilePane::eventFilter(QObject *object,QEvent *event) {
    if (object==table && event->type()==QEvent::KeyPress) {
        const auto *e=static_cast<QKeyEvent *>(event);
        const auto plain=!(e->modifiers()&~Qt::KeypadModifier);
        switch (plain?e->key():0) {
        case Qt::Key_Return: case Qt::Key_Enter: activate(table->currentRow());return true;
        case Qt::Key_Backspace: up->click();return true;
        case Qt::Key_Delete: case Qt::Key_F8: if (online) emit wish(Wish::Remove);return true;
        case Qt::Key_F2: if (online) emit wish(Wish::Rename);return true;
        case Qt::Key_F5: emit wish(Wish::Copy);return true;
        case Qt::Key_F7: if (online) emit wish(Wish::Make);return true;
        case Qt::Key_Left: if (there) emit across();return true;
        case Qt::Key_Right: if (!there) emit across();return true;
        default: break;
        }
    }
    return QWidget::eventFilter(object,event);
}
// Names come first. A narrow side leaves out what matters least.
void FilePane::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    const int w=width()*100/ui::dp(100);
    table->setColumnHidden(4,w<620);table->setColumnHidden(3,w<540);table->setColumnHidden(2,w<400);
}
void FilePane::dropping(bool on) {
    if (table->property("dropping").toBool()==on) return;
    table->setProperty("dropping",on);
    table->style()->unpolish(table);table->style()->polish(table);
}
// From other programs only to the other computer. From its list only to here,
// and not from the list of a third one: this window would fetch what has the
// same path on its own.
bool FilePane::takes(const QMimeData *data) const {
    if (!online || !copies || where.isEmpty()) return false;
    if (!data->hasFormat(mime())) return there && data->hasUrls();
    const bool from=data->data(mime())=="there";
    return from!=there && (there || data->data(whose())==computer());
}
void FilePane::dragEnterEvent(QDragEnterEvent *e) {if (takes(e->mimeData())) {e->acceptProposedAction();dropping(true);}}
void FilePane::dragLeaveEvent(QDragLeaveEvent *) {dropping(false);}
void FilePane::dragMoveEvent(QDragMoveEvent *e) {if (takes(e->mimeData())) e->acceptProposedAction();}
void FilePane::dropEvent(QDropEvent *e) {
    dropping(false);
    if (!takes(e->mimeData())) return;
    const bool rows=e->mimeData()->hasFormat(mime());
    QStringList list;
    if (rows) list=QString::fromUtf8(e->mimeData()->data("application/x-fluxdesk-paths")).split('\n',Qt::SkipEmptyParts);
    else for (const auto &url:e->mimeData()->urls()) if (url.isLocalFile()) list.append(url.toLocalFile());
    if (list.isEmpty()) return;
    e->setDropAction(Qt::CopyAction);e->accept();
    emit dropped(list,rows);
}

QString SshFiles::join(const QString &folder,const QString &name) {return folder.endsWith('/')?folder+name:folder+"/"+name;}
QString SshFiles::modeText(int mode) {
    if (mode<0) return {};
    QString text;
    for (int i=8;i>=0;--i) text+=mode>>i&1?QChar("xwr"[i%3]):QChar('-');
    return text;
}
SshFiles::SshFiles(SshSession *session,const QString &title,QWidget *parent):QWidget(parent),link(session) {
    setObjectName("sshFiles");
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(8);
    side=new parts::Segments(tr("Side to show"),{tr("This computer"),title.isEmpty()?tr("The other"):title});side->hide();v->addWidget(side);
    split=new QSplitter(Qt::Horizontal);split->setChildrenCollapsible(false);split->setHandleWidth(ui::dp(13));v->addWidget(split,1);
    ours=new FilePane(false,tr("This computer"));theirs=new FilePane(true,title.isEmpty()?tr("The other computer"):title);
    split->addWidget(ours);split->addWidget(theirs);split->setStretchFactor(0,1);split->setStretchFactor(1,1);
    queue=new QWidget;auto *q=new QVBoxLayout(queue);q->setContentsMargins(0,0,0,0);q->setSpacing(6);v->addWidget(queue);queue->hide();
    list=new QTableWidget(0,3);list->setObjectName("sshQueue");list->setAccessibleName(tr("Copies"));
    list->setHorizontalHeaderLabels({tr("Copy"),tr("Progress"),tr("State")});
    list->verticalHeader()->hide();list->verticalHeader()->setDefaultSectionSize(ui::dp(26));
    list->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);list->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Stretch);
    list->setColumnWidth(1,ui::dp(110));list->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);list->setShowGrid(false);list->setSelectionBehavior(QAbstractItemView::SelectRows);
    q->addWidget(list);
    auto *row=new parts::Wrap(4);q->addLayout(row);
    stop=button(tr("Stop"),tr("Stop the selected copies. They can go on later where they stopped."));
    repeat=button(tr("Again"),tr("Copy the selected ones once more, or go on where they stopped"));
    clear=button(tr("Clear list"),tr("Take what is done or stopped off this list"));
    row->addWidget(stop);row->addWidget(repeat);row->addWidget(clear);
    connect(stop,&QPushButton::clicked,this,[this]{act(false);});connect(repeat,&QPushButton::clicked,this,[this]{act(true);});
    connect(clear,&QPushButton::clicked,this,[this]{jobs.removeIf([](const Job &j){return j.state>Job::Running;});refill();});
    connect(list,&QTableWidget::itemSelectionChanged,this,[this]{
        bool runs=false,rests=false;
        const auto rows=list->selectionModel()->selectedRows();
        for (int i=0;i<jobs.size();++i) if (rows.isEmpty() || list->selectionModel()->isRowSelected(i)) (jobs[i].state<=Job::Running?runs:rests)|=true;
        stop->setEnabled(runs);repeat->setEnabled(rests);
    });
    connect(side->group,&QButtonGroup::idClicked,this,[this](int id){turn(id==1);});
    for (auto *pane:{ours,theirs}) {
        connect(pane,&FilePane::wish,this,[this,pane](FilePane::Wish what){wish(pane,what);});
        connect(pane,&FilePane::across,this,[this,pane]{
            auto *to=pane==ours?theirs:ours;
            if (narrow) turn(to==theirs);
            to->enter();
        });
    }
    connect(ours,&FilePane::wanted,this,&SshFiles::openHere);connect(theirs,&FilePane::wanted,this,&SshFiles::open);
    connect(theirs,&FilePane::dropped,this,[this](const QStringList &paths,bool){upload(paths);});
    connect(ours,&FilePane::dropped,this,[this](const QStringList &paths,bool){download(paths);});
    connect(session,&SshSession::filesDone,this,&SshFiles::done);
    connect(session,&SshSession::filesProgress,this,&SshFiles::progress);
    // A workspace can turn file sharing off on this computer.
    if (Managed::denied("fileSharing")) for (auto *pane:{ours,theirs}) pane->setCopies(false,tr("Set by your workspace."));
    auto here=QSettings().value("sshDownloads").toString();
    if (here.isEmpty() || !QDir(here).exists()) here=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    openHere(QDir(here).exists()?here:QString());
}
void SshFiles::turn(bool there) {
    theirSide=there;side->setCurrent(there);
    ours->setVisible(!narrow || !there);theirs->setVisible(!narrow || there);
}
void SshFiles::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    // Two lists side by side only where both have room for names.
    if (const bool small=width()<ui::dp(600);small!=narrow) {
        narrow=small;side->setVisible(small);turn(theirSide);
    }
}
bool SshFiles::replacing() const {return std::any_of(jobs.begin(),jobs.end(),[](const Job &j){return j.inPlace>0;});}
bool SshFiles::busy() const {return std::any_of(jobs.begin(),jobs.end(),[](const Job &j){return j.state<=Job::Running;});}
void SshFiles::setOnline(bool on) {
    online=on;
    theirs->setOnline(on);
    if (!on) {listing=0;acting.clear();}
    else next();
}
void SshFiles::open(const QString &where) {
    if (!link || !online) return;
    theirs->say(tr("Opening…"));
    listing=link->files({{"act","list"},{"path",where}});
}
void SshFiles::openHere(const QString &where) {
    const auto path=where.isEmpty()?QDir::homePath():where=="/"?where:QDir::cleanPath(QDir::fromNativeSeparators(where.startsWith("~/")?QDir::homePath()+where.mid(1):where));
    const auto root=path=="/";
    if (!root && !QFileInfo(path).isDir()) {
        ours->say(tr("There is no such folder on this computer."));
        return;
    }
    // A slow disk must not hold up the window. Only the last one asked for counts.
    const int turn=++looking;
    auto *watch=new QFutureWatcher<QList<FilePane::Row>>(this);
    connect(watch,&QFutureWatcherBase::finished,this,[this,watch,turn,path,root]{
        watch->deleteLater();
        if (turn!=looking) return;
        ours->fill(path,watch->result());
        if (ours->all().isEmpty() && !root && !QFileInfo(path).isReadable()) ours->say(tr("This computer does not allow FluxDesk to look into this folder."));
        if (!root) QSettings().setValue("sshDownloads",path);
    });
    watch->setFuture(QtConcurrent::run(look,path));
}
void SshFiles::upload(const QStringList &files,QString folder) {add(files,folder.isEmpty()?theirs->path():folder,true);}
void SshFiles::download(const QStringList &files,QString folder) {add(files,folder.isEmpty()?ours->path():folder,false);}
void SshFiles::add(const QStringList &paths,const QString &folder,bool up) {
    if (!link || paths.isEmpty() || folder.isEmpty() || Managed::denied("fileSharing")) return;
    ++batches;
    for (const auto &path:paths) {
        Job j;j.up=up;j.from=up?QDir::cleanPath(path):path;j.folder=folder;j.batch=batches;
        jobs.append(j);
    }
    refill();next();
}
// All that wait and belong together are one order, so that many small files
// are on their way at once.
void SshFiles::next() {
    if (!link || !online || running) return;
    const auto it=std::find_if(jobs.begin(),jobs.end(),[](const Job &j){return j.state==Job::Waiting;});
    if (it==jobs.end()) return;
    const bool up=it->up,again=it->again;
    const auto folder=it->folder,rule=it->rule,ownRule=it->ownRule;
    const int batch=it->batch;
    QJsonArray items;
    QList<int> list;
    for (int i=int(it-jobs.begin());i<jobs.size() && list.size()<2000;++i) {
        auto &j=jobs[i];
        if (j.state!=Job::Waiting || j.batch!=batch || j.up!=up || j.again!=again || j.folder!=folder || j.rule!=rule || j.ownRule!=ownRule) continue;
        j.item=int(list.size());j.inPlace=0;j.stop=false;j.done=j.total=j.moved=j.before=0;j.speed=0;j.text.clear();j.now.clear();j.clock.start();
        items.append(j.from);list.append(i);
    }
    QJsonObject order{{"act",up?"upload":"download"},{"items",items},{"again",again},{"batch",batch}};
    order[up?"path":"to"]=folder;
    if (!rule.isEmpty()) order["rule"]=rule;
    if (!ownRule.isEmpty()) order["ownRule"]=ownRule;
    // What an earlier try left there, so that nobody has to look for it.
    QJsonArray left;
    if (up && folder==theirs->path()) for (const auto &r:theirs->all()) if (unfinished(r.name)) left.append(r.name);
    order["parts"]=left;
    running=link->files(order);target=folder;upward=up;
    for (const int i:list) {
        jobs[i].id=running;
        // Of several, each runs once something is heard of it.
        if (list.size()==1) jobs[i].state=Job::Running;
        paint(i);
    }
}
void SshFiles::progress(quint32 id,const QJsonObject &news) {
    for (int i=0;i<jobs.size();++i) if (auto &j=jobs[i];j.id==id && j.item==news["item"].toInt()) {
        if (news.contains("end")) {
            finished(j,news["end"].toObject());
            return paint(i);
        }
        j.state=Job::Running;j.inPlace=news["inPlace"].toInt();
        j.done=news["done"].toInteger();j.total=news["total"].toInteger();j.moved=news["moved"].toInteger();j.now=news["name"].toString();
        // Of the last moments, without what was there from an earlier try.
        if (const auto ms=j.clock.elapsed();ms>=500) {
            const double now=double(j.moved-j.before)*1000/double(ms);
            j.speed=j.speed>0?j.speed*0.7+now*0.3:now;j.before=j.moved;j.clock.restart();
        }
        paint(i);
    }
}
void SshFiles::done(quint32 id,const QJsonObject &reply) {
    const auto error=reply["error"].toString();
    if (id==listing) {
        listing=0;
        if (!error.isEmpty()) return theirs->say(error);
        QList<FilePane::Row> rows;
        for (const auto &value:reply["rows"].toArray()) {
            const auto o=value.toObject();
            rows.append({o["name"].toString(),o["kind"].toString(),o["owner"].toString(),o["size"].isNull()?-1:o["size"].toInteger(),o["time"].toInteger(),o["mode"].toInt(-1)});
        }
        theirs->fill(reply["path"].toString(),rows);
        if (!after.isEmpty()) theirs->say(std::exchange(after,{}));
        return;
    }
    if (acting.contains(id)) {
        acting.remove(id);
        after=error;reload();
        if (!error.isEmpty()) SshHosts::warn(this,tr("Files"),error);
        return;
    }
    if (id==running) ended(reply);
}
// An order is over. Most of its copies told already what became of them.
void SshFiles::ended(const QJsonObject &reply) {
    const auto id=std::exchange(running,0);
    QList<int> list;
    for (int i=0;i<jobs.size();++i) if (jobs[i].id==id) list.append(i);
    // If one that was under way takes the blame, the rest can still work.
    const bool lost=reply["lost"].toBool(),stopped=reply["stopped"].toBool();
    const bool begun=std::any_of(list.begin(),list.end(),[this](int i){return jobs[i].state==Job::Running;});
    for (const int i:list) {
        auto &j=jobs[i];
        const bool mine=stopped || lost?false:list.size()==1 || (begun?j.state==Job::Running:i==list.first());
        // Whoever stopped it does not want it back, even if the line went too.
        if (j.stop) finished(j,{{"error","Stopped."},{"stopped",true}});
        else if (mine) finished(j,reply);
        // Back in the queue. It goes on from here, or once the connection is there again.
        else {j.state=Job::Waiting;j.again=true;j.speed=0;j.id=0;j.inPlace=0;}
        paint(i);
    }
    // Once for all of them. A long list takes a while each time.
    if (!lost) {
        if (upward) {if (target==theirs->path()) reload();}
        else if (target==ours->path()) openHere(target);
    }
    next();
}
void SshFiles::finished(Job &j,const QJsonObject &reply) {
    const auto error=reply["error"].toString();
    const QLocale l;
    j.speed=0;j.id=0;j.inPlace=0;
    const auto skipped=reply["skipped"].toArray();
    if (!error.isEmpty()) {
        j.state=reply["stopped"].toBool() || error=="Stopped."?Job::Stopped:Job::Failed;j.again=true;
        j.text=j.state==Job::Stopped?tr("Stopped. It can go on from here."):error;
    } else {
        j.files=reply["files"].toInt();j.done=j.total=reply["bytes"].toInteger();
        QStringList why;for (const auto &s:skipped) why<<s.toString();
        // A copy that brought nothing at all did not work.
        j.state=j.files || skipped.isEmpty() || j.up || j.done?Job::Done:Job::Failed;
        j.text=j.files==1?tr("1 file, %1").arg(l.formattedDataSize(j.done)):tr("%1 files, %2").arg(j.files).arg(l.formattedDataSize(j.done));
        const auto left=qMax<qint64>(skipped.size(),reply["left"].toInteger());
        if (left==1) j.text+=" · "+why.first();
        else if (left) j.text+=" · "+tr("%1 left out: %2").arg(left).arg(why.mid(0,20).join("; "));
        if (!skipped.isEmpty() && !j.files) j.state=Job::Failed;
        emit copied(j.files);
    }
}
bool SshFiles::answer(const QJsonObject &q) {
    const auto id=quint32(q["files"].toInteger());
    for (const auto &j:jobs) if (j.id==id && j.item==q["item"].toInt() && link) {
        // What is there can be from this very copy. An answer for all others
        // says nothing about that.
        const auto &rule=q["own"].toBool()?j.ownRule:j.rule;
        const auto choice=rule.isEmpty()?j.answers.value(q["from"].toString()):rule;
        if (choice.isEmpty()) return false;
        link->answer(q,{{"choice",choice},{"all",false}});
        return true;
    }
    return false;
}
void SshFiles::decided(const QJsonObject &q,const QString &choice,bool all) {
    const auto id=quint32(q["files"].toInteger());
    int batch=-1;
    // Kept for the time after a lost connection, when it comes up again.
    for (auto &j:jobs) if (j.id==id && j.item==q["item"].toInt()) {j.answers[q["from"].toString()]=choice;batch=j.batch;}
    if (all) for (auto &j:jobs) if (j.batch==batch && j.state<=Job::Running) (q["own"].toBool()?j.ownRule:j.rule)=choice;
}
void SshFiles::act(bool again) {
    const bool some=!list->selectionModel()->selectedRows().isEmpty();
    bool stop=false;
    QHash<int,int> fresh;
    for (int i=0;i<jobs.size();++i) {
        auto &j=jobs[i];
        if (some && !list->selectionModel()->isRowSelected(i)) continue;
        if (again && j.state>Job::Running) {
            // What was complete is a new copy, with a number of its own, so that
            // nothing counts that was brought before. The rest goes on with the
            // answers it had.
            if (j.state==Job::Done) {
                j.again=false;j.answers.clear();j.rule.clear();j.ownRule.clear();
                if (!fresh.contains(j.batch)) fresh[j.batch]=++batches;
                j.batch=fresh[j.batch];
            }
            j.state=Job::Waiting;
        }
        // The others of the same order go on in a new one. See ended().
        else if (!again && j.id) j.stop=stop=true;
        else if (!again && j.state==Job::Waiting) {j.state=Job::Stopped;j.text=tr("Stopped. It can go on from here.");}
        paint(i);
    }
    if (stop && link) link->stopFiles(running);
    next();
}
void SshFiles::paint(int i) {
    if (i<0 || i>=jobs.size() || i>=list->rowCount()) return;
    const auto &j=jobs[i];
    const QLocale l;
    const auto cell=[&](int c,const QString &text) {
        auto *item=list->item(i,c);
        if (!item) {item=new QTableWidgetItem;list->setItem(i,c,item);}
        item->setText(text);item->setToolTip(SshHosts::plainTip(text));
        return item;
    };
    cell(0,leaf(j.from))->setIcon(ui::glyph(j.up?ui::Icon::ArrowUp:ui::Icon::Down));
    list->item(i,0)->setToolTip(SshHosts::plainTip((j.up?tr("%1 to the other computer, into %2"):tr("%1 to this computer, into %2")).arg(j.from,j.folder)));
    auto *bar=qobject_cast<QProgressBar *>(list->cellWidget(i,1));
    if (!bar) {
        auto *b=new QProgressBar;b->setTextVisible(false);b->setAccessibleName(tr("Progress"));
        list->setCellWidget(i,1,b);bar=b;
    }
    const bool runs=j.state==Job::Running;
    bar->setRange(0,runs && !j.total?0:1000);
    bar->setValue(j.state==Job::Done?1000:j.total?int(j.done*1000/qMax<qint64>(1,j.total)):0);
    QString text=j.text;
    if (j.state==Job::Waiting) text=j.again && !online?tr("Goes on once the connection is back"):tr("Waiting");
    else if (runs) {
        text=tr("%1 of %2").arg(l.formattedDataSize(j.done),l.formattedDataSize(j.total));
        if (j.speed>1) text+=" · "+tr("%1 per second").arg(l.formattedDataSize(qint64(j.speed)));
        if (!j.now.isEmpty() && j.now!=leaf(j.from)) text+=" · "+j.now;
        // Half of it would be all that is left there, so this ends first.
        if (j.stop && j.inPlace) text=tr("Finishing this file…");
    }
    cell(2,text);
    emit list->itemSelectionChanged();
}
void SshFiles::refill() {
    list->setRowCount(int(jobs.size()));
    for (int i=0;i<jobs.size();++i) paint(i);
    queue->setVisible(!jobs.isEmpty());
    const int rows=qBound(1,int(jobs.size()),4);
    list->setFixedHeight(list->horizontalHeader()->sizeHint().height()+rows*list->verticalHeader()->defaultSectionSize()+2*list->frameWidth()+2);
    if (!jobs.isEmpty()) list->scrollToBottom();
}
void SshFiles::run(const QJsonObject &request,const QString &doing) {
    if (!link || !online) return;
    theirs->say(doing);
    acting[link->files(request)]=doing;
}
void SshFiles::name(const QString &title,const QString &label,const QString &text,std::function<void(const QString &)> then) {
    auto *d=new QInputDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowTitle(title);d->setLabelText(label);d->setTextValue(text);d->setInputMode(QInputDialog::TextInput);
    connect(d,&QInputDialog::textValueSelected,this,[this,title,text,then](const QString &entered){
        const auto name=entered.trimmed();
        if (name.isEmpty() || name==text) return;
        if (name.contains('/') || name=="." || name=="..") return SshHosts::warn(this,title,tr("A name cannot contain a slash."));
        then(name);
    });
    d->open();
    // The ending of a file mostly stays.
    if (auto *field=d->findChild<QLineEdit *>()) if (const auto dot=text.lastIndexOf('.');dot>0) field->setSelection(0,int(dot));
}
void SshFiles::removeChosen(FilePane *pane) {
    const auto rows=pane->chosen();
    if (rows.isEmpty()) return;
    // Named now. Another folder may be open by the time the person answers.
    const auto paths=pane->paths(rows);
    const bool there=pane==theirs,folders=std::any_of(rows.begin(),rows.end(),[](const FilePane::Row &r){return r.kind=="folder";});
    auto *box=new QMessageBox(QMessageBox::Warning,tr("Delete"),(rows.size()==1?tr("Delete %1?").arg(rows.first().name):tr("Delete these %1 items?").arg(rows.size()))+
        (folders?tr(" Everything in the folders goes too."):QString()),QMessageBox::Cancel,this);
    box->setAttribute(Qt::WA_DeleteOnClose);box->setTextFormat(Qt::PlainText);
    box->setInformativeText(there?tr("The other computer has no trash for this, so it cannot be undone."):tr("They go to the trash where this computer has one."));
    auto *go=box->addButton(tr("Delete"),QMessageBox::DestructiveRole);
    box->setDefaultButton(QMessageBox::Cancel);
    connect(go,&QAbstractButton::clicked,this,[this,there,paths]{
        if (there) return run({{"act","remove"},{"items",QJsonArray::fromStringList(paths)}},tr("Deleting…"));
        QStringList left;
        for (const auto &path:paths) if (!QFile::moveToTrash(path)) left<<QDir::toNativeSeparators(path);
        openHere(ours->path());
        if (!left.isEmpty()) SshHosts::warn(this,tr("Delete"),tr("This could not be moved to the trash: %1").arg(left.join(", ")));
    });
    box->open();
}
void SshFiles::wish(FilePane *pane,FilePane::Wish what) {
    const bool there=pane==theirs;
    const auto rows=pane->chosen();
    const auto folder=pane->path();
    switch (what) {
    case FilePane::Wish::Copy:
        if (rows.isEmpty()) return pane->say(tr("Select what to copy first."));
        if (there) download(pane->paths(rows));else upload(pane->paths(rows));
        break;
    case FilePane::Wish::CopyTo: case FilePane::Wish::Add: {
        const bool add=what==FilePane::Wish::Add;
        auto *pick=new QFileDialog(this,add?tr("Upload files"):tr("Copy to"),ours->path());
        pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(add?QFileDialog::ExistingFiles:QFileDialog::Directory);
        if (!add) pick->setOption(QFileDialog::ShowDirsOnly);
        connect(pick,&QFileDialog::filesSelected,this,[this,add,folder,paths=pane->paths(rows)](const QStringList &chosen){
            if (chosen.isEmpty()) return;
            if (add) upload(chosen,folder);
            else {openHere(chosen.first());download(paths,chosen.first());}
        });
        pick->open();
        break;
    }
    case FilePane::Wish::Remove: removeChosen(pane);break;
    case FilePane::Wish::Rename: {
        if (rows.size()!=1) return pane->say(tr("Select one item to rename it."));
        const auto old=rows.first().name;
        name(tr("Rename"),tr("New name"),old,[this,there,folder,old](const QString &next){
            if (there) return run({{"act","rename"},{"path",join(folder,old)},{"to",join(folder,next)}},tr("Renaming…"));
            const auto to=join(folder,next);
            const bool taken=QFileInfo::exists(to) && QFileInfo(to).canonicalFilePath()!=QFileInfo(join(folder,old)).canonicalFilePath();
            if (taken || !QFile::rename(join(folder,old),to)) SshHosts::warn(this,tr("Rename"),taken?tr("%1 is already there.").arg(next):tr("This computer does not allow it."));
            openHere(folder);
        });
        break;
    }
    case FilePane::Wish::Make:
        name(tr("New folder"),tr("Name"),{},[this,there,folder](const QString &next){
            if (there) return run({{"act","mkdir"},{"path",join(folder,next)}},tr("Creating the folder…"));
            if (!QDir(folder).mkdir(next)) SshHosts::warn(this,tr("New folder"),QFileInfo::exists(join(folder,next))?tr("%1 is already there.").arg(next):tr("This computer does not allow it."));
            openHere(folder);
        });
        break;
    case FilePane::Wish::Mode: {
        if (rows.isEmpty()) return;
        const auto items=QJsonArray::fromStringList(pane->paths(rows));
        name(tr("Permissions"),tr("Permissions as digits, such as 644 for a file or 755 for a folder or program"),rows.first().mode<0?QString():QString::number(rows.first().mode,8),[this,items](const QString &text){
            bool ok=false;
            const int mode=text.toInt(&ok,8);
            if (!ok || text.size()<3 || text.size()>4) return SshHosts::warn(this,tr("Permissions"),tr("Enter three or four digits from 0 to 7."));
            run({{"act","chmod"},{"items",items},{"mode",mode}},tr("Changing permissions…"));
        });
        break;
    }
    }
}
}
