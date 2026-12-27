#include "connect.h"
#include "code.h"
#include "language.h"
#include "brandinfo.h"
#include "collaboration.h"
#include "computers.h"
#include "connectpages.h"
#include "design.h"
#include "deviceid.h"
#include "link.h"
#include "log.h"
#include "phone.h"
#include "phonewidgets.h"
#include "presence.h"
#include "sessionmenu.h"
#include "sheet.h"
#include "settings.h"
#include "teams.h"
#include "teamvisit.h"
#include "viewer.h"
#include "viewingsession.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSslSocket>
#include <QStackedWidget>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace flux {
RelayAccess Connect::relays() {
    if (!QSettings().value("publicRelays",true).toBool()) return RelayAccess::Disabled;
    return qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL")?RelayAccess::Configured:RelayAccess::Automatic;
}
namespace {
constexpr int retryMs=1500;
constexpr qint64 savedWait=15*60*1000000ll;
}
Connect::Connect(Stats::Service statistics) {
    setObjectName("root");
    setWindowTitle(QString::fromUtf8(brand::name));
    auto *outer=new QVBoxLayout(this);outer->setContentsMargins(0,0,0,0);outer->setSpacing(0);
    pages=new QStackedWidget;outer->addWidget(pages,1);
    nav=new NavBar;outer->addWidget(nav);
    nav->add(PhoneIcon::Computers,ui::Icon::Monitor,tr("Computers"),"navComputers");
    nav->add(PhoneIcon::Teams,ui::Icon::Users,tr("Teams"),"openTeams");
    nav->add(PhoneIcon::Settings,ui::Icon::Settings,tr("Settings"),"navSettings");
    connect(nav,&NavBar::chosen,this,[this](int page){turn(Page(page));});

    auto *body=new QWidget;home=body;
    pages->addWidget(phonePage(body,980));
    auto *page=new QVBoxLayout(body);page->setContentsMargins(20,12,20,24);page->setSpacing(0);
    auto *top=new QHBoxLayout;page->addLayout(top);
    logo=new QLabel;logo->setAccessibleName(QString::fromUtf8(brand::name));logo->setMinimumHeight(44);top->addWidget(logo,1);
    add=roundButton([](const ui::Colors &c){return ui::symbol(ui::Icon::Plus,22,c.ink);},tr("Connect to another computer"),"addComputer");top->addWidget(add);
    page->addSpacing(12);
    split=new QBoxLayout(QBoxLayout::TopToBottom);split->setSpacing(0);page->addLayout(split);
    page->addStretch(1);page->addSpacing(20);page->addWidget(phoneMaker());
    connect(add,&QPushButton::clicked,this,[this]{turn(Page::Join);});

    teams=new Teams;pages->addWidget(phonePage(teams));
    auto *stats=new Stats(this,std::move(statistics));
    auto *settings=new Settings(stats);pages->addWidget(phonePage(settings));
    about=new About;pages->addWidget(about);
    joining=new JoinPage;pages->addWidget(phonePage(joining));
    progress=new ProgressPage;pages->addWidget(phonePage(progress,480));
    connect(settings,&Settings::aboutRequested,this,[this]{turn(Page::About);});
    connect(settings,&Settings::languageRequested,this,&Connect::askLanguage);
    connect(settings,&Settings::relaysChanged,this,[this]{presence->cancel();});
    connect(settings,&Settings::picturesChanged,this,&Connect::showComputers);
    connect(about,&About::closed,this,[this]{turn(Page::Settings);});
    connect(joining,&JoinPage::closed,this,[this]{turn(Page::Computers);});
    connect(joining,&JoinPage::join,this,&Connect::join);
    connect(progress,&ProgressPage::cancelled,this,&Connect::stop);
    connect(progress,&ProgressPage::closed,this,[this]{turn(Page::Computers);});
    connect(progress,&ProgressPage::again,this,[this]{if (const auto next=std::exchange(retry,{})) next();});
    connect(teams,&Teams::join,this,[this](const QString &invitation,const QString &name,int computer,bool control){
        if (link || comeback || search || knock) return;
        visiting=name;progress->aim({});
        begin(invitation,false);
        teamComputer=link?computer:0;teamControl=control;
        if (link) status(tr("Connecting to %1").arg(name),tr("Finding the best way to connect…"));
    });
    // Personal access and a team's rules do not mix, as on a desktop.
    connect(teams->team(),&Team::changed,this,&Connect::showComputers);

    presence=new Presence(this);
    connect(presence,&Presence::changed,this,&Connect::showPresence);
    presenceTimer.setInterval(20000);
    connect(&presenceTimer,&QTimer::timeout,this,&Connect::checkPresence);
    portrait.setSingleShot(true);portrait.setInterval(4000);
    connect(&portrait,&QTimer::timeout,this,&Connect::takePicture);
    connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState now){
        if (now==Qt::ApplicationActive) away(false);
        else if (now==Qt::ApplicationSuspended || now==Qt::ApplicationHidden) away(true);
    });
    qApp->installEventFilter(this);
    LastSeen::tidy(Saved::devices(false));
    dress();showComputers();
    QDesktopServices::setUrlHandler("flux",this,"open");
    stats->start(this,[]{return true;},[this]{
        return Page(pages->currentIndex())==Page::Computers && !link && !search && !knock && !session && !comeback && !Sheet::shown(this);
    });
}
void Connect::turn(Page page) {
    const int index=int(page),before=pages->currentIndex();
    for (auto *sheet:findChildren<Sheet *>()) sheet->close(); // It was about the page before.
    pages->setCurrentIndex(index);
    nav->setVisible(index<3);nav->select(index);
    if (index!=before) slideIn(pages->currentWidget(),index<3 && before>=3?-28:index>=3?28:0);
    if (page==Page::Teams) teams->refresh();
    if (page==Page::Computers) checkPresence();
}
Connect::~Connect() {
    QDesktopServices::unsetUrlHandler("flux");
    qApp->removeEventFilter(this);
    if (comeback) comeback->given->store(1);
    presence->cancel();delete std::exchange(search,nullptr);
    delete std::exchange(session,nullptr);
    if (!link) return;
    // Its thread belongs to this window, so it has to end first.
    auto *io=link->thread();
    link->disconnect(this);
    QMetaObject::invokeMethod(link,[l=link]{l->stop();l->deleteLater();});
    // A thread that is destroyed while it runs ends the whole program.
    if (!io->wait(5000)) io->setParent(nullptr);
}
void Connect::open(const QUrl &url) {
    // One session at a time. The link stays in the field for later.
    joining->setText(url.toString(QUrl::FullyEncoded));
    if (session && session->begun) return;
    present();
    if (!link && !comeback && !search && !knock) join(joining->text());
}
void Connect::status(const QString &title,const QString &text,const QString &digits) {
    if (Page(pages->currentIndex())!=Page::Progress) turn(Page::Progress);
    progress->tell(title,text,digits,comeback?tr("Stop trying"):tr("Cancel"));
}
void Connect::fail(const QString &title,const QString &text,const QString &again,std::function<void()> next) {
    if (Page(pages->currentIndex())!=Page::Progress) turn(Page::Progress);
    retry=std::move(next);
    progress->fail(title,text,again);
}
void Connect::refuse(const QString &title,const QString &text) {
    if (Page(pages->currentIndex())!=Page::Join) turn(Page::Join);
    joining->explain(title,text);
}
void Connect::present() {
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    showMaximized();
#else
    show();
#endif
    raise();activateWindow();
    // Leaving full screen gives the bars of the system their own colors back.
    Phone::bars(ui::darkMode(),ui::colors().canvas);
    QTimer::singleShot(500,this,[this]{if (isVisible()) Phone::bars(ui::darkMode(),ui::colors().canvas);});
}
void Connect::busy(bool on) {
    joining->setEnabled(!on);home->setEnabled(!on);nav->setEnabled(!on);
}

void Connect::showComputers() {
    front=nullptr;
    while (auto *item=split->takeAt(0)) {
        if (auto *w=item->widget()) {w->hide();w->deleteLater();}
        delete item;
    }
    const bool team=teams->team()->signedIn();
    const auto devices=Saved::devices(false);
    add->setVisible(!team && !devices.isEmpty());
    if (team) {
        auto *group=new Group;split->addWidget(group);
        auto *row=new Row(tr("You are signed in to a team"),tr("Its computers are under Teams. The ones saved on this device come back when you sign out."));
        row->setSymbol(ui::Icon::Users);row->setOpens(true);group->add(row);
        connect(row,&QPushButton::clicked,this,[this]{turn(Page::Teams);});
        return;
    }
    if (devices.isEmpty()) {
        auto *welcome=new Welcome;welcome->setMaximumWidth(460);split->addWidget(welcome);
        connect(welcome,&Welcome::started,this,[this]{turn(Page::Join);});
        connect(welcome,&Welcome::downloadRequested,this,[]{QDesktopServices::openUrl(QUrl("https://fluxdeskk.github.io/"));});
        arrange();
        return;
    }
    const auto card=[this](const Saved::Device &device,bool large){
        auto *c=new ComputerCard(device,large);
        if (device.key.isEmpty() && !Places::typed(device.place)) connect(c,&QPushButton::clicked,this,[this,device]{
            refuse(tr("%1 needs a new invitation").arg(device.name),tr("The person there can then allow this device for good."));
        });
        else connect(c,&QPushButton::clicked,this,[this,device]{reach(device);});
        connect(c,&ComputerCard::moreRequested,this,[this,device]{offer(device);});
        return c;
    };
    // They are in the order of their last use. The first one is what most
    // people open the app for.
    auto rest=devices;
    if (!devices[0].key.isEmpty() || !devices[0].place.isEmpty()) {front=card(rest.takeFirst(),true);split->addWidget(front,1,Qt::AlignTop);}
    if (!rest.isEmpty()) {
        auto *others=new QWidget;split->addWidget(others,1,Qt::AlignTop);
        auto *v=new QVBoxLayout(others);v->setContentsMargins(0,0,0,0);v->setSpacing(10);
        if (rest.size()<devices.size()) {others->setProperty("after",true);v->addWidget(phoneText("field",rest.size()==1?tr("Another computer"):tr("Other computers")));}
        auto *group=new Group;v->addWidget(group);
        for (const auto &device:std::as_const(rest)) group->add(card(device,false));
    }
    arrange();showPresence();checkPresence();
}
// Beside each other where there is room, such as on a phone held sideways.
void Connect::arrange() {
    const bool rail=width()>height() && height()<560,wide=width()-(rail?84:0)>=640;
    nav->setRail(rail);
    static_cast<QBoxLayout *>(layout())->setDirection(rail?QBoxLayout::RightToLeft:QBoxLayout::TopToBottom);
    split->setDirection(wide?QBoxLayout::LeftToRight:QBoxLayout::TopToBottom);
    split->setSpacing(wide?28:18);
    // Held sideways, the large one must not be higher than the window.
    if (front) front->setMaximumWidth(wide?qMax(300,(height()-(rail?0:61)-160)*16/10):QWIDGETSIZE_MAX);
}
void Connect::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    arrange();
}
// Pictures keep the colors they were drawn with.
void Connect::dress() {
    logo->setPixmap(ui::logo(26));
    Phone::bars(ui::darkMode(),ui::colors().canvas);
}
void Connect::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type()==QEvent::PaletteChange && logo) QTimer::singleShot(0,this,[this]{dress();showComputers();});
}
void Connect::offer(const Saved::Device &device) {
    const auto seen=LastSeen::of(device.key);
    QStringList known;
    for (const auto &word:{seen.system,seen.used.isValid()?tr("Last used: %1").arg(LastSeen::when(seen.used).toLower()):QString()}) if (!word.isEmpty()) known.append(word);
    auto *sheet=new Sheet(this,device.name,known.join(QString::fromUtf8("  ·  ")));
    if (!device.key.isEmpty() || Places::typed(device.place)) connect(sheet->add(ui::Icon::Connect,tr("Connect"),"connectSaved"),&QPushButton::clicked,this,[this,device]{reach(device);});
    auto *gone=sheet->add(ui::Icon::Close,tr("Forget this computer"),"forgetSaved");gone->setDanger(true);
    connect(gone,&QPushButton::clicked,this,[this,device]{forget(device);});
    sheet->open();
}
void Connect::askLanguage() {
    auto *sheet=new Sheet(this,tr("Language"));
    auto *list=new QWidget;auto *v=new QVBoxLayout(list);v->setContentsMargins(0,0,0,0);v->setSpacing(0);
    const auto now=Language::chosen();
    const auto offer=[&](const QString &name,const QString &code){
        auto *row=new Row(name);row->setObjectName("language");row->setMark(code==now);v->addWidget(row);
        connect(row,&QPushButton::clicked,sheet,&Sheet::close);
        // The windows are made again in the new language, see main.cpp.
        if (code!=now) connect(row,&QPushButton::clicked,this,[code]{Language::choose(code);QCoreApplication::exit(Language::changed);});
    };
    offer(tr("Same as this device"),{});
    for (const auto &language:Language::all()) offer(language.name,language.code);
    auto *area=phonePage(list);area->setFixedHeight(qMax(200,height()*3/5));sheet->add(area);
    sheet->open();
}
void Connect::forget(const Saved::Device &device) {
    auto *sheet=new Sheet(this,tr("Forget %1?").arg(device.name),device.place.isEmpty()?tr("You need a new invitation to connect to it again."):tr("To connect again, type its address."));
    auto *row=new QWidget;auto *h=new QVBoxLayout(row);h->setContentsMargins(16,10,16,4);h->setSpacing(10);
    auto *yes=phoneButton(tr("Forget"),Weight::Danger,"forgetYes"),*no=phoneButton(tr("Keep"),Weight::Soft,"forgetNo");
    h->addWidget(yes);h->addWidget(no);sheet->add(row);
    connect(no,&QPushButton::clicked,sheet,&Sheet::close);
    connect(yes,&QPushButton::clicked,sheet,&Sheet::close);
    connect(yes,&QPushButton::clicked,this,[this,device]{
        if (Saved::remove(device,false)) LastSeen::forget(device.key);
        else toast(this,tr("Could not forget it. Check the free space of this device."));
        showComputers();
    });
    sheet->open();
}
void Connect::showPresence() {
    for (auto *card:home->findChildren<ComputerCard *>()) card->setState(presence->state(card->device));
}
void Connect::checkPresence() {
    // Each check asks as this device, so none may run during a connection.
    const bool look=!link && !comeback && !search && !knock && isVisible() && !teams->team()->signedIn() &&
                    qApp->applicationState()!=Qt::ApplicationSuspended;
    QList<Saved::Device> devices;
    if (look) for (const auto &d:Saved::devices(false)) if (!d.key.isEmpty() || !d.place.isEmpty()) devices.append(d);
    if (devices.isEmpty()) return presenceTimer.stop();
    presence->check(devices,relays());
    showPresence();presenceTimer.start();
}
void Connect::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    checkPresence();
}

void Connect::setup(bool internet,const QByteArray &computer) {
    presence->cancel();presenceTimer.stop();
    online=internet;
    link=new Link;
    busy(true);
    // Each connection has its own network thread, as on a desktop.
    auto *io=new QThread(this);io->setObjectName("Session transport");
    link->moveToThread(io);
    connect(link,&QObject::destroyed,io,&QThread::quit,Qt::DirectConnection);
    connect(io,&QThread::finished,io,&QObject::deleteLater);
    io->start(QThread::HighestPriority);
    session=new ViewingSession(link,online?tr("Automatic"):tr("Local network"),this);
    session->computer=computer;
    // Whether giving up on a silent connection leads back to it, see expectReturn().
    session->returns=[s=session,this](bool resumes){
        if (teams->team()->signedIn()) return teamComputer!=0;
        const auto all=Saved::devices(false);
        return resumes || std::any_of(all.begin(),all.end(),[s](const Saved::Device &d){return !d.key.isEmpty() && d.key==s->computer;});
    };
    auto digits=std::make_shared<QString>();
    connect(link,&Link::verification,this,[digits](const QString &text){*digits=text;});
    connect(link,&Link::waiting,this,[this,digits]{
        if (comeback) return;
        if (session && !session->computer.isEmpty()) return status(progress->title(),tr("Waiting for the other computer."));
        if (online) status(tr("Do the digits match?"),tr("Read them to the person there. They allow the connection if they see the same."),*digits);
        else status(tr("Waiting for approval"),tr("The person there has one minute to approve this connection."));
    });
    // The person there allowed this device for good.
    connect(link,&Link::hostSaved,this,[this](const QByteArray &info){
        if (teams->team()->signedIn()) return;
        const auto device=Saved::fromHost(info);
        if (!Saved::save(device,false)) {qCWarning(lcSession)<<"Could not save this computer.";return;}
        // Saving can push out an older one.
        LastSeen::tidy(Saved::devices(false));
        if (session) {
            session->computer=device.key;
            if (session->begun) remember();
        }
        showComputers();
    });
    connect(link,&Link::started,this,[this](const Config &cfg,bool){
        system=cfg.keyboardHost;
        session->start(cfg,1);
        if (comeback) {session->hasty=comeback->hasty;session->privacyWanted=comeback->privacy;comeback.reset();}
        // The newest one comes first. Only now is it certain that it works.
        for (const auto &d:Saved::devices(false)) if (!d.key.isEmpty() && d.key==session->computer) {Saved::save(d,false);break;}
        // One display fills a phone. The session menu switches to the others.
        const auto windows=session->windows();
        if (windows.size()>1) Viewer::arrange(windows,windows.first(),Viewer::Focus);
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
        if (!windows.isEmpty()) {windows.first()->showFullScreen();windows.first()->activateWindow();windows.first()->setFocus();}
#endif
        remember();
        hide();
        turn(Page::Computers); // What shows once the session is over.
        Phone::session(true);
    });
    connect(link,&Link::finished,this,&Connect::finish);
    connect(session,&ViewingSession::input,session,&ViewingSession::deliver);
    connect(session,&ViewingSession::keyboardChanged,this,[](int profile){QSettings().setValue("keyboardProfile",profile);});
}
void Connect::join(const QString &input) {
    if (link || comeback || search || knock) return;
    const auto text=input.trimmed();
    if (teams->team()->signedIn())
        return refuse(tr("Sign out of your team first"),tr("Invitations from outside your team need Personal use. Team invitations are under Teams."));
    if (const auto digits=Code::digits(text);!digits.isEmpty()) return joinCode(digits);
    // A link the host signed carries its ID after a #. Only the signature is checked here.
    const auto signedLink=DeviceId::verify(text);
    if (signedLink.link.isEmpty() && text.contains('#'))
        return refuse(tr("Check the invitation"),tr("The host's signature does not match. Ask for a new invitation."));
    const auto plain=signedLink.link.isEmpty()?text:signedLink.link;
    if (const auto place=Places::typed(text);place && signedLink.link.isEmpty() && !Invite::parse(text).valid()) return joinAddress(*place);
    if (!Invite::parse(plain).valid())
        return refuse(tr("Check the invitation"),text.isEmpty()?tr("Type the code that the other computer shows, or paste an invitation."):
                      text.startsWith("flux:")?tr("This link is not complete. Copy all of it."):
                      tr("This is not a code, which has 12 digits, and not the address or name of a computer."));
    begin(plain,true);
}
// The digits lead to the invitation, on this network or over the internet.
void Connect::joinCode(const QString &digits,const QList<QHostAddress> &also) {
    if (!Code::valid(digits))
        return refuse(tr("Check the code"),digits.size()<Code::length?tr("A code has %1 digits. %2 more to go.").arg(Code::length).arg(Code::length-digits.size()):
                      tr("This code has a typo. Compare it with the other screen."));
    presence->cancel();presenceTimer.stop();
    busy(true);visiting.clear();progress->aim({});
    status(tr("Looking for the other computer"),tr("Keep its code on the screen. This takes a few seconds."));
    search=new CodeSearch(this);
    connect(search,&CodeSearch::found,this,[this](const QString &invitation){
        dropSearch();
        const auto checked=DeviceId::verify(invitation);
        const auto plain=checked.link.isEmpty()?invitation:checked.link;
        if ((checked.link.isEmpty() && invitation.contains('#')) || !Invite::parse(plain).valid())
            return fail(tr("This invitation cannot be used"),tr("Update %1 on both devices and try again.").arg(QString::fromUtf8(brand::name)),{},{});
        begin(plain,true);
    });
    connect(search,&CodeSearch::failed,this,[this,digits,also](CodeSearch::Problem problem){
        dropSearch();
        fail(tr("Nobody shows that code"),problem==CodeSearch::Problem::Offline?tr("This device has no internet connection, and nothing on this network shows that code."):
             problem==CodeSearch::Problem::NoWay?tr("Nothing on this network shows that code. To look further, allow a relay in Settings."):
             tr("Check that the code is still on the screen of the other computer, or choose Show code there again."),
             tr("Try again"),[this,digits,also]{joinCode(digits,also);});
    });
    search->start(digits,relays(),also);
}
void Connect::dropSearch() {
    if (!search) return;
    search->cancel();search->deleteLater();search=nullptr;
    busy(false);presenceTimer.start();
}
void Connect::begin(const QString &plain,bool personal) {
    const auto invitation=Invite::parse(plain);
    const bool internet=!invitation.internet.isEmpty();
    // An invitation for one network address needs TLS 1.3 from Qt, which Qt
    // for iOS does not have. Say so before trying.
    if (!internet && !QSslSocket::supportedProtocols().contains(QSsl::TlsV1_3))
        return refuse(tr("Ask for another invitation"),tr("This device cannot open invitations for one network address. "
                      "On the other computer, choose Automatic or Same network only in Share and send a new invitation."));
    joining->setText({});
    if (personal) {visiting.clear();progress->aim({});}
    setup(internet);
    status(tr("Connecting"),internet?tr("Finding the best way to connect…"):tr("Looking for the other computer on this network…"));
    QMetaObject::invokeMethod(link,[l=link,plain,personal,access=internet && !invitation.localOnly()?relays():RelayAccess::Disabled]{
        // Lets the host offer to allow this device for good.
        if (personal) l->offerPairing([](const QByteArray &hostKey,const QByteArray &invitation){
            return Saved::viewerInfo(Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer,true),hostKey),invitation);
        });
        l->joinWithOptions(plain,access);
    });
}
// Someone chose it on the home screen.
void Connect::reach(const Saved::Device &device) {
    // With an address, that computer says itself what it takes to come in again.
    if (const auto place=Places::typed(device.place);place && (device.key.isEmpty() || presence->state(device)==Presence::Removed) && !teams->team()->signedIn())
        return joinAddress(*place,device.name);
    connectTo(device);
}
void Connect::connectTo(const Saved::Device &device) {
    if (link || teams->team()->signedIn() || device.key.size()!=32) return;
    auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
    if (secret.size()!=32) {
        comeback.reset();busy(false);
        return fail(tr("Ask for a new invitation"),tr("This device lost its access to %1. Forget the computer and connect with an invitation.").arg(device.name),
                    tr("New connection"),[this]{turn(Page::Join);});
    }
    progress->aim(LastSeen::of(device.key).picture);visiting=device.name;
    setup(true,device.key);
    if (!comeback) status(tr("Connecting to %1").arg(device.name),tr("Checking saved access…"));
    QMetaObject::invokeMethod(link,[l=link,secret,peers=device.key+device.routes,place=device.place,
                                    access=device.local?RelayAccess::Disabled:relays()]() mutable {
        // A check a moment ago looked the name up. If not, this thread can wait.
        QList<QHostAddress> places;
        if (const auto typed=Places::typed(place)) {
            places=Places::found(typed->host);
            if (places.isEmpty()) places=Places::find(typed->host);
        }
        l->openSaved(0,std::move(secret),peers,access,places);
    });
}
void Connect::stop() {
    dropSearch();dropKnock();
    if (comeback) {comeback->given->store(1);comeback.reset();}
    if (link) return void(QMetaObject::invokeMethod(link,[l=link]{l->stop();}));
    busy(false);showComputers();turn(Page::Computers);
}
void Connect::finish(const QString &message) {
    const bool began=session && session->begun;
    const auto computer=session?session->computer:QByteArray();
    portrait.stop();
    if (began) {
        takePicture();
        comeback=expectReturn();
        if (comeback) qCInfo(lcSession)<<"The connection was lost. Trying to get it back.";
    }
    Phone::session(false);
    // The viewer windows go with the session. The transport ends on its thread.
    delete std::exchange(session,nullptr);
    if (auto *old=std::exchange(link,nullptr)) old->deleteLater();
    if (comeback) {
        busy(true);
        if (comeback->resume.secret.size()) status(tr("Reconnecting"),tr("The connection was lost. The visit continues by itself as soon as the host answers."));
        else status(tr("Reconnecting to %1").arg(comeback->device.name),comeback->announced?
            tr("It is restarting, or someone is signing in or out there. The session opens again by itself."):
            tr("The connection was lost. The session opens again as soon as that computer answers."));
    } else {
        busy(false);showComputers();
        if (message.isEmpty()) turn(Page::Computers);
        else {
            const auto title=began?tr("The connection ended"):visiting.isEmpty()?tr("Could not connect"):tr("Could not connect to %1").arg(visiting);
            std::optional<Saved::Device> known;
            for (const auto &d:Saved::devices(false)) if (!d.key.isEmpty() && d.key==computer) known=d;
            if (known) fail(title,message,tr("Try again"),[this,device=*known]{connectTo(device);});
            else if (teams->team()->signedIn()) fail(title,message);
            else fail(title,message,tr("New invitation"),[this]{turn(Page::Join);});
        }
    }
    present();
    if (began && !comeback && message.isEmpty()) toast(this,tr("Disconnected"));
    // At once after a loss, as a phone changes networks all the time.
    if (comeback) lookForReturn(comeback->team?(began?4000:15000):began?0:retryMs);
}
std::optional<Connect::Comeback> Connect::expectReturn() const {
    const auto parting=link->parting();
    if (session->ending() || (parting!=Link::Parting::Lost && parting!=Link::Parting::Returning)) return {};
    Comeback next;
    if (teams->team()->signedIn()) {
        // The same rules as for a saved computer, but the workspace leads there.
        next.hasty=micros()-session->begun<20000000?session->hasty+1:0;
        if (!teamComputer || next.hasty>4) return {};
        next.team=teamComputer;next.control=teamControl;next.device.name=visiting;
        next.announced=parting==Link::Parting::Returning;next.until=micros()+savedWait;
        return next;
    }
    next.privacy=session->privacyWanted;next.announced=parting==Link::Parting::Returning;
    if (!session->computer.isEmpty())
        for (const auto &device:Saved::devices(false)) if (device.key==session->computer) {next.device=device;break;}
    if (const auto ticket=link->resumption();ticket.valid()) {
        next.resume=ticket;next.until=ticket.until;
        return next;
    }
    // Something is wrong there if it keeps leaving right away.
    next.hasty=micros()-session->begun<20000000?session->hasty+1:0;
    if (next.device.key.isEmpty() || next.hasty>4) return {};
    next.until=micros()+savedWait;
    return next;
}
void Connect::lookForReturn(int wait) {
    if (!comeback || link) return;
    comeback->given->store(1);
    comeback->given=std::make_shared<std::atomic<quint8>>(quint8(0));
    QTimer::singleShot(wait,this,[this,given=comeback->given]{if (comeback && comeback->given==given && !link) tryReturn();});
}
void Connect::tryReturn() {
    // Once the host no longer waits for the visit, only saved access is left.
    if (comeback->resume.secret.size() && micros()>=comeback->until && !comeback->device.key.isEmpty()) {
        comeback->resume={};comeback->until=micros()+savedWait;
    }
    const bool visit=comeback->resume.secret.size();
    if (micros()>=comeback->until || (comeback->team && !teams->team()->signedIn())) {
        const auto device=comeback->device;
        const bool team=comeback->team;
        comeback.reset();busy(false);showComputers();
        if (team) return fail(tr("The connection ended"),teams->team()->signedIn()?tr("Could not reach %1 again. Connect when it is back.").arg(device.name):
                              tr("Sign in to the workspace again to connect."));
        if (visit) return fail(tr("The connection ended"),tr("The host did not answer in time. Ask for a new invitation."),tr("New invitation"),[this]{turn(Page::Join);});
        return fail(tr("The connection ended"),tr("Could not reach %1 again. Connect when it is back.").arg(device.name),tr("Try again"),[this,device]{connectTo(device);});
    }
    if (comeback->team) {
        // The workspace takes six requests a minute, so not all the time.
        const int id=comeback->team;const bool control=comeback->control;
        visitTeamComputer(teams->team(),id,control,{},this,[this,id,control,given=comeback->given](const QString &invitation,const QString &){
            if (!comeback || comeback->given!=given || *given || link) return;
            if (invitation.isEmpty()) return lookForReturn(15000);
            begin(invitation,false);
            teamComputer=link?id:0;teamControl=control;
        });
        return;
    }
    if (visit) {
        // It has no saved access to ask with, so it is tried directly.
        const auto ticket=comeback->resume;
        setup(true,comeback->device.key);
        QMetaObject::invokeMethod(link,[l=link,ticket]{l->resume(ticket);});
        return;
    }
    // Ask whether it would accept, which disturbs nobody there, until it does.
    const auto device=comeback->device;
    auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
    auto *work=new QFutureWatcher<Link::Answer>(this);
    connect(work,&QFutureWatcherBase::finished,this,[this,work,device,given=comeback->given]{
        work->deleteLater();
        if (!comeback || comeback->given!=given || *given || link) return;
        if (work->result()==Link::Answer::Ready) return connectTo(device);
        if (work->result()==Link::Answer::Revoked) {
            comeback.reset();busy(false);checkPresence();
            return fail(tr("The connection ended"),tr("%1 no longer allows this device. Ask for a new invitation.").arg(device.name),tr("New invitation"),[this]{turn(Page::Join);});
        }
        lookForReturn(retryMs);
    });
    work->setFuture(QtConcurrent::run([secret,peer=device.key+device.routes,given=comeback->given,place=device.place,
                                       access=device.local?RelayAccess::Disabled:relays()]{
        return Link::askSaved(secret,peer,access,*given,place);
    }));
}
// Another app is in front. The session stays for as long as Android lets this
// app run, but the pictures stop. If it was lost, it comes back later.
void Connect::away(bool on) {
    if (on) takePicture(); // The phone may end the app while it is behind another one.
    if (session) for (auto *w:session->windows()) w->setAway(on);
    if (on) return presence->cancel();
    if (comeback && !link) lookForReturn(0);
    else if (isVisible()) showComputers(); // "5 min ago" was true before.
}

// The Back key of Android. It never leaves a session by accident.
bool Connect::eventFilter(QObject *object,QEvent *event) {
    if ((event->type()==QEvent::KeyPress || event->type()==QEvent::KeyRelease) && static_cast<QKeyEvent *>(event)->key()==Qt::Key_Back) {
        event->accept();
        if (event->type()==QEvent::KeyRelease && !static_cast<QKeyEvent *>(event)->isAutoRepeat()) back();
        return true;
    }
    return QWidget::eventFilter(object,event);
}
void Connect::back() {
    if (auto *popup=QApplication::activePopupWidget()) {popup->close();return;}
    if (auto *modal=QApplication::activeModalWidget()) {
        if (auto *dialog=qobject_cast<QDialog *>(modal)) dialog->reject();
        else modal->close();
        return;
    }
    if (session && session->begun) {
        for (auto *w:QApplication::topLevelWidgets()) if (auto *tools=qobject_cast<Collaboration *>(w);tools && tools->isVisible()) {
            tools->hide();return session->focus();
        }
        // Disconnect is at the end of the session menu.
        for (auto *w:session->windows()) if (w->isVisible()) {
            if (auto *menu=w->findChild<SessionMenu *>();menu && !menu->back()) menu->open(false);
            return;
        }
        return;
    }
    if (auto *sheet=Sheet::shown(this)) return sheet->close();
    if (link || comeback || search || knock) return stop();
    switch (Page(pages->currentIndex())) {
    case Page::Computers: return Phone::toBackground();
    case Page::About: if (!about->back()) turn(Page::Settings);return;
    default: return turn(Page::Computers);
    }
}
// What the home screen will show of this computer.
void Connect::remember() {
    if (session->computer.isEmpty() || teams->team()->signedIn()) return;
    LastSeen::used(session->computer,system);
    QString name;
    for (const auto &d:Saved::devices(false)) if (d.key==session->computer) name=d.name;
    for (auto *w:session->windows()) w->setComputer(name);
    portrait.start();
}
void Connect::takePicture() {
    // Not of a computer that was made dark for the people there, and nothing of a team's.
    if (!session || !session->begun || session->computer.isEmpty() || session->privacy || session->privacyWanted || teams->team()->signedIn()) return;
    for (auto *w:session->windows()) if (w->isVisible()) return LastSeen::keep(session->computer,w->snapshot(),[here=QPointer<Connect>(this)]{
        if (here && here->isVisible()) here->showComputers();
    });
}
}
