// The tools of MCP agents for other computers without a window: commands, files
// and tasks for the agent there. What they do is in errands.h.
#include "circle.h"
#include "errands.h"
#include "home.h"
#include "mcptools.h"
#include "saveddevices.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocale>
#include <QStandardPaths>

namespace flux {
namespace {
constexpr int mostAnswer=40000; // Letters. Agents cut or refuse longer answers.
QString shortened(const QString &text) {
    if (text.size()<=mostAnswer) return text;
    const auto head=mostAnswer/4,tail=mostAnswer-head;
    return text.left(head)+QString("\n[%1 characters left out]\n").arg(text.size()-head-tail)+text.right(tail);
}
QString systemOf(const SshHost &h) {return h.system==1?"Windows":h.system==2?"macOS":h.system==3?"Linux":"unknown system";}
QString seconds(const Errands::Job &j) {
    const auto ms=(j.over?j.ended:QDateTime::currentMSecsSinceEpoch())-j.began;
    return QString::number(double(ms)/1000,'f',ms<10000?1:0)+" s";
}
int patience(const QJsonObject &args,int usual) {return qBound(0,args.value("wait_seconds").toInt(usual),McpTools::longestWait);}
// Paths there begin in the home folder of the account.
QString remote(QString path) {
    path=path.trimmed();
    if (path=="~") return {};
    return path.startsWith("~/") || path.startsWith("~\\")?path.mid(2):path;
}
}
void McpTools::halt() {errands->halt();}
bool McpTools::working() const {return errands->busy();}
// The computers that offer it, for errors.
QStringList McpTools::reachable() {
    QStringList names;
    for (const auto &h:Errands::computers()) names<<h.title()+" ("+systemOf(h)+')';
    return names;
}
// Exactly the one that is meant: what runs on the wrong computer cannot be
// taken back. So names count in full, and also those that do not allow it.
std::optional<SshHost> McpTools::elsewhere(const QJsonObject &args,QString &error) {
    const auto wanted=args.value("computer").toString().trimmed();
    const auto all=Errands::computers();
    const QString usual=" Someone there allows it under Settings, Access, Computers that can connect anytime: Change beside this computer, then "
                        "Allow a terminal, files and ports. Then connect to its desktop once from here. Versions before 1.0.2 don't have that, so update FluxDesk there first.";
    if (wanted.isEmpty()) {
        if (all.size()==1) return all.front();
        error=all.isEmpty()?"No saved computer lets this one do that."+usual:"Name a computer: "+reachable().join(", ");
        return {};
    }
    const auto id=[](const QByteArray &key){return key.isEmpty()?QString("no ID"):QString::fromLatin1(key.left(4).toHex().toUpper());};
    auto known=Saved::devices(false);
    if (home) known+=home->circle->elsewhere()+home->onTailscale+home->onNetwork;
    QList<Saved::Device> meant;
    for (const auto &d:known) {
        const bool same=!Saved::nameOf(d).compare(wanted,Qt::CaseInsensitive) || (!d.key.isEmpty() && !id(d.key).compare(wanted,Qt::CaseInsensitive));
        // The same one can be in several of these lists.
        if (same && std::none_of(meant.begin(),meant.end(),[&](const auto &m){return m.key==d.key && (!d.key.isEmpty() || m.place==d.place);})) meant<<d;
    }
    if (meant.size()>1) {
        QStringList ids;
        for (const auto &d:meant) ids<<id(d.key);
        error=QString("%1 computers are called %2. Give the ID of one: %3.").arg(meant.size()).arg(wanted,ids.join(", "));
        return {};
    }
    if (meant.isEmpty()) {
        error="No computer is called exactly "+wanted+(all.isEmpty()?QString("."):". These let this one do it: "+reachable().join(", ")+'.');
        return {};
    }
    for (const auto &h:all) if (h.device==meant.front().key) return h;
    error=Saved::nameOf(meant.front())+" does not let this computer do that."+usual;
    return {};
}
// What a job has to tell now. An answer of an agent is taken apart first.
QJsonObject McpTools::report(int number) {
    const auto *job=errands->job(number);
    if (!job) return text(QString("There is no job %1. They are kept for an hour after their end.").arg(number),true);
    const auto j=*job;
    const auto [out,err]=errands->news(number);
    errands->tell(number);
    const auto head=QString("Job %1 on %2").arg(number).arg(j.computer);
    if (!j.over) {
        QString more;
        if (j.files.contains("done")) more=QString(" %1 of %2 so far.").arg(QLocale::c().formattedDataSize(qint64(j.files["done"].toDouble())),
                                                                           QLocale::c().formattedDataSize(qint64(j.files["total"].toDouble())));
        auto said=head+" still runs after "+seconds(j)+'.'+more+QString(" Use the tool job with number %1 to wait for more or to stop it.").arg(number);
        // An agent answers once, at its end.
        if (!j.agent && !out.isEmpty()) said+="\n\nOutput so far:\n"+shortened(out);
        if (!j.agent && !err.isEmpty()) said+="\n\nErrors so far:\n"+shortened(err);
        return text(said);
    }
    if (j.files.contains("rows")) {
        QStringList lines{j.files["path"].toString()};
        const auto rows=j.files["rows"].toArray();
        for (const auto &v:rows) {
            const auto r=v.toObject();
            const auto kind=r["kind"].toString();
            lines<<QString("%1  %2  %3%4").arg(QDateTime::fromSecsSinceEpoch(qint64(r["time"].toDouble())).toString("yyyy-MM-dd hh:mm"),
                kind=="folder"?QString("-").rightJustified(12):QString::number(qint64(r["size"].toDouble())).rightJustified(12),r["name"].toString(),kind=="folder"?"/":"");
            if (lines.size()>1000) {lines<<QString("and %1 more").arg(rows.size()-1000);break;}
        }
        return text(rows.isEmpty()?lines.front()+" is empty.":lines.join('\n'));
    }
    if (j.files.contains("bytes") && j.problem.isEmpty()) {
        auto said=QString("%1: copied %2 file%3, %4, in %5.").arg(head).arg(j.files["files"].toInt()).arg(j.files["files"].toInt()==1?"":"s")
            .arg(QLocale::c().formattedDataSize(qint64(j.files["bytes"].toDouble())),seconds(j));
        QStringList skipped;
        for (const auto &v:j.files["skipped"].toArray()) skipped<<v.toString();
        if (!skipped.isEmpty()) said+=QString("\nNot copied (%1):\n").arg(qMax(j.files["left"].toInt(),int(skipped.size())))+skipped.mid(0,50).join('\n');
        return text(said);
    }
    if (j.agent && j.problem.isEmpty()) {
        const auto o=QJsonDocument::fromJson(out.trimmed().section('\n',-1).toUtf8()).object();
        if (o["type"]=="result") {
            auto said=o["result"].toString();
            if (said.isEmpty()) said="It gave no answer ("+o["subtype"].toString()+").";
            const auto conversation=o["session_id"].toString();
            return text(shortened(said)+QString("\n\n[Claude Code on %1, %2%3]").arg(j.computer,seconds(j),
                conversation.isEmpty()?QString():", conversation "+conversation),o["is_error"].toBool());
        }
        const auto all=out+err;
        if (j.status==127 || j.status==9009 || (j.status==126 && all.contains("No such file")) || all.contains("not recognized"))
            return text("Claude Code was not found on "+j.computer+". It has to be installed and signed in there.",true);
    }
    auto said=head+(!j.problem.isEmpty()?": "+j.problem:!j.signal.isEmpty()?" was ended by "+j.signal:QString(" ended with exit code %1").arg(j.status))+
              (j.problem.isEmpty()?" after "+seconds(j)+'.':QString());
    if (!out.isEmpty()) said+="\n\nOutput:\n"+shortened(out);
    if (!err.isEmpty()) said+="\n\nErrors:\n"+shortened(err);
    return text(said,!j.problem.isEmpty() && !j.stopped);
}
void McpTools::await(int number,const QString &why,int waitSeconds,Reply reply) {
    if (!number) return reply(text(why.isEmpty()?QString("This did not start."):why,true));
    poll(waitSeconds*1000,[this,number]{const auto *j=errands->job(number);return !j || j->over;},[this,number,reply](bool){reply(report(number));});
}
void McpTools::runCommand(const QJsonObject &args,Reply reply) {
    QString why;
    const auto there=elsewhere(args,why);
    if (!there) return reply(text(why,true));
    const auto command=args.value("command").toString();
    if (command.trimmed().isEmpty()) return reply(text("Give the command.",true));
    const int number=errands->run(*there,command,args.value("folder").toString().trimmed(),args.value("input").toString(),&why);
    await(number,why,patience(args,30),reply);
}
void McpTools::jobs(const QJsonObject &args,Reply reply) {
    const int number=args.value("number").toInt();
    if (!number) {
        QStringList lines;
        for (const int n:errands->jobs()) {
            const auto *j=errands->job(n);
            lines<<QString("%1  %2  %3 on %4, %5").arg(n).arg(j->over?"ended":"runs",j->what,j->computer,seconds(*j));
        }
        return reply(text(lines.isEmpty()?QString("There are no jobs."):lines.join('\n')));
    }
    if (args.value("stop").toBool()) {
        errands->stop(number);
        return await(number,{},10,reply);
    }
    await(number,{},patience(args,30),reply);
}
void McpTools::copyFiles(const QJsonObject &args,Reply reply) {
    QString why;
    const auto there=elsewhere(args,why);
    if (!there) return reply(text(why,true));
    const bool here=args.value("direction").toString()=="from";
    auto folder=args.value("folder").toString().trimmed();
    const auto local=[](QString path){return path=="~" || path.startsWith("~/")?QDir::homePath()+path.mid(1):QDir::fromNativeSeparators(path);};
    QStringList paths;
    for (const auto &v:args.value("paths").toArray()) {
        const auto path=v.toString().trimmed();
        if (path.isEmpty()) continue;
        if (here) {paths<<remote(path);continue;}
        const QFileInfo info(local(path));
        if (!info.isAbsolute()) return reply(text("Give absolute paths. Not usable: "+path,true));
        if (!info.exists()) return reply(text("Not found: "+QDir::toNativeSeparators(info.filePath()),true));
        paths<<info.absoluteFilePath();
    }
    if (paths.isEmpty() || paths.contains(QString())) return reply(text("Give at least one path, and not a whole home folder.",true));
    if (here) {
        folder=folder.isEmpty()?QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)+"/FluxDesk":local(folder);
        if (!QFileInfo(folder).isAbsolute()) return reply(text("folder is an absolute path here.",true));
        if (!QDir().mkpath(folder)) return reply(text("This folder cannot be made: "+QDir::toNativeSeparators(folder),true));
    } else folder=folder.isEmpty()?QString("Downloads"):remote(folder);
    auto rule=args.value("existing").toString();
    if (rule!="replace" && rule!="skip") rule="keep";
    await(errands->copy(*there,here,paths,folder,rule,&why),why,patience(args,longestWait),reply);
}
void McpTools::listFolder(const QJsonObject &args,Reply reply) {
    QString why;
    const auto there=elsewhere(args,why);
    if (!there) return reply(text(why,true));
    await(errands->list(*there,remote(args.value("folder").toString()),&why),why,30,reply);
}
void McpTools::askAgent(const QJsonObject &args,Reply reply) {
    QString why;
    const auto there=elsewhere(args,why);
    if (!there) return reply(text(why,true));
    Errands::Task task;
    task.text=args.value("task").toString();
    if (task.text.trimmed().isEmpty()) return reply(text("Give the task.",true));
    task.folder=args.value("folder").toString().trimmed();
    task.conversation=args.value("conversation").toString().trimmed();
    task.edits=args.value("may_edit_files").toBool();
    task.trusted=args.value("trust_folder").toBool();
    for (const auto &v:args.value("allowed_tools").toArray()) if (const auto t=v.toString().trimmed();!t.isEmpty()) task.tools<<t;
    await(errands->ask(*there,task,&why),why,patience(args,longestWait),reply);
}
}
