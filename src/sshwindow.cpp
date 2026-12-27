#include "sshwindow.h"
#include "language.h"
#include "brandinfo.h"
#include "design.h"
#include "log.h"
#include "managed.h"
#include "secretstore.h"
#include "terminal.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace flux {
namespace {
QList<SshWindow *> &all() {static QList<SshWindow *> list;return list;}
QPushButton *button(const QString &text,const QString &tip={}) {
    auto *b=new QPushButton(text);b->setAutoDefault(false);b->setToolTip(tip);b->setFocusPolicy(Qt::TabFocus);return b;
}
QLabel *words(const QString &text,const QString &style="note") {
    auto *l=new QLabel(text);l->setObjectName(style);l->setTextFormat(Qt::PlainText);l->setWordWrap(true);return l;
}
#ifdef Q_OS_MACOS
QKeySequence keys(const char *mac,const char *) {return QKeySequence(QString::fromLatin1(mac));}
#else
QKeySequence keys(const char *,const char *other) {return QKeySequence(QString::fromLatin1(other));}
#endif
}
QList<SshWindow *> SshWindow::windows() {return all();}
SshWindow *SshWindow::open(const SshHost &host,QWidget *parent,First first) {
    QString why;
    if (SshHosts::denied(&why) || host.settings(&why).isEmpty()) {
        QMessageBox::information(parent,"SSH",why.isEmpty()?tr("This connection cannot be opened."):why);
        return nullptr;
    }
    auto *window=new SshWindow(host,nullptr,first);
    // It deletes itself, but not under a question that is open, see closeEvent().
    window->show();window->raise();window->activateWindow();
    Workspace::log("SSH",host.title());
    return window;
}
SshWindow::SshWindow(const SshHost &host,QWidget *parent,First first):QWidget(parent,Qt::Window),what(host),link(new SshSession(this)),first(first) {
    all().append(this);
    setObjectName("ssh");setWindowTitle(tr("SSH · %1").arg(host.title()));
    if (auto *screen=QGuiApplication::primaryScreen()) resize((first==First::Ports?QSize(620,420):QSize(1040,680)).boundedTo(screen->availableSize()*9/10));
    setMinimumSize(520,340);
    auto *v=new QVBoxLayout(this);v->setContentsMargins(14,12,14,10);v->setSpacing(10);
    auto *top=new QHBoxLayout;top->setSpacing(8);v->addLayout(top);
    auto *badge=new QLabel;badge->setObjectName("glyphTile");badge->setFixedSize(40,40);badge->setAlignment(Qt::AlignCenter);
    badge->setPixmap(ui::symbol(host.device.isEmpty()?ui::Icon::Terminal:ui::Icon::MonitorPair,21,ui::colors().onTint));top->addWidget(badge);
    auto *names=new QVBoxLayout;names->setSpacing(1);top->addLayout(names,1);
    heading=new QLabel(host.title());heading->setObjectName("heading");heading->setTextFormat(Qt::PlainText);
    heading->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);names->addWidget(heading);
    auto *under=new QHBoxLayout;under->setSpacing(6);names->addLayout(under);
    dot=new QLabel;dot->setFixedSize(9,9);under->addWidget(dot,0,Qt::AlignVCenter);
    sub=new QLabel;sub->setObjectName("subtle");sub->setTextFormat(Qt::PlainText);sub->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    under->addWidget(sub,1);
    const auto tool=[&](const QString &text,ui::Icon icon,const QString &tip) {
        auto *b=button(text,tip);b->setIcon(ui::glyph(icon,ui::Tone::Muted));b->setIconSize({23,17});b->setAccessibleName(text);
        b->setProperty("label",text);top->addWidget(b);return b;
    };
    add=tool(tr("Terminal"),ui::Icon::Plus,tr("Open another terminal on this connection"));
    filesButton=tool(tr("Files"),ui::Icon::Folder,tr("Look through the files there and copy them"));
    tunnelsButton=tool(tr("Ports"),ui::Icon::Link,tr("Reach services through this connection"));
    more=tool(tr("More"),ui::Icon::Settings,tr("Find, font, keys and details"));
    filesButton->setCheckable(true);tunnelsButton->setCheckable(true);
    stage=new QStackedWidget;v->addWidget(stage,1);
    // While it connects, and when that fails: one place that says what goes on.
    auto *middle=new QWidget;stage->addWidget(middle);
    auto *center=new QVBoxLayout(middle);center->addStretch(2);
    auto *box=new QFrame;box->setObjectName("sshCard");box->setMaximumWidth(480);box->setMinimumWidth(340);
    auto *line=new QHBoxLayout;line->addStretch(1);line->addWidget(box,8);line->addStretch(1);center->addLayout(line);center->addStretch(3);
    auto *c=new QVBoxLayout(box);c->setContentsMargins(26,24,26,24);c->setSpacing(10);
    cardTitle=words({},"heading");c->addWidget(cardTitle);
    cardText=words({},"note");cardText->setTextInteractionFlags(Qt::TextSelectableByMouse);c->addWidget(cardText);
    busy=new QProgressBar;busy->setObjectName("sshBusy");busy->setRange(0,0);busy->setTextVisible(false);c->addWidget(busy);
    c->addSpacing(8);
    auto *choices=new QHBoxLayout;c->addLayout(choices);
    retry=button(tr("Try again"));retry->setObjectName("primary");edit=button(tr("Change settings…"));giveUp=button(tr("Cancel"));
    choices->addWidget(retry);choices->addWidget(edit);choices->addStretch();choices->addWidget(giveUp);
    c->addSpacing(6);c->addWidget(words(QString::fromUtf8(brand::name)+"  ·  "+brand::madeBy(),"maker"));
    // The connection at work.
    auto *work=new QWidget;stage->addWidget(work);
    auto *w=new QVBoxLayout(work);w->setContentsMargins(0,0,0,0);w->setSpacing(8);
    notice=new QFrame;notice->setObjectName("sshNotice");
    auto *bar=new QHBoxLayout(notice);bar->setContentsMargins(12,8,8,8);
    noticeText=words({},"text");bar->addWidget(noticeText,1);
    wait=button(tr("Stop trying"));again=button(tr("Connect again"));bar->addWidget(wait);bar->addWidget(again);
    w->addWidget(notice);notice->hide();
    split=new QSplitter(Qt::Horizontal);split->setChildrenCollapsible(false);split->setHandleWidth(9);w->addWidget(split,1);
    tabs=new QTabWidget;tabs->setObjectName("sshTabs");tabs->setTabsClosable(true);tabs->setMovable(true);tabs->setDocumentMode(true);
    tabs->setTabBarAutoHide(true);tabs->setMinimumWidth(220);tabs->setElideMode(Qt::ElideRight);split->addWidget(tabs);
    files=new SshFiles(link,host.title());tunnels=new SshTunnels(link);
    split->addWidget(files);split->addWidget(tunnels);files->hide();tunnels->hide();
    split->setStretchFactor(0,3);split->setStretchFactor(1,2);split->setStretchFactor(2,2);
    search=new QWidget;auto *find=new QHBoxLayout(search);find->setContentsMargins(0,0,0,0);
    searchText=new QLineEdit;searchText->setPlaceholderText(tr("Find in this terminal"));searchText->setAccessibleName(tr("Find"));searchText->setClearButtonEnabled(true);
    searchText->addAction(ui::glyph(ui::Icon::Search),QLineEdit::LeadingPosition);
    auto *older=button(tr("Previous"),tr("Towards older output")),*newer=button(tr("Next"),tr("Towards newer output")),*shut=button(tr("Done"));
    find->addWidget(searchText,1);find->addWidget(older);find->addWidget(newer);find->addWidget(shut);
    w->addWidget(search);search->hide();
    status=words({});v->addWidget(status);status->hide();
    quiet.setSingleShot(true);connect(&quiet,&QTimer::timeout,this,[this]{tell({});});
    auto *menu=new QMenu(more);more->setMenu(menu);
    const auto act=[&](const QString &text,QKeySequence shortcut,auto &&run) {
        auto *a=menu->addAction(text,this,run);
        if (!shortcut.isEmpty()) {a->setShortcut(shortcut);a->setShortcutContext(Qt::WindowShortcut);addAction(a);}
        return a;
    };
    act(tr("New terminal"),keys("Ctrl+T","Ctrl+Shift+T"),[this]{newTerminal();});
    act(tr("Close terminal"),keys("Ctrl+W","Ctrl+Shift+W"),[this]{if (tabs->count()>1 || (tabs->count() && (files->isVisible() || tunnels->isVisible()))) closeTab(tabs->currentIndex());else close();});
    act(tr("Next terminal"),QKeySequence("Ctrl+Shift+]"),[this]{if (tabs->count()) tabs->setCurrentIndex((tabs->currentIndex()+1)%tabs->count());});
    act(tr("Previous terminal"),QKeySequence("Ctrl+Shift+["),[this]{if (tabs->count()) tabs->setCurrentIndex((tabs->currentIndex()+tabs->count()-1)%tabs->count());});
    menu->addSeparator();
    act(tr("Find…"),keys("Ctrl+F","Ctrl+Shift+F"),[this]{findBar(true);});
    act(tr("Save output…"),{},[this]{
        auto *t=terminal();
        if (!t) return;
        auto *pick=new QFileDialog(this,tr("Save output"),QDir::homePath(),tr("Text (*.txt)"));
        pick->setAttribute(Qt::WA_DeleteOnClose);pick->setAcceptMode(QFileDialog::AcceptSave);
        pick->setDefaultSuffix("txt");pick->selectFile("terminal.txt");
        connect(pick,&QFileDialog::fileSelected,t,[this,t](const QString &path){
            if (path.isEmpty()) return;
            QSaveFile out(path);
            const auto data=t->everything().toUtf8();
            if (!out.open(QIODevice::WriteOnly) || out.write(data)!=data.size() || !out.commit()) QMessageBox::warning(this,tr("Save output"),out.errorString());
        });
        pick->open();
    });
    act(tr("Reset terminal"),{},[this]{if (auto *t=terminal()) t->reset();})->setToolTip(tr("When it looks stuck or shows odd characters. The program there goes on."));
    menu->addSeparator();
    act(tr("Larger text"),keys("Ctrl+=","Ctrl+Shift+="),[this]{if (auto *t=terminal()) t->setZoom(t->zoom()+1);});
    act(tr("Smaller text"),keys("Ctrl+-","Ctrl+Shift+-"),[this]{if (auto *t=terminal()) t->setZoom(t->zoom()-1);});
    auto *font=menu->addMenu(tr("Font"));
    connect(font,&QMenu::aboutToShow,this,[this,font]{
        font->clear();
        const auto now=QSettings().value("sshFont").toString();
        const auto pick=[&](const QString &label,const QString &family) {
            auto *a=font->addAction(label,this,[this,family]{
                QSettings().setValue("sshFont",family);
                for (auto *w:all()) for (auto *t:w->findChildren<TerminalView *>()) {const int z=t->zoom();t->setZoom(z+1);t->setZoom(z);}
            });
            a->setCheckable(true);a->setChecked(now==family);
        };
        pick(tr("System"),"");
        for (const auto &family:QFontDatabase::families()) if (QFontDatabase::isFixedPitch(family) && !QFontDatabase::isPrivateFamily(family)) pick(family,family);
    });
#ifdef Q_OS_MACOS
    auto *meta=menu->addAction(tr("Use Option as Meta key"),this,[](bool on){
        QSettings().setValue("sshOptionIsMeta",on);
        for (auto *w:all()) for (auto *t:w->findChildren<TerminalView *>()) t->useMeta();
    });
    meta->setCheckable(true);meta->setChecked(QSettings().value("sshOptionIsMeta",false).toBool());
#endif
    copies=menu->addAction(tr("Programs may copy to my clipboard"),this,[this](bool on){link->shareClipboard(on);});
    copies->setCheckable(true);copies->setToolTip(tr("For programs there that copy by themselves, such as tmux and vim. They can never read it."));
    if (Managed::denied("clipboardSync")) {copies->setEnabled(false);copies->setToolTip(tr("Set by your workspace."));}
    menu->addSeparator();
    if (!what.own) act(tr("Sign in with a key from now on…"),{},[this]{install();});
    act(tr("Copy for other SSH programs"),{},[this]{
        QApplication::clipboard()->setText(SshHosts::configBlock(what));
        QMessageBox::information(this,tr("Copy for other SSH programs"),tr("Copied. Paste it into %1. After that ssh, scp, rsync, git and editors on this computer reach it by that name.").arg(QDir::toNativeSeparators(SshHosts::configPath())));
    })->setProperty("always",true);
    if (what.source==SshHost::Source::Typed) act(tr("Save this connection…"),{},[this]{
        auto h=what;
        if (!SshHosts::edit(this,h)) return;
        // This window stays with the computer it is connected to.
        if (h.address()==what.address() && h.jumps==what.jumps) {what=h;heading->setText(h.title());setWindowTitle(tr("SSH · %1").arg(h.title()));}
        tell(tr("Saved. You find it under SSH in the main window."));
    })->setProperty("always",true);
    act(tr("Connection details…"),{},[this]{details();})->setProperty("always",true);
    // A menu needs the connection for most of what it offers.
    connect(menu,&QMenu::aboutToShow,this,[this,menu]{for (auto *a:menu->actions()) if (!a->menu() && !a->isCheckable()) a->setEnabled(ever || a->property("always").toBool());});
    connect(add,&QPushButton::clicked,this,[this]{newTerminal();});
    connect(filesButton,&QPushButton::toggled,this,&SshWindow::showFiles);
    connect(tunnelsButton,&QPushButton::toggled,this,&SshWindow::showTunnels);
    connect(tunnels,&SshTunnels::changed,this,[this]{
        tunnelsButton->setProperty("label",tunnels->count()?QString("Tunnels (%1)").arg(tunnels->count()):QString("Tunnels"));
        resizeEvent(nullptr);
    });
    connect(again,&QPushButton::clicked,link,&SshSession::reconnect);
    connect(retry,&QPushButton::clicked,this,[this]{
        // Nothing runs yet, so new settings can simply start over.
        begin();
    });
    connect(edit,&QPushButton::clicked,this,&SshWindow::change);
    connect(giveUp,&QPushButton::clicked,this,&QWidget::close);
    connect(wait,&QPushButton::clicked,link,&SshSession::stay);
    connect(older,&QPushButton::clicked,this,[this]{if (auto *t=terminal();t && !searchText->text().isEmpty()) tell(t->find(searchText->text(),true)?QString():tr("No older match."));});
    connect(newer,&QPushButton::clicked,this,[this]{if (auto *t=terminal();t && !searchText->text().isEmpty()) tell(t->find(searchText->text(),false)?QString():tr("No newer match."));});
    connect(searchText,&QLineEdit::returnPressed,older,&QPushButton::click);
    connect(searchText,&QLineEdit::textChanged,this,[this](const QString &text){
        auto *t=terminal();
        if (t && !text.isEmpty()) tell(t->find(text,true)?QString():tr("No match."));
    });
    connect(shut,&QPushButton::clicked,this,[this]{findBar(false);});
    connect(new QShortcut(QKeySequence(Qt::Key_Escape),search,nullptr,nullptr,Qt::WidgetWithChildrenShortcut),&QShortcut::activated,this,[this]{findBar(false);});
    connect(tabs,&QTabWidget::tabCloseRequested,this,&SshWindow::closeTab);
    connect(tabs,&QTabWidget::currentChanged,this,[this]{if (auto *t=terminal()) t->setFocus();});
    connect(link,&SshSession::stateChanged,this,&SshWindow::state);
    connect(link,&SshSession::question,this,&SshWindow::question);
    connect(link,&SshSession::note,this,[this](const QString &text){tell(text);});
    connect(link,&SshSession::silent,this,[this](bool on){
        if (on==mute || !online) return;
        mute=on;
        if (!on) {notice->hide();return tell(tr("It answers again."));}
        say(tr("%1 does not answer at the moment. What you type arrives once it does. Connecting again opens new shells.").arg(what.title()),true,true);
        again->setText(tr("Connect again"));
    });
    connect(link,&SshSession::banner,this,[this](const QString &text){bannerText=text.trimmed();if (!bannerText.isEmpty()) tell(tr("The server says: %1").arg(bannerText.left(300)));});
    connect(link,&SshSession::copied,this,[this](const QString &text){
        if (copies->isChecked() && !Managed::denied("clipboardSync")) QApplication::clipboard()->setText(text);
    });
    connect(link,&SshSession::bell,this,[this]{if (!isActiveWindow()) QApplication::alert(this);});
    connect(link,&SshSession::titleChanged,this,[this](quint32 id,const QString &title){
        for (int i=0;i<tabs->count();++i) if (auto *t=qobject_cast<TerminalView *>(tabs->widget(i));t && t->id()==id) {
            tabs->setTabText(i,(title.isEmpty()?tr("Terminal"):title.left(40)).replace('&',"&&"));tabs->setTabToolTip(i,SshHosts::plainTip(title));
        }
    });
    connect(link,&SshSession::shellChanged,this,[this](quint32 id,const QJsonObject &news){
        for (int i=0;i<tabs->count();++i) {
            auto *t=qobject_cast<TerminalView *>(tabs->widget(i));
            if (!t || t->id()!=id) continue;
            const auto now=news["state"].toString();
            t->setRunning(now=="open");
            if (now=="open") {begun[id]=QDateTime::currentMSecsSinceEpoch();if (t==terminal()) t->setFocus();return;}
            if (now=="failed") return say(news["text"].toString(),true);
            // A shell that ended as it should takes its tab along, and the last one the window.
            const int code=news["status"].toInt(-1);
            // What it said right before it ended stays to be read, and nothing
            // disappears under an open question or menu.
            const bool brief=QDateTime::currentMSecsSinceEpoch()-begun.take(id)<4000;
            const bool clean=(code==0 || (code<0 && news["signal"].isUndefined())) && !brief && !occupied();
            if (clean && what.command.isEmpty() && !files->busy() && !tunnels->count()) {
                if (tabs->count()>1) return closeTab(i);
                if (files->isVisible() || tunnels->isVisible()) return closeTab(i);
                QMetaObject::invokeMethod(this,[this]{if (!occupied()) {ended=true;close();}},Qt::QueuedConnection);
                tell(tr("The shell ended."));
                return;
            }
            tell(news["signal"].isString()?tr("The program ended with signal %1.").arg(news["signal"].toString()):code>0?tr("The program ended with code %1.").arg(code):tr("The program ended."));
            updateTabs();
            return;
        }
    });
    updateTabs();begin();
}
bool SshWindow::occupied() const {return QApplication::activeModalWidget() || QApplication::activePopupWidget();}
bool SshWindow::about(const QJsonObject &q) const {
    const auto name=what.device.isEmpty()?what.host:what.name.isEmpty()?QString("FluxDesk"):what.name;
    return q["host"].toString()==name && q["port"].toInt()==what.port && q["user"].toString()==what.user;
}
void SshWindow::begin() {
    ended=false;
    // Where a tunnel is to go stays as it was entered.
    const bool fresh=!tunnels->count();
    link->close();
    files->setOnline(false);
    const auto place=what.device.isEmpty()?what.address():tr("%1 · through FluxDesk").arg(what.user);
    heading->setText(what.title());setWindowTitle(tr("SSH · %1").arg(what.title()));sub->setToolTip(place);
    card(tr("Connecting to %1").arg(what.title()),tr("Getting ready…"),false);
    light(Light::Busy,place);
    // A saved password goes along at once. One that no longer works is forgotten.
    QString why;
    auto settings=what.settings(&why);
    storedFor=what.account();
    if (what.own) storedFor.clear(); // Nobody is asked for one.
    else if (const auto kept=Secrets::load(storedFor);kept.state==Secrets::State::Found) settings["password"]=QString::fromUtf8(kept.value);
    else storedFor.clear();
    if (settings.isEmpty() || !link->open(settings)) {
        ended=true;light(Light::Trouble,place);
        return card(tr("This connection cannot be opened"),why.isEmpty()?tr("Check its settings."):why,true);
    }
    link->setPalette(TerminalView::palette(ui::darkMode()));
    link->shareClipboard(copies->isChecked());
    if (fresh) for (const auto &t:what.tunnels) tunnels->add(t.toObject());
    else tunnels->again();
}
void SshWindow::light(Light color,const QString &text) {
    const auto &c=ui::colors();
    QPixmap lamp(24,24);lamp.fill(color==Light::On?c.green:color==Light::Trouble?c.red:color==Light::Busy?c.warning:c.muted);
    lamp.setDevicePixelRatio(3);dot->setPixmap(lamp);
    const auto state=color==Light::On?tr("Connected"):color==Light::Busy?tr("Connecting"):tr("Not connected");
    dot->setAccessibleName(state);dot->setToolTip(state);
    sub->setText(text);
}
// A word about what just happened. It goes away again by itself.
void SshWindow::tell(const QString &text) {
    status->setText(text);status->setVisible(!text.isEmpty());
    if (text.isEmpty()) quiet.stop();
    else quiet.start(qBound(6000,int(text.size())*90,20000));
}
void SshWindow::card(const QString &title,const QString &text,bool failed) {
    stage->setCurrentIndex(0);
    cardTitle->setText(title);cardText->setText(text);
    busy->setVisible(!failed);retry->setVisible(failed);edit->setVisible(failed && !what.own);
    giveUp->setText(failed?tr("Close"):tr("Cancel"));
    tell({});
    if (failed) retry->setFocus();
}
void SshWindow::change() {
    auto h=what;
    // Something that was typed becomes a saved connection only if the person says so.
    if (!SshHosts::edit(this,h)) return;
    what=h;
    begin();
}
void SshWindow::resizeEvent(QResizeEvent *e) {
    if (e) QWidget::resizeEvent(e);
    // Icons alone still say enough, and leave room for the name.
    const bool narrow=width()<740;
    for (auto *b:{add,filesButton,tunnelsButton,more}) b->setText(narrow?QString():b->property("label").toString());
}
SshWindow::~SshWindow() {
    ui::silenceDialogs(this);
    all().removeOne(this);
    // The answers of an open question have nowhere to go anymore.
    if (asking) asking->disconnect(this);
}
TerminalView *SshWindow::terminal() const {return qobject_cast<TerminalView *>(tabs->currentWidget());}
void SshWindow::newTerminal(const QString &command) {
    if (!ever) return;
    auto *t=new TerminalView(link);
    const int at=tabs->addTab(t,tr("Terminal"));
    tabs->setCurrentIndex(at);
    connect(t,&TerminalView::linkActivated,this,&SshWindow::link_);
    connect(t,&TerminalView::zoomed,this,[this,t](int size){for (auto *o:findChildren<TerminalView *>()) if (o!=t) o->setZoom(size);});
    connect(t,&TerminalView::typedAfterEnd,this,[this]{
        if (online) tell(tr("This terminal has ended. Open a new one."));
    });
    tabs->show();
    if (files->isVisible()) share(files);else if (tunnels->isVisible()) share(tunnels);
    // It needs its size first, or the first lines would be broken too early.
    QMetaObject::invokeMethod(t,[t,command]{t->start(command);t->setFocus();},Qt::QueuedConnection);
    updateTabs();
}
void SshWindow::closeTab(int index) {
    auto *t=qobject_cast<TerminalView *>(tabs->widget(index));
    if (!t) return;
    link->endShell(t->id());
    tabs->removeTab(index);t->deleteLater();
    if (!tabs->count()) leave();
    updateTabs();
}
// Without a terminal the files or the ports have all the room.
void SshWindow::leave() {
    tabs->hide();
    if (!files->isVisible() && !tunnels->isVisible()) QMetaObject::invokeMethod(this,&QWidget::close,Qt::QueuedConnection);
}
void SshWindow::updateTabs() {
    add->setEnabled(online);
    filesButton->setEnabled(ever);tunnelsButton->setEnabled(ever);
}
void SshWindow::showFiles(bool on) {
    if (filesButton->isChecked()!=on) {const QSignalBlocker block(filesButton);filesButton->setChecked(on);}
    files->setVisible(on);
    if (on && online && files->folder().isEmpty()) files->open();
    if (on) {showTunnels(false);share(files);}
    else if (auto *t=terminal()) t->setFocus();
    else if (ever && !tunnels->isVisible()) newTerminal();
}
void SshWindow::showTunnels(bool on) {
    if (tunnelsButton->isChecked()!=on) {const QSignalBlocker block(tunnelsButton);tunnelsButton->setChecked(on);}
    tunnels->setVisible(on);
    if (on) {
        // Not through showFiles(), which would open a terminal in its place.
        files->hide();const QSignalBlocker block(filesButton);filesButton->setChecked(false);
        share(tunnels);
    } else if (ever && !tabs->count() && !files->isVisible() && !filesButton->isChecked()) newTerminal();
}
// The panel gets less than half, and what the person dragged it to later.
void SshWindow::share(QWidget *panel) {
    const int index=split->indexOf(panel);
    auto sizes=split->sizes();
    const int all=split->width();
    if (tabs->isHidden()) {for (int i=0;i<sizes.size();++i) sizes[i]=i==index?all:0;return split->setSizes(sizes);}
    if (sizes.value(index)>60 && sizes.value(0)>60) return;
    const int part=qBound(260,all*42/100,620);
    for (int i=0;i<sizes.size();++i) sizes[i]=i==index?part:i?0:all-part;
    split->setSizes(sizes);
}
void SshWindow::findBar(bool on) {
    search->setVisible(on);
    if (on) {searchText->setFocus();searchText->selectAll();}
    else if (auto *t=terminal()) t->setFocus();
}
void SshWindow::say(const QString &text,bool problem,bool actions) {
    if (!problem && !actions) {tell(text);return;}
    noticeText->setText(text);notice->show();
    again->setVisible(actions);wait->hide();
}
void SshWindow::state(const QString &state,const QString &text,const QJsonObject &about) {
    online=state=="ready";mute=false;
    files->setOnline(online);
    const auto place=what.device.isEmpty()?what.address():tr("%1 · through FluxDesk").arg(what.user);
    if (state=="connecting") {
        light(Light::Busy,place);
        if (ever) noticeText->setText(text);
        else cardText->setText(text);
    } else if (online) {
        facts=about;notice->hide();
        if (!pendingSecret.isEmpty()) {
            if (!Secrets::save(what.account(),pendingSecret.toUtf8())) tell(tr("The password could not be saved."));
            pendingSecret.fill('0');pendingSecret.clear();
        }
        for (auto it=pendingKeys.begin();it!=pendingKeys.end();++it) Secrets::save("ssh key "+it.key(),it.value().toUtf8());
        pendingKeys.clear();
        light(Light::On,place+" · Encrypted");
        sub->setToolTip(tr("Key exchange: %1\nEncryption: %2\nKey of the computer: %3").arg(about["exchange"].toString(),about["cipher"].toString(),about["hostKey"].toString()));
        QStringList hints;
        if (!what.ignored.isEmpty()) hints<<tr("Not used from your OpenSSH configuration: %1.").arg(what.ignored.join(", "));
        if (!bannerText.isEmpty()) hints<<tr("The server says: %1").arg(bannerText.section('\n',0,0).left(200));
        tell(hints.join(' '));
        stage->setCurrentIndex(1);
        const bool begins=!ever;
        ever=true;
        if (begins) {
            if (first==First::Files) {tabs->hide();showFiles(true);files->open();}
            else if (first==First::Ports) {
                tabs->hide();showTunnels(true);
                if (!tunnels->count()) QMetaObject::invokeMethod(tunnels,&SshTunnels::ask,Qt::QueuedConnection);
            } else newTerminal(what.command);
        } else if (files->isVisible()) files->reload();
    } else {
        for (auto *t:findChildren<TerminalView *>()) t->setRunning(false);
        if (asking) asking->reject();
        waiting.clear();
        const bool trying=state=="lost";
        light(trying?Light::Busy:Light::Trouble,place);
        pendingSecret.clear();pendingKeys.clear();
        if (!ever) card(tr("Could not connect to %1").arg(what.title()),text,true);
        else {
            say(trying?tr("%1 Trying again. Terminals open as new shells.").arg(text):text,true,true);
            wait->setVisible(trying);again->setText(trying?tr("Try now"):tr("Connect again"));
            tell({});
        }
    }
    updateTabs();
}
// One question at a time. The next waits until this one is answered.
void SshWindow::question(const QJsonObject &q) {
    if (asking) {waiting.append(q);return;}
    const auto type=q["type"].toString();
    if (type=="hostkey") hostKey(q);
    else if (type=="exists") {if (!files->answer(q)) exists(q);}
    else secret(q);
    if (!asking) {
        // It was answered from the store.
        if (!waiting.isEmpty()) question(waiting.takeFirst());
        return;
    }
    connect(asking,&QDialog::finished,this,[this]{
        asking=nullptr;
        if (!waiting.isEmpty()) question(waiting.takeFirst());
        else if (auto *t=terminal()) t->setFocus();
    },Qt::QueuedConnection);
    asking->setAttribute(Qt::WA_DeleteOnClose);
    asking->open();
    if (!isActiveWindow()) QApplication::alert(this);
}
void SshWindow::hostKey(const QJsonObject &q) {
    const bool changed=q["changed"].toBool();
    const auto host=q["host"].toString(),print=q["fingerprint"].toString(),kind=q["kind"].toString();
    auto *box=new QMessageBox(changed?QMessageBox::Critical:QMessageBox::Question,changed?tr("The computer's key has changed"):tr("Is this the right computer?"),{},QMessageBox::Cancel,this);
    box->setTextFormat(Qt::PlainText);box->setTextInteractionFlags(Qt::TextSelectableByMouse);
    box->setText(changed?tr("The key of %1 is not the one on record.").arg(host):tr("You have not connected to %1 with SSH here before.").arg(host));
    auto text=changed?
        tr("Someone could be posing as it to read your password and everything you do. Go on only if you know why it changed, such as a new installation. Nothing was sent so far.\n\nNew key: %1\nOn record: %2\nIn %3").arg(print,q["old"].toString(),q["place"].toString()):
        tr("Compare its key with one from its administrator, or go on if you just set it up.")+"\n\n"+kind+"\n"+print;
    if (const auto others=q["others"].toArray();!others.isEmpty()) {
        QStringList list;for (const auto &o:others) list.append(o.toString());
        text+="\n\n"+tr("Other keys are on record for this computer (%1), but it did not show any of them.").arg(list.join(", "));
    }
    box->setInformativeText(text);
    auto *once=box->addButton(tr("Only this time"),QMessageBox::AcceptRole);
    auto *always=box->addButton(changed?tr("Replace the key"):tr("Trust it"),changed?QMessageBox::DestructiveRole:QMessageBox::YesRole);
    if (changed) box->setDefaultButton(QMessageBox::Cancel);
    else box->setDefaultButton(static_cast<QPushButton *>(always));
    asking=box;
    connect(box,&QDialog::finished,this,[this,q,box,once,always]{
        const auto *b=box->clickedButton();
        link->answer(q,b==always?QJsonObject{{"trust","always"}}:b==once?QJsonObject{{"trust","once"}}:QJsonObject{{"cancel",true}});
    });
}
void SshWindow::secret(const QJsonObject &q) {
    const auto type=q["type"].toString(),key=q["key"].toString();
    const bool phrase=type=="passphrase",prompts=type=="prompts",password=type=="password" || q["password"].toBool(),again=q["again"].toBool();
    // The saved one did not work, so it goes.
    if (password && !storedFor.isEmpty() && about(q)) {Secrets::remove(storedFor);storedFor.clear();}
    if (phrase && !again) if (const auto kept=Secrets::load("ssh key "+key);kept.state==Secrets::State::Found)
        return link->answer(q,{{"text",QString::fromUtf8(kept.value)}});
    if (phrase && again) Secrets::remove("ssh key "+key);
    auto *d=new QDialog(this);d->setObjectName("sshSignIn");
    const auto who=tr("%1 on %2").arg(q["user"].toString(),q["host"].toString());
    d->setWindowTitle(phrase?tr("Unlock your key"):tr("Sign in"));d->setMinimumWidth(420);
    auto *v=new QVBoxLayout(d);v->setContentsMargins(22,22,22,22);v->setSpacing(12);
    v->addWidget(words(phrase?tr("Unlock your key"):tr("Sign in as %1").arg(who),"heading"));
    if (again) v->addWidget(words(phrase?tr("That passphrase was not right."):tr("That was not accepted. Try again."),"error"));
    if (phrase) v->addWidget(words(tr("The server accepts the key %1. Enter its passphrase. It does not leave this computer.").arg(QDir::toNativeSeparators(QString(key).replace(QDir::homePath()+"/","~/")))));
    // What a server writes stays plain text, and never looks like it is ours.
    if (const auto text=(q["name"].toString()+"\n"+q["instructions"].toString()).trimmed();prompts && !text.isEmpty()) v->addWidget(words(tr("The server says: %1").arg(text.left(2000))));
    auto *form=new QFormLayout;v->addLayout(form);
    QList<QLineEdit *> fields;
    const auto field=[&](const QString &label,bool show) {
        auto *e=new QLineEdit;e->setEchoMode(show?QLineEdit::Normal:QLineEdit::Password);e->setAccessibleName(label);
        auto *name=new QLabel(label);name->setTextFormat(Qt::PlainText);name->setWordWrap(label.size()>40);name->setBuddy(e);
        form->addRow(name,e);fields.append(e);
    };
    if (prompts && !q["password"].toBool())
        for (const auto &value:q["prompts"].toArray()) {const auto p=value.toObject();field(p["text"].toString().trimmed().left(300),p["echo"].toBool());}
    else field(phrase?tr("Passphrase"):tr("Password"),false);
    QCheckBox *keep=nullptr;
    if (phrase || (password && about(q))) {
        keep=new QCheckBox(tr("Remember it on this computer"));keep->setToolTip(tr("Kept in %1.").arg(Secrets::location()));v->addWidget(keep);
    }
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(phrase?tr("Unlock"):tr("Sign in"));SshHosts::mainButton(buttons->button(QDialogButtonBox::Ok));
    if (phrase) {
        auto *skip=buttons->addButton(tr("Without this key"),QDialogButtonBox::ActionRole);
        connect(skip,&QPushButton::clicked,d,[d]{d->done(2);});
    }
    v->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,d,&QDialog::accept);connect(buttons,&QDialogButtonBox::rejected,d,&QDialog::reject);
    fields.first()->setFocus();
    asking=d;
    connect(d,&QDialog::finished,this,[this,q,fields,keep,phrase,key,prompts](int result){
        if (result==2) return link->answer(q,{{"skip",true}});
        if (result!=QDialog::Accepted) return link->answer(q,{{"cancel",true}});
        QJsonArray texts;
        for (auto *e:fields) texts.append(e->text());
        if (keep && keep->isChecked()) {
            if (phrase) pendingKeys[key]=fields.first()->text();
            // Only the password of the computer itself, not of one on the way.
            else if (about(q)) pendingSecret=fields.first()->text();
        }
        link->answer(q,prompts?QJsonObject{{"texts",texts}}:QJsonObject{{"text",texts.first()}});
        for (auto *e:fields) e->clear();
    });
}
void SshWindow::exists(const QJsonObject &q) {
    const auto about=[](const QJsonObject &o) {
        const QLocale l;
        return l.formattedDataSize(o["size"].toInteger())+(o["time"].isDouble()?", "+l.toString(QDateTime::fromSecsSinceEpoch(o["time"].toInteger()),QLocale::ShortFormat):QString());
    };
    auto *box=new QMessageBox(QMessageBox::Question,tr("Already there"),tr("%1 is already there.").arg(q["name"].toString()),QMessageBox::NoButton,this);
    box->setTextFormat(Qt::PlainText);box->setInformativeText(tr("Already there: %1\nTo be copied: %2").arg(about(q["old"].toObject()),about(q["new"].toObject())));
    auto *keep=box->addButton(tr("Keep both"),QMessageBox::AcceptRole);
    auto *replace=box->addButton(tr("Replace"),QMessageBox::DestructiveRole);
    auto *skip=box->addButton(tr("Skip"),QMessageBox::ActionRole);
    auto *stop=box->addButton(tr("Stop"),QMessageBox::RejectRole);
    box->setDefaultButton(static_cast<QPushButton *>(keep));box->setEscapeButton(stop);
    auto *rest=new QCheckBox(tr("Do the same for the rest"));box->setCheckBox(rest);
    asking=box;
    connect(box,&QDialog::finished,this,[this,q,box,keep,replace,skip,rest]{
        const auto *b=box->clickedButton();
        const auto choice=b==keep?"keep":b==replace?"replace":b==skip?"skip":nullptr;
        if (choice) files->decided(q,choice,rest->isChecked());
        link->answer(q,choice?QJsonObject{{"choice",choice},{"all",rest->isChecked()}}:QJsonObject{{"cancel",true}});
    });
}
void SshWindow::install() {
    if (!online) return;
    QDir folder(QDir::homePath()+"/.ssh");
    QStringList list=folder.entryList({"*.pub"},QDir::Files|QDir::Hidden,QDir::Name);
    list.removeIf([](const QString &n){return n.endsWith("-cert.pub");});
    QDialog d(this);d.setWindowTitle(tr("Sign in with a key"));d.setMinimumWidth(440);
    auto *v=new QVBoxLayout(&d);v->setContentsMargins(22,22,22,22);v->setSpacing(12);
    v->addWidget(words(tr("Sign in with a key"),"heading"));
    v->addWidget(words(tr("FluxDesk adds the public half of your key to your account on %1. After that you can sign in without a password.").arg(what.title())));
    auto *pick=new QComboBox;pick->setAccessibleName(tr("Key"));
    for (const auto &name:list) pick->addItem("~/.ssh/"+name.chopped(4),folder.filePath(name));
    pick->addItem(tr("Create a new key…"));v->addWidget(pick);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);buttons->button(QDialogButtonBox::Ok)->setText(tr("Add key"));SshHosts::mainButton(buttons->button(QDialogButtonBox::Ok));v->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&d,&QDialog::accept);connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    if (d.exec()!=QDialog::Accepted || !online) return;
    QString line,secretHalf;
    if (const auto file=pick->currentData().toString();!file.isEmpty()) {
        QFile f(file);
        if (f.open(QIODevice::ReadOnly) && f.size()<65536) line=QString::fromUtf8(f.readAll()).trimmed();
        secretHalf=file.chopped(4);
    } else secretHalf=SshHosts::createKey(this,&line);
    if (line.isEmpty() || line.contains('\n')) return;
    const auto id=link->files({{"act","install-key"},{"key",line}});
    tell(tr("Adding the key…"));
    auto *once=new QObject(this);
    connect(link,&SshSession::filesDone,once,[this,once,id,secretHalf](quint32 which,const QJsonObject &reply){
        if (which!=id) return;
        once->deleteLater();
        const auto error=reply["error"].toString();
        if (!error.isEmpty()) {SshHosts::warn(this,tr("Sign in with a key"),tr("The key could not be added. %1").arg(error));return;}
        // A key with an unusual name has to be named in the connection.
        const auto name=secretHalf.section('/',-1);
        bool found=(name=="id_ed25519" || name=="id_ecdsa" || name=="id_rsa") && what.keys.isEmpty() && secretHalf.startsWith(QDir::homePath()+"/.ssh/");
        if (what.keys.contains(secretHalf)) found=true;
        if (!found) {
            what.keys.append(secretHalf);
            // Only the key is added. The rest may have changed since this window opened.
            if (what.source==SshHost::Source::Saved) {
                for (auto h:SshHosts::saved()) if (h.id==what.id) {if (!h.keys.contains(secretHalf)) h.keys.append(secretHalf);found=SshHosts::save(h);}
            } else if (what.source==SshHost::Source::Device) found=SshHosts::keepDevice(what);
        }
        tell(QString(reply["already"].toBool()?tr("This key was already allowed there."):tr("The key was added."))+
             (found?tr(" The next sign-in uses it."):tr(" To use it from now on, save this connection with the key file %1.").arg(QDir::toNativeSeparators(secretHalf))));
    });
}
void SshWindow::details() {
    const bool asks=!what.own;
    QStringList lines{tr("Computer: %1").arg(what.device.isEmpty()?what.address():tr("%1, through FluxDesk").arg(what.title())),asks?tr("Account: %1").arg(what.user):tr("Account: %1, without a password, as someone there allowed").arg(what.user)};
    if (!what.jumps.isEmpty()) lines<<tr("Through: %1").arg(what.jumps);
    if (online) lines<<tr("Key of the computer: %1").arg(facts["hostKey"].toString())<<tr("Key exchange: %1").arg(facts["exchange"].toString())<<tr("Encryption: %1").arg(facts["cipher"].toString());
    else lines<<tr("Not connected");
    if (!what.ignored.isEmpty()) lines<<""<<tr("Not used from your OpenSSH configuration: %1").arg(what.ignored.join(", "));
    if (!bannerText.isEmpty()) lines<<""<<tr("Message from the server:")<<bannerText;
    QMessageBox box(QMessageBox::NoIcon,tr("Connection details"),lines.join('\n'),QMessageBox::Close,this);
    box.setTextFormat(Qt::PlainText);box.setTextInteractionFlags(Qt::TextSelectableByMouse);
    QPushButton *forget=Secrets::load(what.account()).state==Secrets::State::Found?box.addButton(tr("Forget the password"),QMessageBox::ActionRole):nullptr;
    box.exec();
    if (forget && box.clickedButton()==forget && Secrets::remove(what.account())) tell(tr("The password was forgotten."));
}
void SshWindow::link_(const QString &text) {
    const QUrl url(text,QUrl::StrictMode);
    // A terminal can show anything. Only the web and mail open from here.
    if (!url.isValid() || !QStringList{"http","https","mailto"}.contains(url.scheme().toLower())) return;
    // Where it really leads comes first. The address itself can be made to hide it.
    const auto where=url.scheme().toLower()=="mailto"?tr("Write to %1?").arg(url.path().left(200)):tr("Open %1 in your browser?").arg(url.host(QUrl::FullyEncoded));
    QMessageBox box(QMessageBox::Question,tr("Open link"),where,QMessageBox::Cancel,this);
    box.setTextFormat(Qt::PlainText);box.setInformativeText(url.toDisplayString(QUrl::FullyEncoded|QUrl::RemoveUserInfo).left(500));
    auto *go=box.addButton(tr("Open"),QMessageBox::AcceptRole);box.setDefaultButton(go);
    box.exec();
    if (box.clickedButton()==go) QDesktopServices::openUrl(url);
}
void SshWindow::closeEvent(QCloseEvent *e) {
    int running=0;
    for (auto *t:findChildren<TerminalView *>()) running+=t->running() && t->parent();
    if (!ended && online && (running>1 || files->busy() || tunnels->count())) {
        const auto what=files->replacing()?tr("A file on the other computer is being replaced. If this ends now, only half of it is there."):files->busy()?tr("Files are still being copied."):tunnels->count()?tr("Its ports close too."):tr("%1 terminals are open.").arg(running);
        e->ignore();
        if (findChild<QMessageBox *>("sshClose")) return;
        auto *box=new QMessageBox(QMessageBox::Question,tr("Close this connection"),tr("%1 Close the connection?").arg(what),QMessageBox::Yes|QMessageBox::Cancel,this);
        box->setObjectName("sshClose");box->setAttribute(Qt::WA_DeleteOnClose);box->setDefaultButton(QMessageBox::Yes);
        // After the dialog is gone, as this window goes with it.
        connect(box->button(QMessageBox::Yes),&QPushButton::clicked,this,[this]{ended=true;QMetaObject::invokeMethod(this,&QWidget::close,Qt::QueuedConnection);});
        return box->open();
    }
    link->close();
    QWidget::closeEvent(e);
    if (e->isAccepted()) ui::discard(this);
}

SshTunnels::SshTunnels(SshSession *session,QWidget *parent):QWidget(parent),link(session) {
    setObjectName("sshTunnels");
    auto *v=new QVBoxLayout(this);v->setContentsMargins(0,0,0,0);v->setSpacing(6);
    v->addWidget(words(tr("Reach services on the other computer and its network from here, or let it reach one of yours.")));
    table=new QTableWidget(0,2);table->setHorizontalHeaderLabels({tr("Port"),tr("State")});table->setAccessibleName(tr("Ports"));
    table->verticalHeader()->hide();table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Interactive);table->setColumnWidth(1,120);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);table->setShowGrid(false);table->setMinimumWidth(240);v->addWidget(table,1);
    auto *row=new QHBoxLayout;v->addLayout(row);
    auto *add=button(tr("Open a port…"));remove=button(tr("Close port"));browse=button(tr("Open in browser"));
    row->addWidget(add);row->addWidget(remove);row->addWidget(browse);row->addStretch();
    connect(add,&QPushButton::clicked,this,&SshTunnels::ask);
    connect(remove,&QPushButton::clicked,this,[this]{
        const int r=table->currentRow();
        if (r<0 || r>=entries.size()) return;
        if (link) link->endTunnel(entries[r].id);
        entries.removeAt(r);refill();emit changed();
    });
    connect(browse,&QPushButton::clicked,this,[this]{
        const int r=table->currentRow();
        if (r>=0 && r<entries.size() && entries[r].port) QDesktopServices::openUrl(QUrl(QString("http://127.0.0.1:%1/").arg(entries[r].port)));
    });
    connect(table,&QTableWidget::itemSelectionChanged,this,[this]{
        const int r=table->currentRow();
        const bool some=r>=0 && r<entries.size() && !table->selectedItems().isEmpty();
        remove->setEnabled(some);browse->setEnabled(some && entries[r].what["kind"]=="local" && entries[r].port);
    });
    connect(session,&SshSession::tunnelChanged,this,[this](quint32 id,const QJsonObject &news){
        for (auto &e:entries) if (e.id==id) {
            if (news.contains("error")) {e.error=news["error"].toString();e.port=0;e.visitors=0;}
            if (news.contains("port")) {e.port=news["port"].toInt();e.error.clear();e.warning.clear();}
            if (news.contains("visitors")) e.visitors=news["visitors"].toInt();
            if (news.contains("warning")) e.warning=news["warning"].toString();
        }
        refill();
    });
    connect(session,&SshSession::stateChanged,this,[this](const QString &state){
        if (state=="ready") return;
        for (auto &e:entries) {e.port=0;e.visitors=0;}
        refill();
    });
    refill();
}
void SshTunnels::again() {
    for (auto &e:entries) if (link) {e.error.clear();e.id=link->openTunnel(e.what);}
    refill();
}
void SshTunnels::add(const QJsonObject &tunnel) {
    if (!link) return;
    entries.append({link->openTunnel(tunnel),tunnel});
    refill();emit changed();
}
QString SshTunnels::describe(int row) const {
    if (row<0 || row>=entries.size()) return {};
    const auto &e=entries[row];
    if (!e.error.isEmpty()) return e.error;
    if (!e.port) return tr("Waiting for the connection");
    return (e.warning.isEmpty()?QString():e.warning+" ")+(e.visitors?tr("Open · %1 in use").arg(e.visitors):tr("Open"));
}
void SshTunnels::refill() {
    const int row=table->currentRow();
    table->setRowCount(int(entries.size()));
    for (int i=0;i<entries.size();++i) {
        auto what=entries[i].what;
        if (entries[i].port) what["port"]=entries[i].port;
        const QStringList texts{SshHosts::tunnelText(what),describe(i)};
        for (int c=0;c<2;++c) {
            auto *item=table->item(i,c);
            if (!item) {item=new QTableWidgetItem;table->setItem(i,c,item);}
            item->setText(texts[c]);item->setToolTip(SshHosts::plainTip(texts[c]));
        }
    }
    if (row>=0 && row<entries.size()) table->setCurrentCell(row,0);
    else {remove->setEnabled(false);browse->setEnabled(false);}
    emit table->itemSelectionChanged();
}
void SshTunnels::ask() {
    if (findChild<QDialog *>("sshTunnel")) return;
    auto *d=new QDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);d->setObjectName("sshTunnel");d->setWindowTitle(tr("Open a port"));d->setMinimumWidth(ui::dp(520));
    auto *v=new QVBoxLayout(d);v->setContentsMargins(22,22,22,22);v->setSpacing(12);
    v->addWidget(words(tr("Open a port"),"heading"));
    auto *kind=new ui::Combo;kind->setAccessibleName(tr("Kind"));
    kind->addItem(tr("Reach a service there from this computer"),"local");
    kind->addItem(tr("Let the other computer reach a service here"),"remote");
    kind->addItem(tr("SOCKS proxy: browse from there"),"dynamic");v->addWidget(kind);
    auto *form=new QFormLayout;v->addLayout(form);
    const auto number=[](int value){auto *s=new QSpinBox;s->setRange(0,65535);s->setValue(value);s->setSpecialValueText(tr("Any free port"));s->setButtonSymbols(QAbstractSpinBox::NoButtons);return s;};
    auto *port=number(0),*to=number(8080);auto *host=new QLineEdit("127.0.0.1");
    auto *usual=new ui::Combo;usual->setAccessibleName(tr("Service"));
    usual->addItem(tr("Another one"),0);
    for (const auto &[text,value]:std::initializer_list<std::pair<QString,int>>{{tr("Website"),80},{tr("Website, encrypted"),443},{tr("Website of a program, 8080"),8080},
             {tr("Website of a program, 3000"),3000},{tr("Remote Desktop (RDP)"),3389},{tr("Screen Sharing (VNC)"),5900},{"SSH",22},{tr("Windows file sharing (SMB)"),445},
             {tr("Printer"),631},{"PostgreSQL",5432},{"MySQL",3306}}) usual->addItem(text,value);
    usual->setCurrentIndex(usual->findData(to->value()));
    connect(usual,&QComboBox::activated,d,[usual,to]{if (const int p=usual->currentData().toInt()) to->setValue(p);});
    connect(to,&QSpinBox::valueChanged,d,[usual](int p){const int at=usual->findData(p);usual->setCurrentIndex(qMax(0,at));});
    auto *open=new QCheckBox(tr("Also for other computers on this network"));open->setToolTip(tr("Without this, only programs on this computer can use it."));
    to->setMinimum(1);to->setSpecialValueText({});
    form->addRow(tr("Service"),usual);form->addRow(tr("Port on that computer"),to);form->addRow(tr("Or on one it can reach"),host);form->addRow(tr("Port here"),port);form->addRow(QString(),open);
    host->setAccessibleName(tr("Computer it can reach"));to->setAccessibleName(tr("Port on that computer"));port->setAccessibleName(tr("Port here"));
    auto *hint=words({});v->addWidget(hint);
    const auto refresh=[=]{
        const auto k=kind->currentData().toString();
        const bool dynamic=k=="dynamic",here=k=="remote";
        form->setRowVisible(host,!dynamic);form->setRowVisible(to,!dynamic);form->setRowVisible(usual,!dynamic);
        const auto name=[form](QWidget *field,const QString &text){if (auto *l=qobject_cast<QLabel *>(form->labelForField(field))) l->setText(text);};
        name(to,here?tr("Port of this computer"):tr("Port on that computer"));name(host,here?tr("Or of one this can reach"):tr("Or on one it can reach"));
        name(port,here?tr("Port there"):tr("Port here"));
        open->setText(k=="remote"?tr("Also for other computers on that network"):tr("Also for other computers on this network"));
        hint->setText(dynamic?tr("Set a program to use the SOCKS5 proxy 127.0.0.1 with this port. Its connections then start at the server."):
                      k=="remote"?tr("The port opens on the other computer. Connections to it arrive at the address you enter here."):
                      tr("127.0.0.1 means that computer itself. The name or address of any other one it can reach works too."));
        if (dynamic && port->value()==0) port->setValue(1080);
    };
    connect(kind,&QComboBox::currentIndexChanged,d,refresh);refresh();
    auto *error=words({},"error");v->addWidget(error);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);buttons->button(QDialogButtonBox::Ok)->setText(tr("Open port"));SshHosts::mainButton(buttons->button(QDialogButtonBox::Ok));v->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::rejected,d,&QDialog::reject);
    connect(buttons,&QDialogButtonBox::accepted,d,[=,this]{
        const auto k=kind->currentData().toString();
        const auto near=host->text().trimmed();
        const auto text=(open->isChecked()?"*:":"")+QString::number(port->value())+(k=="dynamic"?QString():":"+(near.contains(':')?"["+near+"]":near)+":"+QString::number(to->value()));
        const auto t=SshHosts::tunnel(k,text);
        if (!t) return error->setText(tr("Enter a name or address, without a URL."));
        add(*t);
        table->setCurrentCell(table->rowCount()-1,0);
        d->accept();
    });
    d->open();
}
}
