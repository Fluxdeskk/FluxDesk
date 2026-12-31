#include "halls.h"
#include "home.h"
#include "relays.h"
#include "screenmap.h"
#include "shortcuts.h"
#include "language.h"
#include "awake.h"
#include "circle.h"
#include "code.h"
#include "computers.h"
#include "desktopasks.h"
#include "guide.h"
#include "parts.h"
#include "deviceid.h"
#include "entrance.h"
#include "startup.h"
#include "virtualscreen.h"
#include "helpindex.h"
#include "helpassistant.h"
#include "viewingsession.h"
#include "workspace.h"
#include "managed.h"
#include "archivequeue.h"
#include "collaboration.h"
#include "codewindow.h"
#include "shareddocs.h"
#include "usbshare.h"
#include "participants.h"
#include "teamunattended.h"
#include "mcp.h"
#include "mcptools.h"
#include "shelldoor.h"
#include "sshdesktop.h"
#include "sshwindow.h"
#include "stats.h"
#include "tabwindow.h"
#include "updatewindow.h"
#include "brandinfo.h"
#include "handcontrol.h"
#include "log.h"
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QCloseEvent>
#include <QDialog>
#include <QFrame>
#include <QHostInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkInterface>
#include <QPainter>
#include <QPlainTextEdit>
#include <QHelpEvent>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QShortcut>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QUrl>
#include <QVBoxLayout>
#include <QStackedWidget>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QToolTip>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <windows.h>
// objbase.h defines COM's `interface`, which shlguid.h needs and WIN32_LEAN_AND_MEAN leaves out.
#include <objbase.h>
#include <appmodel.h>
#include <shobjidl.h>
#include <shlguid.h>
#endif

namespace flux {
namespace {
using namespace parts;
const QString product=QString::fromUtf8(brand::name);
#ifdef Q_OS_WIN
// A .lnk keeps the arguments, which a plain link to the program cannot.
bool windowsShortcut(const QString &path,const QString &program,const QString &arguments,const QString &description) {
    auto wide=[](const QString &text){return reinterpret_cast<const wchar_t *>(text.utf16());};
    const HRESULT com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    IShellLinkW *shortcut=nullptr;
    HRESULT result=CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&shortcut));
    bool saved=SUCCEEDED(result);
    if (saved) {
        const auto target=QDir::toNativeSeparators(program),folder=QDir::toNativeSeparators(QFileInfo(program).absolutePath());
        const auto file=QDir::toNativeSeparators(path);
        shortcut->SetPath(wide(target));shortcut->SetArguments(wide(arguments));shortcut->SetWorkingDirectory(wide(folder));
        shortcut->SetDescription(wide(description.left(250)));shortcut->SetIconLocation(wide(target),0);
        IPersistFile *store=nullptr;
        saved=SUCCEEDED(result=shortcut->QueryInterface(IID_PPV_ARGS(&store)));
        if (saved) {saved=SUCCEEDED(result=store->Save(wide(file),TRUE));store->Release();}
        shortcut->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    if (!saved) qCWarning(lcApp).noquote()<<"Could not save the shortcut"<<QDir::toNativeSeparators(path)+":"<<Log::systemError(result);
    return saved;
}
#endif
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
// Adding a virtual screen can take most of a minute, and Windows shows other
// layouts on the way. A Mac without a monitor swaps its only display for one
// that FluxDesk puts in its place. Look at the displays only once it is done.
void afterScreensSettle(QObject *context,std::function<void()> then) {
    QTimer::singleShot(4000,context,[context,then=std::move(then)]() mutable {
        if (changingVirtualScreen()) afterScreensSettle(context,std::move(then));
        else then();
    });
}
#endif
const QStringList modeNames{"Motion","Studio","Lossless","Weave"};
QString virtualScreenNote() {
#ifdef Q_OS_WIN
    if (screenApproval()==ScreenApproval::Missing)
        return tr("Windows will ask for an administrator on this computer. Approve it once and later screens open without asking.");
#elif defined(Q_OS_LINUX)
    if (QGuiApplication::platformName().startsWith("wayland"))
        return tr("Your desktop will ask on this computer. Choose the virtual display.");
#endif
    return tr("Adding a virtual screen.");
}
class DisplayPreview final : public QWidget {
public:
    DisplayPreview() {setFixedSize(64,42);}
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.fillRect(QRect(1,0,62,36),ui::colors().text);
        const auto art=ui::artwork();
        p.drawImage(QRectF(3,2,58,32),art,QRectF(0,art.height()*.09,art.width(),art.height()*.55));
        p.fillRect(29,36,6,4,ui::colors().muted);p.fillRect(20,40,24,2,ui::colors().text);
    }
};
class DisplayChoice final : public QCheckBox {
public:
    DisplayChoice(const Display &d,int index) {
        setObjectName("display");setCursor(Qt::PointingHandCursor);ui::fix(this,0,68);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        auto *r=horizontal(this,9);r->setContentsMargins(10,8,10,8);
        auto *image=new DisplayPreview;image->setAttribute(Qt::WA_TransparentForMouseEvents);
        r->addWidget(image);auto *c=column(nullptr,0,3);r->addLayout(c,1);
        QString title=tr("Screen %1").arg(index+1);
        if (!index) title+=" · "+tr("Main");
        auto size=QString("%1 × %2").arg(d.pixels.width()).arg(d.pixels.height());
        if (d.portal) {
            const bool known=DesktopAsks::remembers(true) || DesktopAsks::remembers(false);
            title=known?tr("Your desktop remembers it"):tr("Choose a screen after approval");
            size=known?tr("It does not ask again"):DesktopAsks::control()?tr("Your desktop asks which one"):tr("Your desktop asks · View only");
        }
        if (!supported(d.pixels)) size+="   ·   "+tr("Unsupported");
        auto *top=label(title,"rowTitle"),*bottom=label(size,"subtle");
        top->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bottom->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        c->addStretch();c->addWidget(top);c->addWidget(bottom);c->addStretch();
        setAccessibleName(title+", "+size);setToolTip(d.name+"   "+size);
        if (d.portal) setToolTip(DesktopAsks::control()?tr("Your desktop asks which screen to share, and whether others may use it."):tr("Your desktop asks which screen to share. It lets others only watch."));
        auto *check=new Indicator("displayIndicator",20,16);r->addWidget(check);
        connect(this,&QCheckBox::toggled,check,&Indicator::setChecked);
        for(auto *l:findChildren<QLabel *>()) l->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
protected:
    bool hitButton(const QPoint &pos) const override {return rect().contains(pos);}
    void paintEvent(QPaintEvent *event) override {
        QCheckBox::paintEvent(event);
        if (!hasFocus() || !window()->testAttribute(Qt::WA_KeyboardFocusChange)) return;
        QPainter p(this);p.setPen(QPen(ui::colors().accent,2,Qt::SolidLine,Qt::SquareCap,Qt::MiterJoin));p.drawRect(rect().adjusted(5,5,-6,-6));
    }
};
}
// Leave room for the edition beside it.
static QPixmap sidebarLogo(bool compact) {
    if constexpr (brand::branded) {
        // A renamed build shows its own icon and name, never the FluxDesk logo.
        const int side=compact?22:28;
        QFont f=QApplication::font();f.setPixelSize(compact?15:18);f.setWeight(QFont::Bold);
        const QFontMetrics metrics(f);
        const auto name=metrics.elidedText(product,Qt::ElideRight,compact?96:132);
        const int width=side+8+metrics.horizontalAdvance(name);
        QPixmap pm(width*3,side*3);pm.fill(Qt::transparent);pm.setDevicePixelRatio(3);
        QPainter p(&pm);p.setRenderHint(QPainter::Antialiasing);
        mark().paint(&p,QRect(0,0,side,side));
        p.setFont(f);p.setPen(ui::colors().sideText);
        p.drawText(QRect(side+8,0,width-side-8,side),Qt::AlignVCenter|Qt::AlignLeft,name);
        return pm;
    }
#ifdef FLUX_LITE
    return ui::logo(qRound((compact?21:27)*(1+(ui::textSize()-100)*.003)),true);
#else
    return ui::logo(qRound((compact?24:30)*(1+(ui::textSize()-100)*.003)),true);
#endif
}
void Home::showPresence() {
    if (allComputers) allComputers->showStates([this](const Saved::Device &device){return presenceOf(device);});
    for (auto *grid:{computers,tailnet,around})
        if (grid) grid->showStates([this](const Saved::Device &device){return presenceOf(device);});
}
namespace {
// An entry of the side bar. A word that is longer than its place ends in "…",
// and all of it comes up under the pointer.
class SideEntry final : public QPushButton {
public:
    using QPushButton::QPushButton;
protected:
    int over() const {return sizeHint().width()-width();}
    void paintEvent(QPaintEvent *) override {
        QStylePainter p(this);
        QStyleOptionButton option;initStyleOption(&option);
        if (over()>0) option.text=fontMetrics().elidedText(option.text,Qt::ElideRight,fontMetrics().horizontalAdvance(option.text)-over());
        p.drawControl(QStyle::CE_PushButton,option);
        // Something waits behind it.
        if (property("news").toBool()) p.fillRect(QRect(width()-ui::dp(12),(height()-ui::dp(8))/2,ui::dp(8),ui::dp(8)),QColor("#12a150"));
    }
    bool event(QEvent *event) override {
        if (event->type()!=QEvent::ToolTip || !toolTip().isEmpty() || over()<=0) return QPushButton::event(event);
        QToolTip::showText(static_cast<QHelpEvent *>(event)->globalPos(),text(),this);
        return true;
    }
};
}
QFrame *Home::sidebar() {
    auto *panel=frame("side");
    auto *v=column(panel,14,4);
    auto *identity=row(v,5);identity->setContentsMargins(6,0,0,0);
    auto *logo=label("","logo");logo->setAccessibleName(product);
    logo->setPixmap(sidebarLogo(false));identity->addWidget(logo);
#ifdef FLUX_LITE
    identity->addWidget(label(tr("LITE"),"edition"),0,Qt::AlignVCenter);
#endif
    identity->addStretch();
    auto *by=maker();by->setContentsMargins(6,0,0,0);v->addSpacing(1);v->addWidget(by);
    auto *group=new QButtonGroup(this);
    auto nav=[&](QString title,Icon glyph,QString id) {
        auto *b=new SideEntry(title);b->setObjectName(id);b->setCursor(Qt::PointingHandCursor);b->setAutoDefault(false);
        b->setIcon(ui::glyph(glyph,Tone::Side));ui::fixIcon(b,20,28);
        b->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
        v->addWidget(b);
        if (id=="nav" || id=="library") {b->setCheckable(true);group->addButton(b);}
        return b;
    };
    auto tab=[&](QString text,Icon glyph) {
        int i=int(tabs.size());
        auto *b=nav(text,glyph,"nav");tabs.append(b);
        connect(b,&QPushButton::clicked,this,[this,i]{showPage(i);});
        auto *shortcut=new QShortcut(QKeySequence(Qt::CTRL|Qt::Key(Qt::Key_1+i)),this);
        connect(shortcut,&QShortcut::activated,this,[this,i]{showPage(i);});
        b->setToolTip(text+"    "+shortcut->key().toString(QKeySequence::NativeText));
    };
    v->addSpacing(16);
    tab(tr("Home"),Icon::Home);
    auto libraryLink=[&](QString text,Icon glyph,Library::Section section) {
        auto *b=nav(text,glyph,"library");libraryNav.append(b);
        connect(b,&QPushButton::clicked,this,[this,section]{openLibrary(section);});
        return b;
    };
    libraryLink(tr("Computers"),Icon::MonitorPair,Library::Computers);
    tab(tr("Share"),Icon::Share);
    v->addSpacing(14);v->addWidget(label(tr("More"),"group"));v->addSpacing(1);
    libraryLink(tr("History"),Icon::History,Library::History);
    libraryLink(tr("Recordings"),Icon::Recordings,Library::Recordings);
    libraryLink("SSH",Icon::Terminal,Library::Ssh)->setToolTip(tr("Terminals, files and tunnels on other computers"));
    auto *code=codeEntry=nav(tr("Shared code"),Icon::Code,"codeSpace");
    code->setToolTip(tr("Write code and text together with everyone in a session"));
    connect(code,&QPushButton::clicked,this,[]{CodeWindow::openAll();});
    auto *docs=&SharedDocs::here();
    docs->setAllowed(!Managed::denied("clipboardSync")); // From the start, as visitors of other programs come here too.
    // After whoever sent it is through, since a line that ends still counts until then.
    connect(docs,&SharedDocs::listChanged,this,&Home::updateCode,Qt::QueuedConnection);
    connect(docs,&SharedDocs::circlesChanged,this,&Home::updateCode,Qt::QueuedConnection);
    connect(docs,&SharedDocs::allowedChanged,this,&Home::updateCode,Qt::QueuedConnection);
    connect(docs,&SharedDocs::arrived,this,[this](SharedDoc *doc,DocLine *line){
        // Whoever works in another program would not see it.
        if (QApplication::activeWindow() || !tray || !tray->isVisible()) return;
        tray->showMessage(QString::fromUtf8(brand::name),tr("%1 shares “%2” with you. Open it with Shared code.").arg(line->name(),doc->title()),QSystemTrayIcon::Information,6000);
    });
    teamSpace=nav(tr("Teams"),Icon::Users,"teamSpace");
    teamSpace->setToolTip(tr("Share a workspace with other people"));
    connect(teamSpace,&QPushButton::clicked,this,[this]{openWorkspace();});
    v->addStretch();
    tab(tr("Settings"),Icon::Settings);
    helpButton=nav(tr("Help"),Icon::Help,"help");
    helpButton->setToolTip(tr("Help and keyboard shortcuts    F1"));
    connect(helpButton,&QPushButton::clicked,this,[this]{showHelp();});
    connect(new QShortcut(QKeySequence(Qt::Key_F1),this),&QShortcut::activated,this,[this]{showHelp();});
    v->addSpacing(7);v->addWidget(line());v->addSpacing(10);
    auto *device=row(v,10);device->setContentsMargins(5,0,0,0);
    auto *tile=icon(Icon::Monitor,20,Tone::Side);tile->setObjectName("deviceTile");ui::fix(tile,37,37);
    device->addWidget(tile);
    auto *name=column(nullptr,0,2);device->addLayout(name,1);
    local=label("","device");local->setToolTip(Saved::ownName());
    local->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    name->addWidget(local);name->addWidget(new Elided(tr("This computer")+" · "+Saved::ownId(),"footText"));
    return panel;
}
QWidget *Home::toolbar() {
    auto *top=new QWidget;
    auto *h=horizontal(top,12);
    finder=button("","finder");finder->setAccessibleName(tr("Quick find"));
    ui::fix(finder,0,42);finder->setMaximumWidth(380);
    finder->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    auto *search=horizontal(finder,10);search->setContentsMargins(13,0,8,0);
    search->addWidget(icon(Icon::Search,18));
    auto *prompt=label(tr("Search"),"subtle");
    search->addWidget(prompt,1);
    auto *shortcut=new QShortcut(QKeySequence(Qt::CTRL|Qt::Key_K),this);
    auto keys=shortcut->key().toString(QKeySequence::NativeText);
    search->addWidget(label(keys,"key"),0,Qt::AlignVCenter);
    for (auto *l:finder->findChildren<QLabel *>()) l->setAttribute(Qt::WA_TransparentForMouseEvents);
    finder->setToolTip(tr("Find a computer, a setting or an answer    %1").arg(keys));
    connect(shortcut,&QShortcut::activated,this,&Home::quickFind);
    connect(finder,&QPushButton::clicked,this,&Home::quickFind);
    connect(new QShortcut(QKeySequence::Find,this),&QShortcut::activated,this,[this]{
        if (library && library->isVisible()) library->filterBy(library->filterText());
        else quickFind();
    });
    h->addWidget(finder,3);h->addStretch(1);
    // A new version, or how far its update is. See updatewindow.cpp.
    updateBadge=action("",Icon::Refresh,"updates");updateBadge->setAccessibleName(tr("Updates"));
    ui::fixIcon(updateBadge,19);updateBadge->hide();
    connect(updateBadge,&QPushButton::clicked,this,[this]{if (accessBehind && UpdateWindow::summary(*updates).isEmpty()) openStartup();else openUpdates();});
    connect(updates,&Update::changed,this,&Home::showUpdates);
    h->addWidget(updateBadge);
    // While AI agents may operate this app. It opens their settings. See mcp.h.
    agentsBadge=action(tr("AI agents on"),Icon::Link,"agents",Tone::Positive);
    agentsBadge->setAccessibleName(tr("AI agents"));ui::fixIcon(agentsBadge,19);agentsBadge->hide();
    connect(agentsBadge,&QPushButton::clicked,this,&Home::openAgents);
    h->addWidget(agentsBadge);
    workspace=action(tr("Personal"),Icon::User,"workspace",Tone::Muted);
    workspace->setAccessibleName(tr("Workspaces"));ui::fixIcon(workspace,19,23);
    workspace->setToolTip(tr("Open workspace or join a team"));
    workspace->hide(); // Until there is a team.
    connect(workspace,&QPushButton::clicked,this,[this]{openWorkspace();});
    connect(team,&Team::changed,this,&Home::updateWorkspace);
    h->addWidget(workspace);
    auto *switcher=frame("themeSwitch");h->addWidget(switcher);
    auto *toggle=horizontal(switcher,2);toggle->setContentsMargins(3,3,3,3);
    auto *group=new QButtonGroup(switcher);
    auto themeButton=[&](Icon glyph,QString title,bool dark){
        auto *b=action("",glyph,"theme",Tone::Muted);ui::fixIcon(b,18);ui::fix(b,36,34);
        b->setCheckable(true);group->addButton(b);b->setChecked(dark==ui::darkMode());
        b->setAccessibleName(title);b->setToolTip(title);toggle->addWidget(b);
        connect(b,&QPushButton::clicked,this,[this,dark]{setTheme(dark);});
        return b;
    };
    sun=themeButton(Icon::Sun,tr("Light theme"),false);
    moon=themeButton(Icon::Moon,tr("Dark theme"),true);
    return top;
}
void Home::setTheme(bool dark) {
    ui::setDarkMode(dark);
    themeChanged();
}
// The colors, the contrast or the text size are different now.
void Home::themeChanged() {
    side->findChild<QLabel *>("logo")->setPixmap(sidebarLogo(property("compact").toBool()));
    (ui::darkMode()?moon:sun)->setChecked(true);
    appearance->setCurrent(ui::followsSystem()?0:ui::darkMode()?2:1);
    showPresence();
    QResizeEvent same(size(),size());resizeEvent(&same);
}
void Home::startHands() {hands->start();}
Home::Home() {
    DesktopAsks::begin(this,[this]{refresh();});
    team=new Team(this);
    door=new ShellDoor(this);
    stats=new Stats(this);
    updates=new Update(this);
    hands=new HandControl(this);
    circle=new Circle(this);
    connect(circle,&Circle::listChanged,this,&Home::refreshDevices,Qt::QueuedConnection);
    // Nobody here agreed to any of that, so it should not happen unnoticed. The history keeps it, as the next notice comes soon.
    const auto news=[this](const QString &text,const char *entry,const QString &who){
        Workspace::log(entry,who);
        showNotice(text);offerRemedy(tr("Your other devices"),[this]{openCircle();});
        if (tray && tray->isVisible() && !isVisible()) tray->showMessage(QString::fromUtf8(brand::name),text,QSystemTrayIcon::Information,10000);
    };
    connect(circle,&Circle::appeared,this,[news](const QString &name,const QString &by){
        news(tr("%1 now has your list of computers. %2 let it in.").arg(name,by),"New device in the common list",name+" · "+by);
    });
    connect(circle,&Circle::vanished,this,[news](const QString &name,const QString &by){
        news(by.isEmpty()?tr("%1 left your list of devices.").arg(name):tr("%1 is no longer one of your devices. %2 took it out.").arg(name,by),"Device left the common list",by.isEmpty()?name:name+" · "+by);
    });
    connect(circle,&Circle::parted,this,[news](const QString &name){
        news(tr("%1 no longer shares its list with this device.").arg(name),"No longer in one list",name);
    });
    connect(circle,&Circle::broughtTo,this,[news](const QString &computer,const QString &by){
        news(tr("This device can connect to %1 now. %2 brought it there.").arg(computer,by),"Brought to a computer",computer+" · "+by);
    });
    connect(circle,&Circle::removed,this,[this,news]{
        // The window for it says so itself.
        if (circleDialog) return Workspace::log("Taken out of the common list",{});
        news(tr("Another device took this one out of the common list. This device keeps its own computers."),"Taken out of the common list",{});
    });
    unattended=new TeamUnattended(team);
    connect(unattended,&TeamUnattended::requested,this,[this](const UnattendedRequest &request){hostUnattended(unattended,request);});
    connect(unattended,&TeamUnattended::enrolled,this,&Home::enrolled);
    connect(team,&Team::changed,this,[this]{takeStation();});
    unattended->start();
    QTimer::singleShot(0,this,&Home::takeStation);
#ifdef FLUX_LOGIN_AGENT
    auto *around=new QTimer(this);
    connect(around,&QTimer::timeout,this,&Home::lookAround);
    around->start(2000);
#endif
    // Nobody visits yet. Access for one visit that never said goodbye ends soon.
    Saved::settleVisits();
    // Recordings that the workspace collects upload in the background, even after a restart.
    connect(ArchiveQueue::of(team),&ArchiveQueue::message,this,[this](QString text){showNotice(text);});
    options=Managed::shareDefaults();
    connect(team->device(),&Managed::profileChanged,this,&Home::applyProfile);
    settingsTimer=new QTimer(this);settingsTimer->setSingleShot(true);settingsTimer->setInterval(1000);
    connect(settingsTimer,&QTimer::timeout,this,[this]{Unattended::apply(streamSettings());});
    setObjectName("root");setWindowTitle(qApp->applicationName());setMinimumSize(770,558);
    // There may be no monitor at all, for example with the lid closed.
    const auto *monitor=QGuiApplication::primaryScreen();
    auto space=monitor?monitor->availableGeometry().size():QSize(1280,800);
    resize(QSize(1120,720).boundedTo(space-QSize(36,66)).expandedTo(minimumSize()));
    auto *base=horizontal(this,0);base->setSizeConstraint(QLayout::SetNoConstraint);
    side=sidebar();base->addWidget(side);
    auto *area=new QWidget;area->setObjectName("pageArea");base->addWidget(area,1);
    bodyLayout=column(area);bar=toolbar();bodyLayout->addWidget(bar);
    pages=new QStackedWidget;pages->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    bodyLayout->addWidget(pages,1);
    pages->addWidget(connectPage());
    for (auto *page:{sharePage(),settingsPage(),sessionPage()}) pages->addWidget(roomy(page,rooms));
    auto *libraryPanel=frame();auto *libraryContent=new QWidget;
    libraryLayout=column(libraryContent,0,14);sections.append(libraryLayout);
    column(libraryPanel)->addWidget(scrolling(libraryContent));
    libraryTitle=label("","title");
    auto *libraryHead=row(libraryLayout);libraryHead->addWidget(libraryTitle,1);
    ownDevices=button(tr("Your other devices…"));ownDevices->setObjectName("ownDevices");ownDevices->setToolTip(tr("Keep this list the same on all of them"));
    connect(ownDevices,&QPushButton::clicked,this,[this]{openCircle();});
    libraryHead->addWidget(ownDevices);
    allComputers=new ComputerList;libraryLayout->addWidget(allComputers);
    allComputers->hide();
    connect(allComputers,&ComputerList::chosen,this,[this](const Saved::Device &device){showPage(0);openComputer(device);});
    connect(allComputers,&ComputerList::menuWanted,this,&Home::computerMenu);
    pages->addWidget(roomy(libraryPanel,rooms));
    // Messages have the full width and stay until read. Some offer what to do next.
    notification=frame("notice");auto *n=horizontal(notification,11);n->setContentsMargins(15,10,9,10);
    noticeIcon=icon(Icon::Alert,20,Tone::Danger);n->addWidget(noticeIcon,0,Qt::AlignTop);
    notice=label("","noticeText");n->addWidget(notice,1);
    noticeAction=button("","soft");noticeAction->hide();n->addWidget(noticeAction);
    connect(noticeAction,&QPushButton::clicked,this,[this]{
        const auto run=std::exchange(remedy,nullptr);
        showNotice({});
        if (run) run();
    });
    auto *dismiss=action("",Icon::Close,"dismiss",Tone::Muted);dismiss->setAccessibleName(tr("Dismiss message"));n->addWidget(dismiss,0,Qt::AlignTop);
    connect(dismiss,&QPushButton::clicked,this,[this]{showNotice({});});
    notification->hide();
    auto *strip=horizontal(nullptr,0);strip->addWidget(notification);bodyLayout->insertLayout(1,strip);strips={strip,bar->layout()};
    auto changed=[this]{
        refreshDestinations();
        if (!link && pages->currentIndex()==1) refresh();
    };
    auto watch=[this,changed](QScreen *s){connect(s,&QScreen::geometryChanged,this,changed);};
    connect(qApp->styleHints(),&QStyleHints::colorSchemeChanged,this,[this]{QTimer::singleShot(0,this,&Home::themeChanged);});
    for (auto *s:QApplication::screens()) watch(s);
    connect(qApp,&QGuiApplication::screenAdded,this,[watch,changed](QScreen *s){watch(s);changed();});
    connect(qApp,&QGuiApplication::primaryScreenChanged,this,changed);
    connect(qApp,&QGuiApplication::screenRemoved,this,[this,changed](QScreen *s){
        // Detaching a temporary monitor also delivers screenRemoved.
        // End the share only if an originally approved display changed. The
        // first screen of a computer without a monitor also takes the place of
        // one that Qt made up. What is still being chosen may be out of date.
        auto verify=[this]{
            const auto &shown=sharing?originalDisplays:pendingDisplays;
            if ((link || sharing) && hosting && (shown.isEmpty() || !displaysPresent(shown,seen()))) {
                qCWarning(lcSession)<<(sharing?"A shared display is gone or changed after a monitor was removed. Sharing ends.":
                                       "A monitor was removed before sharing started. The pending share ends.");
                // A device with saved access and control comes back by itself,
                // to the displays there are then or to a virtual one.
                if (sharing && link && comesBack())
                    QMetaObject::invokeMethod(link,&Link::leave);
                else end();
            }
        };
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // The system reports half-finished layouts while a virtual screen comes
        // or goes. Capture checks its own output, so look again once settled.
        if ((sharing || !pendingDisplays.isEmpty()) && changingVirtualScreen()) afterScreensSettle(this,verify);
        else
#endif
        verify();
        // Its windows move to the monitors with the most room, one at a time.
        for (auto *client:sessions) for (auto *w:client->windows())
            w->leaveMonitor(s);
        if (auto *tabs=TabWindow::here()) tabs->leaveMonitor(s);
        changed();
    });
    presence=new Presence(this);
    connect(presence,&Presence::changed,this,&Home::showPresence);
    presenceTimer=new QTimer(this);presenceTimer->setSingleShot(true);
    connect(presenceTimer,&QTimer::timeout,this,&Home::checkPresence);
    connect(pages,&QStackedWidget::currentChanged,this,&Home::checkPresence);
    connect(qApp,&QGuiApplication::applicationStateChanged,this,&Home::checkPresence);
    refreshDestinations();resetPermissions();showPage(0);
    if (team->managed() || Managed::deniedTools()) updateWorkspace();
    refreshDevices();
    // A resolution a session changed comes back if the app ended without that.
    if (!ModeRecord::entries().isEmpty()) if (auto modes=flux::resolutions()) ModeRecord::restore(*modes,displays());
    halls=new Halls(this);
    connect(halls,&Halls::arrived,this,&Home::visitorArrived);
    connect(halls,&Halls::ended,this,[this](int,const QString &error){
        if (!error.isEmpty()) showNotice(tr("Saved access is unavailable. %1").arg(error));
        QTimer::singleShot(error.isEmpty()?0:5000,this,&Home::listenForSaved);
    });
    listenForSaved();
    watchSessions();
    if (const auto there=Unattended::status();served && !there.silent && !there.current)
        showNotice(tr("Access before sign-in uses another version of %1. Update it under Settings, Access.").arg(product));
    // AI agents, if the person here turned them on. See mcp.h.
    agents=new McpServer(this);
    connect(agents,&McpServer::changed,this,&Home::showAgents);
    connect(agents,&McpServer::used,this,[this]{
        showAgents();
        QTimer::singleShot(15500,this,&Home::showAgents);
    });
    agents->start();
    if (McpServer::enabled() && !agents->listening()) showNotice(tr("AI agents can't connect: %1").arg(agents->problem()));
    showAgents();
    Relays::lookAtSystem(this,[this]{connectionChanged();});
    // macOS reopened the app after Screen Recording was allowed.
    if (SystemAccess::resumes()) {
        showNotice(tr("This Mac can now be shared."),true);
        offerRemedy(tr("Show code"),[this]{quickShare();});
    }
}
Home::~Home() {
    ui::silenceDialogs(this);
    // Agents first, so that nothing they asked for runs while the rest goes.
    delete std::exchange(agents,nullptr);
    search.reset();desk.reset();
    pages->disconnect(this);presenceTimer->stop();presence->cancel();
    if (comeback && comeback->given) *comeback->given=1;
    leaving=true;stopListeners();
    for (auto *l:std::exchange(arriving,{})) {l->disconnect(this);QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();});}
    participants.reset();
    auto stop=[this](Link *l) {
        l->disconnect(this);
        QMetaObject::invokeMethod(l,[l]{l->stop();l->deleteLater();},Qt::QueuedConnection);
    };
    if (link) stop(link);
    for (auto *client:sessions) {auto *l=client->transport;delete client;stop(l);}
    finishTransports(this);
}
void Home::showEvent(QShowEvent *event) {
    if (tray) tray->hide();
    QWidget::showEvent(event);
    checkPresence();
}
void Home::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    checkPresence();
}
void Home::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    const bool compact=height()<660 || width()<960;
    if (property("compact").toBool()!=compact) {
        setProperty("compact",compact);
        for (auto *l:findChildren<QLabel *>("title")) repolish(l);
        for (auto *b:side->findChildren<QPushButton *>()) repolish(b);
        side->findChild<QLabel *>("logo")->setPixmap(sidebarLogo(compact));
    }
    // Larger text needs some more room, but the page needs it too.
    int navWidth=qRound((width()<960?164:212)*(1+(ui::textSize()-100)*.003));
    // So do the longer words of some languages, up to a point.
    int longest=0;
    for (auto *b:side->findChildren<QPushButton *>()) {b->ensurePolished();longest=qMax(longest,b->sizeHint().width());}
    navWidth=qBound(navWidth,longest+2*(compact?9:15)+1,navWidth+qBound(16,16+(width()-770)*2/9,48));
    const int x=qMax(compact?14:30,(width()-navWidth-1110)/2),y=qMax(compact?12:24,(height()-820)/2);
    side->setFixedWidth(navWidth);
    side->layout()->setContentsMargins(compact?9:15,compact?17:28,compact?9:15,compact?16:22);
    const int items=int(side->findChildren<QPushButton *>().size());
    const int itemHeight=qBound(30,(height()-ui::dp(compact?190:242))/items,ui::dp(height()<615?34:height()<675?38:42));
    for (auto *b:side->findChildren<QPushButton *>()) b->setFixedHeight(itemHeight);
    local->setText(local->fontMetrics().elidedText(local->toolTip(),Qt::ElideRight,navWidth-ui::dp(compact?72:84)));
    // The pages reach further out than what is on them, which leaves room for shadows.
    const int beside=qMin(x,ui::shadowRoom),under=qMin(y,ui::shadowRoom),over=qMin(compact?12:20,ui::shadowRoom/2);
    bodyLayout->setContentsMargins(x-beside,y,x-beside,y-under);bodyLayout->setSpacing((compact?12:20)-over);
    for (auto *s:strips) s->setContentsMargins(beside,0,beside,0);
    for (auto *room:rooms) room->setContentsMargins(beside,over,beside,under);
    for (auto *s:sections) s->setContentsMargins(compact?18:30,compact?16:26,compact?18:30,compact?16:26);
    for (auto *f:footers) f->setContentsMargins(compact?18:30,compact?10:14,compact?18:30,compact?10:14);
    // Two columns where both have room for their words.
    pageRoom=width()-navWidth-2*x-2;sectionSides=2*(compact?18:30);
    fold(homeColumns,pageRoom-12); // Next to a scroll bar.
    fitSettings();
    shareColumns->setSpacing(compact?18:28);
    shareDivider->show();
    const bool narrow=fold(shareColumns,pageRoom-sectionSides-12) || pageRoom<ui::dp(510);
    if (narrow) shareColumns->setDirection(QBoxLayout::TopToBottom);
    shareColumns->setSpacing(narrow?20:compact?18:28);shareDivider->setVisible(!narrow);
    const int pad=compact?20:qBound(30,(width()-navWidth)/20,54);
    sessionLayout->setContentsMargins(pad,16,pad,16);
    // The picture is a pleasure, not a need. It goes first when room is short.
    banner->setVisible(height()>=ui::dp(690));
    computers->setRows(height()>=ui::dp(880)?2:1);
    for (auto *c:cardLayouts) {const int m=compact?16:20;c->setContentsMargins(m,m,m,m);}
    QTimer::singleShot(0,this,&Home::fitPaste);
    fitSession();
    inviteSteps->setVisible(codePanel->isVisibleTo(this) && height()>=ui::dp(640));
    // Once the page has its new layout.
    QTimer::singleShot(0,this,&Home::fitUpdateBadge);
}
void Home::refreshDestinations() {
    QSignalBlocker block(destination);
    destination->clear();destination->addItem(ui::glyph(Icon::Monitor),tr("Automatic"));
    const auto screens=QApplication::screens();
    for (int i=0;i<screens.size();++i) destination->addItem(ui::glyph(Icon::Monitor),Viewer::screenLabel(screens[i],i+1));
    // A remembered monitor that is connected again counts once more.
    if (!chosenScreen) {
        const auto name=QSettings().value("openSessionsOn").toString();
        for (auto *s:screens) if (!name.isEmpty() && s->name()==name) chosenScreen=s;
    }
    destination->setCurrentIndex(int(screens.indexOf(chosenScreen.data()))+1);
    destination->setToolTip(destination->currentText());
    if (!destination->currentIndex()) chosenScreen=nullptr;
}
bool Home::eventFilter(QObject *obj,QEvent *event) {
    if (event->type()==QEvent::FocusIn || event->type()==QEvent::FocusOut) {
        if (obj==field) setFlag(inputBox,"active",event->type()==QEvent::FocusIn);
        if (obj==mbps) setFlag(streamLimit,"active",event->type()==QEvent::FocusIn);
    }
    if (obj==qApp && event->type()==QEvent::Quit) {
        beforeQuit();
#ifdef Q_OS_MACOS
        farewell();
#endif
    }
    return QWidget::eventFilter(obj,event);
}
void Home::setError(QString message) {
    if (!message.isEmpty() && message!=error->text()) qCInfo(lcApp).noquote()<<"Error:"<<message;
    setFlag(inputBox,"invalid",!message.isEmpty());
    field->setAccessibleDescription(message);
    error->setText(message);error->setVisible(!message.isEmpty());
}
void Home::showNotice(const QString &message,bool calm) {
    // What people saw, so that what they report matches the lines around it.
    // Once while it shows, since some come back every few seconds. Team
    // member names can be email addresses, which stay out of the log.
    static const QRegularExpression address(QStringLiteral("[^\\s@]+@[^\\s@]+"));
    if (!message.isEmpty() && message!=notice->text()) {
        qCInfo(lcApp).noquote()<<"Notice:"<<QString(message).replace(address,QStringLiteral("(email address)"));
        ui::announce(notification,message);
    }
    remedy=nullptr;noticeAction->hide();
    setFlag(notification,"calm",calm);
    static_cast<Symbol *>(noticeIcon)->setGlyph(calm?Icon::Check:Icon::Alert,calm?Tone::Accent:Tone::Danger);
    notice->setText(message);notification->setVisible(!message.isEmpty());
}
// A message with something to do about it.
void Home::offerRemedy(const QString &name,std::function<void()> action) {
    if (!action || notice->text().isEmpty()) return;
    remedy=std::move(action);
    noticeAction->setText(name);noticeAction->show();
}
void Home::updateShareOptions() {
    const QSignalBlocker block(fileSharing);
    fileSharing->setChecked(options.tools&Files);
    // Values from a settings profile are this computer's defaults, not a custom choice.
    const auto defaults=Managed::shareDefaults();
    // Files have their own switch above.
    optionsButton->setText((options.tools|Files)!=(defaults.tools|Files) || options.watermark!=defaults.watermark || options.durationSeconds ||
                           options.idleSeconds || options.invitationSeconds!=defaults.invitationSeconds?tr("Session options · Custom"):tr("Session options"));
    summarizeShare();
}
// A profile can arrive or change while the app runs. It changes the next share and new
// connections. An open session keeps what the person allowed for it.
void Home::updateCode() {
    const auto &docs=SharedDocs::here();
    const bool news=docs.freshCount()>0;
    if (codeEntry && codeEntry->property("news").toBool()!=news) {
        codeEntry->setProperty("news",news);codeEntry->setAccessibleDescription(news?tr("New"):QString());codeEntry->update();
    }
    if (!codeButton) return;
    codeButton->setVisible(docs.allowed() && docs.viewersThere());
    codeButton->setText(docs.news(nullptr)?tr("Shared code")+"  ·  "+tr("New"):tr("Shared code"));
}
void Home::applyProfile() {
    Managed::enforce(options);
    SharedDocs::here().setAllowed(!Managed::denied("clipboardSync"));
    updateInternetAccess();
    entrance->setEnabled(Managed::personalAccess());entrance->setToolTip(Managed::personalAccess()?QString():tr("Set by your workspace."));
    if (busy() || !sessions.isEmpty()) return updateShareOptions();
    // Without an administrator, what answers before sign-in can still drop devices.
    if (!Managed::personalAccess()) {
        if (const auto service=Unattended::status();service.serving()) {
            for (const auto &key:service.devices) Unattended::revoke(key);
            if (!service.entrance.isEmpty()) Unattended::shut();
        }
#ifdef FLUX_LOGIN_AGENT
        LoginWindow::publish({});
#endif
    }
    updateWorkspace();
    stopListeners();refreshDevices();listenForSaved();
}
void Home::updateInternetAccess() {
    const bool custom=qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL") && !Managed::profileRelays();
    const auto overrideValue=qgetenv("FLUXDESK_PUBLIC_RELAYS");
    const bool locked=Link::directOnly() || (!custom && overrideValue=="0");
    const bool forced=overrideValue=="1";
    // A workspace settings profile can fix this choice as well.
    const bool managedChoice=Managed::locked("publicRelays");
    internetAccess->setChecked(!locked && (custom || forced || QSettings().value("publicRelays",true).toBool()));
    internetAccess->setEnabled(!locked && !custom && !forced && !managedChoice);
    internetAccess->setToolTip(locked?tr("This computer only allows local connections.") :
        managedChoice?tr("Set by your workspace.") :
        custom?tr("This computer uses a private connection service.") :
        forced?tr("Internet connections are enabled by this computer’s settings.") :
        tr("Turn this off to connect only on the same network."));
    describeWays();
}
void Home::describeWays() {
    if (!relaysButton) return; // Still being built.
    const auto ways=Relays::settings();
    const bool given=Relays::fixed();
    relaysButton->setText(given?Managed::profileRelays()?tr("Set by your workspace"):tr("Set on this computer"):Relays::summary(ways));
    relaysButton->setEnabled(!given && !Link::directOnly() && internetAccess->isEnabled());
    relaysButton->setToolTip(given || !internetAccess->isEnabled()?internetAccess->toolTip():QString());
    // A name can be longer than the page has room for. The tooltip has all of it.
    const auto proxy=Relays::proxyFixed()?tr("Set on this computer"):ways.proxy.summary();
    proxyButton->setText(proxy.size()>32?proxy.left(20)+QChar(0x2026)+proxy.right(10):proxy);proxyButton->setToolTip(proxy.size()>32?proxy:QString());
}
void Home::updateMicrophones(MicSelection selection) {
    microphones=std::move(selection);
    microphoneOptions->setText(microphones.send ? (microphones.listen?tr("Both mics"):tr("Send mic")) :
                               microphones.listen?tr("Receive mic"):tr("Microphones off"));
    microphoneOptions->setToolTip(microphones.summary());
    summarizeShare();
}
// The next share starts from what the person here chose last, use or only
// watch. Someone still has to be let in. Everything else starts off, and in a
// team every share starts from the least.
void Home::resetPermissions() {
    const bool personal=!team->signedIn() && !team->managed();
    for (auto *item:{allowGamepads,allowPrivacy}) item->setChecked(false);
    allowUsb->setChecked(false);
    updateMicrophones({});
    setLevel(personal && preferControl());
}
void Home::updateMorePermissions() {
    const bool personal=!team->signedIn() && !team->managed();
    allowGamepads->setEnabled(personal && padsSupported());
    // Where controllers cannot be added, the entry stays to say why.
    if (!padsSupported()) {allowGamepads->setText(tr("Gamepads · not available here"));allowGamepads->setToolTip(padsUnsupported());}
    allowPrivacy->setEnabled(personal && coverSupported() && control->isChecked());
    for (auto *item:{allowGamepads,allowPrivacy}) if (!item->isEnabled() && item->isChecked()) item->setChecked(false);
    // Devices of the viewer appear here through a USB/IP client of this system.
    allowUsb->setEnabled(personal && UsbShare::canAttach());
    if (!allowUsb->isEnabled()) allowUsb->setChecked(false);
    // On by itself for whoever works here. It gives them nothing of this computer.
    allowLend->setEnabled(personal && control->isChecked());
    morePermissions->setVisible(personal && (padsSupported() || coverSupported() || !padsUnsupported().isEmpty() || UsbShare::canAttach() || allowLend->isEnabled()));
    const bool pads=allowGamepads->isChecked(),cover=allowPrivacy->isChecked(),usb=allowUsb->isChecked();
    morePermissions->setText(pads+cover+usb>1?tr("%1 more").arg(pads+cover+usb):pads?tr("Gamepads"):cover?tr("Privacy mode"):usb?tr("USB devices"):tr("More"));
    summarizeShare();
}
// Covering every window, also the taskbar, takes a part of FluxDesk that
// Windows starts itself. Ask before adding it, and add no device to it.
void Home::preparePrivacy() {
#ifdef Q_OS_MACOS
    return; // Nothing to add. Each cover checks Accessibility and Screen Recording.
#elif defined(Q_OS_LINUX)
    if (!coverAwaitsSetup()) return; // X11, or it is there already.
#else
    const auto there=Unattended::status();
    if (there.running) return;
    // Setting it up now would take away what that service has.
    if (there.silent || there.asleep) {
        allowPrivacy->setChecked(false);
        return showNotice(tr("The Windows service that covers the displays does not answer. Restart this PC, or set it up again under Startup and sign-in."));
    }
#endif
    allowPrivacy->setChecked(false);
    auto *box=new QMessageBox(QMessageBox::Question,product,tr("Set up privacy mode on this computer?"),QMessageBox::Yes|QMessageBox::Cancel,this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->button(QMessageBox::Yes)->setText(tr("Set up"));
#ifdef Q_OS_LINUX
    box->setInformativeText(tr("On this desktop, only the system itself can block the keyboard and mouse. This adds a small service that does it while a viewer works here. "
                            "An administrator has to approve it once. Remove it under Settings, Startup and sign-in."));
#else
    box->setInformativeText(tr("This adds a small Windows service that can cover every window while a viewer works here. "
                            "Windows asks for an administrator once. Remove it under Settings, Startup and sign-in."));
#endif
    connect(box,&QDialog::finished,this,[this](int result){
        if (result!=QMessageBox::Yes) return;
        stopListeners();
        auto *work=new QFutureWatcher<Unattended::Outcome>(this);
        connect(work,&QFutureWatcherBase::finished,this,[this,work]{
            const bool done=work->result()==Unattended::Outcome::Done;
            work->deleteLater();
            refreshDevices();listenForSaved();
            if (done && allowPrivacy->isEnabled()) allowPrivacy->setChecked(true);
#ifdef Q_OS_LINUX
            if (!done) showNotice(tr("Privacy mode was not set up. Approve it as an administrator."));
        });
        // Whoever may come before sign-in already still may. This adds nobody.
        const bool before=Unattended::status().running;
        auto allowed=before && Managed::personalAccess()?Saved::devices(true):QList<Saved::Device>();
        allowed.removeIf([](const Saved::Device &d){return d.until>0;});
        work->setFuture(QtConcurrent::run([settings=streamSettings(),allowed,before]{return Unattended::setUp(settings,allowed,before);}));
#else
            if (!done) showNotice(tr("Privacy mode was not set up. Approve the Windows prompt as an administrator."));
        });
        work->setFuture(QtConcurrent::run([settings=streamSettings()]{return Unattended::setUp(settings,{},false);}));
#endif
    });
    box->open();
}
// The driver takes a moment to start, and the first time Windows asks for an
// administrator. The session is already open by then and gets its gamepads as
// soon as they can be used.
void Home::offerGamepads() {
    auto cancel=std::make_shared<std::atomic_bool>(false);
    auto *work=new QFutureWatcher<PadBus>(this);
    connect(link,&Link::finished,work,[cancel]{cancel->store(true);});
    connect(work,&QFutureWatcherBase::finished,this,[this,work,l=link]{
        work->deleteLater();
        const auto bus=work->result();
        if (link!=l || disconnecting) return;
        if (!bus.ready) {alert->setText(bus.error);return;}
        // The bus stays for as long as this session can use it.
        QMetaObject::invokeMethod(l,[l,lease=bus.lease]{
            l->enableGamepads([lease](VirtualPads::Rumble rumble){return createVirtualPads(std::move(rumble));});
        });
    });
    work->setFuture(QtConcurrent::run([cancel]{return openPadBus(true,cancel);}));
}
RelayAccess Home::relayAccess() const {return Relays::access(internetAccess->isChecked());}
void Home::updateConnection() {
    const auto choice=addresses->currentData().toString();
    if (choice=="auto")
        networkHint->setText(tr("Works on the same network or over the internet. No setup needed."));
    else if (choice=="internet")
        networkHint->setText(tr("Both computers need internet access. The link leaves out local addresses."));
    else if (choice.isEmpty())
        networkHint->setText(tr("Join a local network, then click Refresh."));
    else if (Link::directOnly() || (team->signedIn() && team->rules()["lan"].toBool()))
        networkHint->setText(tr("Your administrator requires both computers to be on the same network."));
    else if (!internetAccess->isChecked())
        networkHint->setText(tr("Internet connections are off. Both computers must be on the same network."));
    else
        networkHint->setText(tr("Both computers must be on the same network. No internet needed."));
    const auto hint=addresses->currentData(Qt::ToolTipRole).toString();
    addresses->setToolTip(hint.isEmpty()?networkHint->text():hint);
}
void Home::countdown(int seconds) {
    if (!seconds) {countTimer->stop();countLabel->hide();deadline=0;return;}
    deadline=micros()+qint64(seconds)*1000000;countLabel->show();updateCountdown();countTimer->start();
}
void Home::updateCountdown() {
    if (sharing) {
        const qint64 elapsed=(micros()-deadline)/1000000;
        countLabel->setText(QString("%1:%2:%3").arg(elapsed/3600,2,10,QChar('0'))
            .arg(elapsed/60%60,2,10,QChar('0')).arg(elapsed%60,2,10,QChar('0')));
        return;
    }
    int secs=int(qMax<qint64>(0,(deadline-micros()+999999)/1000000));
    countLabel->setText(tr("%1:%2 left").arg(secs/60).arg(secs%60,2,10,QChar('0')));
    if (!secs) {allow->setEnabled(false);copyButton->setEnabled(false);countTimer->stop();}
}
void Home::sessionCode(QString code) {
    // Two groups are easier to compare than one long number.
    if (code.size()==6) code.insert(3,' ');
    codeText->setText(code);codeText->setVisible(!code.isEmpty());
    codeText->setAccessibleDescription(code.isEmpty()?QString():QStringList(code.remove(' ').split(QString(),Qt::SkipEmptyParts)).join(' '));
}
void Home::updateSelection() {
    Config cfg;
    for (int j=0;j<choices.size();++j) if (choices[j]->isChecked()) cfg.screens.append(monitors[j]);
    for (int j=0;j<choices.size();++j)
        choices[j]->setEnabled(supported(monitors[j].pixels) && (cfg.screens.size()<maxDisplays || choices[j]->isChecked()));
    selected->setText(!cfg.screens.isEmpty() && !cfg.supportedDisplays() ? tr("Select fewer screens") :
                      tr("%1 selected").arg(cfg.screens.size()));
    share->setEnabled(cfg.supportedDisplays() && addresses->count());
    summarizeShare();
}
void Home::refresh() {
    QStringList keep;for(int i=0;i<choices.size();++i) if (choices[i]->isChecked()) keep.append(monitors[i].id);
    bool first=choices.isEmpty();
    while(auto *item=monitorList->takeAt(0)) {delete item->widget();delete item;}
    choices.clear();monitors=seen();
    if (!DesktopAsks::control()) {
        control->setChecked(false);control->setEnabled(false);
        control->setToolTip(tr("This desktop lets others watch its screen, but not use it."));
    }
    for(int i=0;i<monitors.size();++i) {
        const auto &d=monitors[i];auto *box=new DisplayChoice(d,i);
        if(supported(d.pixels) && (first || keep.contains(d.id))) {box->setChecked(true);first=false;}
        monitorList->addWidget(box);choices.append(box);
        if (d.portal && (DesktopAsks::remembers(true) || DesktopAsks::remembers(false))) {
            auto *again=button(tr("Choose another screen next time"),"link");again->setObjectName("forgetScreen");
            again->setToolTip(tr("Your desktop asks again. Devices with saved access wait until someone answers."));
            connect(again,&QPushButton::clicked,this,[this]{DesktopAsks::forget();QTimer::singleShot(0,this,&Home::refresh);});
            monitorList->addWidget(again,0,Qt::AlignLeft);
        }
        connect(box,&QCheckBox::toggled,this,&Home::updateSelection);
    }
    if (choices.isEmpty()) {
        QString reason;
#ifdef Q_OS_LINUX
        requestPermissions(false,reason);
#endif
        if (reason.isEmpty()) reason=tr("No active displays found. Connect a display, then refresh.");
        monitorList->addWidget(label(reason,"note"));
    }
    monitorList->addStretch();
    refreshNetworks();
    summary->setText(QString("%1 · %2 · %3").arg(modeTitles()[modes->checkedId()],resolutions->currentText(),rates->currentText()));
}
void Home::refreshNetworks(bool reset) {
    const QSignalBlocker block(addresses);
    const auto current=addresses->currentData().toString();
    addresses->clear();
    const bool teamLocal=team->signedIn() && team->rules()["lan"].toBool();
    // A local-only Teams policy requires a specific IPv4 invitation.
    if (!teamLocal) {
        if (internetAccess->isChecked()) addresses->addItem(tr("Any network (recommended)"),"auto");
        addresses->addItem(tr("Same network only"),"local");
        if (internetAccess->isChecked()) addresses->addItem(tr("Only over the internet"),"internet");
    }
    bool separate=addresses->count()>0;
    for(auto net:QNetworkInterface::allInterfaces()) {
        if(!net.flags().testFlag(QNetworkInterface::IsUp) || net.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
        for(auto addr:net.addressEntries()) {
            auto ip=addr.ip();if(ip.protocol()!=QAbstractSocket::IPv4Protocol || ip.isLinkLocal()) continue;
            if (teamLocal && !Places::direct(ip)) continue;
            if (separate) {addresses->insertSeparator(addresses->count());separate=false;}
            // A Mac only has a number for it.
            const bool tailscale=Places::tailscale(ip) && (net.name().startsWith("utun") || net.humanReadableName().contains("tailscale",Qt::CaseInsensitive));
            addresses->addItem(tr("Only through %1").arg(tailscale?QStringLiteral("Tailscale"):net.humanReadableName()),ip.toString());
            addresses->setItemData(addresses->count()-1,net.humanReadableName()+" · "+ip.toString(),Qt::ToolTipRole);
        }
    }
    if (!reset && !current.isEmpty()) {
        int index=addresses->findData(current);
        // Losing a selected adapter must not silently enable internet sharing.
        if (index<0 && current!="auto" && current!="internet") index=addresses->findData("local");
        if (index>=0) addresses->setCurrentIndex(index);
    }
    updateConnection();updateSelection();
}
void Home::showPage(int id) {
    if(busy() || id<0 || id>2 || (id==1 && !sessions.isEmpty())) return;
    if (id==1 && (team->role()=="viewer" || team->role()=="guest")) return;
    showWaiting();tabs[id]->setChecked(true);pages->setCurrentIndex(id);
    if (id==1) refresh();
    if (id==0) {
        setError({});
        if (team->signedIn() || team->managed()) go->setFocus();
        else field->setFocus(Qt::OtherFocusReason);
    }
}
void Home::openLibrary(int index,QString filter) {
    if (busy() || index<0 || index>=libraryNav.size()) return;
    if (index==Library::Computers && (team->signedIn() || team->managed())) return;
    auto section=Library::Section(index);
    allComputers->setVisible(section==Library::Computers && allComputers->count()>0);
    ownDevices->setVisible(section==Library::Computers && Managed::personalAccess());
    showNotice({});
    libraryNav[index]->setChecked(true);
    libraryTitle->setText(Library::title(section));
    if (library) ui::discard(library);
    library=new Library(section);
    libraryLayout->addWidget(library,1);
    connect(library,&Library::verifiedHost,this,[this](QString text){
        if (!team->signedIn() && !team->managed() && !link) {showPage(0);joinInvitation(text);}
    });
    pages->setCurrentIndex(4);
    checkPresence(); // The sections share one page.
    if (!filter.isEmpty()) library->filterBy(filter);
}
void Home::openWorkspace(QString page) {
    if (busy()) return;
    if (workspaceDialog) {
        if (auto *open=qobject_cast<Workspace *>(workspaceDialog)) open->selectPage(page);
        workspaceDialog->raise();workspaceDialog->activateWindow();return;
    }
    auto *dialog=new Workspace(team,sessions.isEmpty(),this);
    workspaceDialog=dialog;
    dialog->selectPage(page);
    connect(dialog,&QDialog::finished,this,[this]{
        if (pages->currentIndex()!=4) return;
        for (int i=0;i<libraryNav.size();++i) if (libraryNav[i]->isChecked()) openLibrary(i,library->filterText());
    });
    connect(dialog,&Workspace::shareWith,this,[this](int id){
        if (id!=recipient) {
            resetPermissions();
            options=Managed::shareDefaults();
        }
        recipient=id;updateWorkspace();showPage(1);
    });
    connect(dialog,&Workspace::connectToComputer,this,&Home::joinTeamComputer);
    connect(dialog,&Workspace::beforeSignIn,this,&Home::openStartup,Qt::QueuedConnection);
    connect(dialog,&Workspace::connectTo,this,[this](QString text){
        if (team->signedIn() && !link) {showPage(0);joinInvitation(text);}
    });
    connect(dialog,&Workspace::verifiedHost,this,[this](QString text){
        if (!team->signedIn() && !team->managed() && !link) {showPage(0);joinInvitation(text);}
    });
    dialog->open();
}
void Home::updateWorkspace() {
    bool active=team->signedIn();
    if (active!=inTeam) {
        inTeam=active;
        QSettings().setValue("teamOpen",active); // The next start goes on where this one is.
        stopListeners();refreshDevices();listenForSaved();
        field->clear();
        if (active && pages->currentIndex()==4 && libraryNav[Library::Computers]->isChecked()) showPage(0);
        resetPermissions();
        options=Managed::shareDefaults();recipient=0;
    }
    if (!active || team->member(recipient).isEmpty()) recipient=0;
    // Nothing to see here for people without a team.
    workspace->setText(active?tr("Teams"):tr("Personal"));workspace->setVisible(active || team->managed());
    workspace->setToolTip(active?team->title():tr("Personal computers, history and teams"));
    teamSpace->setText(active?tr("Team inbox"):tr("Teams"));
    libraryNav[Library::Computers]->setVisible(!active && !team->managed());
    if (active) connectHint->setText(tr("Signed in to %1. Open the inbox for invitations.").arg(team->title()));
    else if (field->text().isEmpty()) connectHint->setText(tr("Type the code it shows, or its address or name."));
    inputBox->setVisible(!active && !team->managed());inviteLabel->setVisible(!active && !team->managed());
    field->setEnabled(!active);paste->setVisible(!active);
    field->setPlaceholderText(active?tr("Delivered to your team inbox"):"0000 0000 0000");
    go->setText(active?tr("Open team inbox"):tr("Connect"));
    if (pages->currentIndex()==1 && (team->role()=="viewer" || team->role()=="guest")) showPage(0);
    if (!busy()) updateTabs();
    auto who=team->member(recipient)["name"].toString();
    auto title=!active?tr("Share this computer"):recipient?tr("Share with %1").arg(who):tr("Choose a team member");
    shareHeading->setText(shareHeading->fontMetrics().elidedText(title,Qt::ElideRight,qMax(490,width()-275)));
    shareHeading->setToolTip(title);
    share->setText(active?(recipient?tr("Send invitation"):tr("Choose recipient")):tr("Show code"));
    openShare->setText(active?tr("Share with a member"):tr("Show code"));
    // A settings profile can turn files and clipboard off on this computer.
    const int denied=Managed::deniedTools();
    int permissions=(active?(recipient?team->permissions(recipient):0):511)&~Team::toolFlags(denied);
    control->setEnabled((permissions&32) && DesktopAsks::control());
    sound->setEnabled((permissions&64) && soundSupported());microphoneOptions->setEnabled(permissions&128);
    if (!control->isEnabled()) control->setChecked(false);
    if (!sound->isEnabled()) sound->setChecked(false);
    if (!microphoneOptions->isEnabled()) updateMicrophones({});
    options.tools&=Team::tools(permissions);
    fileSharing->setEnabled(Team::tools(permissions)&Files);
    fileSharing->setToolTip(denied&Files?tr("Set by your workspace."):tr("Send files and folders both ways. Drop them where you want them on the remote desktop."));
    fileSharing->setAccessibleDescription(fileSharing->toolTip());
    updateShareOptions();
    if (!active && team->managed()) {
        workspace->setText(tr("Teams"));workspace->setToolTip(tr("This computer requires a team sign-in."));
        field->setEnabled(false);field->setPlaceholderText(tr("Managed workspace"));paste->hide();
        go->setText(tr("Sign in"));connectHint->setText(tr("Sign in to your managed workspace to share or connect."));
        shareHeading->setText(tr("Managed workspace"));share->setText(tr("Sign in to share"));openShare->setText(tr("Sign in to share"));
    }
    advance->setChecked(false);
    advance->setVisible(active && team->directory()["preapproval"].toBool() && recipient &&
        QStringList{"member","owner","admin"}.contains(team->member(recipient)["role"].toString()));
    updateHome();
}
void Home::copy() {
    if (invite->text().isEmpty()) return;
    linkGiven=true;
    qApp->clipboard()->setText(invite->text());copyButton->setText(tr("Link copied"));
    copyButton->setIcon(ui::glyph(Icon::Check,Tone::Positive));
    ui::announce(copyButton,tr("Invitation link copied"));
    QTimer::singleShot(1800,this,[this]{copyButton->setText(tr("Copy link"));copyButton->setIcon(ui::glyph(Icon::Link,Tone::Accent));});
}
void Home::clearInvitation() {
    const auto copied=qApp->clipboard()->text();
    if ((!invite->text().isEmpty() && copied==invite->text()) || (desk && copied==Code::grouped(desk->code()))) qApp->clipboard()->clear();
    invite->clear();reveal->setChecked(false);sessionEntry->hide();copyButton->setEnabled(true);countdown(0);
}
void Home::status(QString title,QString text) {state->setText(title);detail->setText(text);}
void Home::showHelp(QString query) {
    if (help) {help->raise();help->activateWindow();return;}
    auto *dialog=new QDialog(this);help=dialog;
    dialog->setWindowTitle(tr("%1 Help").arg(product));dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setMinimumWidth(504);dialog->resize(ui::dp(600),qMin(ui::dp(660),screen()->availableGeometry().height()-80));
    auto *layout=column(dialog,22,12);auto *head=row(layout);head->addWidget(label(tr("Help"),"title"),1);
    auto *version=column(nullptr,0,2);head->addLayout(version);
    version->addWidget(label(qApp->applicationName()+" "+qApp->applicationVersion(),"rowTitle"),0,Qt::AlignRight);
    version->addWidget(label(brand::madeBy(),"maker"),0,Qt::AlignRight);
    auto *search=new QLineEdit;
    search->setMaxLength(160);search->setClearButtonEnabled(true);
    search->setPlaceholderText(tr("What would you like to know?"));
    search->setAccessibleName(tr("Search offline guides"));
    layout->addWidget(search);
    auto *stack=new QStackedWidget;layout->addWidget(stack,1);
    auto *intro=new QWidget;stack->addWidget(intro);
    auto *results=new QPlainTextEdit;results->setReadOnly(true);
    results->setAccessibleName(tr("Matching guide passages"));stack->addWidget(results);
    HelpAssistant::attach(layout,search,stack,team);
    connect(search,&QLineEdit::textChanged,dialog,[stack,results](QString query){
        if (query.trimmed().isEmpty()) {stack->setCurrentIndex(0);return;}
        results->setPlainText(searchGuides(query));
        stack->setCurrentIndex(1);
    });
    search->setText(query);
    auto *v=column(intro);
    auto info=[&](Icon glyph,QString title,QString text){
        auto *r=row(v,12);r->addWidget(icon(glyph,20,Tone::Accent),0,Qt::AlignTop);
        auto *c=column(nullptr,0,3);r->addLayout(c,1);c->addWidget(label(title,"field"));c->addWidget(label(text,"note"));v->addSpacing(14);
    };
    info(Icon::Connect,tr("Connect two computers"),tr("On the computer you want to use, choose Show code. Type the code on the other one and choose Connect. Then choose Allow."));
    info(Icon::Key,tr("Reach your own computer anytime"),tr("When it asks, choose Always let this computer in. From then on one click connects, also after a restart. Change it in Settings, Access."));
    info(Icon::Wifi,tr("It does not connect"),tr("Keep the code on the screen while you type it. If that is not it, check the connection on both computers."));
    v->addWidget(line());v->addSpacing(11);
    auto keys=[&](QString name,QString value) {
        auto *r=row(v);auto *what=label(name,"subtle");what->setWordWrap(true);r->addWidget(what,1);r->addWidget(label(value,"key"),0,Qt::AlignTop);v->addSpacing(5);
    };
    keys(tr("Search"),QKeySequence(Qt::CTRL|Qt::Key_K).toString(QKeySequence::NativeText));
    const auto during=[&](const QString &name,Shortcuts::Action action,const QString &more={}) {
        if (const auto text=Shortcuts::text(action);!text.isEmpty()) keys(name,text+more);
    };
    during(tr("In a session: open the menu"),Shortcuts::Menu);during(tr("In a session: full screen and back"),Shortcuts::FullScreen);
    during(tr("In a session: send or look at a file"),Shortcuts::Files);
    during(tr("In a session: go to a screen"),Shortcuts::Display,QString::fromUtf8(" – 9"));during(tr("In a session: tile all screens"),Shortcuts::Tile);
    during(tr("In a session: next computer"),Shortcuts::NextComputer);during(tr("In a session: next tab"),Shortcuts::NextTab);
    during(tr("In a session: how the connection is doing"),Shortcuts::Statistics);
    v->addStretch();v->addSpacing(9);
    // NOTICE asks a modified version to say so and to keep this line.
    const QString terms=tr("Free software you may share under AGPL 3.0, without warranty. See LICENSE and NOTICE.");
    layout->addWidget(label(brand::branded?tr("%1 is a modified version of FluxDesk.").arg(product)+" "+terms+
        "\nBased on FluxDesk, Copyright (C) 2026 The FluxDesk authors,\nhttps://github.com/Fluxdeskk/FluxDesk":
        tr("© 2026 The FluxDesk authors. %1").arg(terms),"note"));
    auto *actions=row(layout);
    auto *check=action(tr("Check my connection"),Icon::Wifi,"soft");actions->addWidget(check);actions->addStretch();
    connect(check,&QPushButton::clicked,dialog,[this,dialog]{dialog->accept();checkConnection();});
    // The files a support request asks for.
    if (const auto folder=Log::folder();!folder.isEmpty()) {
        auto *logs=button(tr("Show log files"),"showLogs");
        logs->setAccessibleName(tr("Show log files"));logs->setToolTip(QDir::toNativeSeparators(folder));
        connect(logs,&QPushButton::clicked,dialog,[folder]{
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(folder)))
                qCWarning(lcApp).noquote()<<"Could not open the log folder"<<QDir::toNativeSeparators(folder)<<"in the file manager.";
        });
        actions->addWidget(logs);
    }
    auto *close=button(tr("Done"),"primary");
    close->setAutoDefault(false);
    connect(close,&QPushButton::clicked,dialog,&QDialog::accept);actions->addWidget(close);
    ui::fitHeight(dialog,dialog->height());dialog->open();
}
bool Home::viewersChoose() {return QSettings().value("viewersChoosePicture",true).toBool();}
// What the switches of the Share page add up to.
Config Home::offered() const {
    Config cfg;cfg.mode=Mode(modes->checkedId());cfg.fps=rates->currentData().toInt();cfg.mbps=mbps->value();
    cfg.resolution=resolutions->currentData().toInt();cfg.pictureChoice=viewersChoose();
    cfg.control=control->isChecked();cfg.audio=sound->isChecked();
    cfg.lockAfter=!team->signedIn() && !team->managed() && QSettings().value("lockAfterShare",false).toBool();
    cfg.hostMic=microphones.send;cfg.viewerMic=microphones.listen;cfg.viewerMicOutput=microphones.output.id;
    cfg.gamepads=allowGamepads->isChecked();cfg.privacy=allowPrivacy->isChecked() && cfg.control;
    for (int i=0;i<choices.size();++i) if (choices[i]->isChecked()) cfg.screens.append(monitors[i]);
    cfg.options=options;
    if (allowUsb->isChecked() && allowUsb->isEnabled()) cfg.options.tools|=Usb;
    if (allowLend->isChecked() && allowLend->isEnabled()) lending::allow(cfg,true);
    // Locked profile values and tools the profile turned off, even if they changed since the options were chosen.
    Managed::enforce(cfg.options);
    // Who may only watch gets nothing that was copied here, and puts nothing there.
    if (!cfg.control) cfg.options.tools&=~Clipboard;
    return cfg;
}
void Home::summarizeShare() {
    if (!shareSummary || !allowUsb || !addresses) return; // Still being built.
    const auto cfg=offered();
    shareSummary->setText(cfg.screens.isEmpty()?tr("Choose at least one screen."):describeShare(cfg));
}
void Home::host() {
    if (busy() || !sessions.isEmpty()) return;
    if (team->signedIn() && !recipient) return openWorkspace(tr("Members"));
    if (team->managed() && !team->signedIn()) return openWorkspace();
    auto cfg=offered();
    if (!cfg.supportedDisplays()) return;
    const auto choice=addresses->currentData().toString();
    if (choice.isEmpty()) return showNotice(tr("This computer is not on a network. Connect to Wi-Fi or plug in a cable, then try again."));
    if ((choice=="auto" || choice=="internet") && askAboutRelays([this]{host();})) return;
    cfg.automaticNetwork=choice=="auto" || choice=="local";
    online=cfg.automaticNetwork || choice=="internet";
    cfg.relays=online && choice!="local" ? relayAccess() : RelayAccess::Disabled;
    // More people may come with the same link, without approval.
    if (online && !team->signedIn() && !team->managed()) cfg.guests=Participants::maxGuests;
    const bool preapproved=team->signedIn() && advance->isVisible() && advance->isChecked();
    if (preapproved) {
        cfg.options.tools&=~Clipboard; // On by default, but such a visit has no tools.
        if (Team::permissions(cfg)) return showNotice(tr("Turn off control, audio, microphones and all collaboration tools for advance approval."));
        auto name=team->member(recipient)["name"].toString();
        if (QMessageBox::question(this,tr("Preapprove one visit"),
            tr("Allow %1 to view %2 selected display(s) without another prompt? They have %3 minutes to join with an authenticator. Viewing ends after at most 15 minutes. Keep FluxDesk open.").arg(name).arg(cfg.screens.size()).arg(cfg.options.invitationSeconds/60),
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        cfg.options.durationSeconds=cfg.options.durationSeconds?qMin(900,cfg.options.durationSeconds):900;
        cfg.options.watermark=name+" · "+team->title();
    }
    advance->setChecked(false);
    if (team->signedIn()) {
        auto error=team->apply(cfg,recipient,online);
        if (!error.isEmpty()) return showNotice(error);
    }
    if (AccessGuide::needed(cfg.control)) {
        auto *guide=new AccessGuide(cfg.control,this);guide->setAttribute(Qt::WA_DeleteOnClose);
        connect(guide,&QDialog::accepted,this,[this,guide]{
            if (guide->watchOnly()) setLevel(false);
            host();
        });
        return guide->open();
    }
    QString why;
    if (!requestPermissions(cfg.control,why)) {showNotice(why);return;}
    auto ip=QHostAddress(choice);setup(Role::Host);
    shareRequest=cfg;
    if (!team->signedIn() && !team->managed()) {
        // The code is there at once. The connection behind it follows in a moment.
        desk=std::make_unique<CodeDesk>(online?cfg.relays:RelayAccess::Disabled);
        // Without a way for others to find the code, the link is what remains.
        connect(desk.get(),&CodeDesk::failed,this,[this]{desk.release()->deleteLater();linkGiven=true;stage(moment);});
        showCode();
    }
    linkGiven=!desk;
    if (team->signedIn()) {
        teamShare=new TeamShare(team,link,recipient,cfg,this,preapproved);
        connect(teamShare,&TeamShare::published,this,[this]{
            if (!allow->isHidden()) {allow->setEnabled(true);return;}
            status(teamShare->preapproved()?tr("Viewing preapproved"):tr("Invitation delivered"),
                   tr("Waiting for %1 to connect through %2.").arg(team->member(recipient)["name"].toString(),team->title())+
                   (routeName==tr("Local network")?" "+tr("Both computers must be on the same network."):QString()));
            cancel->setText(tr("Stop waiting"));
        });
    }
    status(desk?tr("Type this code on the other computer"):tr("Creating invitation"),
           cfg.relays==RelayAccess::Disabled?tr("Checking this network…"):tr("Finding the best way to connect…"));
    access->setText(describeShare(cfg));
    stage(Stage::Preparing);
    if (cfg.guests>0) groupBase=cfg;
    QMetaObject::invokeMethod(link,[l=link,cfg,ip,remote=online,personal=!teamShare]{
        if (personal) l->allowPairing([](bool local){
            return Saved::publicKey(Saved::seed(local?Saved::Identity::LocalHost:Saved::Identity::InternetHost,true));
        });
        if(remote) l->hostInternet(cfg);else l->host(cfg,ip);
    });
}
// What someone gets, in one sentence.
QString Home::describeShare(const Config &cfg) const {
    QStringList can{cfg.screens.size()==1?tr("see this screen"):tr("see %1 screens").arg(cfg.screens.size())};
    const int tools=cfg.options.tools;
    for (const auto &[on,words]:std::initializer_list<std::pair<bool,QString>>{{cfg.control,tr("use the mouse and keyboard")},
        {cfg.audio,tr("hear the sound")},{cfg.hostMic,tr("hear the microphone")},{cfg.viewerMic && !cfg.viewerCam,tr("speak here")},{cfg.viewerCam,tr("use their camera and microphone here")},{tools&Files,tr("copy files")},
        {tools&Clipboard,tr("share copied text")},{tools&Chat,tr("chat")},{tools&Board,tr("draw on the screen")},{tools&Recording,tr("record")},
        {tools&Camera,tr("share a camera")},{cfg.gamepads,tr("use gamepads")},{cfg.privacy,tr("turn on privacy mode")},{tools&Usb,tr("lend USB devices")}})
        if (on) can.append(words);
    const auto last=can.size()>1?can.takeLast():QString();
    auto text=last.isEmpty()?tr("They can %1.").arg(can.first()):tr("They can %1 and %2.").arg(can.join(", "),last);
    if (cfg.options.durationSeconds) text+=tr(" It ends after %1 minutes.").arg(cfg.options.durationSeconds/60);
    if (cfg.options.idleSeconds) text+=tr(" It ends after %1 minutes without activity.").arg(cfg.options.idleSeconds/60);
    if (!cfg.options.watermark.isEmpty()) text+=tr(" The picture has a watermark.");
    return text;
}
void Home::join() {
    if (busy()) return;
    lastAttempt=nullptr; // "Try again" is about this one from here on.
    const auto text=field->text().trimmed();
    const auto digits=Code::digits(text);
    if (digits.isEmpty() && openSsh(text)) return;
    if (team->signedIn() || team->managed()) return openWorkspace();
    if (!digits.isEmpty()) return joinCode(digits);
    const auto parsed=DeviceId::verify(text);
    if (parsed.link.isEmpty() && text.contains('#')) return setError(tr("The signature of this link does not match. Ask for a fresh one."));
    if (const auto place=Places::typed(text);place && parsed.link.isEmpty()) return joinAddress(*place);
    joinInvitation(parsed.link.isEmpty()?text:parsed.link);
}
void Home::addShells(QMenu *menu,const QByteArray &only) {
    using First=SshWindow::First;
    QMenu *list=nullptr,*account=nullptr;
    for (const auto &h:SshHosts::devices()) {
        if (!only.isEmpty() && h.device!=only) continue;
        const auto open=[this,h](First first){return [this,h,first]{SshWindow::open(h,this,first);};};
        if (only.isEmpty()) {
            if (!list) {list=menu->addMenu(ui::glyph(Icon::Terminal),"SSH");list->setObjectName("sshComputers");}
            list->addAction(h.own?h.title():tr("%1, with an account").arg(h.title()),this,open(First::Terminal))->setObjectName("openSsh");
            continue;
        }
        if (h.own) {
            menu->addSeparator();
            menu->addAction(ui::glyph(Icon::Terminal),tr("Terminal"),this,open(First::Terminal))->setObjectName("ownTerminal");
            menu->addAction(ui::glyph(Icon::Folder),tr("Files"),this,open(First::Files))->setObjectName("ownFiles");
            // Only Windows has it. Whoever did not tell what it runs may too.
            if (h.system<=1) menu->addAction(ui::glyph(Icon::Window),tr("Remote Desktop (RDP)"),this,[this,h]{openRdp(h);})->setObjectName("ownRdp");
            menu->addAction(ui::glyph(Icon::Link),tr("Ports…"),this,open(First::Ports))->setObjectName("ownPorts");
            continue;
        }
        account=menu->addMenu(ui::glyph(Icon::Key),tr("SSH with an account"));account->setObjectName("sshAccount");
        account->setToolTip(tr("Through the SSH server of that computer, which asks for a password or a key"));
        account->addAction(ui::glyph(Icon::Terminal),tr("Terminal"),this,open(First::Terminal))->setObjectName("openSsh");
        account->addAction(ui::glyph(Icon::Folder),tr("Files"),this,open(First::Files));
        account->addAction(ui::glyph(Icon::Link),tr("Ports…"),this,open(First::Ports));
    }
}
void Home::openRdp(const SshHost &host) {
    QString why;
    if (SshHosts::denied(&why)) return showNotice(why);
    auto *d=SshDesktop::open(host,this);
    if (d->property("heard").toBool()) return; // Another window for the same one.
    d->setProperty("heard",true);
    connect(d,&SshDesktop::said,this,[this](const QString &text,bool problem){
        showNotice(text,!problem);
        if (problem && isHidden()) QMessageBox::information(nullptr,tr("Remote Desktop (RDP)"),text);
    });
}
bool Home::openSsh(const QString &text) {
    QString why;
    const auto host=SshHosts::typed(text,&why);
    if (!host) {
        if (!why.isEmpty()) setError(why);
        return !why.isEmpty();
    }
    if (SshWindow::open(*host,this)) field->clear();
    return true;
}
void Home::joinInvitation(const QString &text) {
    if (busy()) return;
    if (team->managed() && !team->signedIn()) return openWorkspace();
    const auto invitation=Invite::parse(text);
    if (!invitation.valid()) {
        setError(text.isEmpty()?tr("Type the code from the other computer first."):
                 text.startsWith("flux:")?tr("This link is not complete. Copy all of it."):
                 tr("This is not a code, which has 12 digits, and not the address or name of a computer."));
        field->setFocus();field->selectAll();return;
    }
    online=!invitation.internet.isEmpty();
    if (online && !invitation.localOnly() && askAboutRelays([this,text]{joinInvitation(text);})) return;
    const auto relays=online && invitation.localOnly() ? RelayAccess::Disabled : relayAccess();
    // A code or a link works again after a short interruption.
    if (!lastAttempt) lastAttempt=[this,text]{joinInvitation(text);};
    field->clear();setup(Role::Viewer);
    status(tr("Connecting to the other computer"),!online || relays==RelayAccess::Disabled?tr("Looking for it on this network…"):tr("Finding the best way there…"));
    const bool personal=!team->signedIn() && !team->managed();
    QMetaObject::invokeMethod(link,[l=link,text,relays,personal]{
        if (personal) l->offerPairing([](const QByteArray &hostKey,const QByteArray &invitation){
            return Saved::viewerInfo(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),hostKey),invitation);
        });
        l->joinWithOptions(text,relays);
    });
}
// Everything else waits while one connection is made.
void Home::enterSession() {
    if (pages->currentIndex()!=3) previous=pages->currentIndex()==4?0:pages->currentIndex();
    disconnecting=false;sharing=false;hosting=false;pendingDisplays.clear();showNotice({});
    sessionLabel->setText(online?tr("Private session"):tr("Same network"));sessionCode({});
    routeName=online?tr("Automatic"):tr("Local network");verificationCode.clear();
    for (auto *tab:tabs) tab->setEnabled(false);
    for (auto *item:libraryNav) item->setEnabled(false);
    teamSpace->setEnabled(false);finder->setEnabled(false);
    workspace->setEnabled(false);
    pages->setCurrentIndex(3);clearInvitation();allow->hide();allow->setEnabled(true);access->clear();alert->clear();
    grantRow->setEnabled(true);grantLevel->setCurrent(0);
    cancel->setText(tr("Cancel"));cancel->setEnabled(true);engines.clear();setProperty("toldEncoder",false);
    revoke->hide();revoke->setEnabled(true);revokeMics->hide();revokeMics->setEnabled(true);
    revokeCam->hide();revokeCam->setEnabled(true);
}
// Nothing came of it.
void Home::leaveSession() {
    updateTabs();showPage(previous);
    refreshDevices();listenForSaved();
}
void Home::setup(Role role,Link *adopt,QByteArray computer) {
    // Saved devices keep their way in, except while a code waits for someone.
    if (role==Role::Host && !adopt) stopListeners();
    presence->cancel();
    pendingDevice={};pairingAddresses.clear();reconnecting=adopt!=nullptr;
    groupBase={}; // Only an invitation from host() admits several viewers.
    visitor.clear();awaitingVisit=false;restoreDisplays->hide();
    alwaysAllow->hide();alwaysAllow->setChecked(false);alwaysAllow->setEnabled(true);alwaysAllow->setToolTip({});forgetAccess->hide();
    desk.reset();
    enterSession();
    hosting=role==Role::Host;
    shareRequest={};
    stage(hosting?Stage::Preparing:Stage::Connecting);
    // Each network loop owns its sockets and teardown. Waiting for a slow
    // QUIC close or a decoder cannot block feedback or input to other peers.
    if (adopt) link=adopt;
    else if (hosting) {
        sharedInput=std::make_shared<SharedInput>();
        std::function<QString(const Display &)> others;
        link=new Link(eyes,{},sharedInput->participant("Viewer 1",&others));
        link->displayUsers=std::move(others);
    } else link=new Link;
    if (!adopt) startTransport(link,this);
    auto *client=role==Role::Viewer ? new ViewingSession(link,routeName,this) : nullptr;
    if (client) {client->computer=computer;client->teamComputer=joiningTeam;client->teamControl=joiningControl;client->teamName=joiningName;}
    // As expectReturn() and expectResume() decide once it is lost.
    if (client) client->returns=[this,client](bool resumes){
        if (client->teamComputer) return team->signedIn();
        if (team->signedIn() || team->managed()) return false;
        const auto saved=Saved::devices(false);
        return resumes || std::ranges::any_of(saved,[&](const auto &d){return !client->computer.isEmpty() && d.key==client->computer;});
    };
    connect(link,&Link::verification,this,[this](QString code){verificationCode=code;});
    connect(link,&Link::route,this,[this,session=link](QString path){
        if (session!=link) return;
        routeName=path;
        if (sharing) sessionLabel->setText(tr("Connected   ·   %1").arg(path));
    });
    connect(link,&Link::guestArrived,this,[this,session=link](quint64 guest,QString text){
        if (session!=link || !hosting || disconnecting || !sharedInput || groupBase.guests<=0) return Link::turnAway(guest);
        // Several people may come with a link that someone here passed on. A code is for one.
        if (!linkGiven) {
            qCInfo(lcSession)<<"Turned away someone who used the code of this share as well.";
            return Link::turnAway(guest,true);
        }
        // While the first viewer waits for approval, those who came with the
        // link wait too, and join once it is given.
        if (!participants) {
            participants=std::make_unique<Participants>(team,groupBase,QHostAddress(),recipient,this,eyes,sharedInput);
            participants->holdGuests(true);
        }
        participants->adopt(guest,text);
    });
    connect(link,&Link::invitation,this,[this](QString text){
        countdown(options.invitationSeconds);
        const bool local=Invite::parse(text).localOnly();
        if (local) routeName=tr("Local network");
        if (teamShare) {
            status(tr("Sending invitation"),tr("Checking team permissions…"));
            return teamShare->publish(text);
        }
        // To nobody but whoever asked.
        if (letting && letting->give) return letting->give(text);
        if (letting) {if (!porch->give(letting->question,text)) visitorLost();return;}
        const auto signedLink=DeviceId::signIfEnabled(text);
        if (signedLink.isEmpty()) {
            QMetaObject::invokeMethod(link,[l=link]{l->stop(tr("Cannot sign invitation. Check your ID in Computers."));});
            return;
        }
        if (desk) desk->offer(signedLink);
        sessionLabel->setText(tr("Waiting for the other computer"));
        status(desk?tr("Type this code on the other computer"):tr("Send this link to the other computer"),
               !local?tr("It works from any network. You decide here who comes in."):
               addresses->currentData()=="auto"?tr("The internet did not answer, so this works on the same network only. You decide here who comes in."):
                                                tr("It works on the same network only. You decide here who comes in."));
        invite->setText(signedLink);invite->setCursorPosition(0);
        stage(Stage::Inviting);
        cancel->setText(tr("Cancel"));
    });
    connect(link,&Link::viewerIdentified,this,[this](QByteArray info,QByteArray invitation,bool localOnly){
        if (teamShare || team->signedIn() || team->managed()) return;
        pendingDevice=Saved::fromViewer(info,invitation,localOnly,shareRequest);
        if (pendingDevice.key.isEmpty()) return;
        const auto original=Invite::parse(QString::fromUtf8(invitation));
        if (original.internet.isEmpty()) pairingAddresses.append(original.address);
        for (int offset=49;offset+6<=original.internet.size();offset+=6)
            pairingAddresses.append(QHostAddress(qFromBigEndian<quint32>(original.internet.constData()+offset)));
        if (localOnly && !std::any_of(pairingAddresses.cbegin(),pairingAddresses.cend(),
            [](const auto &ip){return Places::direct(ip);})) return;
        alwaysAllow->show();
        if (Managed::denied("savedAccess")) {
            alwaysAllow->setEnabled(false);alwaysAllow->setToolTip(tr("Set by your workspace."));
            return alert->setText(tr("Your workspace turned this off. This computer asks every time."));
        }
        alert->setText(tr("It can then connect anytime without asking, even when nobody is here. You can change this in Settings, Access.")
                       +(served?" "+tr("An administrator approves access before sign-in separately."):QString()));
    });
    // The way to SSH there may arrive before or after the computer is saved.
    struct Shell {QByteArray key;QString account;};
    auto shell=std::make_shared<Shell>();
    connect(link,&Link::shellOffered,this,[this,shell,client=QPointer(client)](QByteArray key,QString account){
        *shell={key,account};
        if (client && !client->computer.isEmpty()) Saved::setShell(client->computer,key,account);
    });
    struct Own {bool told=false;QByteArray key;QString account;int system=0;};
    auto own=std::make_shared<Own>();
    connect(link,&Link::ownShellOffered,this,[this,own,client=QPointer(client)](QByteArray key,QString account,int system){
        *own={true,key,account,system};
        if (client && !client->computer.isEmpty() && Saved::setOwnShell(client->computer,key,account,system)) refreshDevices();
    });
    // How to wake it when it sleeps, which is also told before or after it is saved.
    auto cards=std::make_shared<QByteArray>();
    connect(link,&Link::cardsTold,this,[cards,client=QPointer(client)](const QByteArray &told){
        *cards=told;
        if (client && !client->computer.isEmpty()) Saved::setCards(client->computer,told);
    });
    // It lets this device bring the others of the same person, see circle.h.
    connect(link,&Link::mayBring,this,[this,l=QPointer(link),client=QPointer(client)](bool on){
        if (on && l && client) for (const auto &[key,name]:circle->wanting(client->computer)) QMetaObject::invokeMethod(l.data(),[l=l.data(),key=key,name=name]{l->bring(key,name);});
    });
    connect(link,&Link::brought,this,[this,client=QPointer(client)](const QByteArray &key,bool in){if (client) circle->letIn(client->computer,key,in);});
    connect(link,&Link::hostSaved,this,[this,shell,own,cards,client=QPointer(client)](QByteArray info){
        if (team->signedIn() || team->managed()) return;
        const auto device=Saved::fromHost(info);
        if (client) client->computer=device.key;
        const bool saved=Saved::save(device,false);
        if (saved && !shell->key.isEmpty()) Saved::setShell(device.key,shell->key,shell->account);
        if (saved && own->told) Saved::setOwnShell(device.key,own->key,own->account,own->system);
        if (saved && !cards->isEmpty()) Saved::setCards(device.key,*cards);
        if (saved) refreshDevices();
        else showNotice(tr("Could not save this computer."));
    });
    connect(link,&Link::pending,this,[this](QString ip){
        clearInvitation();
        desk.reset(); // Its code let one person ask. Nobody else gets in with it.
        if (teamShare && teamShare->preapproved()) {
            if (!teamShare->ready() || disconnecting) return end();
            status(tr("Checking authorization"),tr("Verifying the preapproved visit…"));
            showNormal();raise();QApplication::alert(this);
            return teamShare->approve();
        }
        // Approves by itself once the lease names a person on this computer's list.
        if (teamShare && teamShare->unattended()) {
            if (!teamShare->ready() || disconnecting) return end();
            return status(tr("Checking authorization"),tr("Checking the person against this computer's list…"));
        }
        if (const auto agreed=std::exchange(letting,{})) {
            // The person here compared the numbers and said yes a moment ago.
            if (agreed->always && !alwaysAllow->isHidden() && alwaysAllow->isEnabled()) alwaysAllow->setChecked(true);
            allow->show();allow->setEnabled(true);
            showNormal();raise(); // Whoever comes is seen here, and ended here.
            return allow->click();
        }
        if(help) help->reject();
        const auto name=pendingDevice.name.isEmpty()?tr("Someone"):pendingDevice.name;
        sessionLabel->setText(tr("Someone is asking"));
        if (online) {
            status(tr("%1 wants to connect").arg(name),tr("The other screen shows this number too. If it is different, choose Decline."));
            sessionCode(ip);
        } else status(tr("%1 wants to connect").arg(name),tr("It is at %1 and has your code. Allow it only if you know who it is.").arg(ip));
        stage(Stage::Asking);
        if (teamShare) {
            allow->setEnabled(teamShare->ready());
            detail->setText(tr("Invited %1. %2").arg(team->member(recipient)["name"].toString(),detail->text()));
        }
        countdown(60);cancel->setFocus();
        cancel->setText(tr("Decline"));allow->show();showNormal();raise();activateWindow();qApp->alert(this);
        ui::announce(state,state->text()+". "+detail->text());
    });
    connect(link,&Link::waiting,this,[this]{
        if (reconnecting && comeback && comeback->resume.secret.size()) return status(tr("Reconnecting"),tr("Continuing the visit…"));
        if (reconnecting) return status(tr("Connecting"),tr("Checking saved access…"));
        if (online) {status(tr("Now choose Allow on the other computer"),tr("It shows this number too. If it is different, choose Cancel."));sessionCode(verificationCode);}
        else status(tr("Now choose Allow on the other computer"),tr("It asks there whether to let you in. You have one minute."));
        sessionLabel->setText(tr("Almost there"));
        stage(Stage::Comparing);
        countdown(60);
    });
    if (!adopt) connect(link,&Link::finished,this,[this,client](QString message){cleanup(client,message);});
    struct Activity {QString info; qint64 at=0;};
    auto activity=std::make_shared<Activity>();
    connect(link,&Link::started,this,[this,activity](Config cfg,bool host){
        activity->at=micros();
        activity->info=tr("%1 · %2 · %3 · %4 display(s)").arg(teamShare && teamShare->client()?teamShare->client()->title():team->signedIn()?team->title():"Personal",
            routeName,Team::describe(Team::permissions(cfg))).arg(cfg.screens.size());
        Workspace::log(host?"Shared":"Connected",activity->info);
    });
    connect(link,&Link::finished,this,[activity](QString){
        if (activity->at) Workspace::log("Ended",activity->info+QString(" · %1 seconds").arg((micros()-activity->at)/1000000));
    });
    connect(link,&Link::started,this,[this,client](Config cfg,bool){if (!disconnecting) running(cfg,client);});
    if (client) {
        connect(client,&ViewingSession::sessionsRequested,this,[this,client](QMenu *menu,Viewer *origin){
            populateSessions(menu,client,origin);
        });
        connect(client,&ViewingSession::stopMirroring,this,[this]{setMirroring(false);});
        connect(client,&ViewingSession::sidesRequested,this,[this,client]{offerSides(client);});
        connect(link,&Link::sidesAnswered,this,[this,client=QPointer(client)](int answer){if (client) sidesAnswered(client,answer);});
        connect(client,&ViewingSession::computerStep,this,[this,client](int step,bool *any){
            const auto n=sessions.size(),at=sessions.indexOf(client);
            if (any) *any=n>1;
            if (step && n>1 && at>=0) sessions[(at+step+n)%n]->focus();
        });
        connect(client,&ViewingSession::keyboardChanged,this,[this](int profile){
            QSettings().setValue("keyboardProfile",profile);
            for (auto *session:sessions) for (auto *window:session->windows()) window->setKeyboard(profile);
        });
        connect(client,&ViewingSession::input,this,[this,client](int id,Input event){
            if (event.action==Action::WindowsSecurity && mirroring) return;
            if (!mirroring) client->deliver(id,event);
            else for (auto *peer:sessions) peer->deliver(id,event);
        });
        return;
    }
    // Only the primary, personally authorized link may request a screen. With
    // keyboard and mouse control it already has the whole desktop, and a
    // prompt would leave an unattended computer waiting. Otherwise ask, and
    // pause every participant's injected input before showing the prompt.
    QMetaObject::invokeMethod(link,[l=link]{l->enableVirtualScreen(&createVirtualScreen);});
    connect(link,&Link::virtualScreenRequested,this,[this,l=link,input=sharedInput]{
        if (disconnecting || l!=link) return;
        if (!revoke->isHidden()) {
            alert->setText(virtualScreenNote());
            QMetaObject::invokeMethod(l,[l]{l->answerVirtualScreen(true);});
            return;
        }
        input->pause(true,SharedInput::Pause::VirtualScreen);
        auto *box=new QMessageBox(QMessageBox::Question,product,
            tr("Allow the viewer to add a virtual screen?"),QMessageBox::Yes|QMessageBox::Cancel,this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setDefaultButton(QMessageBox::Cancel);
        box->button(QMessageBox::Yes)->setText(tr("Add screen"));
        QString detail=tr("This extends your desktop and shares the new screen until the session ends. "
                       "Your existing control permissions stay the same.");
        box->setInformativeText(detail+"\n\n"+virtualScreenNote());
        connect(l,&Link::finished,box,&QDialog::reject);
        connect(l,&Link::virtualScreenSetupFinished,box,&QDialog::reject);
        connect(box,&QDialog::finished,l,[l](int result){l->answerVirtualScreen(result==QMessageBox::Yes);});
        if (isHidden() || isMinimized()) showNormal();
        box->open();box->raise();box->activateWindow();qApp->alert(box);
    });
    connect(link,&Link::virtualScreenSetupFinished,this,[input=sharedInput]{
        input->pause(false,SharedInput::Pause::VirtualScreen);
    });
    extraScreens.clear();showScreens({},false);screenButton->hide();
    connect(link,&Link::virtualScreenAction,this,[this,l=link](const QString &label,bool enabled){
        if (link!=l || disconnecting) return;
        showScreens(label,enabled);screenButton->show();
    });
    connect(link,&Link::displayAdded,this,[this](int id,const Display &){extraScreens.append(id);});
    connect(link,&Link::displayRemoved,this,[this](int id){
        extraScreens.removeOne(id);
        if (id>=0 && id<engines.size()) engines[id].clear();
        showEngines();
    });
    tools=std::make_unique<Collaboration>(link,true);
    tools->setWindowTitle(tr("Primary viewer"));
    tools->attachDropTarget(this);
    connect(tools.get(),&Collaboration::available,toolsButton,&QWidget::setVisible);
    connect(link,&Link::started,tools.get(),[this]{
        tools->setPeer(viewerName(true),viewerName(true)!=tr("The viewer"));
    });
    connect(tools.get(),&Collaboration::fileActionChanged,this,[this](const QString &action){
        sendFileButton->setVisible(!action.isEmpty());
        sendFileButton->setText(action);
    });
    connect(link,&Link::toolsChanged,this,[this](int flags){
        if (flags || !sharing) return;
        alert->setText(tr("Session tools revoked."));
        // An earlier viewer knows only the end of all tools. Its next visits keep the others.
        if (tools && tools->endedRecordingOnly()) return;
        if ((pendingDevice.files || pendingDevice.clipboard || pendingDevice.recording) && !forgetAccess->isHidden()) {
            if (Saved::revokeTools(pendingDevice)) {
                pendingDevice.files=pendingDevice.clipboard=pendingDevice.recording=false;
                alert->setText(tr("Session tools revoked. Files, the clipboard and recording are off for its next visits too."));
            } else alert->setText(tr("Session tools revoked for this visit. Could not turn them off for the next one."));
        }
    });
    connect(tools.get(),&Collaboration::notice,this,[this](QString message){alert->setText(message);});
    // Nor does whoever comes with the same permission, or comes back.
    connect(tools.get(),&Collaboration::recordingWithdrawn,this,[this]{
        groupBase.options.tools&=~Recording;
        if (participants) participants->withdrawLinkRecording();
        endRecording(pendingDevice.key);
        if (teamShare && teamShare->unattended()) if (auto *by=TeamUnattended::of(teamShare->client())) by->endRecording();
    });
    connect(link,&Link::microphonesChanged,this,[this](bool sending,bool listening,bool revoked){
        if (revoked) {
            revokeMics->hide();
            access->setText(access->text().replace(microphones.summary(),tr("Microphone access revoked")));
        } else {
            const QString mic=sending && listening ? tr("Sending and receiving") :
                sending ? tr("Mic on") : listening ? tr("Receiving mic") : tr("Mic available");
            revokeMics->setText(tr("%1   ·   Revoke access").arg(mic));
            if (sending || listening) revokeMics->show();
        }
    });
    connect(link,&Link::webcamChanged,this,[this](int now){
        using webcam::Status;
        const auto state=Status(now);
        revokeCam->setVisible(state==Status::Ready || state==Status::InUse || state==Status::Asking);
        revokeCam->setText(state==Status::InUse?tr("A program here uses their camera   ·   Stop"):tr("Their camera is ready for programs here   ·   Stop"));
        if (state==Status::Asking) alert->setText(tr("The viewer offers a camera for programs here. Approve it once as an administrator."));
        else if (state==Status::Declined || state==Status::Failed) alert->setText(tr("Programs here cannot use the viewer’s camera yet. See Settings, Camera."));
    });
    connect(link,&Link::controlRevoked,this,[this]{
        if (!revoke->isHidden()) {
            revoke->hide();
            viewersButton->setEnabled(true);viewersButton->setToolTip({});
            access->setText(access->text().replace(tr("Keyboard and mouse"),tr("View only")));
        }
    });
    connect(link,&Link::warning,this,[this](QString message){alert->setText(message);});
    connect(link,&Link::desktopNews,this,[this,asks=false](int,Link::DesktopNews what) mutable {
        if (what==Link::DesktopNews::Asks) alert->setText(tr("Your desktop asks which screen to share. Answer it there, and allow remote control in it if they should work here."));
        else if (what==Link::DesktopNews::NoControl) alert->setText(tr("Remote control was not allowed when your desktop asked, so they can only watch."));
        else if (asks) alert->clear();
        asks=what==Link::DesktopNews::Asks;
    });
    connect(link,&Link::encoder,this,[this](int i,QString name){
        while (engines.size()<=i) engines.append("");
        const int extra=i+1-int(originalDisplays.size());
        engines[i]=(extra>0?virtualScreenName(extra):tr("Display %1").arg(i+1))+"   ·   "+name;
        showEngines();
        // Motion was chosen, so say once why it is made in another way.
        if (shareRequest.mode!=Mode::Motion || property("toldEncoder").toBool() || (!name.startsWith("VP9") && !name.startsWith("Weave"))) return;
        setProperty("toldEncoder",true);
        alert->setText(name.startsWith("VP9")?tr("No graphics card here makes video for this viewer, so the processor does. If this computer gets slow, choose Balanced in Settings."):
            tr("The picture is sent as in Balanced, because this computer makes no video that the viewer can show."));
    });
    watchHostRequests();
    watchSides();
    watchElevation();
}
void Home::showEngines() {
    auto list=engines;list.removeAll("");
    auto summary=list;
    int maximum=height()<635?1:3;
    if (summary.size()>maximum+1) {
        summary=summary.mid(0,maximum);summary.append(tr("+ %1 more displays").arg(list.size()-maximum));
    }
    access->setText(summary.join("\n"));access->setToolTip(list.join("\n"));
}
// A plain button while there is nothing to choose from, then a list.
void Home::showScreens(const QString &label,bool enabled) {
    delete screenButton->menu();
    const bool list=!extraScreens.isEmpty() && label!=tr("Remove virtual screen") && label!=tr("Removing virtual screen...");
    screenButton->setText(list?tr("Virtual screens (%1)").arg(extraScreens.size()):label);
    screenButton->setEnabled(list || enabled);
    if (!list) return;
    auto *menu=new QMenu(screenButton);
    menu->setObjectName("hostScreens");
    menu->addAction(ui::glyph(Icon::Plus,Tone::Accent),label,this,[this]{
        if (link && !disconnecting) QMetaObject::invokeMethod(link,[l=link]{l->requestVirtualScreen();});
    })->setEnabled(enabled);
    menu->addSeparator();
    auto ids=extraScreens;
    std::sort(ids.begin(),ids.end());
    for (int id:ids) menu->addAction(ui::glyph(Icon::Minus,Tone::Accent),tr("Remove %1").arg(virtualScreenName(id+1-int(originalDisplays.size())).toLower()),this,[this,id]{
        if (link && !disconnecting) QMetaObject::invokeMethod(link,[l=link,id]{l->removeVirtualScreen(id);});
    });
    screenButton->setMenu(menu);
}

void Home::updateTabs() {
    const bool available=!busy();
    workspace->setEnabled(available);teamSpace->setEnabled(available);finder->setEnabled(available);
    for (auto *item:libraryNav) item->setEnabled(available);
    for (auto *tab:tabs) tab->setEnabled(available);
    const bool permit=team->role()!="guest" && team->role()!="viewer";
    tabs[1]->setEnabled(available && sessions.isEmpty() && permit);
    tabs[1]->setToolTip(!permit?tr("This team role can only view."):sessions.isEmpty()?tr("Choose screens, sound, files and more"):
                        tr("Disconnect from the other computer before sharing this one."));
    updateHome();
    checkPresence();
}
void Home::running(const Config &cfg,ViewingSession *client) {
    clearInvitation();sessionCode({});allow->hide();alwaysAllow->hide();lastAttempt=nullptr;
    if (!client) {
        originalDisplays=cfg.screens;
        rememberViewer(cfg);
        sharing=true;cancel->setText(tr("Stop sharing"));
        auto ip=online?QHostAddress():QHostAddress(addresses->currentData().toString());
        const bool others=participants && participants->count() && reconnecting;
        if (!participants) participants=std::make_unique<Participants>(team,cfg,ip,recipient,this,eyes,sharedInput);
        participants->holdGuests(false);
        if (!others) connect(participants.get(),&Participants::guestJoined,this,[this](QString who){
            showNotice(tr("%1 joined with the same code. Manage everyone under Viewers.").arg(who),true);
        });
        viewersButton->setText(tr("Viewers (%1)").arg(visitors()));viewersButton->show();viewersButton->setEnabled(true);
        if (teamShare && (teamShare->preapproved() || teamShare->unattended())) viewersButton->hide();
        viewersButton->setToolTip(tr("Manage each viewer. Opening this panel pauses remote input."));
        if (!others) connect(participants.get(),&Participants::forgotten,this,[this](const QList<QByteArray> &gone){
            takeOutThere(gone);
            refreshDevices();listenForSaved();
        });
        if (!others) connect(participants.get(),&Participants::recordingEnded,this,&Home::endRecording);
        if (!others) connect(participants.get(),&Participants::changed,this,[this](int n){
            if (!link && !n && sharing && !disconnecting) {
                // The last one left, after the first had gone.
                QMetaObject::invokeMethod(this,[this]{if (!link && sharing && participants && !participants->count()) cleanup(nullptr,{});},Qt::QueuedConnection);
                return;
            }
            // A display that changes its size would break the picture of the others.
            if (link && reconnecting && pendingDevice.displayChanges)
                QMetaObject::invokeMethod(link,[l=link,alone=!n]{l->grantDisplayModes(alone);});
            int total=link?n+int(!participants->handedOff()):n;
            viewersButton->setText(tr("Viewers (%1)").arg(total));
            cancel->setText(total>1?tr("Stop all sharing"):tr("Stop sharing"));
        });
        if (!others) connect(participants.get(),&Participants::handoff,this,[this](QString name){
            if (!link || disconnecting) return;
            revoke->hide();revokeMics->hide();revokeCam->hide();toolsButton->hide();codeButton->hide();sendFileButton->hide();askSwitch->hide();alert->clear();
            access->setText(tr("Lead viewer · %1").arg(name));
            QMetaObject::invokeMethod(link,[l=link]{l->stop();});
        });
        if (!others) connect(participants.get(),&Participants::leadEnded,this,[this,room=participants.get()]{
            if (participants.get()==room) end();
        },Qt::QueuedConnection);
        // More of the saved devices can come as well.
        QTimer::singleShot(0,this,&Home::listenForSaved);
        deadline=micros();countLabel->show();updateCountdown();countTimer->start();
        sessionLabel->setText(tr("Connected   ·   %1").arg(routeName));
        const auto name=pendingDevice.name;
        status(name.isEmpty()?QString(cfg.control?tr("Someone is using this computer"):tr("Someone is watching this screen")):
               name+(cfg.control?tr(" is using this computer"):tr(" is watching this screen")),describeShare(cfg));
        stage(Stage::Sharing);
        access->clear();
        revoke->setVisible(cfg.control || cfg.gamepads);
        if (cfg.gamepads) offerGamepads();
#ifdef Q_OS_LINUX
        // How much of it works depends on the desktop. Neither the window nor the session waits for its answer.
        if (cfg.privacy) {
            auto *work=new QFutureWatcher<Abilities>(this);
            connect(work,&QFutureWatcherBase::finished,this,[this,work,l=QPointer<Link>(link),who=pendingDevice.name]{
                work->deleteLater();
                if (l && l==link) QMetaObject::invokeMethod(link,[l=link,who,kinds=work->result()]{
                    l->enablePrivacy([who](Cover::Style style,std::function<void(Cover::Event)> tell){return coverDisplays(who,style,std::move(tell));},kinds);
                });
            });
            work->setFuture(QtConcurrent::run([]{
                return Abilities((coverSupported(Cover::Dark)?PrivacyMode:Abilities(0))|(coverSupported(Cover::Clear)?InputBlock:Abilities(0)));
            }));
        }
#else
        if (cfg.privacy) QMetaObject::invokeMethod(link,[l=link,who=pendingDevice.name]{
            l->enablePrivacy([who](Cover::Style style,std::function<void(Cover::Event)> tell){return coverDisplays(who,style,std::move(tell));});
        });
#endif
        // A microphone for programs here shows once it is on.
        revokeMics->setVisible(cfg.hostMic || (cfg.viewerMic && !cfg.viewerCam));
        revokeMics->setText(tr("Turn off microphones"));
        awaitingVisit=false;
        offerHostControls(cfg);
        offerElevation(cfg);
        return;
    }
    // The launcher owns the pending handshake. Once approved, only this
    // session's windows communicate with that transport.
    setMirroring(false);
    // The chosen monitor, or else the one with the fewest open windows. The
    // windows of other sessions stay where they are. Several displays spread
    // over the monitors in that order.
    QScreen *target=chosenScreen;
    if (!target && !sessions.isEmpty() && cfg.screens.size()==1) target=Viewer::freeMonitors().value(0);
    sessions.append(client);link=nullptr;
    // One that comes back by itself leaves the keyboard where someone types.
    const QPointer<QWidget> typing=comeback && (comeback->quiet || toldInTab())?QApplication::activeWindow():nullptr;
    client->placed=comeback && !comeback->windows.isEmpty() && (TabWindow::wanted() ||
        std::any_of(comeback->windows.begin(),comeback->windows.end(),[](const WindowPlace &w){return w.tab>=0;}));
    client->start(cfg,++sessionCounter,target);
    // The computer there may control this one, through the service from before sign-in.
    if (served) if (const auto there=Unattended::status().visitors;!there.isEmpty())
        QMetaObject::invokeMethod(client->transport,[l=client->transport,there]{l->avoid(there);});
    // Also when somebody opens it by hand before it answered.
    if (!comeback) for (int i=0;i<waiting.size();++i) if (waiting[i].device.key==client->computer) {comeback=waiting.takeAt(i);break;}
    if (comeback) restoreWindows(client);
    if (typing && typing!=this && typing->isVisible()) {typing->raise();typing->activateWindow();}
    keepSessions();
    updateTabs();showPage(0);
    hide();
}
void Home::setMirroring(bool enabled) {
    if (enabled==mirroring) return;
    int n=0;
    for (auto *s:sessions) if (s->canControl()) ++n;
    if (enabled && n<2) return;
    mirroring=enabled;
    for (auto *s:sessions) s->setMirrored(enabled?n:0);
}
void Home::populateSessions(QMenu *menu,ViewingSession *current,Viewer *origin) {
    int controlled=0;
    for (auto *client:sessions) {
        if (client->canControl()) ++controlled;
        auto *item=menu->addAction(client->label(),client,&ViewingSession::focus);
        item->setEnabled(!client->ending());
        if (client==current) item->setIcon(ui::glyph(Icon::Check,Tone::Accent));
        connect(client,&QObject::destroyed,item,[item]{item->setEnabled(false);});
    }
    if (ScreenMap::here().screens().size()>1) {
        menu->addSeparator();
        auto *action=menu->addAction(ui::glyph(Icon::MonitorPair),tr("Arrange all screens…"),this,[this,w=QPointer<Viewer>(origin)]{
            ScreenMap::open(w?static_cast<QWidget *>(w.data()):this);
        });
        action->setObjectName("arrangeScreens");
        action->setToolTip(tr("Say where the screens of all computers are beside each other. The pointer goes from one to the next that way."));
    }
    if (sessions.size()>1) {
        menu->addSeparator();
        auto arrange=[this,w=QPointer<Viewer>(origin)](Viewer::Layout layout){
            QList<Viewer *> windows;
            for (auto *s:sessions) if (!s->ending()) windows.append(s->windows());
            if (windows.isEmpty()) return;
            Viewer::arrange(windows,w?w.data():windows.first(),layout,0,w?w->screen():screen());
        };
        menu->addAction(tr("Tile all sessions here"),this,[arrange]{arrange(Viewer::Tile);})->setObjectName("tileSessions");
        menu->addAction(tr("Spread all sessions across monitors"),this,[arrange]{arrange(Viewer::Spread);})->setObjectName("spreadSessions");
        menu->addAction(tr("Show all sessions as tabs"),this,[arrange]{arrange(Viewer::Tabs);})->setObjectName("tabSessions");
        if (controlled>1 && !team->signedIn()) {
            auto *action=menu->addAction(tr("Mirror keyboard and mouse to %1 sessions").arg(controlled));
            action->setObjectName("mirrorInput");action->setCheckable(true);action->setChecked(mirroring);
            // Don't let an already open menu include a newly connected machine.
            connect(action,&QAction::triggered,this,[this,peers=sessions](bool enabled){
                if (!enabled || peers==sessions) setMirroring(enabled);
            });
        }
    }
    if (!current) return;
    addShells(menu,current->computer);
    menu->addSeparator();
    auto *join=menu->addAction(ui::glyph(Icon::Plus,Tone::Accent),link?tr("Pending connection"):tr("New connection"),this,[this]{
        if (!link) showPage(0);
        if (isMinimized()) showNormal();else show();
        raise();activateWindow();
        if (!link) field->setFocus();
    });
    join->setObjectName("newConnection");
}
void Home::end() {
    teamWaiting.clear();
    stopWaiting();
    if (search) {
        search->cancel();search.reset();
        return leaveSession();
    }
    if (knock) {
        knock.reset();
        if (passwordDialog) passwordDialog->close();
        return leaveSession();
    }
    if ((!link && !sharing) || disconnecting) return;
    disconnecting=true;cancel->setEnabled(false);allow->setEnabled(false);revoke->setEnabled(false);
    participants.reset();viewersButton->hide();
    clearInvitation();sessionCode({});
    if (link) QMetaObject::invokeMethod(link,[l=link]{l->stop();});
    else cleanup(nullptr,{});
}
void Home::cleanup(ViewingSession *client,const QString &message) {
    auto text=message;
    const bool wasHosting=hosting && !client;
    if (!client) letting.reset();
    const auto other=client?QString():std::exchange(switchTo,{});
    if (!other.isEmpty()) text.clear();
    const bool closes=std::exchange(closing,false); // The window waits for this to close.
    if (client && sessions.removeOne(client)) {
        setMirroring(false);
        for (const auto &d:Saved::devices(false)) if (d.key==client->computer && !d.key.isEmpty()) Saved::visitEnds(d,false);
        const bool returning=expectReturn(*client) || expectResume(*client);
        keepTabs(client,returning,message);
        auto *transport=client->transport;delete client;transport->deleteLater();
        keepSessions();
        if (returning) return showReturn();
        updateTabs();
        // Another connection or approval may be using the launcher already.
        if (link || !sessions.isEmpty()) return;
        sessionCounter=0;resetPermissions();
    } else {
        delete client;
        QTimer::singleShot(0,this,&Home::receive); // There may be room for someone again.
        auto *old=std::exchange(link,nullptr);
        if (!old && !sharing) return;
        // A visit that was lost, not ended here, may come back for a while.
        const auto back=other.isEmpty() && old && hosting && sharing && !disconnecting && !(participants && participants->handedOff()) ?
            old->resumption() : Resume{};
        if (std::exchange(awaitingVisit,false) && message==tr("The connection request or approval expired."))
            text=tr("%1 did not come back in time. Show a new code to continue.").arg(visitor.isEmpty()?tr("The other computer"):visitor);
        if (teamShare) {
            std::exchange(teamShare,nullptr)->finish();
            // What answers may have to change since that visit began. Not before the workspace has heard of its end.
            QTimer::singleShot(4000,this,&Home::takeStation);
        }
        tools.reset();toolsButton->hide();codeButton->hide();sendFileButton->hide();screenButton->hide();
        restoreDisplays->hide();
        if (old) old->deleteLater();
        // The others may be looking at the only screen there is.
        if (wasHosting && (disconnecting || !participants || !(participants->saved() || participants->handedOff()))) releaseScreen();
        if (wasHosting && reconnecting && !pendingDevice.key.isEmpty()) Saved::visitEnds(pendingDevice,true);
        const bool quietly=!sharing && waitOn(message);
        if (comeback && !sharing) return showReturn();
        if (quietly) {
            sharing=false;clearInvitation();updateTabs();resetPermissions();showPage(previous);
            refreshDevices();listenForSaved();
            if (closes) QTimer::singleShot(0,this,&QWidget::close);
            return;
        }
        if (!disconnecting && participants && participants->saved()) return othersStay();
        if (!disconnecting && participants && participants->handedOff()) {
            sessionLabel->setText(tr("Sharing · Handed off"));
            status(tr("Sharing your screen"),tr("Manage permissions in Viewers. Disconnecting the lead viewer ends sharing for everyone."));
            return;
        }
        participants.reset();sharedInput.reset();viewersButton->hide();desk.reset();
        options=Managed::shareDefaults();updateShareOptions();
        sharing=false;
        clearInvitation();updateTabs();
        resetPermissions();showPage(previous);
        if (back.valid() && awaitVisit(back)) return;
        if (back.valid()) text=tr("The connection was lost, and the screens here changed since. Show a new code to continue.");
        // The session that wanted to switch sides goes on, and its window is the one that someone looks at.
        if (const auto wanted=std::exchange(turning,{});wanted && wanted->client && !wanted->client->ending())
            wanted->client->tell(text.isEmpty()?tr("Switching sides did not work. Try again in a moment."):text);
        if (!sessions.isEmpty() && isHidden()) return;
    }
    refreshDevices();listenForSaved();
    const bool expired=wasHosting && text==tr("The connection request or approval expired.");
    if (text.isEmpty()) showWaiting();
    else showNotice(expired?tr("Nobody connected in time, so the code no longer works."):text);
    // The same as before, also when it was less than what is offered by default.
    if (expired) offerRemedy(tr("Show a new code"),[this,full=shareRequest.control]{quickLevel->setCurrent(full?0:1);quickShare();});
    else if (!wasHosting && lastAttempt && !text.isEmpty()) offerRemedy(tr("Try again"),lastAttempt);
    if (text.isEmpty() && std::exchange(savedSomeone,false)) remindOfAccess();
    show();raise();
    // The sides are switched: this computer goes to see the one that saw it.
    if (!other.isEmpty()) QTimer::singleShot(0,this,[this,other]{if (!busy()) joinInvitation(other);});
}
bool Home::availableInBackground() const {
    // Closing during an active share must still stop screen capture.
    // A restart or shutdown for a viewer waits for this app to quit.
    if (link || sharing || !sessions.isEmpty() || powerStarting()) return false;
    if (answersWorkspace()) return true;
    return !team->signedIn() && !team->managed() && !served &&
        (!Saved::devices(true).isEmpty() || Entrance::settings().open()) && !Managed::denied("savedAccess");
}
void Home::toTray(bool available) {
    if (available) listenForSaved();
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        qCInfo(lcApp)<<"There is no system tray, so the window minimizes instead and stays open to allowed devices.";
        showMinimized(); // Keep a way back on desktops without a tray.
        return;
    }
    if (!tray) {
        tray=new QSystemTrayIcon(mark(),this);
        auto *menu=new QMenu(this);
        auto restore=[this]{showNormal();raise();activateWindow();};
        menu->addAction(tr("Open %1").arg(product),this,restore);
        menu->addAction(tr("Show code"),this,[this,restore]{restore();quickShare();});
        if (updates->available()) trayUpdates=menu->addAction(tr("Check for updates…"),this,&Home::openUpdates);
        // Quick to reach when another app needs the camera.
        auto *hand=menu->addAction(tr("Hand control"));hand->setCheckable(true);
        connect(hand,&QAction::triggered,hands,&HandControl::setWanted);
        connect(menu,&QMenu::aboutToShow,hand,[hand]{hand->setChecked(HandControl::wanted());});
        menu->addAction(tr("Quit %1").arg(product),qApp,&QCoreApplication::quit);
        tray->setContextMenu(menu);
        connect(tray,&QSystemTrayIcon::activated,this,[restore](auto reason){
            if (reason==QSystemTrayIcon::Trigger || reason==QSystemTrayIcon::DoubleClick) restore();
        });
    }
    tray->setToolTip((available?tr("%1 - Available to allowed devices"):tr("%1 - An AI agent works on another computer")).arg(product)+"\n"+brand::madeBy());
    tray->show();
    hide();
}
void Home::startStatistics() {
    stats->start(this,[this]{return internetAccess->isChecked() && !team->managed();},
                 [this]{return !busy() && sessions.isEmpty() && field->text().isEmpty();});
}
void Home::startInBackground() {
    if (availableInBackground()) {
        qCInfo(lcApp)<<"Opened at sign-in, and waiting in the background for allowed devices.";
        return toTray();
    }
    // Teams, or no device allowed yet. Closing the window would quit, so it stays in reach.
    qCInfo(lcApp)<<"Opened at sign-in, minimized: no allowed device can connect without the window.";
    showMinimized();
}
namespace {
// Quitting closes this window as well. A second request to quit in the middle of
// that makes a Mac end the process on the spot, with a session open, its keys
// held down and its screens left behind. So it always comes from the event loop.
void quitSoon() {QMetaObject::invokeMethod(qApp,&QCoreApplication::quit,Qt::QueuedConnection);}
}
void Home::closeEvent(QCloseEvent *e) {
    if (search) end(); // Nobody is here to see what it finds.
    if (comeback && comeback->quiet && link && !going) {
        // An attempt that nobody asked for just now goes back to waiting first.
        // It must not keep the app from the background, or end it.
        e->ignore();
        if (!std::exchange(closing,true)) {
            --comeback->refusals;
            QMetaObject::invokeMethod(link,[l=link]{l->stop();});
        }
        return;
    }
    stopWaiting();
    clearInvitation();
    // macOS quits the app to open it again with what was just allowed. That must not end in the background.
    if (availableInBackground() && !(going && SystemAccess::reopening())) {
        e->ignore();
        return toTray();
    }
    e->accept();
    const auto open=[this]{return !SshWindow::windows().isEmpty() || !SshDesktop::all().isEmpty() || CodeWindow::now() || (agents && agents->tools().working());};
    if (sessions.isEmpty() && open()) {
        // SSH connections, what someone writes and what agents do elsewhere go on. The app ends with the last of them.
        e->ignore();
        if (agents && agents->tools().working()) toTray(false); // It has no window of its own to come back from.
        else hide();
        const auto last=[this,open]{if (isHidden() && !open() && sessions.isEmpty() && !busy() && !availableInBackground()) quitSoon();};
        for (auto *w:SshWindow::windows()) connect(w,&QObject::destroyed,this,last);
        for (auto *d:SshDesktop::all()) connect(d,&QObject::destroyed,this,last);
        if (auto *w=CodeWindow::now()) connect(w,&QObject::destroyed,this,last);
        if (agents) connect(&agents->tools(),&McpTools::jobsOver,this,last);
        return;
    }
    if (sessions.isEmpty()) quitSoon();
    else if (link) end();
}
Launch Launch::parse(const QStringList &arguments) {
    Launch request;
    QString given;
    for (qsizetype i=1;i<arguments.size();++i) {
        const auto &value=arguments[i];
        if ((value=="--connect" || value=="--saved") && i+1<arguments.size()) (value=="--saved"?request.saved:given)=arguments[++i].trimmed();
        else if (value.startsWith("flux:",Qt::CaseInsensitive)) given=value.trimmed();
    }
    const auto hex=[](QChar c){return (c>='0' && c<='9') || (c>='a' && c<='f');};
    if (request.saved.size()!=20 || !std::all_of(request.saved.cbegin(),request.saved.cend(),hex)) {
        request.rejected=!request.saved.isEmpty();request.saved.clear();
    }
    if (given.isEmpty()) return request;
    if (const auto digits=Code::digits(given);!digits.isEmpty()) {
        request.rejected=!Code::valid(digits);
        if (!request.rejected) {request.invitation=Code::grouped(digits);request.saved.clear();}
        return request;
    }
    // Read as join() reads it: a signature must match, and the invitation must parse.
    const auto checked=given.size()<=256?DeviceId::verify(given).link:QString();
    if (checked.isEmpty() || !Invite::parse(checked).valid()) {request.rejected=true;return request;}
    request.invitation=given;request.saved.clear();
    return request;
}
QStringList Launch::arguments() const {
    if (!invitation.isEmpty()) return {"--connect",invitation};
    if (!saved.isEmpty()) return {"--saved",saved};
    // An app that runs already says that a link does not work, as a new one does.
    if (rejected) return {"--connect","?"};
    return {};
}
QString Launch::savedId(const QByteArray &key) {
    return QString::fromLatin1(QCryptographicHash::hash("flux saved computer\n"+key,QCryptographicHash::Sha256).toHex().left(20));
}
QString Launch::shortcut(const QString &folder,const QString &name,const QByteArray &key) {
    if (key.size()!=32 || folder.isEmpty()) return {};
    QString title;
    for (const QChar c:name) if (c.isPrint() && !QStringLiteral("\\/:*?\"<>|%$`'").contains(c)) title+=c;
    title=title.trimmed().left(60);
    while (title.startsWith('.')) title.remove(0,1);
    if (title.isEmpty()) title=tr("Saved computer");
#if defined(Q_OS_WIN)
    const QString suffix=".lnk";
#elif defined(Q_OS_MACOS)
    const QString suffix=".command";
#else
    const QString suffix=".desktop";
#endif
    const QDir dir(folder);
    auto path=dir.filePath(title+suffix);
    for (int n=2;QFileInfo::exists(path);++n) {
        if (n>99) return {};
        path=dir.filePath(QString("%1 %2%3").arg(title).arg(n).arg(suffix));
    }
    const auto program=QCoreApplication::applicationFilePath(),id=savedId(key);
    const auto about=tr("Connect to %1 with %2").arg(title,product);
#ifdef Q_OS_WIN
    return windowsShortcut(path,program,"--saved "+id,about)?path:QString();
#else
#ifdef Q_OS_MACOS
    // A new process hands the request to the running app, or becomes it.
    auto quote=[](QString text){return "'"+text.replace("'","'\\''")+"'";};
    const auto bundle=QFileInfo(QCoreApplication::applicationDirPath()+"/../..").canonicalFilePath();
    const QString text="#!/bin/sh\n# "+about+". It asks before connecting.\n"+(bundle.endsWith(".app")?
        QString("open -n -a %1 --args --saved %2").arg(quote(bundle),id):quote(program)+" --saved "+id+" >/dev/null 2>&1 &")+"\n";
#else
    // Desktop Entry quoting: string escapes first, then the Exec rules.
    auto quote=[](QString text){
        text.replace("\\","\\\\\\\\").replace("\"","\\\\\"").replace("`","\\\\`").replace("$","\\\\$").replace("%","%%");
        return "\""+text+"\"";
    };
    const auto flatpak=qEnvironmentVariable("FLATPAK_ID"),image=qEnvironmentVariable("APPIMAGE"),started=image.isEmpty()?program:image;
    // GNOME looks for the program before it reads %% as a percent sign, so a path with one needs a program in front.
    const auto command=!flatpak.isEmpty()?"flatpak run "+quote(flatpak):QString(started.contains('%')?"env ":"")+quote(started);
    const QString text="[Desktop Entry]\nType=Application\nName="+title+"\nComment="+about+"\nExec="+command+
        " --saved "+id+"\nIcon="+QString::fromUtf8(brand::id)+"\nTerminal=false\n";
#endif
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text.toUtf8())<0 || !file.commit()) {
        qCWarning(lcApp).noquote()<<"Could not write the shortcut"<<path+":"<<file.errorString();
        return {};
    }
    QFile::setPermissions(path,QFile::permissions(path)|QFileDevice::ExeOwner|QFileDevice::ExeUser);
    return path;
#endif
}
bool Home::open(const Launch &request) {
    if (isHidden() || isMinimized()) showNormal();
    raise();activateWindow();
    if (request.rejected) showNotice(tr("That link or shortcut does not work here. Type the code from the other computer instead."));
    if (request.empty()) return false;
    if (busy() || pages->currentIndex()==3) {showNotice(tr("Finish the current connection, then open the link again."));return false;}
    if (team->signedIn() || team->managed()) {showNotice(tr("Invitations arrive in your team inbox. Choose Personal to use a link."));return false;}
    showPage(0);
    if (!request.invitation.isEmpty()) {
        // Shown for review. Only Connect starts a connection.
        field->setText(request.invitation);field->setCursorPosition(0);field->setFocus(Qt::OtherFocusReason);
        return true;
    }
    for (const auto &device:Saved::devices(false)) if (device.key.size()==32 && Launch::savedId(device.key)==request.saved) {
        // More computers than the first page shows are on their own page.
        if (!computers->focusOn(device.key)) {openLibrary(Library::Computers);allComputers->focusOn(device.key);}
        const auto name=Saved::nameOf(device);
        auto *box=new QMessageBox(QMessageBox::Question,product,tr("Connect to %1?").arg(name),QMessageBox::Yes|QMessageBox::Cancel,this);
        box->setObjectName("savedShortcut");box->setAttribute(Qt::WA_DeleteOnClose);
        box->button(QMessageBox::Yes)->setText(tr("Connect"));box->setDefaultButton(QMessageBox::Yes);
        box->setInformativeText(tr("You opened its shortcut. %1 connects only when you choose Connect.").arg(product));
        connect(box,&QDialog::finished,this,[this,device](int result){if (result==QMessageBox::Yes) reconnect(device);});
        box->open();
        return true;
    }
    showNotice(tr("That computer is no longer saved here. Choose Show code on it and type the code here."));
    return false;
}
}
