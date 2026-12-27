// Settings, one topic at a time. Everything saves as it changes.
#include "home.h"
#include "handpage.h"
#include "inputpage.h"
#include "mediapage.h"
#include "recordpage.h"
#include "language.h"
#include "sshwindow.h"
#include "awake.h"
#include "brandinfo.h"
#include "log.h"
#include "managed.h"
#include "parts.h"
#include "shelldoor.h"
#include "startup.h"
#include "stats.h"
#include "tabwindow.h"
#include "team.h"
#include "update.h"
#include "viewingsession.h"
#include <QFileInfo>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QMenu>
#include <QPainter>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>
#ifdef Q_OS_WIN
#include <windows.h>
#include <appmodel.h>
#endif

namespace flux {
using namespace parts;
namespace {
const QString product=QString::fromUtf8(brand::name);
// What people care about, for Motion, Studio, Lossless and Weave.
using parts::modeTitles;
const QStringList engines{"Motion","Studio","Lossless","Weave"};
class ModeChoice final : public QPushButton {
public:
    ModeChoice(int id,Icon symbol,const QString &caption,bool enabled) {
        setObjectName("choice");setCheckable(true);setEnabled(enabled);setCursor(Qt::PointingHandCursor);
        setAccessibleName(modeTitles()[id]);setAccessibleDescription(caption);setToolTip(tr("Video engine: %1").arg(engines[id]));
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);ui::fix(this,0,72);
        auto *r=horizontal(this,12);r->setContentsMargins(14,6,14,6);
        auto *badge=parts::icon(symbol,22);r->addWidget(badge);
        auto *c=column(nullptr,0,2);r->addLayout(c,1);
        c->addStretch();auto *name=label(modeTitles()[id],"rowTitle");c->addWidget(name);
        auto *description=label(caption,"note"); // Two lines where the window is narrow.
        c->addWidget(description);c->addStretch();
        auto *radio=new Indicator("modeIndicator",19,15);r->addWidget(radio);
        auto update=[=](bool checked){
            setFlag(badge,"active",checked);setFlag(name,"active",checked);radio->setChecked(checked);
        };
        update(false);connect(this,&QPushButton::toggled,this,update);
        for (auto *l:findChildren<QLabel *>()) l->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
};
ui::Switch *toggle(bool on) {
    auto *s=new ui::Switch(QString());s->setChecked(on);
    s->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(s,44,30);
    return s;
}
QComboBox *wide(QComboBox *box) {
    box->setSizePolicy(QSizePolicy::Fixed,QSizePolicy::Fixed);ui::fix(box,178,0);
    return box;
}
}
void Home::fitSettings() {
    int widest=0;
    for (int i=0;i<topicPages->count();++i)
        if (auto *area=qobject_cast<QScrollArea *>(topicPages->widget(i))) widest=qMax(widest,area->widget()->minimumSizeHint().width());
    const bool beside=topicNames->minimumSizeHint().width()+49+widest+12<=pageRoom-sectionSides;
    topicNames->setVisible(beside);topicRule->setVisible(beside);topicMenu->setVisible(!beside);
}
QWidget *Home::settingsPage() {
    auto *page=frame();auto *v=column(page);sections.append(v);
    auto *reset=action(tr("Reset defaults"),Icon::Reset,"quiet",Tone::Muted);
    reset->setToolTip(tr("Put back the picture and connection settings"));
    auto *extras=new QWidget;auto *extra=new Wrap(4);extras->setLayout(extra);
    if (updates->available()) {
        auto *look=action(tr("Updates"),Icon::Refresh,"quiet",Tone::Muted);look->setAccessibleName(tr("Updates"));
        look->setToolTip(tr("Look for a new version of %1 and install it").arg(product));
        connect(look,&QPushButton::clicked,this,&Home::openUpdates);
        extra->addWidget(look);
    }
    extra->addWidget(reset);
    leading(v,tr("Settings"),tr("Changes save by themselves."),extras);
    v->addWidget(line());v->addSpacing(16);
    // A list of topics beside them, or a menu above them in a small window or with large text.
    topicMenu=new ui::Combo;topicMenu->setAccessibleName(tr("Topic"));v->addWidget(topicMenu);
    auto *split=horizontal(nullptr,24);v->addLayout(split,1);
    topicNames=new QWidget;auto *names=column(topicNames,0,4);split->addWidget(topicNames);
    topicPages=new QStackedWidget;topicPages->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
    topicRule=line(true);split->addWidget(topicRule);split->addWidget(topicPages,1);
    topics=new QButtonGroup(this);
    auto topic=[&](const QString &name,Icon glyph) {
        auto *b=action(name,glyph,"section",Tone::Muted);b->setCheckable(true);ui::fix(b,158,42);ui::fixIcon(b,19,28);
        const int id=topicPages->count();
        topics->addButton(b,id);names->addWidget(b);topicMenu->addItem(ui::glyph(glyph),name);
        auto *content=new QWidget;auto *c=column(content,0,16);c->setContentsMargins(2,2,14,2);
        topicPages->addWidget(scrolling(content));
        connect(b,&QPushButton::clicked,topicPages,[this,id]{topicPages->setCurrentIndex(id);topicMenu->setCurrentIndex(id);});
        return c;
    };
    QSettings prefs;
    auto *general=topic(tr("General"),Icon::Settings),*picture=topic(tr("Picture"),Icon::Monitor),*network=topic(tr("Connection"),Icon::Globe),
         *access=topic(tr("Access"),Icon::Key),*mouse=topic(tr("Controls"),Icon::Mouse),*media=topic(tr("Camera"),Icon::Camera),*films=topic(tr("Recording"),Icon::Recordings),*comfort=topic(tr("Accessibility"),Icon::Accessibility),*gestures=topic(tr("Hand control"),Icon::Hand);
    new HandPage(hands,gestures);gestures->addStretch();
    inputSettings=(new InputPage(mouse,this))->first;mouse->addStretch();
    recordSettings=(new RecordPage(films))->first;films->addStretch();
    auto *lent=new MediaPage(media);media->addStretch();mediaSettings=lent->first;
    connect(lent,&MediaPage::lendingChanged,this,[this]{resetPermissions();if (served || servedTeam) settingsTimer->start();});
    names->addStretch();topics->button(0)->setChecked(true);
    int widest=0;
    for (auto *b:topics->buttons()) widest=qMax(widest,qMax(b->minimumWidth(),b->sizeHint().width()));
    for (auto *b:topics->buttons()) b->setFixedWidth(widest);
    connect(topicMenu,&QComboBox::activated,this,[this](int id){topics->button(id)->setChecked(true);topicPages->setCurrentIndex(id);});

    // General
    auto *look=new Segments(tr("Appearance"),{tr("System"),tr("Light"),tr("Dark")});look->setObjectName("segments");ui::fix(look,230,40);
    look->setCurrent(ui::followsSystem()?0:ui::darkMode()?2:1);
    connect(look->group,&QButtonGroup::idClicked,this,[this](int id){
        if (id) return setTheme(id==2);
        ui::followSystem();themeChanged();
    });
    appearance=look;
    general->addWidget(option(tr("Appearance"),tr("Light, dark, or the same as your system."),look));
    general->addWidget(line());
    auto *language=new ui::Combo;language->setObjectName("language");language->setAccessibleName(tr("Language"));wide(language);
    language->addItem(tr("Same as the system"),QString());
    for (const auto &choice:Language::all()) language->addItem(choice.name,choice.code);
    language->setCurrentIndex(qMax(0,language->findData(Language::chosen())));
    ui::fix(language,204,0); // Once it knows its words, "Same as the system" is the longest.
    general->addWidget(option(tr("Language"),tr("%1 opens again in the language you choose.").arg(product),language));
    connect(language,&QComboBox::activated,this,[this,language]{
        const auto code=language->currentData().toString();
        if (code==Language::chosen()) return;
        Language::choose(code);
        // Nothing that runs ends for this. See main.cpp for the way back.
        if (link || busy() || !sessions.isEmpty() || !SshWindow::windows().isEmpty())
            return showNotice(tr("The language changes the next time you open %1.").arg(product));
        QCoreApplication::exit(Language::changed);
    });
    general->addWidget(line());
    auto *login=toggle(Startup::enabled());login->setObjectName("openAtSignIn");
    general->addWidget(option(tr("Open when I sign in"),tr("%1 waits in the background, so your computers can connect after a restart.").arg(product),login));
    connect(login,&QCheckBox::clicked,this,[this,login](bool on){
        Startup::setWanted(on);
        const bool done=Startup::setEnabled(on);
        const QSignalBlocker block(login);login->setChecked(Startup::enabled());
        if (!done || login->isChecked()!=on) showNotice(on && Startup::turnedOffInSystem()?
            tr("Your system's own startup settings turned %1 off. Turn it on there first.").arg(product):tr("Could not change this. Check your system's startup settings."));
    });
    general->addWidget(line());
    auto *again=toggle(reopens());again->setObjectName("reopenSessions");
    general->addWidget(option(tr("Open the last sessions again"),tr("Sessions that were open come back when %1 starts, with their windows and virtual screens.").arg(product),again));
    connect(again,&QCheckBox::clicked,this,&Home::setReopens);
    general->addWidget(line());
    destination=new ui::Combo;destination->setObjectName("destination");destination->setAccessibleName(tr("Open windows on"));
    destination->setIconSize({19,19});wide(destination);
    general->addWidget(option(tr("Open windows on"),tr("The screen where other computers appear."),destination));
    connect(destination,&QComboBox::currentIndexChanged,this,[this](int index){
        chosenScreen=QApplication::screens().value(index-1);
        destination->setToolTip(destination->currentText());
        // By name, so that it is found again after a restart or a reconnect.
        if (chosenScreen) QSettings().setValue("openSessionsOn",chosenScreen->name());
        else QSettings().remove("openSessionsOn");
    });
    general->addWidget(line());
    auto *together=toggle(TabWindow::wanted());together->setObjectName("openAsTabs");
    general->addWidget(option(tr("Open computers as tabs of one window"),tr("Each screen of another computer gets a tab instead of a window. Any of them can have a window of its own later."),together));
    connect(together,&QCheckBox::clicked,this,[](bool on){TabWindow::setWanted(on);});
#ifdef Q_OS_WIN
    // The MSIX package declares flux:// itself. A portable copy registers it
    // for this user only when asked, and removes only its own entry.
    UINT32 packageName=0;
    if (GetCurrentPackageFullName(&packageName,nullptr)==APPMODEL_ERROR_NO_PACKAGE) {
        const auto program=QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        const auto command=QString("\"%1\" \"%2\"").arg(program,"%1");
        auto *links=toggle(QSettings("HKEY_CURRENT_USER\\Software\\Classes",QSettings::NativeFormat)
                           .value("flux/shell/open/command/Default").toString()==command);
        links->setObjectName("linkHandler");
        connect(links,&QCheckBox::toggled,this,[this,links,program,command](bool on){
            QSettings classes("HKEY_CURRENT_USER\\Software\\Classes",QSettings::NativeFormat);
            if (on) {
                classes.setValue("flux/Default","URL:"+product+" invitation");
                classes.setValue("flux/URL Protocol",QString(""));
                classes.setValue("flux/DefaultIcon/Default",QString("\"%1\",0").arg(program));
                classes.setValue("flux/shell/open/command/Default",command);
            } else if (classes.value("flux/shell/open/command/Default").toString()==command) classes.remove("flux");
            classes.sync();
            if (classes.status()==QSettings::NoError) return;
            qCWarning(lcApp).noquote()<<QString("Could not %1 in HKEY_CURRENT_USER\\Software\\Classes: QSettings reports %2.")
                .arg(on?"register this app for flux:// links":"remove its flux:// link handler")
                .arg(classes.status()==QSettings::AccessError?"an access error":"a format error");
            const QSignalBlocker block(links);links->setChecked(!on);
            showNotice(tr("Could not change which app opens invitation links."));
        });
        // The installers of Full and Lite both set up these links. When the one that opened them is gone, the other takes over.
        const auto opens=QSettings("HKEY_CLASSES_ROOT",QSettings::NativeFormat).value("flux/shell/open/command/Default").toString();
        if (Update::Place::find().kind()=="installer" && !links->isChecked() && !QFileInfo::exists(opens.section('"',1,1))) links->setChecked(true);
        general->addWidget(line());
        general->addWidget(option(tr("Open invitation links here"),tr("Links that start with flux:// open in %1, filled in. You still choose Connect.").arg(product),links));
    }
#endif
    // A managed computer's person cannot agree for its owner.
    if (stats->available() && !team->managed()) {
        shareStatistics=stats->option();
        general->addWidget(line());general->addWidget(shareStatistics);
    }
    general->addStretch();
    auto *about=frame("well");auto *signature=horizontal(about,14);signature->setContentsMargins(14,12,12,12);
    auto *emblem=new QLabel;emblem->setPixmap(mark().pixmap(QSize(40,40),3));emblem->setScaledContents(true);ui::fix(emblem,40,40);
    signature->addWidget(emblem);
    auto *nameLines=column(nullptr,0,2);signature->addLayout(nameLines,1);
    nameLines->addWidget(new Elided(qApp->applicationName()+" "+qApp->applicationVersion(),"rowTitle"));
    nameLines->addWidget(new Elided(brand::madeBy(),"subtle"));
    auto *aboutMore=button(tr("About and help"));signature->addWidget(aboutMore);
    connect(aboutMore,&QPushButton::clicked,this,[this]{showHelp();});
    // Closing the window can leave the app waiting for computers that may connect.
    auto *quit=button(tr("Quit"));quit->setAccessibleName(tr("Quit %1").arg(product));signature->addWidget(quit);
    connect(quit,&QPushButton::clicked,qApp,&QCoreApplication::quit);
    general->addWidget(about);

    // Picture
    picture->addWidget(label(tr("What matters most?"),"heading"));
    modes=new QButtonGroup(this);
    const QStringList hints{tr("Games and video"),tr("Design work and small details in motion"),tr("Every color exactly as it is, for fast networks"),tr("Sharp text and everyday use. Recommended")};
    const Icon icons[]={Icon::Motion,Icon::Studio,Icon::Lossless,Icon::Weave};
    auto *cards=column(nullptr,0,8);picture->addLayout(cards);
#ifdef FLUX_LITE
    const int order[]={3,2,0,1}; // What this edition has comes first.
#else
    const int order[]={3,0,1,2};
#endif
    for (int i:order) {
        bool enabled=true;
#ifdef FLUX_LITE
        enabled=i>=2;
#endif
        auto *b=new ModeChoice(i,icons[i],enabled?hints[i]:tr("Available in %1 Full").arg(product),enabled);
        modes->addButton(b,i);cards->addWidget(b);
    }
    const int mode=qBound(0,prefs.value("mode",3).toInt(),3);
    modes->button(modes->button(mode)->isEnabled()?mode:3)->setChecked(true);
    sub=label("","note");picture->addWidget(sub);
    picture->addWidget(line());
    resolutions=new ui::Combo;resolutions->setObjectName("resolution");resolutions->addItem(tr("Native"),0);
    for (int p:{1440,1080,720,2160,540}) resolutions->addItem(QString("%1p").arg(p),p);
    resolutions->setCurrentIndex(qMax(0,resolutions->findData(prefs.value("resolution",0).toInt())));
    resolutions->setAccessibleName(tr("Picture size"));wide(resolutions);
    picture->addWidget(option(tr("Picture size"),tr("A smaller picture uses less data. The screen itself stays the same."),resolutions));
    rates=new ui::Combo;rates->setObjectName("frameLimit");rates->setAccessibleName(tr("Pictures per second"));wide(rates);
    for (int f:{30,60,90,120}) rates->addItem(tr("%1 fps").arg(f),f);
    rates->setCurrentIndex(qBound(0,prefs.value("rate",3).toInt(),3));
    picture->addWidget(option(tr("Pictures per second"),tr("More looks smoother. Less uses less data."),rates));
    streamLimit=frame("input");ui::fix(streamLimit,178,42);auto *r=horizontal(streamLimit,4);r->setContentsMargins(12,0,5,0);
    mbps=new QSpinBox;mbps->setObjectName("embedded");mbps->setRange(5,500);mbps->setSingleStep(5);
    mbps->setButtonSymbols(QAbstractSpinBox::NoButtons);mbps->setSuffix(tr(" Mbps"));
    mbps->setValue(prefs.value("mbps",80).toInt());mbps->installEventFilter(this);r->addWidget(mbps,1);
    uncapped=label(tr("No limit"),"subtle");r->addWidget(uncapped,1);
    stepDown=action("",Icon::Minus,"step",Tone::Muted);stepUp=action("",Icon::Plus,"step",Tone::Muted);
    stepDown->setAccessibleName(tr("Decrease speed limit"));stepUp->setAccessibleName(tr("Increase speed limit"));
    for (auto *b:{stepDown,stepUp}) {ui::fix(b,30,30);b->setAutoRepeat(true);r->addWidget(b);}
    connect(stepDown,&QPushButton::clicked,mbps,&QSpinBox::stepDown);
    connect(stepUp,&QPushButton::clicked,mbps,&QSpinBox::stepUp);
    picture->addWidget(option(tr("Speed limit for each screen"),tr("The most a picture may use. It adapts below that by itself."),streamLimit));
    picture->addWidget(line());
    auto *choose=toggle(viewersChoose());choose->setObjectName("viewersChoose");
    picture->addWidget(option(tr("Viewers may choose the picture"),tr("What matters most, the size and the speed, but never more than what is set here."),choose));
    connect(choose,&QCheckBox::clicked,this,[this](bool on){
        QSettings().setValue("viewersChoosePicture",on);
        // Whoever is connected notices at once.
        if (link && hosting) QMetaObject::invokeMethod(link,[l=link,on]{l->allowPictureChoice(on);});
        if (served || servedTeam) settingsTimer->start();
    });
    picture->addStretch();

    // Connection. Relays from a settings profile are not the computer's own, so the choice stays open.
    const bool custom=qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL") && !Managed::profileRelays();
    const bool locked=Link::directOnly() || (!custom && qgetenv("FLUXDESK_PUBLIC_RELAYS")=="0");
    internetAccess=toggle(true);internetAccess->setObjectName("publicRelays");
    updateInternetAccess();
    connect(internetAccess,&QCheckBox::toggled,this,[this](bool enabled){
        QSettings().setValue("publicRelays",enabled);
        refreshNetworks(true);
        if (served) Unattended::apply(streamSettings());
        stopListeners();listenForSaved();checkPresence();
        refreshDevices();
        describeWays();
    });
    network->addWidget(option(tr("Connect over the internet"),tr("Works from any network. Turn it off to connect only on the same network."),internetAccess));
    auto *networkNote=label("","note");network->addWidget(networkNote);
    auto explainAccess=[this,networkNote,locked,custom] {
        networkNote->setText(locked || custom ? internetAccess->toolTip() : internetAccess->isChecked() ?
            tr("Everything is end-to-end encrypted. A relay helps computers find each other and can see IP addresses, timing and data use.") :
            tr("Both computers must be on the same network. %1 won’t use a relay.").arg(product));
    };
    connect(internetAccess,&QCheckBox::toggled,this,explainAccess);
    explainAccess();
    network->addWidget(line());
    relaysButton=button({});relaysButton->setObjectName("relays");relaysButton->setAccessibleName(tr("Relays"));
    network->addWidget(option(tr("Relays"),tr("Where computers find each other over the internet: your own, or public ones for trying things out."),relaysButton));
    connect(relaysButton,&QPushButton::clicked,this,&Home::openRelays);
    network->addWidget(line());
    proxyButton=button({});proxyButton->setObjectName("proxy");proxyButton->setAccessibleName(tr("Proxy"));
    network->addWidget(option(tr("Proxy"),tr("For networks that reach the internet only through one."),proxyButton));
    connect(proxyButton,&QPushButton::clicked,this,&Home::openProxy);
    describeWays();
    network->addWidget(line());
    auto *test=action(tr("Check now"),Icon::Wifi,"");test->setObjectName("checkConnection");
    network->addWidget(option(tr("Is my connection ready?"),tr("Finds out whether other computers can reach this one, and what is in the way if not."),test));
    connect(test,&QPushButton::clicked,this,&Home::checkConnection);
    network->addWidget(line());
    auto *comeBack=new ui::Combo;comeBack->setObjectName("resumeVisits");wide(comeBack);
    for (const auto &[text,seconds]:QList<std::pair<QString,int>>{{tr("Off"),0},{tr("Within 1 minute"),60},{tr("Within 2 minutes"),120},{tr("Within 5 minutes"),300}})
        comeBack->addItem(text,seconds);
    comeBack->setCurrentIndex(qMax(0,comeBack->findData(prefs.value("resumeSeconds",120).toInt())));
    network->addWidget(option(tr("After a lost connection"),tr("Someone you let in can come back without a new code. Never after you end the session."),comeBack));
    connect(comeBack,&QComboBox::currentIndexChanged,this,[comeBack]{QSettings().setValue("resumeSeconds",comeBack->currentData().toInt());});
    auto *tailscale=toggle(showsTailscale());tailscale->setObjectName("tailscaleComputers");
    network->addWidget(option(tr("My computers on Tailscale"),tr("Shows them on Home when Tailscale is installed here."),tailscale));
    connect(tailscale,&QCheckBox::clicked,this,[this](bool on){QSettings().setValue("tailscaleComputers",on);lookOnTailscale();});
    auto *nearby=toggle(showsNetwork());nearby->setObjectName("networkComputers");
    network->addWidget(option(tr("Computers on this network"),tr("Looks for those that let others find them, and shows them on Home."),nearby));
    connect(nearby,&QCheckBox::clicked,this,&Home::showNetwork);
    network->addStretch();

    // Access
    auto *anytime=label(tr("Computers that can connect anytime"),"heading");anytime->setWordWrap(true);access->addWidget(anytime);
    accessList=new QWidget;accessRows=column(accessList,0,8);access->addWidget(accessList);
    // Its menu has the permissions of each computer. The rows above open the parts.
    allowedDevices=button(tr("Allowed devices"));allowedDevices->setAccessibleName(tr("Allowed devices"));
    allowedDevices->setObjectName("allowedDevices");allowedDevices->setMenu(new QMenu(allowedDevices));
    allowedDevices->hide();access->addWidget(allowedDevices);
    access->addWidget(line());
    entrance=button(tr("Set up…"));entrance->setObjectName("entrance");entrance->setAccessibleName(tr("Connect by address"));
    access->addWidget(option(tr("Connect by address"),tr("With a permanent password, or from your computers on Tailscale. For when nobody is here."),entrance));
    connect(entrance,&QPushButton::clicked,this,&Home::openEntrance);
    if (!Managed::personalAccess()) {entrance->setEnabled(false);entrance->setToolTip(tr("Set by your workspace."));}
    access->addWidget(line());
    auto *found=toggle(findable());found->setObjectName("findable");
    access->addWidget(option(tr("Others on this network can find this computer"),tr("It appears on their Home page with its name. Whoever chooses it asks you first, and you compare a number."),found));
    connect(found,&QCheckBox::clicked,this,[this](bool on){QSettings().setValue("findable",on);receive();});
    if (!Managed::personalAccess()) {found->setEnabled(false);found->setToolTip(tr("Set by your workspace."));}
    access->addWidget(line());
    addressRules=button("");addressRules->setObjectName("addresses");addressRules->setAccessibleName(tr("Addresses that may connect"));
    access->addWidget(option(tr("Addresses that may connect"),tr("Also needed on top of a code, a password or saved access. For example only your own network."),addressRules));
    connect(addressRules,&QPushButton::clicked,this,&Home::openAddresses);describeAddresses();
    access->addWidget(line());
    if (ShellDoor::permitted()) {
        auto *ssh=toggle(ShellDoor::wanted());ssh->setObjectName("sshThrough");
        access->addWidget(option(tr("SSH for these computers"),tr("Those that may use the mouse and keyboard can also reach the SSH server here. It still asks for an account."),ssh));
        connect(ssh,&QCheckBox::clicked,this,[this](bool on){ShellDoor::setWanted(on);refreshDevices();});
        access->addWidget(line());
    }
    auto *awake=toggle(Awake::wanted());awake->setObjectName("keepAwake");
    access->addWidget(option(tr("Keep this computer awake for them"),tr("It cannot be reached while it sleeps. Only while it is plugged in. The screen may still turn off."),awake));
    connect(awake,&QCheckBox::clicked,this,[this](bool on){Awake::setWanted(on);keepAwake();if (served || servedTeam) settingsTimer->start();});
    access->addWidget(line());
    startup=button(tr("Set up…"));startup->setObjectName("startup");
    startup->setAccessibleName(tr("Startup and sign-in"));
    access->addWidget(option(tr("Startup and sign-in"),tr("Let them in after a restart, also before anyone signs in."),startup));
    connect(startup,&QPushButton::clicked,this,[this,login]{
        openStartup();
        const QSignalBlocker block(login);login->setChecked(Startup::enabled());
    });
    access->addWidget(line());
    auto *agentSettings=button(tr("Set up…"));agentSettings->setObjectName("agentSettings");
    agentSettings->setAccessibleName(tr("AI agents"));
    access->addWidget(option(tr("AI agents"),tr("Let assistants such as Claude Code or Codex operate %1 through MCP.").arg(product),agentSettings));
    connect(agentSettings,&QPushButton::clicked,this,&Home::openAgents);
    access->addStretch();

    // Accessibility
    const QList<int> sizes{100,115,130,150};
    auto *text=new Segments(tr("Text size"),{tr("Normal"),tr("Large"),tr("Larger"),tr("Largest")});ui::fix(text,300,40);
    int closest=0;
    for (int i=0;i<sizes.size();++i) if (qAbs(sizes[i]-ui::textSize())<qAbs(sizes[closest]-ui::textSize())) closest=i;
    text->setCurrent(closest);textSizes=text;
    connect(text->group,&QButtonGroup::idClicked,this,[this,sizes](int id){
        ui::setTextSize(sizes.value(id,100));themeChanged();
    });
    comfort->addWidget(label(tr("Text size"),"field"));comfort->addWidget(text,0,Qt::AlignLeft);
    comfort->addWidget(label(tr("Makes text and buttons larger everywhere in %1.").arg(product),"note"));
    comfort->addWidget(line());
    auto *contrast=toggle(ui::highContrast());contrast->setObjectName("highContrast");
    comfort->addWidget(option(tr("Stronger contrast"),tr("Darker text and clear edges around everything."),contrast));
    connect(contrast,&QCheckBox::toggled,this,[this](bool on){ui::setHighContrast(on);themeChanged();});
    comfort->addWidget(line());
    auto *keys=button(tr("Show shortcuts"));
    comfort->addWidget(option(tr("Keyboard"),tr("Tab moves, Space chooses and Escape closes. Every action works without a mouse."),keys));
    connect(keys,&QPushButton::clicked,this,[this]{showHelp();});
    comfort->addWidget(line());
    comfort->addWidget(label(
#ifdef Q_OS_MACOS
        tr("VoiceOver reads every button, field and message here.")
#elif defined(Q_OS_WIN)
        tr("Narrator, NVDA and other screen readers read every button, field and message here.")
#else
        tr("Orca reads every button, field and message here.")
#endif
        ,"note"));
    comfort->addStretch();

    connect(reset,&QPushButton::clicked,this,[this]{
        if (internetAccess->isEnabled() && !internetAccess->isChecked()) internetAccess->setChecked(true);
        else refreshNetworks(true);
        if (internetAccess->isEnabled()) QSettings().remove("publicRelays");
        destination->setCurrentIndex(0);
        QSettings().remove("keyboardProfile");
        for (auto *session:sessions) for (auto *window:session->windows()) window->setKeyboard(0);
        modes->button(3)->setChecked(true);resolutions->setCurrentIndex(0);rates->setCurrentIndex(3);mbps->setValue(80);describe();
        showNotice(tr("The picture and connection settings are back to their defaults."),true);
    });
    connect(modes,&QButtonGroup::idClicked,this,&Home::describe);
    for (auto *combo:{rates,resolutions}) connect(combo,&QComboBox::currentIndexChanged,this,&Home::describe);
    connect(mbps,&QSpinBox::valueChanged,this,&Home::describe);describe();
    return page;
}
void Home::describe() {
    const int id=modes->checkedId();
    sub->setText(QStringList{
        tr("For smooth video and games. Without a graphics card that makes video, the processor does, or it switches to Balanced."),
        tr("Keeps small details clear during movement. Switches to Balanced on unsupported computers."),
        tr("Keeps colors exact. Moving pictures can use a lot of data."),
        tr("Keeps text sharp and saves data by sending only the parts of the screen that change.")
    }[id]);
    mbps->setVisible(id!=2);stepUp->setVisible(id!=2);stepDown->setVisible(id!=2);uncapped->setVisible(id==2);
    mbps->setAccessibleName(tr("Speed limit for each screen"));
    stepDown->setEnabled(mbps->value()>5);stepUp->setEnabled(mbps->value()<500);
    QSettings prefs;prefs.setValue("mode",id);prefs.setValue("rate",rates->currentIndex());
    prefs.setValue("mbps",mbps->value());prefs.setValue("resolution",resolutions->currentData().toInt());
    if (served || servedTeam) settingsTimer->start();
}
// Opens the topic that has this control, and puts the keyboard there.
void Home::showSetting(QWidget *control) {
    showPage(2);
    if (pages->currentIndex()!=2) return;
    for (int i=0;i<topicPages->count();++i) if (auto *area=qobject_cast<QScrollArea *>(topicPages->widget(i));area && area->isAncestorOf(control)) {
        topics->button(i)->setChecked(true);topicPages->setCurrentIndex(i);topicMenu->setCurrentIndex(i);
        QTimer::singleShot(0,area,[area,control=QPointer(control)]{if (control) area->ensureWidgetVisible(control,20,60);});
    }
    control->setFocus(Qt::ShortcutFocusReason);
}
// Who can come in without asking, with the menus that refreshDevices() made.
void Home::fillAccess() {
    while (auto *item=accessRows->takeAt(0)) {delete item->widget();delete item;}
    const auto allowed=Saved::devices(true);
    if (Managed::denied("savedAccess") || allowed.isEmpty()) {
        auto *empty=label(Managed::denied("savedAccess")?tr("Your workspace turned this off."):
            tr("None yet. Every connection asks first. To let one of your own computers in anytime, choose Always let this computer in when it connects."),"note");
        accessRows->addWidget(empty);
        return;
    }
    const auto entries=allowedDevices->menu()->actions();
    for (int i=0;i<allowed.size();++i) {
        const auto &device=allowed[i];
        auto *card=frame("well");auto *r=horizontal(card,12);r->setContentsMargins(12,9,9,9);
        r->addWidget(tile(Icon::Monitor,34,18));
        auto *words=column(nullptr,0,2);r->addLayout(words,1);
        words->addWidget(new Elided(Saved::nameOf(device),"rowTitle"));
        QStringList can{device.control?tr("Can use this computer"):tr("Can only watch")};
        if (device.files) can.append(tr("copy files"));
        if (device.control && !device.clipboard) can.append(tr("no clipboard"));
        if (device.byItself) can.append(tr("came in by address"));
        can.append(device.local?tr("same network"):tr("any network"));
        words->addWidget(new Elided(can.join(" · "),"subtle"));
        auto *change=button(tr("Change"),"link");change->setAccessibleName(tr("Change access for %1").arg(Saved::nameOf(device)));
        change->setObjectName("changeAccess");
        if (i<entries.size() && entries[i]->menu()) change->setMenu(entries[i]->menu());
        r->addWidget(change);accessRows->addWidget(card);
    }
}
}
