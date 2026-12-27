#include "connect.h"
#include "circle.h"
#include "code.h"
#include "devices.h"
#include "language.h"
#include "brandinfo.h"
#include "collaboration.h"
#include "computers.h"
#include "connectpages.h"
#include "design.h"
#include "deviceid.h"
#ifdef FLUX_PHONE_HOST
#include "hosting.h"
#include "hostingpage.h"
#endif
#include "link.h"
#include "log.h"
#include "nearby.h"
#include "phone.h"
#include "phonewidgets.h"
#include "relays.h"
#include "relaysheet.h"
#include "presence.h"
#include "sessionmenu.h"
#include "sheet.h"
#include "settings.h"
#include "teams.h"
#include "teamvisit.h"
#include "viewer.h"
#include "viewingsession.h"
#include "wake.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSslSocket>
#include <QStackedWidget>
#include <QThread>
#include <QThreadPool>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace flux {
RelayAccess Connect::relays() {
    return Relays::access(QSettings().value("publicRelays",true).toBool());
}
// Nobody uses a relay without having chosen it. The first connection that
// needs one asks, and goes on with the answer.
bool Connect::askAboutRelays(std::function<void()> then) {
    if (!QSettings().value("publicRelays",true).toBool() || !Relays::undecided()) return false;
    openRelaySheet(this,true,[then=std::move(then)](bool internet){
        if (!internet) QSettings().setValue("publicRelays",false);
        then();
    });
    return true;
}
namespace {
constexpr int retryMs=1500;
constexpr qint64 savedWait=15*60*1000000ll,wakingWait=3*60*1000000ll,callAgain=10*1000000ll;
}
Connect::Connect(Stats::Service statistics) {
    setObjectName("root");
    setWindowTitle(QString::fromUtf8(brand::name));
    auto *outer=new QVBoxLayout(this);outer->setContentsMargins(0,0,0,0);outer->setSpacing(0);
    auto *middle=new QVBoxLayout;middle->setSpacing(0);outer->addLayout(middle,1);
    news=new QFrame;news->setObjectName("news");news->hide();middle->addWidget(news);
    auto *line=new QHBoxLayout(news);line->setContentsMargins(20,6,8,6);line->setSpacing(4);
    auto *told=new QVBoxLayout;told->setSpacing(0);line->addLayout(told,1);
    newsText=phoneText("newsText");newsText->setContentsMargins(0,8,0,0);told->addWidget(newsText);
    auto *look=phoneButton(tr("Your other devices"),Weight::Quiet,"newsDevices");look->setProperty("compact",true);told->addWidget(look,0,Qt::AlignLeft);
    auto *shut=roundButton([](const ui::Colors &c){return ui::symbol(ui::Icon::Close,20,c.ink);},tr("Close"),"closeNews");
    shut->setProperty("weight","bare");line->addWidget(shut,0,Qt::AlignTop);
    connect(shut,&QPushButton::clicked,this,[this]{QSettings().remove("deviceNews");showNews();});
    connect(look,&QPushButton::clicked,this,[this]{
        QSettings().remove("deviceNews");showNews();
        openDevices(Page::Computers);
    });
    pages=new QStackedWidget;middle->addWidget(pages,1);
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
    // What there is of these depends, see showComputers().
    auto *group=new Group;teamPart=group;page->addWidget(group);
    auto *team=new Row(tr("You are signed in to a team"),tr("Its computers are under Teams. The ones saved on this device come back when you sign out."));
    team->setSymbol(ui::Icon::Users);team->setOpens(true);group->add(team);
    connect(team,&QPushButton::clicked,this,[this]{turn(Page::Teams);});
    welcome=new Welcome;welcome->setMaximumWidth(460);page->addWidget(welcome);
    connect(welcome,&Welcome::started,this,[this]{turn(Page::Join);});
    connect(welcome,&Welcome::downloadRequested,this,[]{QDesktopServices::openUrl(QUrl("https://fluxdeskk.github.io/"));});
    list=new ComputerList;page->addWidget(list);
    connect(list,&ComputerList::chosen,this,&Connect::reach);
    connect(list,&ComputerList::moreRequested,this,&Connect::offer);
    aroundPart=new QWidget;aroundPart->hide();page->addWidget(aroundPart);
    auto *found=new QVBoxLayout(aroundPart);found->setContentsMargins(0,24,0,0);found->setSpacing(10);
    found->addWidget(phoneText("field",tr("On this network")));
    around=new Group;around->setAccessibleName(tr("Computers on this network"));found->addWidget(around);
    found->addWidget(phoneText("note",tr("They let others find them. Someone there decides whether you get in.")));
    morePart=new QWidget;page->addWidget(morePart);
    auto *below=new QVBoxLayout(morePart);below->setContentsMargins(0,24,0,0);
    more=new Group;below->addWidget(more);
    devicesRow=new Row(tr("Your other devices"));devicesRow->setObjectName("openDevices");
    devicesRow->setSymbol(ui::Icon::MonitorPair);devicesRow->setOpens(true);more->add(devicesRow);
    connect(devicesRow,&QPushButton::clicked,this,[this]{openDevices(Page::Computers);});
    page->addStretch(1);page->addSpacing(20);page->addWidget(phoneMaker());
    connect(add,&QPushButton::clicked,this,[this]{turn(Page::Join);});

    teams=new Teams;pages->addWidget(phonePage(teams));
    auto *stats=new Stats(this,std::move(statistics));
    settings=new Settings(stats);pages->addWidget(phonePage(settings));
    about=new About;pages->addWidget(about);
    joining=new JoinPage;pages->addWidget(phonePage(joining));
    progress=new ProgressPage;pages->addWidget(phonePage(progress,480));
    circle=new Circle(this);
    devices=new DevicesPage(circle,{&Connect::relays,[this](std::function<void()> then){return askAboutRelays(std::move(then));},[this]{
#ifdef FLUX_PHONE_HOST
        return hosting && !hosting->guests().isEmpty();
#else
        return false;
#endif
    }});
    pages->addWidget(phonePage(devices,480));
    // Behind another app it is only silent, so what the others have stays in the list.
    connect(circle,&Circle::listChanged,this,[this]{if (!behind) showComputers();},Qt::QueuedConnection);
    connect(circle,&Circle::devicesChanged,this,&Connect::showDevices,Qt::QueuedConnection);
    connect(circle,&Circle::appeared,this,[this](const QString &name,const QString &by){keepNews(tr("%1 now has your list of computers. %2 let it in.").arg(name,by));});
    connect(circle,&Circle::vanished,this,[this](const QString &name,const QString &by){
        keepNews(by.isEmpty()?tr("%1 left your list of devices.").arg(name):tr("%1 is no longer one of your devices. %2 took it out.").arg(name,by));
    });
    connect(circle,&Circle::parted,this,[this](const QString &name){keepNews(tr("%1 no longer shares its list with this device.").arg(name));});
    connect(circle,&Circle::broughtTo,this,[this](const QString &computer,const QString &by){keepNews(tr("This device can connect to %1 now. %2 brought it there.").arg(computer,by));});
    connect(circle,&Circle::removed,this,[this]{if (!devices->isVisible()) keepNews(tr("Another device took this one out of the common list. This device keeps its own computers."));});
    connect(devices,&DevicesPage::closed,this,[this]{turn(devicesFrom);});
    connect(devices,&DevicesPage::busyChanged,this,&Connect::settleScreen);
    nearby=new NearbySearch(this);
    connect(nearby,&NearbySearch::changed,this,&Connect::showAround);
    connect(settings,&Settings::aboutRequested,this,[this]{turn(Page::About);});
    connect(settings,&Settings::devicesRequested,this,[this]{openDevices(Page::Settings);});
    connect(settings,&Settings::languageRequested,this,&Connect::askLanguage);
    connect(settings,&Settings::relaysChanged,this,[this]{presence->cancel();settleCircle();});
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
#ifdef FLUX_PHONE_HOST
    if (auto phone=HostPhone::here()) allowSharing(std::move(phone));
#endif
    dress();showComputers();showNews();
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
    if (page==Page::Computers) circle->callAll();
    checkPresence();
#ifdef FLUX_PHONE_HOST
    conceal();
#endif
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
    // Android tells this on its own thread.
    if (QThread::currentThread()!=thread()) return void(QMetaObject::invokeMethod(this,[this,url]{open(url);}));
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
// It takes a code from that computer first.
void Connect::needCode(const Saved::Device &device) {
    if (device.via.isEmpty()) return refuse(tr("%1 needs a new invitation").arg(Saved::nameOf(device)),tr("The person there can then allow this device for good."));
    turn(Page::Join);
    joining->setText({});
    joining->explain(tr("Type a code from %1").arg(Saved::nameOf(device)),Presence::labelOf(device,Presence::Removed).hint,true);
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
    news->findChild<QPushButton *>("newsDevices")->setEnabled(!on);
}

QList<Saved::Device> Connect::computers() const {
    return teams->team()->signedIn()?QList<Saved::Device>():Saved::devices(false)+circle->elsewhere();
}
// As it is by now. A card can be older than the addresses of its computer.
Saved::Device Connect::current(const Saved::Device &device) const {
    if (!device.key.isEmpty()) for (const auto &d:computers()) if (d.key==device.key) return d;
    return device;
}
void Connect::showComputers() {
    if (behind) return; // Once this app is in front again.
    const bool team=teams->team()->signedIn();
    const auto all=computers();
#ifdef FLUX_PHONE_HOST
    showSharing();
#endif
    add->setVisible(!all.isEmpty());
    teamPart->setVisible(team);morePart->setVisible(!team);
    welcome->setVisible(!team && all.isEmpty());
    list->setVisible(!all.isEmpty());list->setComputers(all);
    settleCircle();
    arrange();showPresence();showAround();showDevices();checkPresence();
}
// Beside each other where there is room, such as on a phone held sideways.
void Connect::arrange() {
    const bool rail=width()>height() && height()<560,wide=width()-(rail?84:0)>=640;
    nav->setRail(rail);
    static_cast<QBoxLayout *>(layout())->setDirection(rail?QBoxLayout::RightToLeft:QBoxLayout::TopToBottom);
    // Held sideways, the large one must not be higher than the window.
    list->setBeside(wide,qMax(300,(height()-(rail?0:61)-160)*16/10));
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
    if (event->type()==QEvent::PaletteChange && logo) QTimer::singleShot(0,this,[this]{dress();list->redraw();showComputers();});
}
// The devices of this person tell each other what is new while this app is in front.
void Connect::settleCircle() {circle->update(!behind && !teams->team()->signedIn(),relays());}
void Connect::showDevices() {
    QStringList names;
    for (const auto &m:circle->others()) names.append(m.name);
    devicesRow->setNote(names.isEmpty()?tr("Show the same list of computers on all of them"):names.join(", "));
    settings->tellDevices(names,!teams->team()->signedIn());
}
void Connect::openDevices(Page from) {
    devicesFrom=from;turn(Page::Devices);
}
// Someone changed on another device who gets the list, so the person here has
// to see it. It stays until they close it, also over the end of the app.
void Connect::keepNews(const QString &text) {
    auto all=QSettings().value("deviceNews").toStringList();
    all.append(text);
    QSettings().setValue("deviceNews",QStringList(all.mid(qMax(0,all.size()-6))));
    showNews();
}
void Connect::showNews() {
    const auto all=QSettings().value("deviceNews").toStringList();
    newsText->setText(all.join('\n'));news->setVisible(!all.isEmpty());
    if (news->isVisible()) ui::announce(newsText,all.last());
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
void Connect::showPresence() {
    list->showStates([this](const Saved::Device &device){return presence->state(device);});
}
void Connect::checkPresence() {
    // Only while someone sees it. Each check asks as this device, so none may
    // run during a connection.
    const bool look=!behind && !link && !comeback && !search && !knock && isVisible() && !teams->team()->signedIn() && Page(pages->currentIndex())==Page::Computers;
    if (look) nearby->start();
    else nearby->stop();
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
    // How to wake it when it sleeps, which it tells before or after it is saved.
    auto cards=std::make_shared<QByteArray>();
    connect(link,&Link::cardsTold,this,[this,cards](const QByteArray &told){
        *cards=told;
        if (session && !session->computer.isEmpty() && !teams->team()->signedIn()) Saved::setCards(session->computer,told);
    });
    // It lets this device bring the others of the same person, see circle.h.
    connect(link,&Link::mayBring,this,[this,l=link](bool on){
        if (!on || !session || link!=l) return;
        for (const auto &[key,name]:circle->wanting(session->computer)) QMetaObject::invokeMethod(l,[l,key=key,name=name]{l->bring(key,name);});
    });
    connect(link,&Link::brought,this,[this](const QByteArray &key,bool in){if (session) circle->letIn(session->computer,key,in);});
    auto digits=std::make_shared<QString>();
    connect(link,&Link::verification,this,[digits](const QString &text){*digits=text;});
    connect(link,&Link::waiting,this,[this,digits]{
        if (comeback || agreed) return;
        if (session && !session->computer.isEmpty()) return status(progress->title(),tr("Waiting for the other computer."));
        if (online) status(tr("Do the digits match?"),tr("Read them to the person there. They allow the connection if they see the same."),*digits);
        else status(tr("Waiting for approval"),tr("The person there has one minute to approve this connection."));
    });
    // The person there allowed this device for good.
    connect(link,&Link::hostSaved,this,[this,cards](const QByteArray &info){
        if (teams->team()->signedIn()) return;
        const auto device=Saved::fromHost(info);
        if (!Saved::save(device,false)) {qCWarning(lcSession)<<"Could not save this computer.";return;}
        // Saving can push out an older one.
        LastSeen::tidy(Saved::devices(false));
        if (!cards->isEmpty()) Saved::setCards(device.key,*cards);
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
        if (behind) for (auto *w:windows) w->setAway(true); // It was on its way when another app came in front.
        remember();
        hide();
        list->clearSearch();
        turn(Page::Computers); // What shows once the session is over.
        Phone::session(true);settleScreen();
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
    if (askAboutRelays([this,digits,also]{joinCode(digits,also);})) return;
    presence->cancel();presenceTimer.stop();
    busy(true);visiting.clear();progress->aim({});
    status(tr("Looking for the other computer"),tr("Keep its code on the screen. This takes a few seconds."));
    search=new CodeSearch(this);
    connect(search,&CodeSearch::found,this,[this](const QString &invitation){
        dropSearch();
        // A code for the common list of someone's devices, typed in the other place.
        if (Circle::invites(invitation)) {
            joining->setText({});openDevices(Page::Computers);
            return devices->offer(invitation);
        }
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
    if (internet && !invitation.localOnly() && askAboutRelays([this,plain,personal]{begin(plain,personal);})) return;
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
void Connect::reach(const Saved::Device &chosen) {
    if (link || comeback || search || knock || teams->team()->signedIn()) return;
    const auto device=current(chosen);
    if (device.key.isEmpty() || !device.via.isEmpty() || presence->state(device)==Presence::Removed) {
        // With an address, that computer says itself what it takes to come in.
        if (const auto place=Places::typed(placeOf(device))) {
            wake(device); // In case it sleeps. It asks who comes once it is awake.
            return joinAddress(*place,Saved::nameOf(device));
        }
        return needCode(device);
    }
    connectTo(device);
}
void Connect::connectTo(const Saved::Device &device) {
    if (link || teams->team()->signedIn() || device.key.size()!=32) return;
    if (!device.local && askAboutRelays([this,device]{connectTo(device);})) return;
    auto secret=Saved::viewerSecret(Saved::seed(Saved::Identity::Viewer),device.key);
    if (secret.size()!=32) {
        comeback.reset();busy(false);
        return fail(tr("Ask for a new invitation"),tr("This device lost its access to %1. Forget the computer and connect with an invitation.").arg(Saved::nameOf(device)),
                    tr("New connection"),[this]{turn(Page::Join);});
    }
    // One that sleeps answers nobody. One that may sleep is asked first.
    if (const auto state=presence->state(device);!comeback && !device.cards.isEmpty() && state!=Presence::Online) return wakeAndOpen(device,state==Presence::Offline);
    progress->aim(LastSeen::of(device.key).picture);visiting=Saved::nameOf(device);
    setup(true,device.key);
    if (!comeback || comeback->waking) status(tr("Connecting to %1").arg(visiting),tr("Checking saved access…"));
    QMetaObject::invokeMethod(link,[l=link,secret,peers=device.key+device.routes,place=device.place,
                                    access=device.local?RelayAccess::Disabled:relays()]() mutable {
        // A check a moment ago looked the name up. If not, this thread can wait, but a name that nobody knows holds
        // nothing up where another way leads there.
        QList<QHostAddress> places;
        if (const auto typed=Places::typed(place)) {
            places=Places::found(typed->host);
            if (places.isEmpty()) places=Places::find(typed->host,access==RelayAccess::Disabled && peers.size()<=32?-1:700);
        }
        l->openSaved(0,std::move(secret),peers,access,places);
    });
}
// Calls a computer that sleeps, on the networks of this device. See src/wake.h.
void Connect::wake(const Saved::Device &device) {
    const auto cards=Wake::unpack(device.cards);
    if (!cards || cards->isEmpty()) return;
    qCInfo(lcSession).noquote()<<"Calls"<<Saved::nameOf(device)<<"awake.";
    QThreadPool::globalInstance()->start([cards=*cards]{Wake::call(cards);});
}
// It answers nobody while it sleeps, so this waits until it does. `silent` if
// it did not answer a moment ago.
void Connect::wakeAndOpen(const Saved::Device &device,bool silent) {
    presence->cancel();presenceTimer.stop();
    Comeback next;
    next.device=device;next.waking=true;next.silent=silent;next.until=micros()+wakingWait;
    comeback=std::move(next);
    busy(true);visiting=Saved::nameOf(device);progress->aim(LastSeen::of(device.key).picture);
    tellReturn();settleScreen();lookForReturn(0);
}
void Connect::settleScreen() {
    const bool on=!behind && (devices->busy() || (comeback && comeback->waking) || (knock && knock->asked));
    if (std::exchange(lit,on)!=on) Phone::waiting(on);
}
void Connect::stop() {
    dropSearch();dropKnock();
    if (comeback) {comeback->given->store(1);comeback.reset();settleScreen();}
    if (link) return void(QMetaObject::invokeMethod(link,[l=link]{l->stop();}));
    busy(false);showComputers();turn(Page::Computers);
}
void Connect::finish(const QString &message) {
    const bool began=session && session->begun;
    const auto computer=session?session->computer:QByteArray();
    portrait.stop();agreed=false;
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
        busy(true);tellReturn();
    } else {
        busy(false);showComputers();
        if (message.isEmpty()) turn(Page::Computers);
        else {
            const auto title=began?tr("The connection ended"):visiting.isEmpty()?tr("Could not connect"):tr("Could not connect to %1").arg(visiting);
            std::optional<Saved::Device> known;
            for (const auto &d:Saved::devices(false)) if (!d.key.isEmpty() && d.key==computer) known=d;
            // It may have gone to sleep since it answered for the last time.
            if (known) fail(title,message,tr("Try again"),[this,device=*known]{if (device.cards.isEmpty()) connectTo(device);else wakeAndOpen(device,false);});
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
void Connect::tellReturn() {
    const auto name=Saved::nameOf(comeback->device);
    if (comeback->resume.secret.size()) status(tr("Reconnecting"),tr("The connection was lost. The visit continues by itself as soon as the host answers."));
    else if (comeback->waking && comeback->silent) status(tr("Waking %1").arg(name),tr("It does not answer, so this device calls it awake over the network. The session opens as soon as it is there, which can take a minute or two."));
    else if (comeback->waking) status(tr("Connecting to %1").arg(name),tr("Checking saved access…"));
    else status(tr("Reconnecting to %1").arg(name),comeback->announced?
        tr("It is restarting, or someone is signing in or out there. The session opens again by itself."):
        tr("The connection was lost. The session opens again as soon as that computer answers."));
}
void Connect::lookForReturn(int wait) {
    if (!comeback || link) return;
    comeback->given->store(1);
    comeback->given=std::make_shared<std::atomic<quint8>>(quint8(0));
    if (behind) return; // It goes on once this app is in front again.
    QTimer::singleShot(wait,this,[this,given=comeback->given]{if (comeback && comeback->given==given && !*given && !link) tryReturn();});
}
void Connect::tryReturn() {
    // Once the host no longer waits for the visit, only saved access is left.
    if (comeback->resume.secret.size() && micros()>=comeback->until && !comeback->device.key.isEmpty()) {
        comeback->resume={};comeback->until=micros()+savedWait;
    }
    const bool visit=comeback->resume.secret.size();
    if (micros()>=comeback->until || (comeback->team && !teams->team()->signedIn())) {
        const auto device=comeback->device;
        const auto name=Saved::nameOf(device);
        const bool team=comeback->team,waking=comeback->waking;
        comeback.reset();busy(false);showComputers();settleScreen();
        if (waking) return fail(tr("Could not connect to %1").arg(name),tr("%1 did not wake up. It may be switched off, or its network card may not listen while it sleeps.").arg(name),
                                tr("Try again"),[this,device]{reach(device);});
        if (team) return fail(tr("The connection ended"),teams->team()->signedIn()?tr("Could not reach %1 again. Connect when it is back.").arg(device.name):
                              tr("Sign in to the workspace again to connect."));
        if (visit) return fail(tr("The connection ended"),tr("The host did not answer in time. Ask for a new invitation."),tr("New invitation"),[this]{turn(Page::Join);});
        return fail(tr("The connection ended"),tr("Could not reach %1 again. Connect when it is back.").arg(name),tr("Try again"),[this,device]{reach(device);});
    }
    if (comeback->waking && comeback->silent && (!comeback->called || micros()>=comeback->called+callAgain)) {
        comeback->called=micros();wake(comeback->device);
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
        const auto name=Saved::nameOf(device);
        if (work->result()==Link::Answer::Revoked) {
            const bool waking=comeback->waking;
            comeback.reset();busy(false);settleScreen();
            return fail(waking?tr("Could not connect to %1").arg(name):tr("The connection ended"),tr("%1 no longer allows this device. Ask for a new invitation.").arg(name),
                        tr("New invitation"),[this]{turn(Page::Join);});
        }
        if (comeback->waking && !std::exchange(comeback->silent,true)) tellReturn();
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
    behind=on;
    if (session) for (auto *w:session->windows()) w->setAway(on);
    if (on) {
        // Nothing goes on that nobody waits for.
        presence->cancel();presenceTimer.stop();nearby->stop();
        devices->pause();
        if (comeback) comeback->given->store(1);
    }
    settleCircle();settleScreen();
    if (on) return;
    if (comeback && !link) {
        // It may be awake by now, so it gets one more chance.
        if (comeback->waking) comeback->until=qMax(comeback->until,micros()+callAgain);
        lookForReturn(0);
    } else if (isVisible()) showComputers(); // "5 min ago" was true before.
}

// The Back key of Android. It never leaves a session by accident.
bool Connect::eventFilter(QObject *object,QEvent *event) {
#ifdef FLUX_PHONE_HOST
    if (hosting && (event->type()==QEvent::FocusIn || event->type()==QEvent::FocusOut) && qobject_cast<QLineEdit *>(object))
        QTimer::singleShot(0,this,&Connect::conceal);
#endif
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
    case Page::Devices: if (!devices->back()) turn(devicesFrom);return;
    default: return turn(Page::Computers);
    }
}
// What the home screen will show of this computer.
void Connect::remember() {
    if (session->computer.isEmpty() || teams->team()->signedIn()) return;
    LastSeen::used(session->computer,system);
    QString name;
    for (const auto &d:Saved::devices(false)) if (d.key==session->computer) name=Saved::nameOf(d);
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
#ifdef FLUX_PHONE_HOST
// This phone as the host. Android has a way for it, iOS has not.
void Connect::allowSharing(std::unique_ptr<HostPhone> phone) {
    if (hosting) return;
    hosting=new Hosting(std::move(phone),this);
    sharing=new SharePage(hosting);pages->addWidget(phonePage(sharing,480));
    shareRow=new Row(tr("Share this phone"));shareRow->setObjectName("sharePhone");
    shareRow->setSymbol(ui::Icon::Phone);shareRow->setOpens(true);more->add(shareRow);
    connect(shareRow,&QPushButton::clicked,this,[this]{turn(Page::Share);});
    connect(sharing,&SharePage::closed,this,[this]{turn(Page::Computers);});
    connect(sharing,&SharePage::started,this,&Connect::share);
    connect(hosting,&Hosting::asked,this,&Connect::answerDoor);
    connect(hosting,&Hosting::changed,this,[this]{
        // Whoever came in could take that code, or answer for the owner of this phone.
        if (devices->busy() && !hosting->guests().isEmpty()) devices->leave(tr("The code has ended, because someone is connected to this phone."));
        showSharing();conceal();
        if (!interrupted || hosting->stage()==Hosting::Stage::Asking) return;
        // Back to the computer that was on the screen before the question.
        interrupted=false;turn(Page::Computers);
        if (session && session->begun) {hide();session->focus();}
    });
    // A team's rules and visits without them do not mix, as on a desktop.
    connect(teams->team(),&Team::changed,this,[this]{
        if (teams->team()->signedIn() && hosting->on()) hosting->stop(tr("This phone is no longer shared, because you signed in to a team."));
        showSharing();
    });
    showSharing();
}
void Connect::showSharing() {
    if (!hosting) return;
    shareRow->setText(hosting->on()?tr("This phone is shared"):tr("Share this phone"));
    shareRow->setNote(SharePage::summary(*hosting));
}
void Connect::share() {
    if (teams->team()->signedIn() || hosting->on()) return;
    if (askAboutRelays([this]{share();})) return;
    hosting->start(relays());
}
void Connect::answerDoor() {
    if (session && session->begun && !isVisible()) interrupted=true;
    present();turn(Page::Share);
}
void Connect::conceal() {
    if (!hosting) return;
    const auto guests=hosting->guests();
    const auto at=Page(pages->currentIndex());
    const auto *field=qobject_cast<QLineEdit *>(QApplication::focusWidget());
    const bool secret=at==Page::Join || at==Page::Devices || (at==Page::Share && (hosting->stage()==Hosting::Stage::Inviting || hosting->stage()==Hosting::Stage::Asking)) ||
                      (field && field->echoMode()==QLineEdit::Password);
    Phone::conceal(secret && !guests.isEmpty());
    hosting->shade(secret && !guests.isEmpty());
}
#endif
}
