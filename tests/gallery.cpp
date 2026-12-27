// Pictures of the main window for looking at the design: every page in both
// themes, a small window, large text and strong contrast.
//   FluxGallery -platform offscreen <folder> [part of a name]
// With --check instead of a folder it is a test: at many window and text sizes,
// is anything cut off, or wider than its place?
// FLUXDESK_LANGUAGE=de in the environment takes them in German.
// It uses settings of its own, made-up computers and no network.
#include "entrance.h"
#include "home.h"
#include "code.h"
#include "guide.h"
#include "language.h"
#include "parts.h"
#include "link.h"
#include "saveddevices.h"
#include <QAbstractButton>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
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
static void findCut(QWidget *window,const QString &name) {
    for (auto *area:window->findChildren<QScrollArea *>()) if (area->isVisibleTo(window) && area->widget() && area->widget()->width()>area->viewport()->width()) {
        ++found;qWarning().noquote()<<"WIDE"<<name<<area->widget()->width()<<"in"<<area->viewport()->width();
        for (auto *w:area->widget()->findChildren<QWidget *>()) if (w->isVisibleTo(window) && w->minimumSizeHint().width()>area->viewport()->width()-40)
            qWarning().noquote()<<"    "<<w->metaObject()->className()<<w->objectName()<<w->minimumSizeHint()<<w->property("text").toString().left(50);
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
        if (!words.isEmpty()) ++found;
        if (!words.isEmpty()) qWarning().noquote()<<"CUT"<<name<<w->objectName()<<w->size()<<"needs"<<w->sizeHint()<<words.left(60);
    }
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
}; }
// Windows of their own size, for computers that are reached by their address.
void flux::GalleryTest::eachDialog(Home &w,int text) {
    const auto look=[&](const QPointer<QDialog> &dialog,const QString &name) {
        if (!dialog) {++found;qWarning().noquote()<<"No dialog for"<<name;return;}
        settle(6);findCut(dialog,QString("%1, text %2").arg(name).arg(text));
        dialog->close();settle(6);
    };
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
// For every size a window can have, and every size of text: nothing is cut off
// or wider than its place. Returns how much is.
static int checkSizes(const QString &only) {
    Saved::seed(Saved::Identity::Viewer,true);
    computer("Office-PC",'C');computer("LIVING-ROOM-MEDIA-CENTER-2",'B');computer("Studio Mac",'A');
    // Only watching is only watching.
    Config all;all.control=all.audio=all.gamepads=all.hostMic=all.viewerMic=true;all.options.tools=allTools;
    const auto less=all.watching();
    if (less.control || less.audio || less.gamepads || less.hostMic || less.viewerMic || less.options.tools&(Files|Clipboard|Usb)) {
        ++found;qWarning()<<"Someone who may only watch gets more than the picture.";
    }
    for (int text:{100,125,150}) {
        ui::setTextSize(text);
        Home w;w.findChild<QLabel *>("device")->setToolTip("A computer with a rather long name");w.show();settle(4);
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
        if (QString("dialogs").contains(only) || only.contains("dialog")) GalleryTest::eachDialog(w,text);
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
