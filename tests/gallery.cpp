// Pictures of the main window for looking at the design: every page in both
// themes, a small window, large text and strong contrast.
//   FluxGallery -platform offscreen <folder> [part of a name]
// With --check instead of a folder it is a test: at many window and text sizes,
// is anything cut off, or wider than its place?
// FLUXDESK_LANGUAGE=de in the environment takes them in German.
// It uses settings of its own, made-up computers and no network.
#include "sshwindow.h"
#include "tabwindow.h"
#include "codewindow.h"
#include "docwire.h"
#include "entrance.h"
#include "home.h"
#include "marks.h"
#include "inputpage.h"
#include "relays.h"
#include "code.h"
#include "guide.h"
#include "language.h"
#include "parts.h"
#include "link.h"
#include "saveddevices.h"
#include "secretstore.h"
#include "viewingsession.h"
#include <QDialogButtonBox>
#include <QMenu>
#include <QPushButton>
#include <QListWidget>
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QRegularExpression>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <functional>
#include <QThread>
#include <QDebug>
using namespace flux;
static void settle(int rounds=3) {
    for (int i=0;i<rounds;++i) {QApplication::processEvents();QApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);}
}
// Words that have less room than they need, which a picture easily hides.
static int found=0;
static QStringList cuts(QWidget *window,const QString &name) {
    QStringList list;
    const auto add=[&]{list.append(QString());return QDebug(&list.last()).noquote();};
    for (auto *area:window->findChildren<QScrollArea *>()) if (area->isVisibleTo(window) && area->widget() && area->widget()->width()>area->viewport()->width()) {
        add()<<"WIDE"<<name<<area->widget()->width()<<"in"<<area->viewport()->width();
        for (auto *w:area->widget()->findChildren<QWidget *>()) if (w->isVisibleTo(window) && w->minimumSizeHint().width()>area->viewport()->width()-40)
            add()<<"    "<<w->metaObject()->className()<<w->objectName()<<w->minimumSizeHint()<<w->property("text").toString().left(50);
    }
    for (auto *w:window->findChildren<QWidget *>()) {
        if (!w->isVisibleTo(window) || !w->width()) continue;
        QString words;
        if (auto *l=qobject_cast<QLabel *>(w)) {
            if (l->pixmap().isNull() && !l->text().isEmpty() && !l->toolTip().contains(l->text().left(3))) {
                const bool low=l->wordWrap()?l->heightForWidth(l->width())>l->height()+1:l->sizeHint().height()>l->height()+2;
                if (low || (!l->wordWrap() && l->sizeHint().width()>l->width()+1)) words=l->text();
            }
        } else if (auto *b=qobject_cast<QAbstractButton *>(w)) {
            const int room=b->fontMetrics().horizontalAdvance(b->text())+(b->icon().isNull()?0:b->iconSize().width());
            const int box=qobject_cast<QCheckBox *>(b) && b->objectName()!="display"?26:0;
            if (!b->text().isEmpty() && (room+box>b->width() || b->fontMetrics().height()>b->height())) words=b->text();
        }
        if (!words.isEmpty()) add()<<"CUT"<<name<<w->objectName()<<w->size()<<"needs"<<w->sizeHint()<<words.left(60);
    }
    return list;
}
static void findCut(QWidget *window,const QString &name) {
    auto list=cuts(window,name);
    // A busy computer may not be done with the layout yet.
    for (int i=0;i<10 && !list.isEmpty();++i) {QThread::msleep(20);settle();list=cuts(window,name);}
    found+=int(list.size());
    for (const auto &line:list) qWarning().noquote()<<line;
}
static QPushButton *named(QWidget &w,const QString &id,const QString &text={}) {
    for (auto *b:w.findChildren<QPushButton *>(id)) if (text.isEmpty() || b->text()==text || b->accessibleName()==text) return b;
    qFatal("Missing button %s",qPrintable(id+" "+text));
}
static void computer(const char *name,char key) {
    Saved::Device d;d.name=name;d.key=QByteArray(32,key);d.local=false;
    Saved::save(d,false);
}
// Every moment on the way to a session, without another computer.
namespace flux { struct GalleryTest {
    static void eachMoment(Home &w,const std::function<void(const QString &)> &then);
    static void eachDialog(Home &w,int text);
    static void eachQuestion(Home &w,int text);
    static void shellMenu(Home &w);
}; }
// What the menu of a computer and the search offer: only what it told us.
void flux::GalleryTest::shellMenu(Home &w) {
    const auto device=Saved::devices(false).value(0);
    const auto wrong=[](const QString &what){++found;qWarning().noquote()<<"The menu of a computer is wrong:"<<what;};
    const auto has=[&](const QStringList &names,const QStringList &without) {
        QMenu m;w.computerMenu(device,&m);
        for (const auto &n:names) if (!m.findChild<QObject *>(n)) wrong("no "+n);
        for (const auto &n:without) if (m.findChild<QObject *>(n)) wrong(n+" is there");
    };
    const QStringList own{"ownTerminal","ownFiles","ownPorts"};
    has({},own+QStringList{"ownRdp","sshAccount"});
    Saved::setOwnShell(device.key,QByteArray(32,'d'),"anna",0);has(own+QStringList{"ownRdp"},{"sshAccount"});
    Saved::setOwnShell(device.key,QByteArray(32,'d'),"anna",2);has(own,{"ownRdp","sshAccount"});
    Saved::setShell(device.key,QByteArray(32,'d'),"anna");has(own+QStringList{"sshAccount"},{"ownRdp"});
    w.quickFind();
    if (auto *list=w.findChild<QListWidget *>("matches")) {
        auto *query=list->window()->findChild<QLineEdit *>();
        const auto finds=[&](const QString &text,const QString &what) {
            query->setText(text);settle(4);
            if (list->findItems(what,Qt::MatchContains).isEmpty()) wrong("the search does not know "+what);
        };
        finds("terminal on","Terminal on ");finds("files on","Files on ");finds("ports of","Ports of ");finds("ssh with","SSH with an account on ");
        list->window()->close();settle(4);
    } else wrong("no search");
    Saved::setOwnShell(device.key,{},{},0);has({"sshAccount"},own);
    Saved::setShell(device.key,{},{});has({},own+QStringList{"sshAccount"});
}
// Windows of their own size, for computers that are reached by their address.
void flux::GalleryTest::eachDialog(Home &w,int text) {
    const auto look=[&](const QPointer<QDialog> &dialog,const QString &name) {
        if (!dialog) {++found;qWarning().noquote()<<"No dialog for"<<name;return;}
        settle(6);findCut(dialog,QString("%1, text %2").arg(name).arg(text));
        // With FLUX_DIALOGS=FOLDER, pictures of them for people to look at.
        if (const auto folder=qEnvironmentVariable("FLUX_DIALOGS");!folder.isEmpty()) dialog->grab().save(QString("%1/%2-%3.png").arg(folder,QString(name).replace(QRegularExpression("[^a-z]+"),"-")).arg(text));
        dialog->close();settle(6);
    };
    const auto sheet=[&w](const char *name){return QPointer<QDialog>(w.findChild<QDialog *>(name));};
    const auto before=Relays::settings();
    showShortcuts(&w);look(sheet("shortcutsDialog"),"dialog shortcuts");
    // Someone on this network asks to be let in.
    QSettings().setValue("findable",true);w.beFound();
    w.showVisitor({1,"A computer with a rather long name in the office","fe80::1c2b:3d4e:5f60:7182","123 456"});
    look(sheet("visitorDialog"),"dialog a visitor on this network");
    QSettings().remove("findable");w.beFound();
    // Groups and tags, some of them in use already.
    Mark mark;mark.group="An office with a rather long name";mark.tags={"linux","build machine","one more tag that is long"};mark.favorite=true;
    if (const auto known=Saved::devices(false);!known.isEmpty()) {
        Mark::set(known[0].key,mark);w.noteComputer(known[0]);
        look(sheet("marksDialog"),"dialog group and tags");
        Mark::forget(known[0].key);
    }
    w.openCircle();look(sheet("circleDialog"),"dialog your other devices");
    w.openAddresses();
    if (const auto addresses=sheet("addressDialog")) addresses->findChild<QFrame *>("addressRule")->findChildren<QAbstractButton *>().value(1)->click();
    look(sheet("addressDialog"),"dialog addresses that may connect");
    w.openEntrance();
    if (QDialog *entrance=w.entranceDialog) {
        // Turning the codes on shows the key first.
        entrance->findChild<QAbstractButton *>("usePassword")->setChecked(true);
        entrance->findChild<QAbstractButton *>("useSecond")->setChecked(true);
        look(entrance->findChild<QDialog *>("secondDialog"),"dialog codes from an app");
        entrance->reject();
    }
    w.openRelays();look(sheet("relayDialog"),"dialog relays");
    Relays::save({Relays::Source::Own,{{"https://relay-with-a-rather-long-name.department.example.com:8443","token"},{"https://relay.example.org",""}},
                  {Relays::Proxy::Socks,"proxy-with-a-rather-long-name.example.com",1080,"someone",""}});
    w.openRelays();look(sheet("relayDialog"),"dialog relays, two of my own");
    w.openProxy();look(sheet("proxyDialog"),"dialog proxy");
    Relays::save(before);
    w.internetAccess->setChecked(true);
    if (!w.askAboutRelays({})) {++found;qWarning()<<"Nothing asks which relays to use";}
    look(w.relayQuestion,"dialog first question about relays");
    w.internetAccess->setChecked(false);
    w.openEntrance();look(w.entranceDialog,"dialog connect by address");
    auto now=Entrance::settings();
    now.password=Pake::record("olive-train-49 moon");now.accounts={"someone.with.a.rather.long.name@example.com","colleague@example.org"};
    Entrance::save(now);
    w.openEntrance();look(w.entranceDialog,"dialog connect by address, in use");
    Entrance::save({});
    w.knock=std::make_unique<Knock>();w.knockName="Studio Mac";
    w.askPassword({});look(w.passwordDialog,"dialog password");
    w.knock=std::make_unique<Knock>();
    w.askPassword(tr("That is not the password. Capital letters count."));look(w.passwordDialog,"dialog wrong password");
    w.knock.reset();
}
// What comes up about the account of an administrator and the people who are signed in to a Windows PC: at the viewer,
// and for the person there.
void flux::GalleryTest::eachQuestion(Home &w,int text) {
    const auto look=[&](const QPointer<QDialog> &dialog,const QString &name) {
        if (!dialog) {++found;qWarning().noquote()<<"No dialog for"<<name;return;}
        settle(6);findCut(dialog,QString("%1, text %2").arg(name).arg(text));
        if (const auto folder=qEnvironmentVariable("FLUX_DIALOGS");!folder.isEmpty()) dialog->grab().save(QString("%1/%2-%3.png").arg(folder,QString(name).replace(QRegularExpression("[^a-z]+"),"-")).arg(text));
        // As small as it gets.
        dialog->resize(dialog->minimumWidth(),340);settle(6);findCut(dialog,QString("%1 in little room, text %2").arg(name).arg(text));
        dialog->close();settle(6);
    };
    const QString admin="A-DOMAIN-NAME\\administrator-of-everything";
    {
        Link link;
        ViewingSession session(&link,"Local",nullptr);
        Config cfg;cfg.control=true;cfg.screens={{"a","a",{0,0,1280,720},{1280,720}}};
        session.start(cfg,1);settle(4);
        auto *over=session.windows().first();
        const auto sheet=[over](const char *name){return QPointer<QDialog>(over->findChild<QDialog *>(name));};
        session.askAdministrator();look(sheet("administratorDialog"),"dialog administrator access");
        session.adminName=admin;session.askAdministrator();
        if (const auto d=sheet("administratorDialog")) d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click(); // Without a password.
        look(sheet("administratorDialog"),"dialog administrator access with an account");
        emit link.signedInTold({{1,"anna",true,true,true},{2,"AN-OFFICE-NAME\\someone-with-a-long-name",false,true,false},{3,"carla",false,false,false}});
        look(sheet("sessionsDialog"),"dialog whose screen");
    }
    auto *link=new Link;w.setup(Home::Role::Host,link);
    for (const auto &account:{QString(),admin}) {
        emit link->elevationRequested(account);
        const QPointer<QDialog> asked(w.findChild<QDialog *>("elevationRequest"));
        if (asked && !account.isEmpty()) {
            const auto texts=asked->findChildren<QLabel *>();
            if (std::none_of(texts.begin(),texts.end(),[&](const QLabel *l){return l->text().contains(account);})) {++found;qWarning()<<"The host does not read which account it is";}
        }
        look(asked,account.isEmpty()?"dialog a viewer wants administrator access":"dialog a viewer typed an account");
    }
    w.end();settle(6);for (int i=0;i<40 && w.link;++i) {QThread::msleep(5);settle(1);}
}
void flux::GalleryTest::eachMoment(Home &w,const std::function<void(const QString &)> &then) {
    w.online=true;w.desk=std::make_unique<CodeDesk>(RelayAccess::Disabled);
    auto *link=new Link;w.setup(Home::Role::Host,link);
    if (!w.desk) w.desk=std::make_unique<CodeDesk>(RelayAccess::Disabled);
    Invite sample;sample.internet=QByteArray(48,'\7')+'\1';sample.key=sample.internet.left(16);
    emit link->invitation(sample.text());settle(4);then("code");
    emit link->pending("418 273");
    // A code is for one person. Whoever else heard it comes too late.
    if (w.desk || w.linkGiven) {++found;qWarning()<<"The code still works after someone asked.";}
   w.alwaysAllow->show();w.fitSession();settle(4);then("asking");
    w.stage(Home::Stage::Sharing);w.allow->hide();w.codeText->hide();w.alwaysAllow->hide();
    for (auto *b:{w.toolsButton,w.revoke,w.sendFileButton,w.screenButton,w.restoreDisplays,w.viewersButton}) b->show();
    w.fitSession();settle(4);then("sharing");
    w.end();settle(6);for (int i=0;i<40 && w.link;++i) {QThread::msleep(5);settle(1);}
}
// The files of two computers and the ports of one, in windows of any size.
static void eachShell(int text) {
    SshSession session;
    const QList<FilePane::Row> rows{{"Reports and drafts of the last year","folder","tilak",-1,1700000000,0755},{"backup.iso","file","tilak",123456789012,1700000000,0644},
                                    {"A letter with a name that is far longer than the list is wide.txt","file","root",12,1,0600}};
    SshFiles files(&session,"A computer with a rather long name");
    for (auto *pane:files.findChildren<FilePane *>()) pane->fill("/Users/someone/Documents/Projects",rows);
    files.upload({"/tmp/backup.iso","/tmp/A letter with a name that is far longer than the list is wide.txt"},"/Users/someone");
    files.show();
    for (const auto &size:QList<QSize>{{1280,700},{980,600},{700,560},{500,520}}) {
        files.resize(size);settle(6);
        findCut(&files,QString("shell files at %1x%2, text %3").arg(size.width()).arg(size.height()).arg(text));
    }
    SshTunnels ports(&session);
    ports.add({{"kind","local"},{"port",0},{"host","a-server.with-a-long-name.example.org"},{"to",3389}});
    ports.resize(560,360);ports.show();settle(6);
    findCut(&ports,QString("shell ports, text %1").arg(text));
    ports.ask();
    if (QPointer<QDialog> d=ports.findChild<QDialog *>("sshTunnel")) {settle(6);findCut(d,QString("shell port dialog, text %1").arg(text));d->close();settle(6);}
    else {++found;qWarning()<<"No dialog to open a port";}
}
// The window for shared code: someone else in it, looking for words, only
// looking, and its settings, in windows of any size.
static void eachCode(int text) {
    Someone anna("Annabelle"),ben("LIVING-ROOM-MEDIA-CENTER-2");
    Joined line(anna,ben);calm();
    auto *doc=anna.docs->create("A document with a name that is far longer than its place is wide.py","def area(width, height):\n    return width * height\n");
    anna.docs->share(doc,nullptr,true);calm();
    CodeWindow w(anna.docs.get()),other(ben.docs.get()),empty(ben.docs.get());
    w.show();w.setDoc(doc);other.show();other.setDoc(ben.doc(doc->id));empty.show();
    doc->setEveryoneEdits(false);calm();
    for (const auto &size:QList<QSize>{{1280,760},{980,600},{760,560},{620,480},{460,340}}) {
        const auto name=[&](const char *what){return QString("code %1 at %2x%3, text %4").arg(what).arg(size.width()).arg(size.height()).arg(text);};
        w.resize(size);other.resize(size);empty.resize(size);
        settle(6);findCut(&w,name("window"));findCut(&other,name("only looking"));findCut(&empty,name("empty"));
        w.findBar(true,true);settle(6);findCut(&w,name("search"));w.findBar(false);
    }
    w.resize(980,600);w.settings();settle(6);
    if (QPointer<QDialog> d=w.findChild<QDialog *>("codeSettings")) {findCut(d,QString("code settings, text %1").arg(text));d->close();settle(6);}
    else {++found;qWarning()<<"No settings for shared code";}
    w.setDoc(nullptr);other.setDoc(nullptr);
}
// Several computers in one window, with one that is away for a moment.
static void eachTabs(int text) {
    QImage image(1280,720,QImage::Format_RGB32);image.fill(QColor("#2b5c8a"));
    QList<Viewer *> all;
    for (int i=0;i<4;++i) {
        // The second computer shows two displays.
        const bool second=i==1 || i==2;
        Config cfg;cfg.control=true;cfg.screens={{"a","a",{0,0,1280,720},{1280,720}}};
        if (second) cfg.screens.append({"b","b",{1280,0,1280,720},{1280,720}});
        auto *v=new Viewer(i==2,cfg,i<2?i+1:i);
        v->setComputer(QStringList{"Office-PC","LIVING-ROOM-MEDIA-CENTER-2","Studio Mac"}[i<2?i:i-1]);
        Picture p(image);p.sequence=1;v->receive(std::move(p));
        TabWindow::add(v,TabWindow::Front);all.append(v);
    }
    auto *w=TabWindow::here();
    if (!w || w->count()!=4) {++found;qWarning()<<"No window with four tabs";return;}
    emit all[0]->happened();
    TabWindow::showTab(all[1]);
    const auto look=[&](const char *what) {
        for (const auto &size:QList<QSize>{{1280,760},{900,600},{600,480},{400,340}}) {
            const auto name=QString("tabs %1 at %2x%3, text %4").arg(what).arg(size.width()).arg(size.height()).arg(text);
            w->resize(size);settle(6);findCut(w,name);
            if (const auto folder=qEnvironmentVariable("FLUX_DIALOGS");!folder.isEmpty()) w->grab().save(QString("%1/tabs-%2-%3-%4.png").arg(folder,what).arg(size.width()).arg(text));
        }
    };
    look("open");
    all[2]->setStalled(true,true);
    TabWindow::showTab(all[3]);
    w->keep(all[3],QString("The connection was lost. The session opens again as soon as that computer answers."));look("away");
    w->settle({});look("over");
    for (auto *v:std::as_const(all)) v->close();
    if (auto *rest=TabWindow::here()) rest->close();
    settle(6);
}
// For every size a window can have, and every size of text: nothing is cut off
// or wider than its place. Returns how much is.
static int checkSizes(const QString &only) {
    Saved::seed(Saved::Identity::Viewer,true);
    computer("Office-PC",'C');computer("LIVING-ROOM-MEDIA-CENTER-2",'B');computer("Studio Mac",'A');
    // As someone keeps them who has more than these.
    Mark one;one.group="At home";one.tags={"media","living room","one more tag that is long"};one.favorite=true;Mark::set(QByteArray(32,'B'),one);
    Mark two;two.tags={"linux"};Mark::set(QByteArray(32,'C'),two);
    // Only watching is only watching.
    Config all;all.control=all.audio=all.gamepads=all.hostMic=all.viewerMic=true;all.options.tools=allTools;
    const auto less=all.watching();
    if (less.control || less.audio || less.gamepads || less.hostMic || less.viewerMic || less.options.tools&(Files|Clipboard|Usb)) {
        ++found;qWarning()<<"Someone who may only watch gets more than the picture.";
    }
    for (int text:{100,125,150}) {
        ui::setTextSize(text);
        Home w;w.findChild<QLabel *>("device")->setToolTip("A computer with a rather long name");w.show();settle(4);
        if (text==100 && QString("shell").contains(only)) GalleryTest::shellMenu(w);
        const QList<QSize> sizes{{770,558},{860,600},{960,660},{1036,720},{1120,720},{1280,800},{1500,900},{1920,1080}};
        const auto look=[&](const QString &page) {
            for (const auto &size:sizes) {
                const auto name=QString("%1 at %2x%3, text %4").arg(page).arg(size.width()).arg(size.height()).arg(text);
                if (!name.contains(only)) continue;
                w.resize(size);settle(4);findCut(&w,name);
            }
        };
        look("home");w.showPage(1);look("share");w.showPage(2);
        for (auto *b:w.findChildren<QPushButton *>("section")) {b->click();look("settings "+b->text().toLower());}
        for (auto *b:w.findChildren<QPushButton *>("library")) {b->click();look("library "+b->text().toLower());}
        w.showPage(0);GalleryTest::eachMoment(w,look);
        if (QString("dialogs").contains(only) || only.contains("dialog")) {GalleryTest::eachDialog(w,text);GalleryTest::eachQuestion(w,text);}
        if (QString("shell").contains(only)) eachShell(text);
        if (QString("code").contains(only)) eachCode(text);
        if (QString("tabs").contains(only)) eachTabs(text);
    }
    ui::setTextSize(100);
    qInfo()<<found<<"places are too small";
    return found;
}
int main(int argc,char **argv) {
    qputenv("FLUXDESK_RELAY_ONLY","1");
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("FluxDesk");app.setApplicationVersion(FLUX_VERSION);
    const QString folder=app.arguments().value(1,"gallery"),only=app.arguments().value(2);
    if (folder!="--check") QDir().mkpath(folder);
    QTemporaryDir scratch;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,scratch.path());
    // This has the name of the app, and the login keychain would take it for the app itself.
    Secrets::setFolder(scratch.path()+"/secrets");
    QSettings().setValue("publicRelays",false);
    if (qEnvironmentVariableIsSet("FLUXDESK_LANGUAGE")) Language::start();
    styleApp();
    if (folder=="--check") return checkSizes(only)?1:0;
    int made=0;
    auto shoot=[&](QWidget *w,const QString &name) {
        settle();
        if (!name.contains(only)) return;
        findCut(w,name);
        if (!w->grab().save(folder+"/"+name+".png")) qFatal("Could not save %s",qPrintable(name));
        ++made;
    };
    struct Look {QString name;bool dark;QSize size;int text;bool strong;};
    const QList<Look> looks{{"light",false,{1120,720},100,false},{"dark",true,{1120,720},100,false},{"small",false,{770,558},100,false},
                            {"large",false,{1120,760},150,false},{"strong",false,{1120,720},115,true},{"strongdark",true,{770,558},100,true}};
    for (const auto &look:looks) {
        ui::setDarkMode(look.dark);ui::setTextSize(look.text);ui::setHighContrast(look.strong);
        for (bool returning:{false,true}) {
            QSettings().remove("outgoing");
            for (const auto &d:Saved::devices(false)) Saved::remove(d,false);
            if (returning) {
                Saved::seed(Saved::Identity::Viewer,true);
                computer("Office-PC",'C');computer("LIVING-ROOM-MEDIA-CENTER-2",'B');computer("Studio Mac",'A');
            }
            Home w;w.findChild<QLabel *>("device")->setToolTip("Tilaks Mac mini");
            w.resize(look.size);w.show();settle(6);
            const auto as=[&](const QString &page){return page+"-"+look.name;};
            if (!returning) {
                shoot(&w,as("home-first"));
                QLineEdit *field=nullptr;
                for (auto *f:w.findChildren<QLineEdit *>("embedded")) if (f->accessibleName()==tr("Code from the other computer")) field=f;
                field->setText("4821 0937 5515");shoot(&w,as("home-typo"));field->clear();
                w.showPage(1);shoot(&w,as("share"));
                w.showPage(2);
                for (auto *b:w.findChildren<QPushButton *>("section")) {b->click();shoot(&w,as("settings-"+b->text().toLower()));}
                continue;
            }
            for (int i=0;i<80;++i) {QThread::msleep(5);settle(1);}
            shoot(&w,as("home"));
            named(w,"library",tr("Computers"))->click();shoot(&w,as("computers"));
            named(w,"library",tr("History"))->click();shoot(&w,as("history"));
            named(w,"help")->click();settle();
            if (auto *help=w.findChild<QDialog *>()) {shoot(help,as("help"));help->reject();settle();}
            w.showPage(0);
            auto *check=new ConnectionCheck(RelayAccess::Disabled,true,&w);check->show();
            for (int i=0;i<100;++i) {QThread::msleep(5);settle(1);}
            shoot(check,as("check"));delete check;
#ifdef Q_OS_MACOS
            {AccessGuide guide(true,&w);guide.show();shoot(&guide,as("guide"));}
#endif
        }
    }
    qInfo()<<made<<"pictures in"<<folder;
}
