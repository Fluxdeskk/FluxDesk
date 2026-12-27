#include "agentsetup.h"
#include "brandinfo.h"
#include "log.h"
#include "mcp.h"
#include "update.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <memory>
#include <optional>

namespace flux {
namespace {
const QString told=QStringLiteral("agents/claude"); // How the entry that this app made starts it.
// What Claude Code starts and reaches for this person. Nothing if it cannot be read.
std::optional<QJsonObject> entries() {
    const auto folder=qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    QFile file(!AgentSetup::settings.isEmpty()?AgentSetup::settings:(folder.isEmpty()?QDir::homePath():folder)+"/.claude.json");
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto all=QJsonDocument::fromJson(file.readAll());
    if (!all.isObject()) return {};
    return all.object().value("mcpServers").toObject();
}
// Qt takes letters such as ü apart when it starts a program on a Mac.
QString whole(const QStringList &way) {return way.join('\n').normalized(QString::NormalizationForm_C);}
QStringList wayOf(const QJsonObject &entry) {
    QStringList way{entry["command"].toString()};
    for (const auto &a:entry["args"].toArray()) way<<a.toString();
    return way;
}
bool leadsHere(const QJsonObject &entry) {
    if (whole(wayOf(entry))==whole(AgentSetup::connector())) return true;
    // One made by hand over HTTP, unless its key is an old one.
    return entry["url"].toString()==McpServer::endpoint(McpServer::port()) &&
           entry["headers"].toObject()["Authorization"].toString()=="Bearer "+McpServer::key();
}
// Whether it is, or once was, a way to this app. Anything else of the same name
// belongs to the person, such as a FluxDesk on another computer.
bool ours(const QJsonObject &entry,const QString &made) {
    const auto way=wayOf(entry);
    if (whole(way)==made) return true;
    const auto program=[](const QString &path){return QString(path).replace('\\','/').section('/',-1);};
    if (way.size()==2 && way[1]=="--mcp" && program(way[0])==program(AgentSetup::connector()[0])) return true;
    const QUrl url(entry["url"].toString());
    return (url.host()=="127.0.0.1" || url.host()=="localhost") && url.path()=="/mcp";
}
// An app that was not started from a terminal does not know these folders.
QStringList folders() {
    const auto home=QDir::homePath();
#ifdef Q_OS_WIN
    return {home+"/.local/bin",qEnvironmentVariable("APPDATA")+"/npm",qEnvironmentVariable("LOCALAPPDATA")+"/Programs/claude"};
#else
    return {home+"/.local/bin",home+"/.claude/local",home+"/.npm-global/bin",home+"/bin","/opt/homebrew/bin","/usr/local/bin"};
#endif
}
}
QString AgentSetup::claude() {
    if (!program.isEmpty()) return program;
    const auto found=QStandardPaths::findExecutable("claude",folders());
    return found.isEmpty()?QStandardPaths::findExecutable("claude"):found;
}
QStringList AgentSetup::connector() {
    if (const auto flatpak=qEnvironmentVariable("FLATPAK_ID");!flatpak.isEmpty()) return {"flatpak","run",flatpak,"--mcp"};
    const auto image=qEnvironmentVariable("APPIMAGE");
#ifdef Q_OS_MACOS
    // An app that was never moved out of Downloads runs in a temporary place.
    const QFileInfo exe(QCoreApplication::applicationFilePath());
    const auto bundle=QFileInfo(exe.absolutePath()+"/../..").canonicalFilePath();
    if (bundle.endsWith(".app")) return {MacUpdate::original(bundle)+"/Contents/MacOS/"+exe.fileName(),"--mcp"};
#endif
    return {QDir::toNativeSeparators(image.isEmpty()?QCoreApplication::applicationFilePath():image),"--mcp"};
}
QString AgentSetup::name() {
    const auto name=QString::fromUtf8(brand::id).section('.',-1).toLower();
#ifdef FLUX_LITE
    return name+"-lite";
#else
    return name;
#endif
}
bool AgentSetup::known() {
    const auto list=entries();
    return list && std::any_of(list->begin(),list->end(),[](const QJsonValue &entry){return leadsHere(entry.toObject());});
}
void AgentSetup::settle(bool wanted,bool now) {
    if (!allowed) return;
    on=wanted;asked=wanted && (asked || now);
    if (busy) again=true;
    else work();
}
void AgentSetup::work() {
    again=false;
    const auto made=QSettings().value(told).toString();
    const auto list=entries();
    const bool there=list && list->contains(name()),wanted=on;
    const bool mine=there && ours(list->value(name()).toObject(),made);
    if (wanted && known()) {asked=false;return;}
    // Taken out of Claude Code by hand: it stays out until the switch is used again.
    if (wanted && !asked && !there && made==whole(connector())) return;
    if (wanted && there && !mine) {
        asked=false;
        qCInfo(lcApp).noquote()<<"Claude Code has something else called"<<name()+". It is left alone.";
        return;
    }
    if (!wanted && made.isEmpty()) return; // Not made by this app.
    if (!wanted && list && !mine) return QSettings().remove(told); // Gone already, or replaced by hand.
    if (claude().isEmpty()) return; // Looked for again at the next start.
    asked=false;busy=true;
    const auto finish=[this] {
        busy=false;
        emit changed();
        if (again) work();
    };
    const auto add=[this,finish] {
        run(QStringList{"mcp","add","--scope","user",name(),"--"}+connector(),[finish](bool ok,const QString &said) {
            if (ok) {
                QSettings().setValue(told,whole(connector()));
                qCInfo(lcApp)<<"Claude Code on this computer knows this app now.";
            } else qCWarning(lcApp).noquote()<<"Claude Code could not be told about this app:"<<said.simplified().left(300);
            finish();
        });
    };
    if (wanted && !there) return add();
    // One with this name that leads elsewhere is from another version or port.
    run({"mcp","remove","--scope","user",name()},[wanted,add,finish](bool ok,const QString &said) {
        if (wanted) return add();
        const auto left=entries();
        if (left?!left->contains(name()):ok) {
            QSettings().remove(told);
            qCInfo(lcApp)<<"Claude Code no longer has an entry for this app.";
        } else qCWarning(lcApp).noquote()<<"Claude Code still has an entry for this app. It is tried again at the next start:"<<said.simplified().left(300);
        finish();
    });
}
void AgentSetup::run(const QStringList &arguments,std::function<void(bool ok,QString said)> done) {
    auto *p=new QProcess(this);
    auto place=QProcessEnvironment::systemEnvironment();
    place.insert("PATH",(QStringList{QFileInfo(claude()).absolutePath()}+folders()).join(QDir::listSeparator())+QDir::listSeparator()+place.value("PATH"));
    p->setProcessEnvironment(place);p->setWorkingDirectory(QDir::homePath());
    p->setProcessChannelMode(QProcess::MergedChannels);p->setStandardInputFile(QProcess::nullDevice());
    auto over=std::make_shared<bool>(false);
    const auto end=[p,done=std::move(done),over](bool ok) {
        if (std::exchange(*over,true)) return;
        const auto said=QString::fromUtf8(p->readAll());
        p->deleteLater();
        done(ok,said);
    };
    connect(p,&QProcess::finished,this,[end](int code,QProcess::ExitStatus how){end(how==QProcess::NormalExit && !code);});
    connect(p,&QProcess::errorOccurred,this,[end](QProcess::ProcessError e){if (e==QProcess::FailedToStart) end(false);});
    QTimer::singleShot(30000,p,[p]{p->kill();});
    p->start(claude(),arguments);
}
}
