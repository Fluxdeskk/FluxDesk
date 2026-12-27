#include "errands.h"
#include "log.h"
#include "managed.h"
#include "ssh.h"
#include "workspace.h"
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QRegularExpression>

namespace flux {
namespace {
constexpr qint64 rests=5*60*1000;       // How long a connection waits for more to do.
constexpr qint64 remembered=60*60*1000; // And a job that ended for somebody to look.
constexpr int mostJobs=16,mostText=256*1024;
qint64 now() {return QDateTime::currentMSecsSinceEpoch();}
// The end counts most, and the beginning says what it was.
void append(QString &to,const QString &more) {
    to+=more;
    if (to.size()<=mostText) return;
    const auto much=to.size()-mostText;
    to.replace(mostText/4,much,QString("\n[%1 characters left out]\n").arg(much));
}
}
struct Errands::Order {
    int job=0;
    QString rule; // Of a copy, for a name that is taken.
    std::function<quint32(SshSession &)> send;
    std::function<void(SshSession &,quint32)> stop;
    quint32 id=0; // Once it was sent.
};
struct Errands::Line {
    SshHost host;
    std::unique_ptr<SshSession,void(*)(SshSession *)> ssh{nullptr,[](SshSession *s){s->close();s->deleteLater();}};
    bool ready=false;
    qint64 used=0;
    QList<Order> orders; // What waits for the connection or goes on.
    Order *of(quint32 id) {for (auto &o:orders) if (o.id && o.id==id) return &o;return nullptr;}
};
Errands::Errands(QObject *parent):QObject(parent) {
    idle.setInterval(30000);
    connect(&idle,&QTimer::timeout,this,&Errands::tidy);
}
Errands::~Errands()=default;
bool Errands::windows(const SshHost &there) {return there.system==1;} // As in Saved::Device.
QList<SshHost> Errands::computers() {
    auto list=SshHosts::devices();
    list.removeIf([](const SshHost &h){return !h.own;});
    return list;
}
const Errands::Job *Errands::job(int number) const {return all.value(number).get();}
QList<int> Errands::jobs() const {auto list=all.keys();std::sort(list.begin(),list.end());return list;}
std::pair<QString,QString> Errands::news(int number) {
    const auto j=all.value(number);
    return j?std::pair{std::exchange(j->out,{}),std::exchange(j->err,{})}:std::pair<QString,QString>{};
}
Errands::Line *Errands::connection(const SshHost &there,QString *why) {
    if (SshHosts::denied(why)) return nullptr;
    if (const auto it=lines.constFind(there.device);it!=lines.cend()) return it->get();
    const auto settings=there.settings(why);
    if (settings.isEmpty()) return nullptr;
    auto l=std::make_shared<Line>();
    l->host=there;l->ssh.reset(new SshSession(this));l->used=now();
    auto *ssh=l->ssh.get();
    const auto key=there.device;
    connect(ssh,&SshSession::stateChanged,this,[this,key](const QString &state,const QString &text,const QJsonObject &){
        const auto l=lines.value(key);
        if (!l) return;
        if (state=="ready") {
            l->ready=true;
            for (auto &o:l->orders) if (!o.id) o.id=o.send(*l->ssh);
        } else if (state!="connecting") {
            // Commands are not run twice, so nothing waits for it to come back.
            QTimer::singleShot(0,this,[this,key,text]{drop(key,text);});
        }
    });
    // Nobody is there to answer. Files have a rule, so what is asked all the same
    // is about a name that this very copy took before: that one stays.
    connect(ssh,&SshSession::question,this,[this,key,ssh](const QJsonObject &question){
        if (question["type"]!="exists") return ssh->answer(question,{{"cancel",true}});
        const auto l=lines.value(key);
        const auto *o=l?l->of(quint32(question["files"].toDouble())):nullptr;
        ssh->answer(question,{{"choice",QString(o && o->rule=="skip"?"skip":"keep")},{"all",false}});
    });
    connect(ssh,&SshSession::ran,this,[this,key](quint32 id,const QJsonObject &news){
        const auto l=lines.value(key);
        auto *o=l?l->of(id):nullptr;
        const auto j=o?all.value(o->job):nullptr;
        if (!j) return;
        append(j->out,news["out"].toString());append(j->err,news["err"].toString());
        if (news["state"]!="ended") return void(emit changed(j->number));
        j->status=news["status"].toInt(-1);j->signal=news["signal"].toString();
        end(j->number,news["error"].toString());
    });
    connect(ssh,&SshSession::filesProgress,this,[this,key](quint32 id,const QJsonObject &progress){
        const auto l=lines.value(key);
        auto *o=l?l->of(id):nullptr;
        if (const auto j=o?all.value(o->job):nullptr;j && progress.contains("moved")) {j->files=progress;emit changed(j->number);}
    });
    connect(ssh,&SshSession::filesDone,this,[this,key](quint32 id,const QJsonObject &reply){
        const auto l=lines.value(key);
        auto *o=l?l->of(id):nullptr;
        const auto j=o?all.value(o->job):nullptr;
        if (!j) return;
        j->files=reply;
        end(j->number,reply["error"].toString());
    });
    if (!ssh->open(settings)) {
        if (why) *why="The connection to "+there.title()+" could not be opened.";
        return nullptr;
    }
    Workspace::log("SSH",there.title());
    lines.insert(key,l);
    idle.start();
    return l.get();
}
int Errands::begin(const SshHost &there,const QString &what,std::function<quint32(SshSession &)> send,std::function<void(SshSession &,quint32)> stop,QString *why,const QString &rule) {
    int busy=0;
    for (const auto &j:std::as_const(all)) busy+=!j->over;
    if (busy>=mostJobs) {
        if (why) *why=QString("%1 jobs are running already. Wait for one or stop one.").arg(busy);
        return 0;
    }
    auto *l=connection(there,why);
    if (!l) return 0;
    auto j=std::make_shared<Job>();
    j->number=next++;j->computer=there.title();j->what=what;j->began=now();
    all.insert(j->number,j);
    Order o{j->number,rule,std::move(send),std::move(stop),0};
    if (l->ready) o.id=o.send(*l->ssh);
    l->orders.append(std::move(o));l->used=now();
    qCInfo(lcApp).noquote()<<QString("Job %1 of an AI agent on %2: %3.").arg(j->number).arg(j->computer,j->what);
    return j->number;
}
void Errands::end(int number,const QString &problem) {
    const auto j=all.value(number);
    if (!j || j->over) return;
    j->over=true;j->ended=now();j->problem=j->stopped && !problem.isEmpty()?QString("It was stopped."):problem;
    for (const auto &l:std::as_const(lines)) if (l->orders.removeIf([number](const Order &o){return o.job==number;})) l->used=now();
    qCInfo(lcApp).noquote()<<QString("Job %1 on %2 ended after %3 s%4.").arg(number).arg(j->computer).arg((j->ended-j->began)/1000.0,0,'f',1)
        .arg(!j->problem.isEmpty()?": "+j->problem:j->status>=0?QString(" with code %1").arg(j->status):QString());
    emit changed(number);
}
void Errands::drop(const QByteArray &key,const QString &why) {
    const auto l=lines.take(key);
    if (!l) return;
    for (const auto &o:QList<Order>(l->orders)) end(o.job,why.isEmpty()?"The connection to "+l->host.title()+" was lost.":why);
}
void Errands::stop(int number) {
    const auto j=all.value(number);
    if (!j || j->over) return;
    j->stopped=true;
    for (const auto &l:std::as_const(lines)) for (auto &o:l->orders) if (o.job==number) {
        if (o.id) return o.stop(*l->ssh,o.id);
        return end(number,"stopped"); // It had not begun.
    }
}
void Errands::halt() {
    for (const int number:jobs()) stop(number);
    const auto drain=[this](bool late) {
        for (const auto &key:lines.keys()) {
            const auto l=lines.value(key);
            // What was asked for since then goes on.
            const bool over=std::all_of(l->orders.begin(),l->orders.end(),[&](const Order &o){const auto j=all.value(o.job);return late && (!j || j->stopped);});
            if (over) drop(key,"It was stopped.");
        }
    };
    drain(false);
    QTimer::singleShot(5000,this,[drain]{drain(true);});
}
void Errands::tell(int number) {
    const auto j=all.value(number);
    if (!j || !j->over) return;
    j->told=true;
    if (j->files.contains("rows")) all.remove(number);
}
bool Errands::busy() const {
    return std::any_of(all.begin(),all.end(),[t=now()](const auto &j){return !j->over || (!j->told && t-j->ended<remembered);});
}
void Errands::tidy() {
    const auto t=now();
    // A settings profile can take it back at any time.
    if (!lines.isEmpty() && SshHosts::denied()) halt();
    for (const auto &key:lines.keys()) if (lines[key]->orders.isEmpty() && t-lines[key]->used>rests) lines.remove(key);
    all.removeIf([t](const auto &it){return (*it)->over && t-(*it)->ended>remembered;});
    if (!busy()) emit rested();
    if (lines.isEmpty() && all.isEmpty()) idle.stop();
}
QString Errands::quoted(const QString &text,bool windows) {
    if (windows) return '"'+text+'"'; // See fits().
    // Whatever shell the account has. fish also reads a backslash inside quotes.
    QString safe;
    for (const QChar c:text) {
        if (c=='\'' || c=='\\') safe+="'\\"+QString(c)+'\'';
        else safe+=c;
    }
    return '\''+safe+'\'';
}
// cmd.exe reads some signs even inside quotes, and has no way to write them.
static bool fits(const QString &text,const char *what,QString *why) {
    static const QRegularExpression bad("[\"%\\r\\n]");
    if (!text.contains(bad)) return true;
    if (why) *why=QString("On Windows, %1 cannot have quotes, percent signs or line breaks.").arg(what);
    return false;
}
static bool atHome(const QString &folder) {return folder=="~" || folder.startsWith("~/") || folder.startsWith("~\\");}
// For cmd.exe: the rest only runs if the folder is there.
static QString intoFolder(const QString &folder) {
    if (folder.isEmpty()) return {};
    return "cd /d "+Errands::quoted(atHome(folder)?"%USERPROFILE%"+QDir::toNativeSeparators(folder.mid(1)):QDir::toNativeSeparators(folder),true)+" || exit 1 & ";
}
// The same for the plain shell of the others.
static QString atFolder(const QString &folder) {
    if (folder.isEmpty()) return {};
    return "cd -- "+(!atHome(folder)?Errands::quoted(folder,false):folder.size()<3?QString("~"):"~/"+Errands::quoted(folder.mid(2),false))+" && ";
}
QString Errands::line(const QString &command,const QString &folder,bool windows,QString *why) {
    if (windows) {
        if (command.trimmed().contains(QRegularExpression("[\r\n]"))) {
            if (why) *why="On Windows a command is one line, as its shell stops at a line break. Join commands with &, or copy a script there and run that.";
            return {};
        }
        if (!fits(folder,"folder",why)) return {};
        return "chcp 65001>nul & "+intoFolder(folder)+command.trimmed(); // Its programs print in an old alphabet otherwise.
    }
    // The shell of the account reads the command. Getting into the folder is left
    // to one that is the same everywhere.
    if (folder.isEmpty()) return command;
    return "/bin/sh -c "+quoted(atFolder(folder)+"exec \"${SHELL:-/bin/sh}\" -c "+quoted(command,false),false);
}
// What the log says of a command. Anything but a plain name can hold a password.
static QString programOf(const QString &command) {
    static const QRegularExpression plain(R"(^[\w./~:\\+-]{1,60}$)",QRegularExpression::UseUnicodePropertiesOption);
    const auto first=command.trimmed().section(QRegularExpression("\\s"),0,0);
    return plain.match(first).hasMatch()?first:QString("a command");
}
int Errands::run(const SshHost &there,const QString &command,const QString &folder,const QString &input,QString *why) {
    const auto whole=line(command,folder,windows(there),why);
    if (whole.isEmpty()) return 0;
    return begin(there,"runs "+programOf(command),[whole,input](SshSession &s){return s.run(whole,input);},[](SshSession &s,quint32 id){s.stopRun(id);},why);
}
int Errands::copy(const SshHost &there,bool here,const QStringList &paths,const QString &folder,const QString &rule,QString *why) {
    if (Managed::denied("fileSharing")) {
        if (why) *why="A settings profile of this computer does not allow copying files.";
        return 0;
    }
    QJsonObject order{{"act",here?"download":"upload"},{"items",QJsonArray::fromStringList(paths)},{here?"to":"path",folder},{"rule",rule}};
    const auto many=QString("%1 file%2 or folder%2").arg(paths.size()).arg(paths.size()==1?"":"s");
    return begin(there,QString(here?"copies %1 here":"copies %1 there").arg(many),
                 [order](SshSession &s){return s.files(order);},[](SshSession &s,quint32 id){s.stopFiles(id);},why,rule);
}
int Errands::list(const SshHost &there,const QString &folder,QString *why) {
    const QJsonObject order{{"act","list"},{"path",folder}};
    return begin(there,"lists a folder",[order](SshSession &s){return s.files(order);},[](SshSession &s,quint32 id){s.stopFiles(id);},why);
}
int Errands::ask(const SshHost &there,const Task &task,QString *why) {
    const bool win=windows(there);
    static const QRegularExpression plain("^[A-Za-z0-9][A-Za-z0-9-]{7,63}$");
    if (!task.conversation.isEmpty() && !plain.match(task.conversation).hasMatch()) {
        if (why) *why="conversation is the number from an earlier answer.";
        return 0;
    }
    const auto tools=task.tools.join(',');
    if (win && (!fits(task.folder,"folder",why) || !fits(tools,"allowed_tools",why))) return 0;
    auto claude=program+" -p --output-format json";
    // Without a person to ask, it would run whatever a folder from anywhere has
    // in its settings: hooks, servers and programs.
    if (!task.trusted) claude+=" --setting-sources user";
    if (task.edits) claude+=" --permission-mode acceptEdits";
    if (!tools.isEmpty()) claude+=" --allowedTools "+quoted(tools,win);
    if (!task.conversation.isEmpty()) claude+=" --resume "+task.conversation;
    // An app does not know the folders that a terminal knows, and cmd.exe would
    // take a program of that name from the folder it is in.
    const auto whole=win?
        "chcp 65001>nul & set \"NoDefaultCurrentDirectoryInExePath=1\" & set \"PATH=%USERPROFILE%\\.local\\bin;%APPDATA%\\npm;%LOCALAPPDATA%\\Programs\\claude;%PATH%\" & "+
            intoFolder(task.folder)+claude:
        "/bin/sh -c "+quoted("PATH=\"$HOME/.local/bin:$HOME/.claude/local:$HOME/.npm-global/bin:$HOME/bin:/opt/homebrew/bin:/usr/local/bin:$PATH\"; export PATH; "+
            atFolder(task.folder)+"exec "+claude,false);
    const int number=begin(there,"asks Claude Code",[whole,text=task.text](SshSession &s){return s.run(whole,text);},[](SshSession &s,quint32 id){s.stopRun(id);},why);
    if (number) all[number]->agent=true;
    return number;
}
}
