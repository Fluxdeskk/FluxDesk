#include "printqueue.h"
#include "language.h"
#include "log.h"
#include <QCoreApplication>
#include <QDir>
#include <QFutureWatcher>
#include <QLockFile>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSettings>
#include <QThreadPool>
#include <QtConcurrentRun>
#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif

namespace flux {
namespace {
constexpr auto records="printerQueues";
constexpr int maxAttempts=5;
// One thread for every queue command, so that a removal always follows the
// addition it undoes and the cleanup at start comes first.
QThreadPool *serial() {
    static QPointer<QThreadPool> pool;
    if (!pool) {
        pool=new QThreadPool(qApp);
        pool->setMaxThreadCount(1);
    }
    return pool;
}
bool validTag(const QString &tag) {
    static const QRegularExpression hex("^[0-9a-f]{8}$");
    return hex.match(tag).hasMatch();
}
QString lockFile(const QString &tag) {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("printers/"+tag+".lock");
}
// The account that may print to the queue. CUPS reads a list separated by
// commas, and a leading @ would name a group.
QString accountName() {
#ifdef _WIN32
    return {};
#else
    struct passwd entry{},*found=nullptr;
    char buffer[4096];
    if (getpwuid_r(geteuid(),&entry,buffer,sizeof buffer,&found) || !found || !found->pw_name) return {};
    const auto name=QString::fromLocal8Bit(found->pw_name);
    static const QRegularExpression safe(R"(^[A-Za-z0-9_][A-Za-z0-9._@$\\-]{0,63}$)");
    return safe.match(name).hasMatch()?name:QString();
#endif
}
QVariantMap recordOf(const QueueSpec &spec) {
    return {{"kind",int(spec.kind)},{"name",spec.name},{"port",spec.port},{"attempts",0}};
}
QueueSpec specOf(const QString &tag,const QVariantMap &record) {
    QueueSpec spec;
    spec.tag=tag;
    spec.kind=record.value("kind").toInt()==QueueSpec::Windows?QueueSpec::Windows:QueueSpec::Cups;
    spec.name=record.value("name").toString();
    spec.port=record.value("port").toString();
    return spec;
}
// What a command printed, short and on one line, without URIs, which can hold the printer's credentials.
QString excerpt(const QByteArray &output) {
    static const QRegularExpression uri(R"([A-Za-z][A-Za-z0-9+.-]*://\S+)");
    const auto text=QString::fromLocal8Bit(output).simplified().replace(uri,"<URI>");
    return text.isEmpty()?QString("no output"):text.left(300);
}
QString tool(const QueueSpec &spec) {return spec.kind==QueueSpec::Windows?QStringLiteral("PowerShell"):QStringLiteral("lpadmin");}
// Whether a failed removal only means that the queue is gone already.
bool gone(const QueueSpec &spec,int code,const QByteArray &output) {
    if (!code) return true;
    return spec.kind==QueueSpec::Cups && code>0 && output.contains("does not exist");
}
// Runs the removal and reports whether nothing of the queue is left.
bool takeDown(const QueueSpec &spec,const QueueRunner &runner) {
    bool ok=true;
    for (const auto &command:removeCommands(spec)) {
        QByteArray output;
        const int code=runner(command,&output);
        if (gone(spec,code,output)) continue;
        ok=false;
        // A command that did not run at all was logged where it failed.
        if (code>0) qCWarning(lcPrint).noquote()<<QString("Could not remove the printer \"%1\": %2 exit code %3: %4").arg(spec.name,tool(spec))
            .arg(code).arg(excerpt(output));
    }
    // Documents that were not sent go with the printer.
    if (spec.kind==QueueSpec::Windows) purgeSpool(spec.port);
    return ok;
}
}

QString randomTag() {return QString::number(QRandomGenerator::system()->generate()|0x10000000u,16).right(8);}
QString viewerLabel(const QString &viewer) {
    QString label;
    for (const QChar c:viewer.simplified()) {
        const auto category=c.category();
        if (category==QChar::Other_Control || category==QChar::Other_Format || category==QChar::Other_Surrogate ||
            category==QChar::Other_PrivateUse || category==QChar::Other_NotAssigned) continue;
        // Characters that printer names or the commands here treat specially.
        // Brackets, * and ? are wildcards to PowerShell.
        if (QStringView(u"\\/:*?\"<>|,!#'`$%;&[]").contains(c)) continue;
        label+=c;
    }
    label=label.simplified();
    if (label.size()>32) label=label.left(32).trimmed();
    return label.isEmpty()?QStringLiteral("Viewer"):label;
}
QueueSpec cupsQueue(const QString &viewer,const QString &uri,const QString &tag) {
    QueueSpec spec;
    spec.kind=QueueSpec::Cups;spec.tag=tag;spec.uri=uri;
    const auto label=viewerLabel(viewer);
    spec.description=QString::fromUtf8("FluxDesk – ")+label;
    spec.location="FluxDesk session";
    spec.user=accountName();
    // Queue names cannot hold spaces, slashes or quotes. Keep ASCII letters
    // and digits, and the tag keeps the name apart from every other queue.
    QString ascii;
    for (const QChar c:label) {
        if (c.unicode()<128 && c.isLetterOrNumber()) ascii+=c;
        else if (!ascii.isEmpty() && !ascii.endsWith('-')) ascii+='-';
    }
    while (ascii.endsWith('-')) ascii.chop(1);
    ascii=ascii.left(24);
    while (ascii.endsWith('-')) ascii.chop(1);
    if (ascii.isEmpty()) ascii="Viewer";
    if (!spec.user.isEmpty() && validTag(tag)) spec.name="FluxDesk-"+ascii+"-"+tag;
    return spec;
}
QueueSpec recordedQueue(const QString &tag,const QVariantMap &record,const QString &folder) {
    auto spec=specOf(tag,record);
    static const QRegularExpression cups("^FluxDesk-[A-Za-z0-9]+(-[A-Za-z0-9]+)*-[0-9a-f]{8}$");
    const auto prefix=QString::fromUtf8("FluxDesk – "),label=spec.name.mid(prefix.size());
    const bool valid=validTag(tag) && (spec.kind==QueueSpec::Windows?
        spec.name.startsWith(prefix) && viewerLabel(label)==label && spoolPort(spec.port,tag,folder):
        spec.name.size()<=42 && cups.match(spec.name).hasMatch() && spec.name.endsWith(tag) && spec.port.isEmpty());
    if (!valid) spec.name.clear();
    return spec;
}
QList<QueueCommand> addCommands(const QueueSpec &spec) {
    if (spec.kind==QueueSpec::Windows) return windowsCommands(spec,true);
    const auto program=lpadminPath().isEmpty()?QStringLiteral("lpadmin"):lpadminPath();
    // CUPS builds the queue from what the printer reports. Only the account
    // that approved it may print, it is never shared on the network, and a
    // job that fails is dropped instead of stopping the queue.
    return {{program,{"-p",spec.name,"-E","-v",spec.uri,"-m","everywhere","-D",spec.description,"-L",spec.location,
                      "-o","printer-is-shared=false","-o","printer-error-policy=abort-job","-u","allow:"+spec.user}}};
}
QList<QueueCommand> removeCommands(const QueueSpec &spec) {
    if (spec.kind==QueueSpec::Windows) return windowsCommands(spec,false);
    const auto program=lpadminPath().isEmpty()?QStringLiteral("lpadmin"):lpadminPath();
    // Deleting a CUPS queue also deletes the jobs that are still in it.
    return {{program,{"-x",spec.name}}};
}
QString queueProblem(const QueueSpec &spec,int code,const QByteArray &output) {
    const bool windows=spec.kind==QueueSpec::Windows;
    if (code<0) return windows?QStringLiteral("PowerShell did not run, so the printer could not be added."):
                               tr("lpadmin did not run, so the printer could not be added.");
    if (windows && code==QueueForbidden) return tr("Adding a printer needs administrator rights on this computer.");
    if (windows && code==QueueExists) return QString::fromUtf8("A printer named “%1” already exists here.").arg(spec.name);
    const auto text=QString::fromLocal8Bit(output).simplified();
    if (!windows && (text.contains("Forbidden",Qt::CaseInsensitive) || text.contains("Unauthorized",Qt::CaseInsensitive) ||
                     text.contains("not authorized",Qt::CaseInsensitive)))
        return tr("Adding a printer needs an administrator account here, or membership in the lpadmin group.");
    return text.isEmpty()?tr("The printer could not be added."):tr("The printer could not be added.")+" "+text.left(240);
}
int runQueueCommand(const QueueCommand &command,QByteArray *output) {
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    if (command.input.isEmpty()) process.setStandardInputFile(QProcess::nullDevice());
#ifdef _WIN32
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a){a->flags|=0x08000000;}); // CREATE_NO_WINDOW
#else
    // Messages stay in English for the checks above. A new session has no
    // terminal, so a request for a password fails instead of waiting.
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.insert("LC_ALL","C");
    process.setProcessEnvironment(environment);
    process.setChildProcessModifier([]{::setsid();});
#endif
    process.start(command.program,command.arguments);
    if (!command.input.isEmpty()) {process.write(command.input);process.closeWriteChannel();}
    // Never the arguments: they hold the printer's URI with its credentials, or a whole script.
    const auto name=QFileInfo(command.program).fileName();
    if (!process.waitForStarted(10000)) {
        qCWarning(lcPrint).noquote()<<QString("Could not run %1: %2")
            .arg(name.isEmpty()?QString("the print queue command"):name,process.errorString());
        return -1;
    }
    const bool finished=process.waitForFinished(90000);
    if (!finished) {
        qCWarning(lcPrint).noquote()<<QString("%1 did not finish within 90 seconds and was stopped.").arg(name);
        process.kill();process.waitForFinished(3000);
    } else if (process.exitStatus()!=QProcess::NormalExit) qCWarning(lcPrint).noquote()<<QString("%1 crashed: %2").arg(name,process.errorString());
    if (output) *output=process.readAll().left(64*1024);
    return finished && process.exitStatus()==QProcess::NormalExit?process.exitCode():-1;
}

struct PrintQueue::State {
    QueueRunner runner;
    QueueSpec spec;
    std::unique_ptr<QLockFile> lock;
    enum Phase {Idle,Adding,Added,Removed} phase=Idle;
};
PrintQueue::PrintQueue(QueueRunner runner,QObject *parent) : QObject(parent),s(std::make_shared<State>()) {
    s->runner=runner?std::move(runner):QueueRunner(&runQueueCommand);
}
PrintQueue::~PrintQueue() {remove();}
bool PrintQueue::active() const {return s->phase==State::Added;}
void PrintQueue::add(const QueueSpec &spec) {
    if (s->phase!=State::Idle) return;
    s->spec=spec;
    QString problem;
    if (spec.name.isEmpty() || !validTag(spec.tag))
        problem=spec.kind==QueueSpec::Cups?tr("The name of this account cannot be used to limit who prints."):
                                           tr("The printer could not be prepared.");
    else {
        // Lock and record first, so that a crash at any later point leaves
        // what the next start needs to remove the queue.
        QDir().mkpath(QFileInfo(lockFile(spec.tag)).path());
        s->lock=std::make_unique<QLockFile>(lockFile(spec.tag));
        s->lock->setStaleLockTime(0);
        if (!s->lock->tryLock(0)) problem=tr("The printer could not be prepared.");
    }
    if (!problem.isEmpty()) {
        qCWarning(lcPrint).noquote()<<QString("Could not prepare the printer for the session (tag %1): %2").arg(spec.tag,problem);
        s->phase=State::Removed;s->lock.reset();
        QTimer::singleShot(0,this,[this,problem]{emit added(false,problem);});
        return;
    }
    QSettings settings;
    settings.setValue(QString("%1/%2").arg(records,spec.tag),recordOf(spec));
    settings.sync();
    s->phase=State::Adding;
    using Result=std::pair<int,QByteArray>;
    auto *watcher=new QFutureWatcher<Result>(this);
    connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher]{
        watcher->deleteLater();
        const auto [code,output]=watcher->result();
        if (s->phase!=State::Adding) return;
        if (!code) {
            qCInfo(lcPrint).noquote()<<QString("Added the printer \"%1\" for the session.").arg(s->spec.name);
            s->phase=State::Added;emit added(true,{});return;
        }
        // Part of it may exist. The removal also deletes the record.
        const auto problem=queueProblem(s->spec,code,output);
        if (code>0) qCWarning(lcPrint).noquote()<<QString("Could not add the printer \"%1\": %2 exit code %3: %4").arg(s->spec.name,tool(s->spec))
            .arg(code).arg(excerpt(output));
        remove();
        emit added(false,problem);
    });
    watcher->setFuture(QtConcurrent::run(serial(),[runner=s->runner,commands=addCommands(spec)]{
        Result result{0,{}};
        for (const auto &command:commands) {
            result.second.clear();
            result.first=runner(command,&result.second);
            if (result.first) break;
        }
        return result;
    }));
}
void PrintQueue::remove() {
    if (s->phase==State::Idle || s->phase==State::Removed) return;
    s->phase=State::Removed;
    // Queued behind an addition that may still run, so it undoes that too.
    // It keeps the lock until it is done, and the record if it failed.
    serial()->start([state=s]{
        const bool ok=takeDown(state->spec,state->runner);
        QSettings settings;
        if (ok) {
            qCInfo(lcPrint).noquote()<<QString("Removed the printer \"%1\".").arg(state->spec.name);
            settings.remove(QString("%1/%2").arg(records,state->spec.tag));
        }
        settings.sync();
        state->lock.reset();
    });
}
int removeStaleQueues(const QueueRunner &runner) {
    QSettings settings;
    settings.beginGroup(records);
    int removed=0;
    for (const auto &tag:settings.childKeys()) {
        const auto record=settings.value(tag).toMap();
        const auto spec=recordedQueue(tag,record);
        if (spec.name.isEmpty()) {
            qCWarning(lcPrint).noquote()<<QString("Dropped printer record %1, which does not hold what FluxDesk writes. Nothing was removed.")
                .arg(tag);
            settings.remove(tag);continue;
        }
        // A lock that another running process holds means its session is live.
        QDir().mkpath(QFileInfo(lockFile(tag)).path());
        QLockFile lock(lockFile(tag));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) continue;
        const int attempts=record.value("attempts").toInt()+1;
        if (const bool ok=takeDown(spec,runner);ok || attempts>=maxAttempts) {
            if (ok) qCInfo(lcPrint).noquote()<<QString("Removed the printer \"%1\" that an earlier run left behind.").arg(spec.name);
            else qCWarning(lcPrint).noquote()<<QString("Gave up removing the printer \"%1\" after %2 attempts.").arg(spec.name).arg(attempts);
            settings.remove(tag);++removed;
        }
        else {
            auto again=record;
            again["attempts"]=attempts;
            settings.setValue(tag,again);
        }
    }
    settings.endGroup();
    settings.sync();
    return removed;
}
void cleanUpPrinters() {
    serial()->start([]{removeStaleQueues(&runQueueCommand);});
}
}
