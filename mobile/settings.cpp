#include "settings.h"
#include "language.h"
#include "brandinfo.h"
#include "design.h"
#include "lastseen.h"
#include "phonewidgets.h"
#include "relays.h"
#include "relaysheet.h"
#include "stats.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QTextEdit>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace flux {
namespace {
Group *group(QVBoxLayout *page,const QString &title) {
    page->addSpacing(22);page->addWidget(phoneText("field",title));page->addSpacing(8);
    auto *g=new Group;page->addWidget(g);
    return g;
}
Toggle *choice(Group *g,const QString &text,const QString &about,const QString &name,const QString &key) {
    auto *t=new Toggle(text,about);t->setObjectName(name);t->setChecked(QSettings().value(key,true).toBool());g->add(t);
    QObject::connect(t,&QCheckBox::toggled,t,[key](bool on){QSettings().setValue(key,on);});
    return t;
}
// A question with two or three answers side by side.
Segments *pick(Group *g,const QString &title,const QStringList &names,int now,QLabel **about=nullptr) {
    auto *w=new QWidget;auto *v=new QVBoxLayout(w);v->setContentsMargins(16,14,16,16);v->setSpacing(10);
    v->addWidget(phoneText("rowTitle",title));
    auto *s=new Segments(names,now);v->addWidget(s);
    if (about) {*about=phoneText("note");v->addWidget(*about);}
    g->add(w);
    return s;
}
}
void Settings::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    for (const auto &look:std::as_const(looks)) look();
}
Settings::Settings(Stats *stats,QWidget *parent) : QWidget(parent) {
    auto *page=new QVBoxLayout(this);page->setContentsMargins(20,16,20,28);page->setSpacing(0);
    page->addWidget(phoneText("title",tr("Settings")));

    auto *g=group(page,tr("Touch"));
    QLabel *means=nullptr;
    auto *touch=pick(g,tr("One finger"),{tr("Moves the pointer"),tr("Touches directly")},QSettings().value("touchMode","trackpad").toString()=="trackpad"?0:1,&means);
    touch->setObjectName("touchMode");
    const auto explain=[means](int mode){means->setText(mode?tr("A tap clicks exactly where you touch. Good for large buttons and for tablets."):
                                                            tr("The screen works like the trackpad of a laptop, and a tap clicks where the pointer is."));};
    explain(touch->current());
    looks.append([touch]{touch->choose(QSettings().value("touchMode","trackpad").toString()=="trackpad"?0:1);});
    connect(touch,&Segments::chosen,this,[explain](int mode){QSettings().setValue("touchMode",mode?"direct":"trackpad");explain(mode);});
    choice(g,tr("Keys below the picture"),tr("Ctrl, Alt, Esc, arrows, F1 to F12 and more"),"touchKeys","touchKeys");
    choice(g,tr("Vibrate on a long touch"),{},"vibrate","vibrate");

    g=group(page,tr("Sessions"));
    choice(g,tr("Share the clipboard"),tr("Copy on one device and paste on the other, if the other computer allows it"),"shareClipboardAlways","shareClipboard");
    choice(g,tr("Keep the screen on"),{},"keepScreenOn","keepScreenOn");
    connect(choice(g,tr("Use a relay if needed"),tr("Encrypted, for networks that allow no direct connection. Without it some computers are out of reach."),"publicRelays","publicRelays"),
            &QCheckBox::toggled,this,&Settings::relaysChanged);
    auto *which=new Row(tr("Relays"));which->setObjectName("relays");which->setOpens(true);g->add(which);
    looks.append([which]{which->setValue(Relays::fixed()?tr("Set on this device"):Relays::summary(Relays::settings()));});
    connect(which,&QPushButton::clicked,this,[this,which]{
        if (Relays::fixed()) return;
        openRelaySheet(window(),false,[this,which](bool){which->setValue(Relays::summary(Relays::settings()));emit relaysChanged();});
    });

    g=group(page,tr("Home screen"));
    devices=new Row(tr("Your other devices"));devices->setObjectName("settingsDevices");devices->setOpens(true);g->add(devices);
    connect(devices,&QPushButton::clicked,this,&Settings::devicesRequested);
    auto *pictures=new Toggle(tr("Show screens"),tr("A small picture of each computer's screen as you last saw it. It stays on this device."));
    pictures->setObjectName("screenPictures");pictures->setChecked(LastSeen::wanted());g->add(pictures);
    connect(pictures,&QCheckBox::toggled,this,[this](bool on){LastSeen::setWanted(on);emit picturesChanged();});
    auto *theme=pick(g,tr("Appearance"),{tr("Automatic"),tr("Light"),tr("Dark")},ui::followsSystem()?0:ui::darkMode()?2:1);
    theme->setObjectName("theme");
    connect(theme,&Segments::chosen,this,[](int choice){if (choice) ui::setDarkMode(choice==2);else ui::followSystem();});

    for (const auto &[name,key]:{std::pair("touchKeys","touchKeys"),std::pair("vibrate","vibrate"),std::pair("shareClipboardAlways","shareClipboard"),
                                 std::pair("keepScreenOn","keepScreenOn"),std::pair("publicRelays","publicRelays")})
        looks.append([t=findChild<Toggle *>(name),key]{t->setChecked(QSettings().value(key,true).toBool());});

    if (stats->available()) {
        g=group(page,tr("Privacy"));
        auto *share=new Toggle(tr("Share anonymous usage statistics"),tr("The version, your system and the processor type, on days you use it. Never names, device IDs or anything about your sessions."));
        share->setObjectName("shareStatistics");share->setChecked(Stats::on());g->add(share);
        connect(share,&QCheckBox::toggled,stats,&Stats::choose);
        connect(stats,&Stats::chosen,share,[share](bool on){const QSignalBlocker quiet(share);share->setChecked(on);});
    }
    page->addSpacing(22);
    g=new Group;page->addWidget(g);
    auto *language=new Row(tr("Language"));language->setObjectName("openLanguage");language->setOpens(true);
    for (const auto &l:Language::all()) if (l.code==Language::current()) language->setValue(l.name);
    g->add(language);
    connect(language,&QPushButton::clicked,this,&Settings::languageRequested);
    auto *about=new Row(tr("About %1").arg(QString::fromUtf8(brand::name)));about->setObjectName("openAbout");about->setValue(QCoreApplication::applicationVersion());about->setOpens(true);
    g->add(about);
    connect(about,&QPushButton::clicked,this,&Settings::aboutRequested);
    page->addSpacing(18);page->addWidget(phoneMaker());
    page->addStretch(1);
}
void Settings::tellDevices(const QStringList &names,bool personal) {
    devices->setVisible(personal);
    devices->setNote(names.isEmpty()?tr("Show the same list of computers on all of them"):names.join(", "));
}
About::About(QWidget *parent) : QWidget(parent),pages(new QStackedWidget),text(new QTextEdit) {
    setObjectName("pageArea");setAttribute(Qt::WA_StyledBackground);
    auto *outer=new QVBoxLayout(this);outer->setContentsMargins(0,10,0,0);outer->setSpacing(0);
    const auto product=QString::fromUtf8(brand::name);
    QPushButton *arrow=nullptr;
    auto *top=phoneHeader(tr("About"),arrow);static_cast<QHBoxLayout *>(top->layout())->setContentsMargins(10,0,20,0);outer->addWidget(top);
    title=top->findChild<QLabel *>("pageTitle");
    connect(arrow,&QPushButton::clicked,this,[this]{if (!back()) emit closed();});
    outer->addWidget(pages,1);

    auto *list=new QWidget;pages->addWidget(phonePage(list));
    auto *v=new QVBoxLayout(list);v->setContentsMargins(20,26,20,28);v->setSpacing(0);
    auto *logo=new QLabel;logo->setPixmap(ui::logo(34));logo->setAccessibleName(product);v->addWidget(logo);v->addSpacing(12);
    v->addWidget(phoneText("rowTitle",brand::madeBy()));v->addSpacing(2);
    v->addWidget(phoneText("body",tr("Version %1").arg(QCoreApplication::applicationVersion())));v->addSpacing(4);
    v->addWidget(phoneText("body",tr("© 2026 The FluxDesk authors. Free software you may share under AGPL 3.0, without warranty.")));
    auto *g=group(v,tr("Project"));
    for (const auto &[name,url]:{std::pair(tr("Website"),"https://fluxdeskk.github.io/"),std::pair(tr("Source code"),"https://github.com/Fluxdeskk/FluxDesk")}) {
        auto *row=new Row(name);row->setValue(QUrl(url).host());row->setOpens(true);g->add(row);
        connect(row,&QPushButton::clicked,this,[url=QUrl(url)]{QDesktopServices::openUrl(url);});
    }
    // The notices that mobile/mobile.cmake puts into the app.
    const QDir notices("assets:/licenses");
    QList<std::pair<QString,QString>> found;
    for (const auto &[file,name]:{std::pair("LICENSE",tr("FluxDesk license")),std::pair("NOTICE",tr("Notice")),std::pair("Components",tr("Components")),
                                  std::pair("Internet",tr("Network libraries")),std::pair("OpenSSL",QString("OpenSSL")),std::pair("LZ4",QString("LZ4")),std::pair("miniaudio",QString("miniaudio")),
                                  std::pair("Geist",QString("Geist")),std::pair("LGPL-3.0",tr("GNU LGPL 3.0")),std::pair("GPL-3.0",tr("GNU GPL 3.0"))})
        if (notices.exists(QString(file)+".txt")) found.append({name,notices.filePath(QString(file)+".txt")});
    if (!found.isEmpty()) {
        g=group(v,tr("Licenses"));
        for (const auto &[name,file]:std::as_const(found)) {
            auto *row=new Row(name);row->setOpens(true);g->add(row);
            connect(row,&QPushButton::clicked,this,[this,name,file]{read(name,file);});
        }
    }
    v->addStretch(1);
    text->setObjectName("notices");text->setReadOnly(true);text->setFrameShape(QFrame::NoFrame);
    text->setAcceptRichText(false);text->setTextInteractionFlags(Qt::NoTextInteraction);scrollByFinger(text);
    pages->addWidget(text);
}
void About::read(const QString &name,const QString &file) {
    QFile from(file);
    text->setPlainText(from.open(QIODevice::ReadOnly)?QString::fromUtf8(from.readAll()):QString());
    title->setText(name);pages->setCurrentIndex(1);slideIn(text,28);
}
bool About::back() {
    if (!pages->currentIndex()) return false;
    title->setText(tr("About"));pages->setCurrentIndex(0);slideIn(pages->currentWidget(),-28);
    return true;
}
}
