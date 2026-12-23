// The diagnostic log: where it goes, what a line looks like, folded repeats,
// rotation, an earlier run that did not exit, the helpers and FFmpeg's own
// messages. Everything goes to a temporary folder.
#include "log.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include <memory>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/log.h>
}
#endif
#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif
using namespace flux;
namespace {
int failures=0;
void check(bool ok,const QString &what) {
    if (!ok) {std::fprintf(stderr,"FAIL: %s\n",qPrintable(what));++failures;}
}
QString read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}
int count(const QString &text,const QString &part) {return int(text.count(part));}
// What comes before a message from the main thread.
QString head(const char *level,const char *category,const char *thread="main") {
    return QString::fromLatin1(level).leftJustified(5)+' '+QString::fromLatin1(category).leftJustified(14)+" ["+thread+"] ";
}
}
int main(int argc,char **argv) {
    QTemporaryDir home;
    if (!home.isValid()) return 2;
    // macOS writes to ~/Library/Logs, Linux to the XDG state folder and
    // Windows to the app data folder, which test mode moves.
    qputenv("HOME",QFile::encodeName(home.path()));
    qputenv("XDG_STATE_HOME",QFile::encodeName(home.path()+"/state"));
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("FluxDesk");
    QCoreApplication::setApplicationName("FluxLogCheck");
    QCoreApplication::setApplicationVersion("9.8.7");
    // Only the file matters here. Thousands of lines on the console would not.
    qInstallMessageHandler([](QtMsgType,const QMessageLogContext &,const QString &){});
    Log::start(Log::Role::App);
    QCoreApplication app(argc,argv);
    const auto path=Log::file();
    check(!path.isEmpty() && QFileInfo::exists(path),"the log file exists: "+path);
    check(path.endsWith("/FluxLogCheck.log"),"the file is named after the app: "+path);
#ifndef Q_OS_WIN
    check(Log::folder().startsWith(home.path()),"the folder is in the home folder: "+Log::folder());
    struct stat st{};
    check(!stat(QFile::encodeName(path).constData(),&st) && (st.st_mode&0777)==0600,"only the owner can read the file");
    check(!stat(QFile::encodeName(Log::folder()).constData(),&st) && (st.st_mode&0777)==0700,"only the owner can open the folder");
#endif
    auto text=read(path);
    check(text.contains("===== FluxLogCheck 9.8.7 started as the app, process "),"the start is marked");
    check(text.contains(head("INFO","flux.app")+"System: "),"the system is described");

    qCWarning(lcSession).noquote()<<"First warning.";
    for (int i=0;i<4;++i) qCInfo(lcApp)<<"Again.";
    qCInfo(lcApp)<<"Different.";
    qCWarning(lcFiles).noquote()<<"one\ntwo\n";
    qCDebug(lcNet)<<"Hidden detail.";
    QLoggingCategory::setFilterRules("flux.net.debug=true");
    qCDebug(lcNet)<<"Shown detail.";
    QLoggingCategory::setFilterRules({});
    std::unique_ptr<QThread> worker(QThread::create([]{qCInfo(lcCapture)<<"From a worker.";}));
    worker->setObjectName("Worker");
    worker->start();worker->wait(5000);
    text=read(path);
    const QRegularExpression line(R"(^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} [+-]\d\d:\d\d WARN  flux\.session   \[main\] First warning\.$)",
                                  QRegularExpression::MultilineOption);
    check(line.match(text).hasMatch(),"a line has the time, zone, level, category, thread and message");
    check(count(text,"Again.")==1 && text.contains(head("INFO","flux.app")+"Same message 3 more times in "),"repeats are counted, not written");
    check(text.contains(head("WARN","flux.files")+"one\n    two\n"),"further lines of a message are indented");
    check(!text.contains("Hidden detail") && text.contains(head("DEBUG","flux.net")+"Shown detail."),"debug only when asked for");
#ifndef Q_OS_WIN
    check(text.contains(head("INFO","flux.capture","Worker")+"From a worker."),"a thread is named");
#endif

    // An earlier owner that never removed its mark did not exit normally.
    const auto marker=Log::folder()+"/FluxLogCheck.running";
    {
        QFile stale(marker);
        check(stale.open(QIODevice::WriteOnly) && stale.write("process 1, started earlier")>0,"a stale mark");
    }
    Log::claim();
    text=read(path);
    check(text.contains(head("WARN","flux.app")+"The previous run (process 1, started earlier) did not exit normally."),
          "an earlier run that did not exit is noted");
    check(read(marker).startsWith(QString("process %1,").arg(QCoreApplication::applicationPid())),"this run marks itself");

    check(Log::duration(4200)=="4.2 s" && Log::duration(45000)=="45 s" && Log::duration(125000)=="2m 05s" &&
          Log::duration(7392000)=="2h 03m 12s","durations: "+Log::duration(7392000));
    check(Log::size(512)=="512 bytes" && Log::size(1536)=="1.5 KiB" && Log::size(5*1024*1024)=="5.0 MiB" &&
          Log::size(300LL*1024*1024)=="300 MiB","sizes: "+Log::size(300LL*1024*1024));
    check(Log::fingerprint(QByteArray::fromHex("0a1b2c3d4e5f"))=="0A1B2C3D" && Log::fingerprint({})=="unknown","fingerprints");
#ifdef Q_OS_WIN
    check(Log::systemError(2).contains("(error 2)") && Log::systemError(qint64(0x80070005)).contains("(0x80070005)"),
          "Windows errors: "+Log::systemError(2));
#else
    check(Log::systemError(2).endsWith("(errno 2)") && Log::systemError(2).size()>10,"errno: "+Log::systemError(2));
#endif
#ifndef FLUX_LITE
    av_log(nullptr,AV_LOG_ERROR,"A codec complains %d times.\n",3);
    check(read(path).contains(head("WARN","flux.video")+"FFmpeg: A codec complains 3 times."),"FFmpeg's errors are logged");
#endif

    // 4 MiB a file, and four earlier ones.
    const QString filler(1000,QChar('x'));
    for (int i=0;i<26000;++i) qCInfo(lcRecording).noquote()<<i<<filler;
    const auto folder=Log::folder();
    check(QFileInfo(path).size()<4*1024*1024,"the current file stays below 4 MiB");
    for (int n=1;n<=4;++n) check(QFileInfo::exists(QString("%1/FluxLogCheck.%2.log").arg(folder).arg(n)),QString("file %1 is kept").arg(n));
    check(!QFileInfo::exists(folder+"/FluxLogCheck.5.log"),"a fifth earlier file is not kept");

    check(Log::finish(3)==3,"finish returns the code");
    check(read(path).contains(head("INFO","flux.app")+"Exiting with code 3 after "),"the exit is noted");
    check(!QFileInfo::exists(marker),"a normal exit removes the mark");
    if (failures) std::fprintf(stderr,"%d log checks failed\n",failures);
    else std::printf("All log checks passed.\n");
#ifdef Q_OS_WIN
    QDir(folder).removeRecursively(); // Test mode keeps it in the profile.
#endif
    return failures?1:0;
}
