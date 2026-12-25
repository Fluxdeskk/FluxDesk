#include "revive.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <cstdlib>
#include <stdexcept>

// A program that crashes starts again: in the background, once the one that
// crashed is gone, and neither right after its start nor for ever.
using namespace flux;
namespace {
void check(bool ok,const QString &why) {if (!ok) throw std::runtime_error(why.toStdString());}
// What the new one says, or nothing if there is none.
QString crash(const QString &self,int before,int settle) {
    QTemporaryDir dir;
    const auto note=dir.filePath("note");
    QProcess p;
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("FLUX_REVIVE_NOTE",note);
    p.setProcessEnvironment(env);
    p.setProcessChannelMode(QProcess::ForwardedChannels);
    p.start(self,{"--crash",QString::number(before),QString::number(settle)});
    check(p.waitForFinished(20000) && p.exitCode()==7,"the program did not run");
    QElapsedTimer t;t.start();
    while (t.elapsed()<(settle?1500:8000)) {
        QFile f(note);
        if (f.open(QIODevice::ReadOnly)) if (const auto text=QString::fromUtf8(f.readAll());text.endsWith('.')) return text;
        if (before>=5 && t.elapsed()>1500) break;
        QThread::msleep(30);
    }
    return {};
}
}
int main(int argc,char **argv) {
    const int times=Revive::arrived(argc,argv);
    QCoreApplication app(argc,argv);
    const auto note=qEnvironmentVariable("FLUX_REVIVE_NOTE");
    if (times) {
        // What the one before held has to be free now.
        QLockFile lock(note+".lock");
        const bool alone=lock.tryLock(0);
        QFile f(note);
        if (f.open(QIODevice::WriteOnly)) f.write(QString("%1 %2 %3.").arg(times).arg(app.arguments().contains("--background")?"background":"window",alone?"alone":"too early").toUtf8());
        return 0;
    }
    if (app.arguments().value(1)=="--crash") {
        QLockFile lock(note+".lock");
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) return 8;
        Revive::enable(app.applicationFilePath(),app.arguments().value(2).toInt(),app.arguments().value(3).toInt());
        Revive::now();
        // As long as the system writes its report. Another crash meanwhile changes nothing.
        QThread::msleep(400);
        Revive::now();
        std::_Exit(7);
    }
    try {
        const auto self=app.applicationFilePath();
        check(crash(self,0,0)=="1 background alone.","it did not come back: "+crash(self,0,0));
        check(crash(self,4,0)=="5 background alone.","the fifth time in a row does not count");
        check(crash(self,5,0).isEmpty(),"it would go on for ever");
        check(crash(self,0,60000).isEmpty(),"a program that crashes at its start would do so again and again");
        qInfo()<<"A program that crashes comes back, but not for ever";
    } catch (const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
