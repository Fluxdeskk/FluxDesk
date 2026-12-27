// Managed settings from a workspace profile, enforced on this computer. Uses
// temporary settings and a seeded profile. It connects to nothing.
#include "managed.h"
#include "collaboration.h"
#include "design.h"
#include "home.h"
#include "team.h"
#include "vnc.h"
#include "workspace.h"
#include <QApplication>
#include <QCheckBox>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
const QString origin="https://studio.example.org";
void seed(const QJsonObject &settings,const QStringList &locked) {
    QSettings prefs;
    prefs.setValue("managed/settings",QString::fromUtf8(QJsonDocument(settings).toJson(QJsonDocument::Compact)));
    prefs.setValue("managed/locked",locked);prefs.setValue("managed/origin",origin);
    prefs.setValue("managed/version",QString(64,'a'));prefs.setValue("managed/profile","Studio");
}
QCheckBox *box(QWidget &window,const QString &text) {
    for (auto *b:window.findChildren<QCheckBox *>()) if (b->text()==text) return b;
    throw std::runtime_error(("Missing check box "+text).toStdString());
}
// Malformed values from a workspace never reach the settings.
void received() {
    QStringList errors;
    const auto good=Managed::accept(QJsonObject{{"fileSharing",false},{"invitationMinutes",5},{"watermark","  Studio\tdesk  "},
        {"relays",QJsonArray{"https://relay1.example.org/","https://relay2.example.org:8443"}},{"jobs","diagnostics"},
        {"archiveRecordings",true},{"recordSessions",true},{"locked",QJsonArray{"fileSharing"}}},errors);
    check(errors.isEmpty() && good["watermark"].toString()=="Studio desk" && good["invitationMinutes"].toInt()==5 && !good.contains("locked")
          && good["relays"].toArray()==QJsonArray({"https://relay1.example.org","https://relay2.example.org:8443"}),"valid profile");
    const QList<QJsonObject> bad{
        {{"savedAccess","no"}},{{"personal",1}},{{"invitationMinutes",0}},{{"invitationMinutes",11}},{{"invitationMinutes",2.5}},
        {{"invitationMinutes","5"}},{{"watermark",QJsonArray{"x"}}},{{"watermark",QString(97,'x')}},{{"jobs","all"}},
        {{"relays","https://relay.example.org"}},{{"relays",QJsonArray{"http://relay.example.org"}}},
        {{"relays",QJsonArray{"https://relay.example.org/path"}}},{{"relays",QJsonArray{"https://user@relay.example.org"}}},
        {{"relays",QJsonArray{"https://relay.example.org/?q"}}},{{"relays",QJsonArray{"https://a.example,https://b.example"}}},
        {{"relays",QJsonArray{"https://relay.example.org","https://relay.example.org/"}}},{{"relays",QJsonArray{5}}},
        {{"unknownKey",true}}};
    for (const auto &item:bad) {
        errors.clear();
        check(Managed::accept(item,errors).isEmpty() && errors.size()==1,"malformed profile value");
    }
    QJsonArray many;
    for (int i=0;i<9;++i) many.append(QString("https://r%1.example.org").arg(i));
    errors.clear();
    check(Managed::accept({{"relays",many}},errors).isEmpty() && errors.size()==1,"too many relays");
}
void values() {
    seed({{"fileSharing",false},{"clipboardSync",false},{"savedAccess",false},{"personal",false},{"history",false},
          {"invitationMinutes",5},{"watermark","Studio"},{"allowInternet",false}},
         {"fileSharing","clipboardSync","savedAccess","personal","invitationMinutes","watermark","allowInternet"});
    check(Managed::denied("fileSharing") && Managed::denied("clipboardSync") && Managed::denied("savedAccess")
          && Managed::denied("personal") && !Managed::denied("history") && Managed::deniedTools()==(Files|Clipboard),"denied grants");
    const auto defaults=Managed::shareDefaults();
    check(defaults.invitationSeconds==300 && defaults.watermark=="Studio","share defaults");
    ShareOptions options;options.tools=Chat|Files|Clipboard|Board;options.invitationSeconds=600;options.watermark="Mine";
    Managed::enforce(options);
    check(options.tools==(Chat|Board) && options.invitationSeconds==300 && options.watermark=="Studio","locked share options");
    // Without Personal, only the workspace that sent the profile can be used, as with a machine policy.
    Team team(nullptr),policy(nullptr,"https://policy.example.org");
    check(team.managed() && team.managedOrigin()==origin && team.permitsOrigin(QUrl(origin))
          && !team.permitsOrigin(QUrl("https://other.example.org")) && !team.permitsOrigin(QUrl("https://studio.example.org.evil.test")),"profile origin");
    check(policy.managedOrigin()=="https://policy.example.org" && !policy.permitsOrigin(QUrl(origin)),"machine policy wins");
    // An unlocked false leaves the choice with the person.
    seed({{"fileSharing",false},{"savedAccess",false},{"invitationMinutes",3},{"watermark","Desk"}},{});
    options={};options.tools=Files;Managed::enforce(options);
    check(!Managed::deniedTools() && !Managed::denied("savedAccess") && Managed::requiredOrigin().isNull() && options.tools==Files
          && options.invitationSeconds==600 && options.watermark.isEmpty() && Managed::shareDefaults().invitationSeconds==180,"unlocked values");
    check(!Team(nullptr).managed(),"personal without a lock");
}
void relays() {
    seed({{"relays",QJsonArray{"https://relay1.example.org","https://relay2.example.org:8443"}}},{});
    // A relay list of the computer itself wins over the profile.
    qputenv("FLUXDESK_RELAY_URL","https://machine.example.org");
    Managed::startRelays();
    check(!Managed::profileRelays() && qgetenv("FLUXDESK_RELAY_URL")=="https://machine.example.org","machine relays");
    qunsetenv("FLUXDESK_RELAY_URL");
    Managed::startRelays();
    check(Managed::profileRelays() && qgetenv("FLUXDESK_RELAY_URL")=="https://relay1.example.org,https://relay2.example.org:8443","profile relays");
    qunsetenv("FLUXDESK_RELAY_URL");
}
// What a person sees: locked choices are disabled with one explanation.
void windows() {
    seed({},{});
    Home home;home.show();QApplication::processEvents();
    auto *files=home.findChild<QCheckBox *>("fileSharing");
    auto *internet=home.findChild<QCheckBox *>("publicRelays");
    check(files && files->isEnabled() && internet && internet->isEnabled(),"open without a profile");
    QSettings().setValue("publicRelays",true);
    seed({{"fileSharing",false},{"savedAccess",false},{"allowInternet",false},{"clipboardSync",false}},
         {"fileSharing","savedAccess","allowInternet","clipboardSync"});
    QSettings().setValue("publicRelays",false);
    // The profile changes while the window is open.
    auto *team=home.findChild<Team *>();
    check(team && team->device(),"home team");
    emit team->device()->profileChanged();
    QApplication::processEvents();
    check(!files->isEnabled() && !files->isChecked() && files->toolTip()=="Set by your workspace.","file sharing locked");
    check(!internet->isEnabled() && !internet->isChecked() && internet->toolTip()=="Set by your workspace.","internet locked");
    auto *devices=home.findChild<QPushButton *>("allowedDevices");
    check(devices && devices->menu() && devices->menu()->actions().value(0) &&
          devices->menu()->actions().value(0)->text().contains("Set by your workspace"),"saved access off");
    // Session options show the locked tools and values, and keep them.
    seed({{"fileSharing",false},{"clipboardSync",false},{"invitationMinutes",4},{"watermark","Studio"}},
         {"fileSharing","clipboardSync","invitationMinutes","watermark"});
    bool inspected=false;
    QTimer::singleShot(0,[&]{
        auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto boxes=dialog->findChildren<QCheckBox *>();
        auto numbers=dialog->findChildren<QSpinBox *>();
        auto fields=dialog->findChildren<QLineEdit *>();
        auto *ttl=*std::find_if(numbers.begin(),numbers.end(),[](QSpinBox *n){return !n->isEnabled();});
        auto *mark=*std::find_if(fields.begin(),fields.end(),[](QLineEdit *f){return f->placeholderText()=="Optional visible text";});
        inspected=std::count_if(numbers.begin(),numbers.end(),[](QSpinBox *n){return !n->isEnabled();})==1 && ttl->value()==4
            && ttl->toolTip()=="Set by your workspace." && !mark->isEnabled() && mark->text()=="Studio"
            && std::count_if(boxes.begin(),boxes.end(),[](QCheckBox *b){return !b->isEnabled() && b->toolTip()=="Set by your workspace.";})==2;
        dialog->accept();
    });
    auto options=Managed::shareDefaults();options.tools=Files|Chat;
    configureShare(nullptr,options,511);
    check(inspected && !(options.tools&(Files|Clipboard)) && options.invitationSeconds==240 && options.watermark=="Studio","session options");
    // Both roles drop the tools the profile turned off.
    Link link;
    Collaboration tools(&link,false);
    tools.openTools(Files|Chat);
    check(tools.enabled() && !tools.canBrowseFiles() && tools.fileAction().isEmpty(),"viewer tools");
    tools.openTools(Files|Clipboard);
    check(!tools.enabled(),"only denied tools");
    {
        VncWindow vnc("127.0.0.1",1);
        check(box(vnc,"Share clipboard")->toolTip()=="Set by your workspace.","VNC clipboard");
    }
    // Removing the device listing ends the profile, and the window follows.
    team->device()->forget();
    QApplication::processEvents();
    check(files->isEnabled() && internet->isEnabled() && !Managed::deniedTools() && QSettings().value("managed/settings").isNull(),"forget profile");
}
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    QTemporaryDir temp;
    if (!temp.isValid()) return 2;
    app.setOrganizationName("FluxDesk");app.setApplicationName("ProfileTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    qunsetenv("FLUXDESK_RELAY_URL");qunsetenv("FLUXDESK_PUBLIC_RELAYS");
    styleApp();
    try {
        received();values();relays();windows();
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    qInfo()<<"Managed profile values, locks and windows passed";
    return 0;
}
