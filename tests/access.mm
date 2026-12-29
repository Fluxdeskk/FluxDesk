// The window that leads through the permissions of macOS, and the way back
// from the settings: macOS asks the app to quit and opens it again.
//   FluxAccessCheck            checks what is remembered, and that quitting works
//   FluxAccessCheck --real     by hand, from a bundle with an identifier of its
//                              own: the window with the real lists of this Mac
#import <AppKit/AppKit.h>
#include "guide.h"
#include "design.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
using namespace flux;
namespace {
int failures=0;
void check(bool ok,const char *what) {if (!ok) {++failures;std::fprintf(stderr,"FAILED: %s\n",what);}}
void settle(int ms=50) {QElapsedTimer t;t.start();while (t.elapsed()<ms) QApplication::processEvents(QEventLoop::AllEvents,10);}
void remembered() {
    qputenv("FLUXDESK_PRETEND_ACCESS","");
    QWidget window;window.resize(900,700);window.show();
    {
        AccessGuide guide(true,&window);guide.open();settle();
        SystemAccess::remember(true);
        check(SystemAccess::reopening(),"nobody knows that someone is in the settings");
        guide.reject();settle();
        check(!SystemAccess::reopening(),"Cancel leaves something for the next start");
    }
    {
        AccessGuide guide(true,&window);guide.open();settle();
        SystemAccess::remember(true);
        QEvent quit(QEvent::Quit);QCoreApplication::sendEvent(qApp,&quit);settle();
        check(!guide.isVisible(),"the window stays open while the app quits");
        check(SystemAccess::reopening(),"quitting forgets what the person was about to do");
    }
    {
        AccessGuide guide(true,&window);guide.open();settle();
        guide.showHints();settle(150);
        for (auto *l:guide.findChildren<QLabel *>()) if (l->isVisible() && l->wordWrap())
            check(l->height()>=l->heightForWidth(l->width()),qPrintable("no room for: "+l->text()));
        guide.reject();settle();
    }
    check(!SystemAccess::resumes(),"it goes on without the permission");
    SystemAccess::remember(false);qputenv("FLUXDESK_PRETEND_ACCESS","screen");
    check(SystemAccess::resumes(),"the next start does not go on");
    check(!SystemAccess::resumes(),"it goes on twice");
    QSettings().setValue("guide/resume",(QDateTime::currentSecsSinceEpoch()-4000)*2);
    check(!SystemAccess::reopening() && !SystemAccess::resumes(),"it goes on an hour later");
}
// What System Settings does for "Quit & Reopen", and the system at log out.
void quits(const QString &home) {
    QProcess app;app.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    auto environment=QProcessEnvironment::systemEnvironment();
    environment.insert("FLUXDESK_PRETEND_ACCESS","");environment.insert("QT_QPA_PLATFORM","cocoa");
    app.setProcessEnvironment(environment);
    app.start(QCoreApplication::applicationFilePath(),{"--window",home});
    check(app.waitForReadyRead(20000),"the window does not open");
    settle(500);
    NSRunningApplication *running=[NSRunningApplication runningApplicationWithProcessIdentifier:pid_t(app.processId())];
    check(running && [running terminate],"macOS can't ask the app to quit");
    const bool gone=app.waitForFinished(8000);
    check(gone,"the open window keeps the app from quitting");
    if (!gone) {app.kill();app.waitForFinished();return;}
    check(app.exitStatus()==QProcess::NormalExit && !app.exitCode(),"quitting ends in a crash");
    check(SystemAccess::reopening(),"the next start knows nothing of the way back");
}
}
int main(int argc,char **argv) {
    if (const int code=SystemAccess::answer(argc,argv);code>=0) return code;
    const bool window=argc==3 && !qstrcmp(argv[1],"--window"),real=argc==2 && !qstrcmp(argv[1],"--real");
    if (!window && !real) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("FluxDesk");app.setApplicationName("AccessTest");
    QTemporaryDir scratch;const auto home=window?QString::fromLocal8Bit(argv[2]):scratch.path();
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,home);
    styleApp();
    if (window || real) {
        QWidget behind;behind.resize(900,700);behind.show();
        AccessGuide guide(true,&behind);guide.open();
        QObject::connect(&guide,&QDialog::finished,&app,[&](int result){if (real) app.exit(result==QDialog::Accepted?0:1);});
        if (window) {SystemAccess::remember(true);QTimer::singleShot(300,&app,[]{std::puts("ready");std::fflush(stdout);});}
        return app.exec();
    }
    remembered();quits(home);
    if (!failures) std::puts("Permissions of macOS: everything is right.");
    return failures?1:0;
}
