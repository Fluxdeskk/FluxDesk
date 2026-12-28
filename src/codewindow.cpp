#include "codewindow.h"
#include "design.h"
#include "language.h"
#include "parts.h"
#include <QAbstractListModel>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QShortcut>
#include <QScrollBar>
#include <QAbstractItemView>
#include <QStringEncoder>
#include <QStringDecoder>
#include <QStyledItemDelegate>
#include <QToolTip>
#include <QVBoxLayout>
#include <QtConcurrentRun>

namespace flux {
using namespace parts;
namespace {
QPointer<CodeWindow> &theWindow() {static QPointer<CodeWindow> one;return one;}
QString tooLongText() {return tr("A line of more than %1 characters is too much for this window.").arg(QLocale().toString(CodeEditor::longest));}
QKeySequence keys(const char *others,const char *mac) {
#ifdef Q_OS_MACOS
    Q_UNUSED(others)
    return QKeySequence(QString::fromLatin1(mac));
#else
    Q_UNUSED(mac)
    return QKeySequence(QString::fromLatin1(others));
#endif
}
// Small buttons without a frame, as in the line at the bottom.
QPushButton *quiet(const QString &text,const QString &tip={}) {
    auto *b=button(text,"codeQuiet");b->setToolTip(tip);b->setFocusPolicy(Qt::TabFocus);
    return b;
}
QPushButton *symbolButton(ui::Icon icon,const QString &name,const QString &keysText={}) {
    auto *b=button({},"codeTool");
    b->setIcon(ui::glyph(icon));ui::fixIcon(b,18);b->setAccessibleName(name);
    b->setToolTip(keysText.isEmpty()?name:name+"    "+keysText);b->setFocusPolicy(Qt::TabFocus);
    return b;
}
// Return opens what is chosen, where the system has another use for it.
template<class Run> void onReturn(QAbstractItemView *view,Run run) {
    for (const auto key:{Qt::Key_Return,Qt::Key_Enter})
        QObject::connect(new QShortcut(QKeySequence(key),view,nullptr,nullptr,Qt::WidgetShortcut),&QShortcut::activated,view,[view,run]{if (view->currentIndex().isValid()) run(view->currentIndex());});
}
QString when(qint64 ms) {
    const auto t=QDateTime::fromMSecsSinceEpoch(ms);
    const auto days=t.date().daysTo(QDate::currentDate());
    if (days==0) return QLocale().toString(t.time(),QLocale::ShortFormat);
    if (days==1) return tr("Yesterday");
    return QLocale().toString(t.date(),QLocale::ShortFormat);
}
QString indentText(const SharedDoc *doc) {return doc->tabs()?tr("Tabs: %1").arg(doc->indent()):tr("Spaces: %1").arg(doc->indent());}
}

// ---- The list ------------------------------------------------------------------
class DocList final : public QAbstractListModel {
public:
    enum Role { Id=Qt::UserRole, Live, Fresh, Below };
    explicit DocList(SharedDocs *docs,QObject *parent):QAbstractListModel(parent),docs(docs) {
        waiting.setSingleShot(true);waiting.setInterval(250);
        connect(&waiting,&QTimer::timeout,this,[this]{look();});
        connect(docs,&SharedDocs::listChanged,this,[this]{refill();});
        connect(&search,&QFutureWatcher<QSet<QByteArray>>::finished,this,[this]{if (!search.isCanceled()) {inside=search.result();refill();}});
        refill();
    }
    ~DocList() override {search.disconnect();search.waitForFinished();}
    int rowCount(const QModelIndex &parent={}) const override {return parent.isValid()?0:int(rows.size());}
    QVariant data(const QModelIndex &index,int role) const override {
        if (index.row()<0 || index.row()>=rows.size()) return {};
        const auto &e=rows[index.row()];
        switch (role) {
        case Qt::DisplayRole: return e.title;
        case Qt::ToolTipRole: return ui::plainTip(e.title);
        case Qt::AccessibleTextRole: return QStringList{e.title,below(e),e.fresh?tr("New"):QString(),e.live?tr("Shared"):QString()}.filter(QRegularExpression(".")).join(", ");
        case Id: return e.id;
        case Live: return e.live;
        case Fresh: return e.fresh;
        case Below: return below(e);
        }
        return {};
    }
    int rowOf(const QByteArray &id) const {
        for (int i=0;i<rows.size();++i) if (rows[i].id==id) return i;
        return -1;
    }
    void filter(const QString &text) {
        wanted=text.trimmed();inside.clear();
        refill();
        if (wanted.isEmpty()) waiting.stop();else waiting.start();
    }
    QString filterText() const {return wanted;}
private:
    static QString below(const SharedDocs::Entry &e) {
        const auto time=when(e.changed);
        return e.from.isEmpty()?time:tr("%1 · from %2").arg(time,e.from);
    }
    // In the texts as well, away from the window.
    void look() {
        if (search.isRunning()) return void(waiting.start());
        QList<QPair<QByteArray,QString>> files;
        for (const auto &e:docs->entries()) files.append({e.id,docs->path(e.id)});
        search.setFuture(QtConcurrent::run([files,text=wanted]{
            QSet<QByteArray> found;
            for (const auto &[id,path]:files) if (SharedDocs::read(path).contains(text,Qt::CaseInsensitive)) found.insert(id);
            return found;
        }));
    }
    void refill() {
        QList<SharedDocs::Entry> now;
        for (const auto &e:docs->entries()) if (wanted.isEmpty() || e.title.contains(wanted,Qt::CaseInsensitive) || inside.contains(e.id)) now.append(e);
        std::stable_sort(now.begin(),now.end(),[](const auto &a,const auto &b){return a.live>b.live;});
        // Someone may be about to click. Nothing moves unless it has to.
        const bool same=std::equal(now.begin(),now.end(),rows.begin(),rows.end(),[](const auto &a,const auto &b){return a.id==b.id;});
        if (!same) beginResetModel();
        rows=std::move(now);
        if (!same) endResetModel();else if (!rows.isEmpty()) emit dataChanged(index(0),index(int(rows.size())-1));
    }
    SharedDocs *const docs;
    QList<SharedDocs::Entry> rows;
    QString wanted;
    QSet<QByteArray> inside;
    QTimer waiting;
    QFutureWatcher<QSet<QByteArray>> search;
};
namespace {
class DocRow final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &,const QModelIndex &) const override {return {ui::dp(120),ui::dp(50)};}
    void paint(QPainter *p,const QStyleOptionViewItem &option,const QModelIndex &index) const override {
        const auto &c=ui::colors();
        const bool chosen=option.state&QStyle::State_Selected,fresh=index.data(DocList::Fresh).toBool();
        auto box=option.rect;
        if (chosen) p->fillRect(box,c.sideTint);
        else if (option.state&QStyle::State_MouseOver) p->fillRect(box,c.sideHover);
        if (chosen) p->fillRect(QRect(box.left(),box.top(),3,box.height()),c.sideAccent);
        box.adjust(ui::dp(14),ui::dp(7),-ui::dp(12),-ui::dp(6));
        // Green while someone is in it.
        if (index.data(DocList::Live).toBool()) {
            const int side=ui::dp(8);
            p->fillRect(QRect(box.right()-side,box.top()+ui::dp(5),side,side),QColor("#2fbf71"));
            box.setRight(box.right()-ui::dp(16));
        }
        p->setFont(ui::font(14,fresh?QFont::Bold:QFont::DemiBold));p->setPen(chosen || fresh?QColor(Qt::white):c.sideText);
        const int half=box.height()/2;
        p->drawText(QRect(box.left(),box.top(),box.width(),half),Qt::AlignLeft|Qt::AlignVCenter,p->fontMetrics().elidedText(index.data().toString(),Qt::ElideRight,box.width()));
        p->setFont(ui::font(12,QFont::Medium));p->setPen(chosen?QColor("#e9edf3"):c.sideMuted);
        const auto below=fresh?tr("New · %1").arg(index.data(DocList::Below).toString()):index.data(DocList::Below).toString();
        p->drawText(QRect(box.left(),box.top()+half,box.width(),half),Qt::AlignLeft|Qt::AlignVCenter,p->fontMetrics().elidedText(below,Qt::ElideRight,box.width()));
    }
};
}

// ---- Who is there --------------------------------------------------------------
class PeopleBar final : public QWidget {
public:
    std::function<void(quint64,QPoint)> chosen;
    std::function<const CodeTheme &()> theme;
    explicit PeopleBar(QWidget *parent=nullptr):QWidget(parent) {
        setObjectName("codePeople");setFocusPolicy(Qt::TabFocus);setCursor(Qt::PointingHandCursor);setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);
    }
    void show(const QList<DocPerson> &people) {
        all=people;setVisible(all.size()>1);
        QStringList names;for (const auto &p:all) names.append(p.name);
        setAccessibleName(tr("In this document: %1").arg(names.join(", ")));
        updateGeometry();update();
    }
    void limit(int count) {if (std::exchange(most,count)!=count) {updateGeometry();update();}}
    QSize sizeHint() const override {return {shown()*step()+ui::dp(2),ui::dp(32)};}
    QSize minimumSizeHint() const override {return sizeHint();}
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        for (int i=0;i<shown();++i) {
            const auto box=boxOf(i);
            const bool rest=i==most-1 && all.size()>most;
            const auto &person=all[i];
            auto color=rest?ui::colors().muted:theme().person(person.color);
            if (!rest && !person.looks) color.setAlphaF(.45f); // Connected, but not looking.
            p.fillRect(box,color);
            if (person.me && !rest) {p.setPen(QPen(ui::colors().ink,2));p.drawRect(box.adjusted(1,1,-1,-1));}
            p.setFont(ui::font(12,QFont::Bold));p.setPen(rest?ui::colors().surface:theme().dark?QColor(Qt::black):QColor(Qt::white));
            p.drawText(box,Qt::AlignCenter,rest?QString("+%1").arg(all.size()-i):initials(person.name));
        }
        if (hasFocus()) {p.setPen(QPen(ui::colors().accent,2));p.drawRect(rect().adjusted(1,1,-1,-1));}
    }
    void mousePressEvent(QMouseEvent *event) override {
        const int i=int(event->position().x())/step();
        if (i>=0 && i<shown() && chosen) chosen(i==most-1 && all.size()>most?0:all[i].id,mapToGlobal(QPoint(i*step(),height()+2)));
    }
    void keyPressEvent(QKeyEvent *event) override {
        if ((event->key()==Qt::Key_Space || event->key()==Qt::Key_Return) && chosen) return chosen(0,mapToGlobal(QPoint(0,height()+2)));
        QWidget::keyPressEvent(event);
    }
    bool event(QEvent *event) override {
        if (event->type()==QEvent::ToolTip) {
            const auto *help=static_cast<QHelpEvent *>(event);
            const int i=help->pos().x()/step();
            if (i>=0 && i<shown()) {
                const auto &p=all[i];
                QToolTip::showText(help->globalPos(),ui::plainTip((p.me?tr("%1 (you)").arg(p.name):p.name)+(p.owner?" · "+tr("made this document"):QString())+(p.edits?QString():" · "+tr("only looks"))),this);
            }
            return true;
        }
        return QWidget::event(event);
    }
private:
    static QString initials(const QString &name) {
        const auto words=name.split(' ',Qt::SkipEmptyParts);
        QString s;
        for (const auto &w:words) if (s.size()<2 && w[0].isLetterOrNumber()) s+=w[0].toUpper();
        return s.isEmpty()?name.left(1).toUpper():s;
    }
    int step() const {return ui::dp(34);}
    int shown() const {return int(std::min<qsizetype>(all.size(),most));}
    QRect boxOf(int i) const {return {i*step(),ui::dp(1),ui::dp(30),ui::dp(30)};}
    QList<DocPerson> all;
    int most=6;
};

// ---- The window ------------------------------------------------------------------
CodeWindow *CodeWindow::now() {return theWindow();}
static CodeWindow &made() {
    if (!theWindow()) {
        theWindow()=new CodeWindow(&SharedDocs::here());theWindow()->setAttribute(Qt::WA_DeleteOnClose);
        // Whatever ends the app, the window goes before the documents and the application itself.
        QObject::connect(qApp,&QCoreApplication::aboutToQuit,theWindow(),[]{delete theWindow();});
    }
    return *theWindow();
}
void CodeWindow::present() {
#ifdef Q_OS_MACOS
    // A window that may fill the screen itself opens on a desktop of its own,
    // and takes the remote screen away with it. One that may not stays above.
    const auto tops=QApplication::topLevelWidgets();
    const bool above=std::any_of(tops.begin(),tops.end(),[this](const QWidget *w){return w!=this && w->isVisible() && w->isFullScreen();});
    if (!isFullScreen() && windowFlags().testFlag(Qt::WindowFullscreenButtonHint)==above) {
        setWindowFlag(Qt::WindowFullscreenButtonHint,!above);
        setWindowFlag(Qt::CustomizeWindowHint,above); // Qt goes by the one before only with this.
    }
#endif
    if (isMinimized()) showNormal();else show();
    raise();activateWindow();
    edit->setFocus();
}
void CodeWindow::open(DocLine *with) {
    auto &w=made();
    w.remember();
    const auto whose=w.whose();
    w.circle=with;w.forViewers=!with;w.computer=with?with->name():QString();
    const bool same=w.doc() && !whose.isEmpty() && whose==w.whose();
    auto *now=w.doc();
    auto *latest=w.docs->latest(with);
    // What is new comes first, then what is open with them already.
    if (latest && latest->isNew()) w.setDoc(latest);
    else if (now && now->live() && now->sharedWith(with)) {}
    else {
        // One that goes on with them in a moment, after a new connection.
        QStringList names;
        if (with) names.append(with->name());else for (const auto &line:w.docs->viewersHere()) names.append(line->name());
        const auto later=now?now->awaited():QStringList();
        const bool soon=now && !now->live() && std::any_of(names.begin(),names.end(),[&](const QString &name){return later.contains(name);});
        const auto last=w.before();
        auto *page=last.doc.isEmpty()?nullptr:w.docs->open(last.doc);
        // One that already waits for them, or the one that was open the last time. Anything else that is
        // open is not for them. Only the first time there is a new one, unless an empty page is left over.
        if (auto *waits=w.waitingFor(with)) w.setDoc(waits);
        else if (soon) {}
        else if (page && (page->live()?page->sharedWith(with):same || !latest)) w.resume(page,last.seen);
        else if (latest) w.setDoc(latest);
        else if (auto *empty=now && !now->size() && now->mine() && !now->live() && !now->everShared()?now:w.unused()) {w.give(empty);w.setDoc(empty);}
        else w.begin();
    }
    w.refresh();w.present();
}
QString CodeWindow::whose() const {
    // The viewers of this computer see its screen, so nobody gets to see a page of somebody else.
    QStringList names;
    if (!forViewers) names.append(computer);
    else for (const auto &line:docs->viewersHere()) names.append(line->name());
    names.removeAll(QString());names.sort();
    if (names.isEmpty()) return {};
    return "code/with/"+QString::fromLatin1(QCryptographicHash::hash(((forViewers?"viewers\n":"computer\n")+names.join('\n')).toUtf8(),QCryptographicHash::Sha256).toHex().left(24));
}
CodeWindow::Before CodeWindow::before() const {
    const auto key=whose();
    const auto parts=key.isEmpty()?QStringList():QSettings().value(key).toString().split(' ');
    return parts.size()==2?Before{QByteArray::fromHex(parts[0].toLatin1()),parts[1].toLongLong()}:Before{};
}
void CodeWindow::remember() {
    auto *d=doc();
    if (!d) return;
    QSettings s;
    // Not for ever, and not without end.
    const auto put=[&s](const QString &group,const QString &key,const QString &value) {
        s.beginGroup(group);
        const auto all=s.childKeys();
        if (all.size()>=300 && !all.contains(key)) s.remove(QString());
        s.setValue(key,value);
        s.endGroup();
    };
    const auto at=edit->spot();
    put("code/places",QString::fromLatin1(d->id.toHex()),QString("%1 %2 %3").arg(at.head).arg(at.tail).arg(at.top));
    if (const auto key=whose();!key.isEmpty()) {
        const auto last=before();
        const auto seen=d->live()?d->changedAt():last.doc==d->id?last.seen:0;
        put("code/with",key.section('/',-1),QString("%1 %2").arg(QString::fromLatin1(d->id.toHex())).arg(seen));
    }
}
void CodeWindow::resume(SharedDoc *page,qint64 seen) {
    setDoc(page);
    if (doc()!=page || page->live() || page->loading() || docs->asking(page)) return;
    QStringList names;
    if (forViewers) for (const auto &line:docs->viewersHere()) names.append(line->name());else names.append(computer);
    const auto later=page->awaited();
    if (std::any_of(names.begin(),names.end(),[&](const QString &name){return later.contains(name);})) return; // It goes on by itself.
    // They had all of it, so nothing goes to them that was written for nobody.
    if ((seen && page->changedAt()==seen) || (!page->size() && page->mine() && !page->everShared())) return give(page);
    for (const auto &c:docs->circles()) if (forViewers?!c.line:circle && c.line==circle) {
        if (c.able || c.pending) tell(tr("%1 does not see this page now.").arg(names.join(", ")),tr("Go on together"),[this,id=page->id]{if (doc() && doc()->id==id) {give(doc());refresh();}});
        break;
    }
}
SharedDoc *CodeWindow::unused() const {
    for (const auto &e:docs->entries()) if (!e.size && e.from.isEmpty() && !e.live && !e.fresh)
        if (auto *d=docs->open(e.id);d && d->mine() && !d->everShared() && !d->size() && d->file.isEmpty() && d->title().startsWith(SharedDocs::tr("Untitled"))) return d;
    return nullptr;
}
SharedDoc *CodeWindow::waitingFor(const DocLine *with) const {
    for (auto it=waits.crbegin();it!=waits.crend();++it) if (with?!it->viewers && it->whom.value(0)==with:it->viewers) if (auto *doc=docs->open(it->doc)) return doc;
    return nullptr;
}
bool CodeWindow::isWaiting(const SharedDoc *doc) const {return std::any_of(waits.begin(),waits.end(),[doc](const Waiting &w){return w.doc==doc->id;});}
void CodeWindow::give(SharedDoc *doc) {
    // After a new connection another line leads to the same computer.
    if (!forViewers && !circle && !computer.isEmpty()) circle=docs->lineTo(computer);
    if (!isWaiting(doc)) waits.append({doc->id,forViewers?docs->viewersHere():QList<QPointer<DocLine>>{circle},forViewers});
    hand();
}
void CodeWindow::hand() {
    if (!forViewers && !circle && !computer.isEmpty()) circle=docs->lineTo(computer);
    const auto all=std::exchange(waits,{});
    for (const auto &w:all) {
        DocLine *ready=nullptr;
        bool open=false;
        for (const auto &line:w.whom) if (line) {
            if (line->ready()) ready=line;
            open|=line->pending();
        }
        if (ready) {if (auto *doc=docs->open(w.doc)) docs->share(doc,w.viewers?nullptr:ready,true);}
        else if (open) waits.append(w);
        // Otherwise they left, or cannot take part, and the window says so. What is written stays here, whoever comes next.
    }
}
void CodeWindow::openDoc(const QByteArray &id) {
    auto &w=made();
    if (auto *doc=w.docs->open(id)) w.setDoc(doc);
    w.present();
}
void CodeWindow::openAll() {
    auto &w=made();
    if (!w.doc()) {
        const auto last=QByteArray::fromHex(QSettings().value("code/last").toByteArray());
        if (auto *doc=last.isEmpty()?nullptr:w.docs->open(last)) w.setDoc(doc);
    }
    w.present();
}
CodeWindow::CodeWindow(SharedDocs *docs,QWidget *parent):QWidget(parent,Qt::Window),docs(docs),edit(new CodeEditor),list(new DocList(docs,this)) {
    setObjectName("codeWindow");setWindowTitle(tr("Shared code"));setAcceptDrops(true);
    setMinimumSize(480,340);
    if (auto *screen=QGuiApplication::primaryScreen()) resize(QSize(1120,740).boundedTo(screen->availableSize()*9/10));
    if (const auto saved=QSettings().value("code/geometry").toByteArray();!saved.isEmpty()) restoreGeometry(saved);
    menu=new QMenu(this);shares=new QMenu(this);
    auto *root=horizontal(this,0);
    split=new QSplitter;split->setChildrenCollapsible(false);split->setHandleWidth(1);root->addWidget(split);
    side=sidePane();split->addWidget(side);
    auto *work=new QWidget;work->setObjectName("codeWork");split->addWidget(work);
    split->setStretchFactor(0,0);split->setStretchFactor(1,1);
    sideChosen=QSettings().contains("code/side");
    sideWidth=sideChosen?QSettings().value("code/side").toInt():sideNeeds();
    split->setSizes({sideWidth,std::max(ui::dp(400),width()-sideWidth)});
    connect(split,&QSplitter::splitterMoved,this,[this]{sideWidth=side->width();sideChosen=true;fit();});
    auto *v=column(work,0,0);
    v->addWidget(header());
    notice=frame("sshNotice");
    auto *bar=horizontal(notice,10);bar->setContentsMargins(14,8,8,8);
    noticeText=label({},"text");noticeText->setWordWrap(true);bar->addWidget(noticeText,1);
    noticeButton=button({});bar->addWidget(noticeButton);
    refuse=button(tr("Decline"));refuse->hide();bar->addWidget(refuse);
    connect(refuse,&QPushButton::clicked,this,[this]{if (doc()) this->docs->decline(doc());});
    connect(noticeButton,&QPushButton::clicked,this,[this]{
        if (const auto run=std::exchange(toldRun,{})) {told.clear();showNotice();return run();}
        if (!doc()) return;
        if (auto *line=this->docs->asking(doc())) {this->docs->share(doc(),line,true);refresh();}
        else setDoc(this->docs->duplicate(doc())); // Only looking, so a copy to write in.
        edit->setFocus();
    });
    v->addWidget(notice);notice->hide();
    stage=new QStackedWidget;stage->addWidget(nothing());stage->addWidget(edit);v->addWidget(stage,1);
    v->addWidget(finder=searchBar());finder->hide();
    v->addWidget(foot=statusBar());
    actions();
    edit->setLook(CodeLook::load());
    people->theme=[this]()->const CodeTheme & {return edit->theme();};
    people->chosen=[this](quint64 id,QPoint at){personMenu(id,at);};
    telling.setSingleShot(true);
    connect(&telling,&QTimer::timeout,this,[this]{told.clear();toldRun={};showNotice();});
    connect(edit,&CodeEditor::moved,this,&CodeWindow::showPlace);
    connect(edit,&CodeEditor::languageChanged,this,&CodeWindow::showPlace);
    connect(edit,&CodeEditor::matchesChanged,this,&CodeWindow::showMatches);
    connect(edit,&CodeEditor::lookChanged,this,&CodeWindow::keepLook);
    connect(edit,&CodeEditor::filesDropped,this,&CodeWindow::openFiles);
    connect(edit,&CodeEditor::locked,this,[this]{
        if (doc() && !doc()->loading()) ui::announce(this,tr("You can only look at this document."));
        notice->setProperty("pressed",true);showNotice();
    });
    connect(edit,&CodeEditor::overlong,this,[this](bool shown){
        if (shown) setDoc(nullptr);
        tell(tooLongText());
    },Qt::QueuedConnection);
    connect(docs,&SharedDocs::circlesChanged,this,[this]{hand();refresh();});
    connect(docs,&SharedDocs::listChanged,this,[this]{
        // The list was made again. What is open stays marked in it.
        const auto id=!listAt.isEmpty()?std::exchange(listAt,{}):doc() && !view->hasFocus()?doc()->id:QByteArray();
        if (const int row=id.isEmpty()?-1:list->rowOf(id);row>=0 && view->currentIndex().row()!=row) view->setCurrentIndex(list->index(row));
        else if (!doc()) view->clearSelection();
        if (const int top=std::exchange(listTop,-1);top>=0) view->verticalScrollBar()->setValue(top);
    });
    connect(docs,&SharedDocs::arrived,this,[this](SharedDoc *news,DocLine *line){
        // Nothing is lost by turning to it from a page that is still empty.
        if (!doc() || (!doc()->size() && doc()->mine() && !doc()->people().value(1).id)) {setDoc(news);return;}
        if (news==doc()) return;
        tell(tr("%1 shares “%2” with you.").arg(line->name(),news->title()),tr("Open"),[this,id=news->id]{if (auto *d=this->docs->open(id)) setDoc(d);});
    });
    refresh();fit();
}
CodeWindow::~CodeWindow() {
    ui::silenceDialogs(this);
    // The document tells that nobody looks at it here anymore, but not to a window that is going.
    if (auto *d=doc()) d->disconnect(this);
    edit->disconnect(this);docs->disconnect(this);
    edit->setDoc(nullptr);
}
QWidget *CodeWindow::sidePane() {
    auto *pane=frame("side");pane->setMinimumWidth(ui::dp(180));
    auto *v=column(pane,0,0);
    auto *top=horizontal(nullptr,8);top->setContentsMargins(14,14,12,10);v->addLayout(top);
    auto *name=new Elided(tr("Shared code"),"codeSideTitle");top->addWidget(name,1);
    newButton=button({},"codeSideButton");newButton->setIcon(ui::glyph(ui::Icon::Plus,ui::Tone::Side));ui::fixIcon(newButton,18);
    newButton->setAccessibleName(tr("New document"));top->addWidget(newButton);
    auto *open=button({},"codeSideButton");open->setIcon(ui::glyph(ui::Icon::Folder,ui::Tone::Side));ui::fixIcon(open,18);
    open->setAccessibleName(tr("Open a file"));open->setToolTip(tr("Open a file")+"    "+QKeySequence(QKeySequence::Open).toString(QKeySequence::NativeText));top->addWidget(open);
    // Whose window this is.
    auto *device=new Elided(Saved::ownName()+"  ·  "+Saved::ownId(),"footText");device->setToolTip(ui::plainTip(tr("This computer")+": "+Saved::ownName()+" ("+Saved::ownId()+")"));
    auto *deviceRow=horizontal(nullptr,0);deviceRow->setContentsMargins(14,0,12,10);deviceRow->addWidget(device,1);v->addLayout(deviceRow);
    connect(newButton,&QPushButton::clicked,this,[this]{begin();edit->setFocus();});
    connect(open,&QPushButton::clicked,this,&CodeWindow::chooseFiles);
    filter=new QLineEdit;filter->setObjectName("codeFilter");filter->setPlaceholderText(tr("Search names and text"));filter->setAccessibleName(tr("Search"));
    filter->setClearButtonEnabled(true);
    auto *box=horizontal(nullptr,0);box->setContentsMargins(12,0,12,10);box->addWidget(filter);v->addLayout(box);
    connect(filter,&QLineEdit::textChanged,this,[this](const QString &text){
        list->filter(text);
        // Another list, so nothing of the earlier one's place counts.
        listTop=-1;listAt.clear();
        if (const int row=doc()?list->rowOf(doc()->id):-1;row>=0) view->setCurrentIndex(list->index(row));
    });
    view=new QListView;view->setObjectName("codeList");view->setAccessibleName(tr("Documents on this computer"));
    view->setModel(list);view->setItemDelegate(new DocRow(view));view->setFrameShape(QFrame::NoFrame);view->setMouseTracking(true);
    view->setUniformItemSizes(true);view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);view->setContextMenuPolicy(Qt::CustomContextMenu);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);v->addWidget(view,1);
    const auto show=[this](const QModelIndex &index){
        const auto id=index.data(DocList::Id).toByteArray();
        if (id.isEmpty() || (doc() && doc()->id==id)) return;
        if (auto *d=docs->open(id)) {setDoc(d);if (narrow) side->hide();}
        else tell(tr("This document cannot be read."));
    };
    connect(view,&QListView::clicked,this,show);connect(view,&QListView::activated,this,show);
#ifdef Q_OS_MACOS
    onReturn(view,show); // Which is for renaming there.
#endif
    // Where someone looks, and what they chose with the keys, stays while the list is made again.
    connect(list,&QAbstractItemModel::modelAboutToBeReset,this,[this]{listTop=view->verticalScrollBar()->value();listAt=view->hasFocus()?view->currentIndex().data(DocList::Id).toByteArray():QByteArray();});
    connect(view,&QListView::customContextMenuRequested,this,&CodeWindow::listMenu);
    auto *by=maker();by->setObjectName("codeMaker");by->setContentsMargins(14,8,12,10);v->addWidget(by);
    // As wide as its title in every language, until someone moves the edge.
    sideNeeds=[name,top,buttons=QList<QWidget *>{newButton,open}]{
        name->ensurePolished();
        int all=name->fontMetrics().horizontalAdvance(tr("Shared code"))+top->contentsMargins().left()+top->contentsMargins().right()+4;
        for (auto *b:buttons) {b->ensurePolished();all+=b->sizeHint().width()+top->spacing();}
        return qBound(ui::dp(250),all,ui::dp(320));
    };
    return pane;
}
QWidget *CodeWindow::header() {
    auto *bar=new QWidget;bar->setObjectName("codeHeader");
    auto *h=top=horizontal(bar,8);h->setContentsMargins(10,9,12,9);
    listButton=symbolButton(ui::Icon::Sliders,tr("Show or hide the list"));listButton->setIcon(ui::glyph(ui::Icon::Window));h->addWidget(listButton);
    connect(listButton,&QPushButton::clicked,this,[this]{side->setVisible(!side->isVisible());fit();});
    auto *names=column(nullptr,0,0);h->addLayout(names,1);
    title=new QLineEdit;title->setObjectName("codeTitle");title->setAccessibleName(tr("Name of the document"));title->setMaxLength(200);names->addWidget(title);
    about=new Elided({},"codeAbout");about->setTextFormat(Qt::PlainText);names->addWidget(about);
    connect(title,&QLineEdit::editingFinished,this,[this]{named();refresh();});
    connect(title,&QLineEdit::returnPressed,this,[this]{edit->setFocus();});
    people=new PeopleBar;h->addWidget(people);
    viewOnly=new ui::Switch(tr("View only"));viewOnly->setObjectName("codeViewOnly");h->addWidget(viewOnly);
    connect(viewOnly,&QCheckBox::clicked,this,[this](bool on){if (doc()) doc()->setEveryoneEdits(!on);});
    shareButton=button(tr("Share"),"codeShare");shareButton->setIcon(ui::glyph(ui::Icon::Users,ui::Tone::OnAccent,ui::Tone::OnAccent));ui::fixIcon(shareButton,17,24);h->addWidget(shareButton);
    connect(shareButton,&QPushButton::clicked,this,[this]{shareMenu();shares->popup(shareButton->mapToGlobal(QPoint(0,shareButton->height()+2)));});
    look=symbolButton(ui::Icon::Sliders,tr("Look and defaults"),keys("Ctrl+,","Ctrl+,").toString(QKeySequence::NativeText));h->addWidget(look);
    connect(look,&QPushButton::clicked,this,&CodeWindow::settings);
    more=symbolButton(ui::Icon::More,tr("More"));h->addWidget(more);
    connect(more,&QPushButton::clicked,this,[this]{menu->popup(more->mapToGlobal(QPoint(more->width()-menu->sizeHint().width(),more->height()+2)));});
    return bar;
}
// Only what was typed counts. Someone else may have given it another name meanwhile.
void CodeWindow::named() {
    if (doc() && title->isModified() && !title->text().trimmed().isEmpty()) doc()->setTitle(title->text());
    title->setModified(false);
}
QWidget *CodeWindow::nothing() {
    auto *page=new QWidget;page->setObjectName("codeWork");
    auto *v=column(page,16,14);v->addStretch(2);
    auto *box=column(nullptr,0,12);auto *line=horizontal(nullptr,0);line->addStretch();line->addLayout(box);line->addStretch();v->addLayout(line);v->addStretch(3);
    auto *sign=tile(ui::Icon::Code,52,27);auto *row=horizontal(nullptr,0);row->addWidget(sign);row->addStretch();box->addLayout(row);
    box->addWidget(label(tr("Write code together"),"heading"));
    auto *text=label(tr("Everyone in a session sees every letter as it is typed, and can write too. Documents stay on this computer until you delete them."),"note");
    text->setMaximumWidth(ui::dp(420));text->setMinimumWidth(ui::dp(240));box->addWidget(text);
    auto *buttons=startRow=horizontal(nullptr,10);box->addLayout(buttons);
    auto *fresh=button(tr("New document"),"primary"),*file=button(tr("Open a file"));
    buttons->addWidget(fresh);buttons->addWidget(file);buttons->addStretch();
    connect(fresh,&QPushButton::clicked,this,[this]{begin();edit->setFocus();});connect(file,&QPushButton::clicked,this,&CodeWindow::chooseFiles);
    return scrolling(page); // A small window with large text has no room for all of it.
}
QWidget *CodeWindow::searchBar() {
    auto *bar=new QWidget;bar->setObjectName("codeHeader");
    auto *v=column(bar,0,6);v->setContentsMargins(12,8,12,8);
    auto *h=horizontal(nullptr,6);v->addLayout(h);
    findRows=v;findRow=h;
    wanted=new QLineEdit;wanted->setPlaceholderText(tr("Find"));wanted->setAccessibleName(tr("Find"));wanted->setClearButtonEnabled(true);h->addWidget(wanted,1);
    const auto option=[&](const QString &text,const QString &name){
        auto *b=button(text,"codeOption");b->setCheckable(true);b->setToolTip(name);b->setAccessibleName(name);b->setFocusPolicy(Qt::TabFocus);h->addWidget(b);
        connect(b,&QPushButton::toggled,this,[this]{edit->search({wanted->text(),cases->isChecked(),words->isChecked(),pattern->isChecked()});});
        return b;
    };
    cases=option("Aa",tr("Capital and small letters count"));words=option("ab|",tr("Whole words"));pattern=option(".*",tr("Regular expression"));
    count=label({},"codePlace");count->setMinimumWidth(ui::dp(74));h->addWidget(count);
    auto *back=symbolButton(ui::Icon::ArrowUp,tr("Previous"),QKeySequence(QKeySequence::FindPrevious).toString(QKeySequence::NativeText));
    auto *next=symbolButton(ui::Icon::Down,tr("Next"),QKeySequence(QKeySequence::FindNext).toString(QKeySequence::NativeText));
    auto *shut=symbolButton(ui::Icon::Close,tr("Close"),"Esc");
    for (auto *b:{back,next,shut}) h->addWidget(b);
    connect(back,&QPushButton::clicked,this,[this]{edit->step(true);});connect(next,&QPushButton::clicked,this,[this]{edit->step(false);});
    connect(shut,&QPushButton::clicked,this,[this]{findBar(false);});
    connect(wanted,&QLineEdit::textChanged,this,[this](const QString &text){edit->search({text,cases->isChecked(),words->isChecked(),pattern->isChecked()});});
    connect(wanted,&QLineEdit::returnPressed,this,[this]{edit->step(QApplication::keyboardModifiers()&Qt::ShiftModifier);});
    replacer=new QWidget;v->addWidget(replacer);
    auto *r=horizontal(replacer,6);r->setContentsMargins(0,0,0,0);
    with=new QLineEdit;with->setPlaceholderText(tr("Replace with"));with->setAccessibleName(tr("Replace with"));r->addWidget(with,1);
    again=button(tr("Replace"));every=button(tr("Replace all"));r->addWidget(again);r->addWidget(every);
    connect(again,&QPushButton::clicked,this,[this]{edit->replaceOne(with->text());});
    connect(with,&QLineEdit::returnPressed,again,&QPushButton::click);
    connect(every,&QPushButton::clicked,this,[this]{const int n=edit->replaceAll(with->text());count->setText(n<0?tr("Too complex to search"):tr("%1 replaced").arg(n));});
    return bar;
}
QWidget *CodeWindow::statusBar() {
    auto *bar=new QWidget;bar->setObjectName("codeFoot");
    auto *h=horizontal(bar,2);h->setContentsMargins(12,3,8,3);
    place=label({},"codePlace");place->setWordWrap(false);h->addWidget(place);
    h->addStretch();
    state=label({},"codePlace");state->setWordWrap(false);h->addWidget(state);h->addSpacing(8);
    language=quiet({},tr("Language of the document"));indent=quiet({},tr("How lines are indented"));ends=quiet({},tr("How lines end in files: LF on Mac and Linux, CRLF on Windows"));
    for (auto *b:{indent,ends,language}) h->addWidget(b);
    connect(language,&QPushButton::clicked,this,&CodeWindow::languageMenu);
    connect(indent,&QPushButton::clicked,this,&CodeWindow::indentMenu);
    connect(ends,&QPushButton::clicked,this,[this]{if (doc()) doc()->setCrlf(!doc()->crlf());});
    return bar;
}
void CodeWindow::actions() {
    const auto act=[this](QMenu *in,const QString &text,QKeySequence keys,bool writes,auto run) {
        auto *a=in->addAction(text,this,run);
        if (!keys.isEmpty()) {a->setShortcut(keys);a->setShortcutContext(Qt::WindowShortcut);addAction(a);}
        if (writes) writing.append(a);
        return a;
    };
    auto *fresh=act(menu,tr("New document"),QKeySequence::New,false,[this]{begin();edit->setFocus();});
    newButton->setToolTip(tr("New document")+"    "+fresh->shortcut().toString(QKeySequence::NativeText));
    act(menu,tr("Open a file…"),QKeySequence::Open,false,[this]{chooseFiles();});
    menu->addSeparator();
    act(menu,tr("Save to a file"),QKeySequence::Save,false,[this]{save(false);});
    act(menu,tr("Save to another file…"),QKeySequence("Ctrl+Shift+S"),false,[this]{save(true);});
    act(menu,tr("Copy all text"),{},false,[this]{if (doc()) {QApplication::clipboard()->setText(doc()->text());tell(tr("All text is on the clipboard."));}});
    act(menu,tr("Make a copy"),{},false,[this]{if (doc()) setDoc(docs->duplicate(doc()));});
    act(menu,tr("Rename"),QKeySequence(Qt::Key_F2),true,[this]{rename();});
    act(menu,tr("Delete…"),{},false,[this]{if (doc()) removeDoc(doc()->id);});
    menu->addSeparator();
    act(menu,tr("Find…"),QKeySequence::Find,false,[this]{findBar(true);});
    act(menu,tr("Replace…"),keys("Ctrl+H","Ctrl+Alt+F"),true,[this]{findBar(true,true);});
    act(menu,tr("Find next"),QKeySequence::FindNext,false,[this]{edit->step(false);});
    act(menu,tr("Find previous"),QKeySequence::FindPrevious,false,[this]{edit->step(true);});
    act(menu,tr("Go to line…"),keys("Ctrl+G","Meta+G"),false,[this]{goToLine();});
    auto *lines=menu->addMenu(tr("Lines"));
    act(lines,tr("Comment on or off"),QKeySequence(Qt::CTRL|Qt::Key_Slash),true,[this]{edit->toggleComment();});
    act(lines,tr("Indent"),QKeySequence(Qt::CTRL|Qt::Key_BracketRight),true,[this]{edit->indent(true);});
    act(lines,tr("Indent less"),QKeySequence(Qt::CTRL|Qt::Key_BracketLeft),true,[this]{edit->indent(false);});
    act(lines,tr("Move up"),QKeySequence(Qt::ALT|Qt::Key_Up),true,[this]{edit->moveLines(false);});
    act(lines,tr("Move down"),QKeySequence(Qt::ALT|Qt::Key_Down),true,[this]{edit->moveLines(true);});
    act(lines,tr("Copy up"),QKeySequence(Qt::ALT|Qt::SHIFT|Qt::Key_Up),true,[this]{edit->copyLines(false);});
    act(lines,tr("Copy down"),QKeySequence(Qt::ALT|Qt::SHIFT|Qt::Key_Down),true,[this]{edit->copyLines(true);});
    act(lines,tr("Delete lines"),QKeySequence(Qt::CTRL|Qt::SHIFT|Qt::Key_K),true,[this]{edit->deleteLines();});
    menu->addSeparator();
    const auto zoom=[this](int step){auto l=edit->look();l.size=step?l.size+step:CodeLook().size;edit->setLook(l);keepLook();};
    act(menu,tr("Larger text"),QKeySequence(Qt::CTRL|Qt::Key_Equal),false,[zoom]{zoom(1);})->setShortcuts({QKeySequence(Qt::CTRL|Qt::Key_Equal),QKeySequence(Qt::CTRL|Qt::Key_Plus)});
    act(menu,tr("Smaller text"),QKeySequence(Qt::CTRL|Qt::Key_Minus),false,[zoom]{zoom(-1);});
    act(menu,tr("Normal text"),QKeySequence(Qt::CTRL|Qt::Key_0),false,[zoom]{zoom(0);});
    menu->addSeparator();
    act(menu,tr("Look and defaults…"),QKeySequence(Qt::CTRL|Qt::Key_Comma),false,[this]{settings();});
    act(menu,tr("Close window"),QKeySequence::Close,false,[this]{close();});
    auto *stop=new QAction(this);stop->setShortcut(Qt::Key_Escape);stop->setShortcutContext(Qt::WindowShortcut);addAction(stop);
    connect(stop,&QAction::triggered,this,[this]{
        // The name stays as it was. One handler for all, as two for the same key would do nothing.
        if (title->hasFocus()) {title->setModified(false);edit->setFocus();refresh();}
        else if (finder->isVisible()) findBar(false);else if (!told.isEmpty()) {told.clear();toldRun={};showNotice();}
    });
}

// ---- What it shows ---------------------------------------------------------------
void CodeWindow::setDoc(SharedDoc *next) {
    if (doc()==next) return refresh();
    if (next && CodeEditor::tooLong(next->text())) return tell(tooLongText());
    remember();
    named(); // It is for the one that was open.
    if (title->hasFocus()) edit->setFocus();
    if (auto *old=doc()) old->disconnect(this);
    told.clear();toldRun={};late=false;
    edit->setDoc(next);wasLive=next && next->live();
    if (next) {
        const auto at=QSettings().value("code/places/"+QString::fromLatin1(next->id.toHex())).toString().split(' ');
        if (at.size()==3) edit->setSpot({at[0].toInt(),at[1].toInt(),at[2].toInt()});
        remember();
    }
    stage->setCurrentIndex(next?1:0);
    if (next) {
        QSettings().setValue("code/last",next->id.toHex());
        for (auto signal:{&SharedDoc::traitsChanged,&SharedDoc::accessChanged,&SharedDoc::peopleChanged,&SharedDoc::sharingChanged,&SharedDoc::problemChanged}) connect(next,signal,this,&CodeWindow::refresh);
        connect(next,&SharedDoc::refused,this,[this,next](const QByteArray &copy){
            const auto *kept=copy.isEmpty()?nullptr:docs->open(copy);
            late=!kept;
            if (kept) tell(tr("%1 turned this to view only. What you wrote meanwhile is in %2.").arg(next->owner(),kept->title()),tr("Open"),[this,copy]{if (auto *d=docs->open(copy)) setDoc(d);});
            showNotice();
        });
        connect(next,&QObject::destroyed,this,[this]{stage->setCurrentIndex(0);refresh();});
    }
    if (const int row=next?list->rowOf(next->id):-1;row>=0) view->setCurrentIndex(list->index(row));
    refresh();
}
SharedDoc *CodeWindow::begin() {
    auto *next=docs->create();
    // Whoever this window was opened for gets it at once. It is empty still.
    if (forViewers || circle || !computer.isEmpty()) give(next);
    setDoc(next);
    return next;
}
QString CodeWindow::withWhom() const {
    QStringList names;
    for (const auto &c:docs->circles()) if (c.able && doc()->sharedWith(c.line)) names.append(c.label());
    return names.join(", ");
}
void CodeWindow::refresh() {
    auto *d=doc();
    if (const bool live=d && d->live();std::exchange(wasLive,live) && !live && d) {
        // Until now they had everything.
        if (const auto key=whose();!key.isEmpty() && before().doc==d->id) QSettings().setValue(key,QString("%1 %2").arg(QString::fromLatin1(d->id.toHex())).arg(d->changedAt()));
    }
    for (QWidget *w:{static_cast<QWidget *>(title),static_cast<QWidget *>(about),static_cast<QWidget *>(shareButton),static_cast<QWidget *>(viewOnly),foot}) w->setVisible(d);
    people->show(d?d->people():QList<DocPerson>());
    for (auto *a:std::as_const(writing)) a->setEnabled(d && d->editable());
    // The other computer has such a window, too, and shows it in the picture of a session.
    const auto here=" · "+Saved::ownName()+" ("+Saved::ownId()+")";
    if (!d) {setWindowTitle(tr("Shared code")+here);showNotice();return;}
    if (!title->hasFocus() || !d->editable()) {title->setText(d->title());title->setCursorPosition(0);} // Its beginning says more than its end.
    title->setReadOnly(!d->editable());
    setWindowTitle(tr("%1 – Shared code").arg(d->title())+here);
    const auto whoViews=[this]{for (const auto &c:docs->circles()) if (!c.line) return c.name;return QString();};
    const auto who=d->live()?withWhom():QString(),later=d->awaited().join(", ");
    about->say(d->loading()?tr("On its way here…"):!who.isEmpty()?tr("Live with %1").arg(who):isWaiting(d)?tr("Waiting for %1 to answer…").arg(forViewers?whoViews():computer):
        !later.isEmpty()?tr("Goes on with %1 when you connect again").arg(later):d->everShared()?tr("Not shared now. Others may have a copy."):tr("Only on this computer"));
    shareButton->setText(d->live()?tr("Shared"):tr("Share"));
    const QSignalBlocker block(viewOnly);
    viewOnly->setChecked(!d->everyoneEdits());viewOnly->setEnabled(d->mine());
    viewOnly->setToolTip(d->mine()?tr("While this is on, only you can write. Others see all of it and can copy it."):ui::plainTip(tr("%1 made this document and decides who can write.").arg(d->owner())));
    showPlace();showNotice();fit();
}
void CodeWindow::showPlace() {
    auto *d=doc();
    if (!d) return;
    const auto c=edit->textCursor();
    const int chosen=std::abs(c.position()-c.anchor());
    place->setText(tr("Line %1, column %2").arg(c.blockNumber()+1).arg(c.positionInBlock()+1)+(chosen?"  ·  "+tr("%1 selected").arg(QLocale().toString(chosen)):QString()));
    language->setText(edit->language().name+(d->language().isEmpty() && !edit->language().id.isEmpty()?" · "+tr("automatic"):QString()));
    indent->setText(indentText(d));ends->setText(d->crlf()?"CRLF":"LF");
    for (auto *b:{language,indent,ends}) b->setEnabled(d->editable());
    state->setText(d->problem().isEmpty()?tr("Saved on this computer"):tr("Could not save this."));
    fitFoot();
    if (finder->isVisible()) showMatches();
}
void CodeWindow::showMatches() {
    const int all=edit->matchCount(),now=edit->matchIndex();
    count->setText(wanted->text().isEmpty()?QString():edit->badPattern()?tr("Not a valid expression"):edit->hardPattern()?tr("Too complex to search"):!all?tr("Nothing found"):now?tr("%1 of %2").arg(now).arg(all):tr("%1 found").arg(all));
    for (auto *b:{again,every}) b->setEnabled(all && doc() && doc()->editable());
}
void CodeWindow::tell(const QString &text,const QString &action,std::function<void()> run) {
    told=text;toldAction=action;toldRun=std::move(run);
    telling.start(toldRun?20000:4500);
    showNotice();
    ui::announce(this,text);
}
void CodeWindow::showNotice() {
    auto *d=doc();
    QString text,action;
    bool asks=false;
    if (!told.isEmpty()) {text=told;if (toldRun) action=toldAction;}
    else if (d && !d->problem().isEmpty()) text=tr("Could not save %1.").arg(d->title())+' '+d->problem();
    else if (const auto *line=d?docs->asking(d):nullptr) {
        text=tr("%1 wants to go on with this document. What you wrote since then goes to them as well.").arg(line->name());
        action=tr("Go on together");asks=true;
    } else if (const auto name=d?docs->asked(d):QString();!name.isEmpty()) text=tr("%1 has this document already. Someone there has to agree before you go on together.").arg(name);
    else if (d && !d->loading() && !d->editable()) {
        text=late?tr("%1 turned this to view only. Your last change came too late.").arg(d->owner()):tr("View only. %1 decides who can write.").arg(d->owner());
        action=tr("Make a copy");
    } else if (d && !d->live()) {
        // Whoever this was opened for may have a FluxDesk that does not know this yet.
        for (const auto &c:docs->circles()) if (forViewers?!c.line:circle && c.line==circle) {
            text=c.able || c.pending?QString():tr("%1 cannot take part. That needs a current FluxDesk on a computer, and a workspace can turn it off. This stays on your computer.").arg(c.name);
            if (c.able || c.pending) break;
        }
    }
    noticeText->setText(text);noticeButton->setText(action);noticeButton->setVisible(!action.isEmpty());
    refuse->setVisible(asks);
    notice->setVisible(!text.isEmpty());
}
void CodeWindow::fit() {
    const bool small=width()<ui::dp(760);
    if (std::exchange(narrow,small)!=small) {
        side->setVisible(!small);
        if (!small) split->setSizes({sideWidth,width()-sideWidth});
    }
    shareButton->setAccessibleName(tr("Share"));shareButton->setToolTip(tr("Choose who works on this document with you"));
    viewOnly->setAccessibleName(tr("View only"));
    // The name of the document needs its place, so words and faces give way to it, one after the other.
    const int room=width()-(side->isVisible()?side->width()+split->handleWidth():0);
    for (int step=0;step<6;++step) {
        people->limit(step<1?6:step<3?3:step<5?2:1);
        viewOnly->setText(step<2?tr("View only"):QString());
        shareButton->setText(step>2?QString():doc() && doc()->live()?tr("Shared"):tr("Share"));
        look->setVisible(step<4); // It is in the menu as well.
        int taken=ui::dp(150)+top->contentsMargins().left()+top->contentsMargins().right();
        for (QWidget *w:{static_cast<QWidget *>(listButton),static_cast<QWidget *>(people),static_cast<QWidget *>(viewOnly),static_cast<QWidget *>(shareButton),static_cast<QWidget *>(look),static_cast<QWidget *>(more)})
            if (!w->isHidden()) taken+=w->sizeHint().width()+top->spacing();
        if (taken<=room) break;
    }
    fitFoot();fitFinder(room);
    int wide=startRow->spacing()+ui::dp(48);
    for (int i=0;i<startRow->count();++i) if (auto *w=startRow->itemAt(i)->widget()) wide+=w->sizeHint().width();
    startRow->setDirection(wide>room?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
}
void CodeWindow::fitFinder(int room) {
    // How many there are goes below the field where that would leave it no place.
    const bool below=room<ui::dp(560);
    if ((findRows->indexOf(count)>=0)==below) return;
    if (below) {findRow->removeWidget(count);findRows->insertWidget(1,count);}
    else {findRows->removeWidget(count);findRow->insertWidget(4,count);}
}
void CodeWindow::fitFoot() {
    // What matters least goes first where there is no room for all.
    const auto *in=foot->layout();
    int taken=in->contentsMargins().left()+in->contentsMargins().right()+ui::dp(8);
    for (QWidget *w:{static_cast<QWidget *>(place),static_cast<QWidget *>(state),static_cast<QWidget *>(indent),static_cast<QWidget *>(ends),static_cast<QWidget *>(language)}) taken+=w->sizeHint().width()+in->spacing();
    const int room=width()-(side->isVisible()?side->width()+split->handleWidth():0);
    for (QWidget *w:{static_cast<QWidget *>(state),static_cast<QWidget *>(ends),static_cast<QWidget *>(indent),static_cast<QWidget *>(place)}) {
        const bool fits=taken<=room;
        if (w->isHidden()==fits) w->setVisible(fits);
        if (!fits) taken-=w->sizeHint().width()+in->spacing();
    }
}
void CodeWindow::resizeEvent(QResizeEvent *event) {QWidget::resizeEvent(event);if (state) fit();}
void CodeWindow::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type()==QEvent::PaletteChange && view) view->viewport()->update();
    // Another size of text, once all of it is there.
    if (event->type()==QEvent::StyleChange && state && !restyling) {
        restyling=true;
        QMetaObject::invokeMethod(this,[this]{
            restyling=false;
            side->setMinimumWidth(ui::dp(180));
            if (!sideChosen) sideWidth=sideNeeds();
            if (!narrow) split->setSizes({sideWidth,width()-sideWidth});
            fit();
        },Qt::QueuedConnection);
    }
}
void CodeWindow::closeEvent(QCloseEvent *event) {
    QSettings s;
    s.setValue("code/geometry",saveGeometry());
    if (sideChosen) s.setValue("code/side",sideWidth);
    // What is open here goes on for the others.
    setDoc(nullptr);
    if (!testAttribute(Qt::WA_DeleteOnClose)) return event->accept();
    theWindow()=nullptr;
    event->accept();
}
void CodeWindow::findBar(bool on,bool replacing) {
    finder->setVisible(on);
    if (!on) {edit->search({});return edit->setFocus();}
    replacer->setVisible(replacing);
    const auto chosen=edit->textCursor().selectedText();
    if (!chosen.isEmpty() && !chosen.contains(QChar::ParagraphSeparator)) wanted->setText(chosen);
    edit->search({wanted->text(),cases->isChecked(),words->isChecked(),pattern->isChecked()});
    wanted->setFocus();wanted->selectAll();showMatches();
}
void CodeWindow::keepLook() {edit->look().save();people->update();}

// ---- Menus -----------------------------------------------------------------------
void CodeWindow::shareMenu() {
    shares->clear();
    auto *d=doc();
    if (!d) return;
    const auto all=docs->circles();
    for (const auto &c:all) if (c.pending) shares->addAction(tr("Waiting for %1 to answer…").arg(c.name).replace('&',"&&"))->setEnabled(false);
    else {
        auto *a=shares->addAction(QString(c.able?c.label():tr("%1 (cannot take part)").arg(c.name)).replace('&',"&&"));
        a->setCheckable(true);a->setChecked(c.able && d->sharedWith(c.line));a->setEnabled(c.able);
        connect(a,&QAction::triggered,this,[this,line=QPointer<DocLine>(c.line),viewers=!c.line](bool on){
            if (doc() && (viewers || line)) docs->share(doc(),line,on);
            refresh();
        });
    }
    if (all.isEmpty()) shares->addAction(tr("Nobody is connected. Connect to a computer, or let someone connect to this one."))->setEnabled(false);
    if (const auto later=d->awaited();!later.isEmpty()) {
        shares->addSeparator();
        shares->addAction(tr("Stop waiting for %1").arg(later.join(", ")).replace('&',"&&"),this,[this]{if (doc()) doc()->stopWaiting();refresh();});
    }
}
void CodeWindow::personMenu(quint64 id,QPoint at) {
    auto *d=doc();
    if (!d) return;
    auto *all=new QMenu(this);all->setAttribute(Qt::WA_DeleteOnClose); // It goes by itself, also with the window.
    auto &m=*all;
    const auto swatch=[this](const DocPerson &p){QPixmap s(ui::dp(12),ui::dp(12));s.fill(edit->theme().person(p.color));return QIcon(s);};
    const auto fill=[&](QMenu *in,const DocPerson &p) {
        if (p.me) {
            in->addAction(tr("Change your name…"),this,[this]{settings();});
            return;
        }
        in->addAction(tr("Go to where they are"),this,[this,who=p.id]{edit->goToPerson(who);})->setEnabled(p.head>=0);
        auto *follow=in->addAction(tr("Follow them"),this,[this,who=p.id](bool on){edit->follow(on?who:0);});
        follow->setCheckable(true);follow->setChecked(edit->followed()==p.id);
        if (doc()->mine()) {
            auto *may=in->addAction(tr("Can write"),this,[this,who=p.id](bool on){if (doc()) doc()->setEdits(who,on);});
            may->setCheckable(true);may->setChecked(p.edits);
        }
    };
    for (const auto &p:d->people()) {
        if (id && p.id!=id) continue;
        const auto name=(p.me?tr("%1 (you)").arg(p.name):p.name)+(p.owner?" · "+tr("made this document"):QString());
        auto shown=name;shown.replace('&',"&&");
        if (id) {m.addAction(swatch(p),shown)->setEnabled(false);fill(&m,p);}
        else {auto *sub=m.addMenu(swatch(p),shown);fill(sub,p);}
    }
    m.popup(at);
}
void CodeWindow::languageMenu() {
    if (!doc()) return;
    // Too many for a menu, so there is a field to find one.
    auto *box=new QFrame(this,Qt::Popup);box->setObjectName("codePopup");box->setAttribute(Qt::WA_DeleteOnClose);
    auto *v=column(box,8,6);
    auto *field=new QLineEdit;field->setPlaceholderText(tr("Search languages"));field->setAccessibleName(tr("Search languages"));v->addWidget(field);
    auto *all=new QListWidget;all->setObjectName("matches");all->setAccessibleName(tr("Languages"));v->addWidget(all);
    const auto add=[&](const QString &name,const QString &id,const QString &also){
        auto *item=new QListWidgetItem(name,all);item->setData(Qt::UserRole,id);item->setData(Qt::UserRole+1,also);
        if (id==doc()->language()) all->setCurrentItem(item);
    };
    add(tr("Automatic, by name and text"),{},{});
    add(tr("Plain text"),"plain","txt");
    auto languages=Syntax::all();languages.removeFirst();
    std::sort(languages.begin(),languages.end(),[](const auto &a,const auto &b){return a.name.compare(b.name,Qt::CaseInsensitive)<0;});
    for (const auto &l:std::as_const(languages)) add(l.name,l.id,l.endings.join(' '));
    connect(field,&QLineEdit::textChanged,all,[all](const QString &text){
        QListWidgetItem *first=nullptr;
        for (int i=0;i<all->count();++i) {
            auto *item=all->item(i);
            const bool fits=item->text().contains(text.trimmed(),Qt::CaseInsensitive) || item->data(Qt::UserRole+1).toString().split(' ').contains(text.trimmed().toLower());
            item->setHidden(!fits);if (fits && !first) first=item;
        }
        all->setCurrentItem(first);
    });
    const auto take=[this,box](QListWidgetItem *item){
        if (item && doc()) doc()->setLanguage(item->data(Qt::UserRole).toString());
        box->close();
    };
    connect(all,&QListWidget::itemClicked,this,take);connect(all,&QListWidget::itemActivated,this,take);
    connect(field,&QLineEdit::returnPressed,this,[all,take]{take(all->currentItem());});
#ifdef Q_OS_MACOS
    onReturn(all,[all,take](const QModelIndex &){take(all->currentItem());});
#endif
    box->resize(ui::dp(280),std::min(ui::dp(420),height()-40));
    box->move(language->mapToGlobal(QPoint(language->width()-box->width(),-box->height()-2)));
    box->show();field->setFocus();
    if (all->currentItem()) all->scrollToItem(all->currentItem(),QAbstractItemView::PositionAtCenter);
}
void CodeWindow::indentMenu() {
    if (!doc()) return;
    auto *all=new QMenu(this);all->setAttribute(Qt::WA_DeleteOnClose); // It goes by itself, also with the window.
    auto &m=*all;
    for (const bool tabs:{false,true}) for (const int n:{2,4,8}) {
        auto *a=m.addAction(tabs?tr("Tabs, as wide as %1 spaces").arg(n):tr("%1 spaces").arg(n),this,[this,n,tabs]{if (doc()) doc()->setIndent(n,tabs);});
        a->setCheckable(true);a->setChecked(doc()->tabs()==tabs && doc()->indent()==n);
        if (!tabs && n==8) m.addSeparator();
    }
    m.popup(indent->mapToGlobal(QPoint(0,-m.sizeHint().height()-2)));
}
void CodeWindow::listMenu(QPoint at) {
    const auto id=view->indexAt(at).data(DocList::Id).toByteArray();
    if (id.isEmpty()) return;
    auto *all=new QMenu(this);all->setAttribute(Qt::WA_DeleteOnClose); // It goes by itself, also with the window.
    auto &m=*all;
    m.addAction(tr("Open"),this,[this,id]{if (auto *d=docs->open(id)) setDoc(d);});
    m.addAction(tr("Rename"),this,[this,id]{if (auto *d=docs->open(id)) {setDoc(d);rename();}});
    m.addAction(tr("Make a copy"),this,[this,id]{if (auto *d=docs->open(id)) setDoc(docs->duplicate(d));});
    m.addAction(tr("Save to another file…"),this,[this,id]{if (auto *d=docs->open(id)) {setDoc(d);save(true);}});
    m.addSeparator();
    m.addAction(tr("Delete…"),this,[this,id]{removeDoc(id);});
    m.popup(view->viewport()->mapToGlobal(at));
}
void CodeWindow::rename() {title->setFocus();title->selectAll();}
void CodeWindow::removeDoc(const QByteArray &id) {
    QString name;
    for (const auto &e:docs->entries()) if (e.id==id) name=e.title;
    auto *ask=new QMessageBox(QMessageBox::Question,tr("Delete"),tr("Delete “%1” from this computer?").arg(name),QMessageBox::NoButton,this);
    ask->setInformativeText(tr("Whoever you shared it with keeps their copy."));ask->setAttribute(Qt::WA_DeleteOnClose);
    ask->setTextFormat(Qt::PlainText);
    auto *yes=ask->addButton(tr("Delete"),QMessageBox::DestructiveRole);ask->setDefaultButton(ask->addButton(QMessageBox::Cancel));
    connect(yes,&QAbstractButton::clicked,this,[this,id]{
        if (doc() && doc()->id==id) setDoc(nullptr);
        docs->remove(id);
    });
    ask->open();
}
void CodeWindow::goToLine() {
    if (!doc()) return;
    auto *ask=new QInputDialog(this);
    ask->setAttribute(Qt::WA_DeleteOnClose);ask->setWindowTitle(tr("Go to line"));ask->setLabelText(tr("Line number"));
    ask->setInputMode(QInputDialog::IntInput);ask->setIntRange(1,edit->blockCount());ask->setIntValue(edit->textCursor().blockNumber()+1);
    connect(ask,&QInputDialog::intValueSelected,this,[this](int line){edit->goTo(line);edit->setFocus();});
    ask->open();
}

// ---- Files -------------------------------------------------------------------------
// What Windows wrote before it knew UTF-8. The rest is as in Latin-1.
static constexpr char16_t western[32]={0x20ac,0,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,0x2c6,0x2030,0x160,0x2039,0x152,0,0x17d,0,
                                       0,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,0x2dc,0x2122,0x161,0x203a,0x153,0,0x17e,0x178};
bool CodeWindow::decode(const QByteArray &data,QString &text,QString *format) {
    const auto is=[&](const char *name){if (format) *format=QLatin1String(name);return true;};
    // Without a state, since a sequence cut off at the end has to count as an error, not as something still to come.
    if (const auto known=QStringConverter::encodingForData(data)) {
        QStringDecoder in(*known,QStringConverter::Flag::Stateless);
        text=in.decode(data);
        if (in.hasError()) return false;
        return is(*known==QStringConverter::Utf8?"utf8 mark":*known==QStringConverter::Utf16LE?"utf16le":*known==QStringConverter::Utf16BE?"utf16be":"");
    }
    // A picture or a program has zeros early on.
    if (data.left(8000).contains('\0')) return false;
    QStringDecoder in(QStringConverter::Utf8,QStringConverter::Flag::Stateless);
    text=in.decode(data);
    if (!in.hasError()) return is("utf8");
    // A few bad bytes in much good UTF-8 leave it what it is. No file is written over with that, though.
    const auto bad=text.count(QChar(QChar::ReplacementCharacter));
    const auto good=std::count_if(text.begin(),text.end(),[](QChar c){return c.unicode()>0x7f && c!=QChar(QChar::ReplacementCharacter);});
    if (good>bad*4) return is("");
    text=QString::fromLatin1(data);
    for (auto &c:text) if (c.unicode()>=0x80 && c.unicode()<0xa0 && western[c.unicode()-0x80]) c=QChar(western[c.unicode()-0x80]);
    return is("western");
}
QByteArray CodeWindow::encode(const SharedDoc *doc,QString *as) {
    if (as) *as=doc->format;
    auto text=doc->text();
    if (doc->crlf()) text.replace('\n',"\r\n");
    const auto &format=doc->format;
    if (format=="utf16le" || format=="utf16be") {
        QStringEncoder out(format=="utf16le"?QStringConverter::Utf16LE:QStringConverter::Utf16BE,QStringConverter::Flag::WriteBom);
        return out.encode(text);
    }
    if (format=="western") {
        QByteArray out(text.size(),Qt::Uninitialized);
        qsizetype n=0;
        for (const auto c:std::as_const(text)) {
            int code=c.unicode()<0x80 || (c.unicode()>=0xa0 && c.unicode()<0x100)?c.unicode():-1;
            for (int i=0;i<32 && code<0;++i) if (western[i]==c.unicode() || (!western[i] && c.unicode()==0x80+i)) code=0x80+i;
            if (code<0) break;
            out[n++]=char(code);
        }
        if (n==text.size()) return out;
        if (as) *as="utf8"; // There is something in it now that the old encoding has no place for.
    }
    return (format=="utf8 mark"?QByteArray("\xef\xbb\xbf"):QByteArray())+text.toUtf8();
}
// Whether the lines of a file begin with tabs rather than with spaces. A Makefile knows nothing else.
static bool tabbed(const QString &name,const QString &text) {
    const auto lines=QStringView(text).left(200000).split(QChar('\n'));
    const auto tabs=std::count_if(lines.begin(),lines.end(),[](QStringView l){return l.startsWith(QChar('\t'));});
    const auto spaces=std::count_if(lines.begin(),lines.end(),[](QStringView l){return l.startsWith(QStringView(u"  "));});
    return tabs>spaces || (tabs==spaces && Syntax::guess(name,{})=="makefile");
}
static QString markOf(const QString &path) {
    const QFileInfo info(path);
    return info.exists()?QString("%1 %2").arg(info.lastModified().toMSecsSinceEpoch()).arg(info.size()):QString();
}
void CodeWindow::chooseFiles() {
    auto *pick=new QFileDialog(this,tr("Open a file"),QSettings().value("code/folder",QDir::homePath()).toString());
    pick->setAttribute(Qt::WA_DeleteOnClose);pick->setFileMode(QFileDialog::ExistingFiles);
    connect(pick,&QFileDialog::filesSelected,this,&CodeWindow::openFiles);
    pick->open();
}
void CodeWindow::openFiles(const QStringList &paths) {
    constexpr qint64 most=100*1024*1024; // More than that takes many times the memory in an editor.
    QStringList problems;
    for (const auto &path:paths) {
        QFile file(path);
        const QFileInfo info(path);
        QString text,format;
        if (info.isDir()) continue;
        if (!file.open(QIODevice::ReadOnly)) {problems.append(tr("“%1” cannot be opened: %2").arg(info.fileName(),file.errorString()));continue;}
        // What is no text shows that at once, however large it is.
        const auto start=file.peek(8000);
        if (!QStringConverter::encodingForData(start) && start.contains('\0')) {problems.append(tr("“%1” is not text.").arg(info.fileName()));continue;}
        if (file.size()>most) {problems.append(tr("“%1” is larger than 100 MB, which is too much for this window.").arg(info.fileName()));continue;}
        const auto data=file.readAll();
        if (!decode(data,text,&format)) {problems.append(tr("“%1” is not text.").arg(info.fileName()));continue;}
        if (CodeEditor::tooLong(text)) {problems.append(tr("“%1” cannot be opened: %2").arg(info.fileName(),tooLongText()));continue;}
        // What is in it is for nobody else until it is shared. And it stays as it is, whatever new documents begin with.
        auto *next=docs->create(info.fileName(),text);
        next->setCrlf(text.count(QLatin1String("\r\n"))*2>text.count('\n'));next->setLanguage({});
        next->setIndent(next->indent(),tabbed(info.fileName(),text));
        next->format=format;
        // Save goes back there at once only if all of it would be as it was, down to the last line end.
        if (!format.isEmpty() && encode(next)==data) next->setFile(info.absoluteFilePath(),format,markOf(info.absoluteFilePath()));
        QSettings().setValue("code/folder",info.absolutePath());
        setDoc(next);
    }
    if (!problems.isEmpty()) tell(problems.join(' '));
}
bool CodeWindow::saveTo(const QString &path,SharedDoc *which) {
    if (!which) which=doc();
    if (!which || path.isEmpty()) return false;
    QSaveFile out(path);
    QString format;
    const auto data=encode(which,&format);
    const bool changed=format!=which->format;
    if (!out.open(QIODevice::WriteOnly) || out.write(data)!=data.size() || !out.commit()) {
        QMessageBox::warning(this,tr("Save to a file"),out.errorString());
        return false;
    }
    which->setFile(path,format,markOf(path));
    QSettings().setValue("code/folder",QFileInfo(path).absolutePath());
    tell(tr("Saved as %1").arg(QDir::toNativeSeparators(path))+(changed?" · UTF-8":""));
    return true;
}
void CodeWindow::save(bool elsewhere) {
    if (!doc()) return;
    if (!elsewhere && !doc()->file.isEmpty()) {
        const auto path=doc()->file,now=markOf(path);
        if (now.isEmpty() || now==doc()->mark) {saveTo(path);return;}
        // Something else wrote it since. That would be gone.
        auto *ask=new QMessageBox(QMessageBox::Warning,tr("Save to a file"),tr("Another program changed “%1” since it was opened here. Replace it with this text?").arg(QFileInfo(path).fileName()),QMessageBox::NoButton,this);
        ask->setAttribute(Qt::WA_DeleteOnClose);ask->setTextFormat(Qt::PlainText);
        auto *yes=ask->addButton(tr("Replace"),QMessageBox::DestructiveRole);ask->setDefaultButton(ask->addButton(QMessageBox::Cancel));
        connect(yes,&QAbstractButton::clicked,this,[this,path,which=QPointer<SharedDoc>(doc())]{if (which) saveTo(path,which);});
        ask->open();
        return;
    }
    auto name=doc()->title();
    name.replace(QRegularExpression("[\\\\/:*?\"<>|]"),"_");
    // Some files have no ending, and are known by their name.
    const auto byName=Syntax::guess(name,{});
    if (!name.contains('.') && (byName.isEmpty() || byName=="plain")) name+='.'+edit->language().endings.value(0,"txt");
    auto *pick=new QFileDialog(this,tr("Save to a file"),doc()->file.isEmpty()?QDir(QSettings().value("code/folder",QDir::homePath()).toString()).filePath(name):doc()->file);
    pick->setAttribute(Qt::WA_DeleteOnClose);pick->setAcceptMode(QFileDialog::AcceptSave);
    if (doc()->file.isEmpty()) pick->selectFile(name);
    // Another document can be open by the time someone has chosen.
    connect(pick,&QFileDialog::fileSelected,this,[this,which=QPointer<SharedDoc>(doc())](const QString &path){if (which) saveTo(path,which);});
    pick->open();
}
void CodeWindow::dragEnterEvent(QDragEnterEvent *event) {if (event->mimeData()->hasUrls()) event->acceptProposedAction();}
void CodeWindow::dropEvent(QDropEvent *event) {
    QStringList files;
    for (const auto &url:event->mimeData()->urls()) if (url.isLocalFile()) files.append(url.toLocalFile());
    event->acceptProposedAction();
    openFiles(files);
}

// ---- Look and defaults ---------------------------------------------------------------
void CodeWindow::settings() {
    auto *dialog=new QDialog(this);dialog->setObjectName("codeSettings");dialog->setAttribute(Qt::WA_DeleteOnClose);dialog->setWindowTitle(tr("Look and defaults"));
    auto *content=new QWidget;
    auto *v=column(content,0,12);v->setContentsMargins(24,20,24,20);
    const auto section=[&](const QString &name){if (v->count()) v->addWidget(line());v->addWidget(label(name,"heading"));};
    const auto combo=[](const QString &name,const QList<QPair<QString,QString>> &choices,const QString &now){
        auto *c=new ui::Combo;c->setAccessibleName(name);c->setMinimumWidth(ui::dp(210));
        for (const auto &[text,value]:choices) c->addItem(text,value);
        c->setCurrentIndex(std::max(0,c->findData(now)));
        return c;
    };
    const auto toggle=[&](const QString &name,const QString &hint,bool on,std::function<void(bool)> set){
        auto *s=new ui::Switch({});s->setAccessibleName(name);s->setChecked(on);connect(s,&QCheckBox::toggled,dialog,std::move(set));
        v->addWidget(option(name,hint,s));
        return s;
    };
    const auto change=[this](std::function<void(CodeLook &)> set){auto l=edit->look();set(l);edit->setLook(l);keepLook();};
    section(tr("You"));
    auto *name=new QLineEdit(QSettings().value("documentName").toString());name->setPlaceholderText(docs->myName());name->setMaxLength(60);name->setMinimumWidth(ui::dp(210));name->setAccessibleName(tr("Your name"));
    v->addWidget(option(tr("Your name"),tr("Others see it at your cursor. Without one it is the name of this computer."),name));
    connect(name,&QLineEdit::editingFinished,dialog,[this,name]{docs->setMyName(name->text());});
    section(tr("How it looks here"));
    QList<QPair<QString,QString>> themes{{tr("As FluxDesk"),""}},fonts{{"Geist Mono",""}};
    for (const auto &t:CodeTheme::all()) themes.append({t.name,t.id});
    for (const auto &family:QFontDatabase::families()) if (QFontDatabase::isFixedPitch(family) && !QFontDatabase::isPrivateFamily(family) && family!="Geist Mono") fonts.append({family,family});
    auto *theme=combo(tr("Colors"),themes,edit->look().theme);
    v->addWidget(option(tr("Colors"),tr("Only for you. Others have their own."),theme));
    connect(theme,&QComboBox::currentIndexChanged,dialog,[change,theme]{change([&](CodeLook &l){l.theme=theme->currentData().toString();});});
    auto *font=combo(tr("Font"),fonts,edit->look().font);
    v->addWidget(option(tr("Font"),{},font));
    connect(font,&QComboBox::currentIndexChanged,dialog,[change,font]{change([&](CodeLook &l){l.font=font->currentData().toString();});});
    QList<QPair<QString,QString>> sizes;
    for (int n=8;n<=48;++n) if (n<=18 || (n<=32?n%2==0:n%8==0) || n==edit->look().size) sizes.append({QString::number(n),QString::number(n)});
    auto *size=combo(tr("Text size"),sizes,QString::number(edit->look().size));
    v->addWidget(option(tr("Text size"),{},size));
    connect(size,&QComboBox::currentIndexChanged,dialog,[change,size]{change([&](CodeLook &l){l.size=size->currentData().toInt();});});
    toggle(tr("Wrap long lines"),{},edit->look().wrap,[change](bool on){change([&](CodeLook &l){l.wrap=on;});});
    toggle(tr("Line numbers"),{},edit->look().numbers,[change](bool on){change([&](CodeLook &l){l.numbers=on;});});
    toggle(tr("Lines at each step of indentation"),{},edit->look().guides,[change](bool on){change([&](CodeLook &l){l.guides=on;});});
    toggle(tr("Show spaces and tabs"),{},edit->look().blanks,[change](bool on){change([&](CodeLook &l){l.blanks=on;});});
    toggle(tr("Close brackets and quotes"),tr("The second one comes by itself as you type the first."),edit->look().pairs,[change](bool on){change([&](CodeLook &l){l.pairs=on;});});
    section(tr("How new documents begin"));
    const auto d=SharedDocs::defaults();
    const auto set=[](std::function<void(SharedDocs::Defaults &)> run){auto d=SharedDocs::defaults();run(d);SharedDocs::setDefaults(d);};
    QList<QPair<QString,QString>> languages{{tr("Automatic, by name and text"),""},{tr("Plain text"),"plain"}},steps;
    auto all=Syntax::all();all.removeFirst();
    std::sort(all.begin(),all.end(),[](const auto &a,const auto &b){return a.name.compare(b.name,Qt::CaseInsensitive)<0;});
    for (const auto &l:std::as_const(all)) languages.append({l.name,l.id});
    for (const bool tabs:{false,true}) for (const int n:{2,4,8}) steps.append({tabs?tr("Tabs, as wide as %1 spaces").arg(n):tr("%1 spaces").arg(n),(tabs?"t":"s")+QString::number(n)});
    auto *lang=combo(tr("Language of the document"),languages,d.language);v->addWidget(option(tr("Language of the document"),{},lang));
    connect(lang,&QComboBox::currentIndexChanged,dialog,[set,lang]{set([&](auto &d){d.language=lang->currentData().toString();});});
    auto *step=combo(tr("Indentation"),steps,(d.tabs?"t":"s")+QString::number(d.indent));v->addWidget(option(tr("Indentation"),{},step));
    connect(step,&QComboBox::currentIndexChanged,dialog,[set,step]{set([&](auto &d){const auto v=step->currentData().toString();d.tabs=v.startsWith('t');d.indent=v.mid(1).toInt();});});
    auto *line=combo(tr("Line ends in files"),{{tr("LF, for Mac and Linux"),"lf"},{tr("CRLF, for Windows"),"crlf"}},d.crlf?"crlf":"lf");v->addWidget(option(tr("Line ends in files"),{},line));
    connect(line,&QComboBox::currentIndexChanged,dialog,[set,line]{set([&](auto &d){d.crlf=line->currentData()=="crlf";});});
    toggle(tr("View only for others"),tr("They can look and copy until you let them write."),!d.everyone,[set](bool on){set([&](auto &d){d.everyone=!on;});});
    auto *outer=column(dialog,0,0);outer->addWidget(scrolling(content),1);
    auto *bottom=horizontal(nullptr,8);bottom->setContentsMargins(24,10,24,16);outer->addLayout(bottom);bottom->addStretch();
    auto *done=button(tr("Done"),"primary");bottom->addWidget(done);connect(done,&QPushButton::clicked,dialog,&QDialog::accept);
    done->setDefault(true);
    dialog->resize(QSize(ui::dp(560),ui::dp(660)).boundedTo(QSize(std::max(width(),ui::dp(400)),std::max(height(),ui::dp(420)))));
    dialog->open();
}
}
