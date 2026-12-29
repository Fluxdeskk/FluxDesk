#include "home.h"
#include "guard.h"
#include "guide.h"
#include "commands.h"
#include "copiedfiles.h"
#include "language.h"
#include "brandinfo.h"
#include "log.h"
#include "printqueue.h"
#include "managed.h"
#include "virtualmic.h"
#include "agentsetup.h"
#include "mcp.h"
#include "relays.h"
#include "sshhosts.h"
#include "revive.h"
#include "startup.h"
#include "takeover.h"
#include "update.h"
#ifdef Q_OS_WIN
#include "agent.h"
#include "companion.h"
#include "docdesk.h"
#include "installer.h"
#include "shareddocs.h"
#endif
#ifdef FLUX_LOGIN_AGENT
#include "loginwindow.h"
#endif
#ifdef Q_OS_LINUX
#include "coverparts.h"
#endif
#include <QApplication>
#include <QBuffer>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QDir>
#include <QFileOpenEvent>
#include <QStandardPaths>
#include <QMessageBox>
#include <QSettings>
#include <QSurfaceFormat>
#include <QSysInfo>
#include <QThreadPool>
#include <QTimer>
#include <memory>
#ifndef FLUX_LITE
extern "C" {
#include <libavutil/avutil.h>
#include <libavutil/log.h>
}
#endif
#ifdef Q_OS_LINUX
extern "C" int XInitThreads();
#endif
namespace {
// macOS hands flux:// links to the running app as events, also the link that
// started it. Only Home decides what to do with them.
class LinkEvents final : public QObject {
public:
    explicit LinkEvents(flux::Home &home):home(home) {}
protected:
    bool eventFilter(QObject *object,QEvent *event) override {
        if (event->type()!=QEvent::FileOpen) return QObject::eventFilter(object,event);
        const auto url=static_cast<QFileOpenEvent *>(event)->url();
        if (url.scheme().compare("flux",Qt::CaseInsensitive)) return QObject::eventFilter(object,event);
        home.open(flux::Launch::parse({{},url.toString()}));
        return true;
    }
private:
    flux::Home &home;
};
}
int main(int argc,char **argv) {
    const int crashes=flux::Revive::arrived(argc,argv);
#ifdef Q_OS_LINUX
    XInitThreads();
#endif
#ifdef Q_OS_WIN
    // Started by the service that answers allowed devices before sign-in.
    if ((argc==3 || (argc==4 && !qstrcmp(argv[3],"other"))) && !qstrcmp(argv[1],"--agent")) return flux::runAgent(argc,argv);
    if (const int code=flux::runInstallerStep(argc,argv);code>=0) return code;
#endif
#ifdef FLUX_LOGIN_AGENT
    // Access at the login window: the agent that macOS starts there, and the
    // steps that set it up and remove it. See loginwindow.h.
    if (argc>=2 && !strncmp(argv[1],"--login-window",14)) {
        if (const int code=flux::LoginWindow::run(argc,argv);code>=0) return code;
        fprintf(stderr,"Usage: --login-window-request | --login-window-setup <request> | --login-window-remove\n");
        return 2;
    }
#endif
    // The administrator's part of an update in a protected folder. See update.h.
    if (const int code=flux::Handover::run(argc,argv);code>=0) return code;
    // A branded build keeps its own settings, profile, log and single instance.
    // The names come before Qt starts, so that the log already holds what Qt
    // says while it starts, such as a platform plugin that does not load.
    const QString product=QString::fromUtf8(flux::brand::name);
    QCoreApplication::setOrganizationName(QString::fromUtf8(flux::brand::organization));
#ifdef FLUX_LITE
    QCoreApplication::setApplicationName(product+" Lite");
#else
    QCoreApplication::setApplicationName(product);
#endif
    QCoreApplication::setApplicationVersion(FLUX_VERSION);
    // An AI agent's MCP connection over stdin and stdout, handed to the running
    // app. It writes no log and leaves the profile to the app. See mcp.h.
    if (argc>=2 && !qstrcmp(argv[1],"--mcp")) return flux::runMcpBridge(argc,argv);
    // The connection for another SSH program to a saved computer, over stdin
    // and stdout. See SshHosts::configBlock.
    if (argc==3 && !qstrcmp(argv[1],"--ssh-proxy")) return flux::SshHosts::proxy(argc,argv);
#ifdef Q_OS_LINUX
    // Waits beside the app to make the displays bright again after a crash. See coverparts.h.
    if (argc==2 && !qstrcmp(argv[1],"--cover-guard")) return flux::guardCover();
#endif
    // Asks macOS what a new process may do, for the one that runs.
    if (const int code=flux::SystemAccess::answer(argc,argv);code>=0) return code;
    // What people and deployment tools do without the window, such as --status. See commands.h.
    if (const int code=flux::Commands::run(argc,argv);code>=0) return code;
#ifdef Q_OS_WIN
    // An installer's entry opens it for everyone who signs in, but not for those who turned that off. See startup.h.
    for (int i=1;i<argc;++i) if (!qstrcmp(argv[i],flux::Startup::everyone) && !flux::Startup::wanted()) return 0;
#endif
    bool check=false;
    for (int i=1;i<argc;++i) check|=!qstrcmp(argv[i],"--check-runtime");
    // A runtime check leaves nothing behind.
    if (!check) {
#ifdef Q_OS_WIN
        const bool companion=argc==4 && !qstrcmp(argv[1],"--companion");
#else
        const bool companion=false;
#endif
        flux::Log::start(companion?flux::Log::Role::Companion:flux::Log::Role::App);
        if (!flux::Handover::arriving(argc,argv)) return flux::Log::finish(0);
    }
    QSurfaceFormat format;
    format.setVersion(3,2); format.setProfile(QSurfaceFormat::CoreProfile);
    format.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(format);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    flux::Language::start();
#ifdef Q_OS_LINUX
    app.setDesktopFileName(QString::fromUtf8(flux::brand::id));
#endif
    QSslSocket::setActiveBackend("openssl");
    if (QSslSocket::activeBackend()!="openssl" ||
        !QSslSocket::supportsSsl() || !QSslSocket::supportedProtocols().contains(QSsl::TlsV1_3)) {
        const QString message=flux::tr("%1 needs the Qt OpenSSL plugin and OpenSSL 3 with TLS 1.3. Install the matching runtime for this processor or reinstall %2.").arg(product,product);
        if (check) qCritical().noquote()<<message;
        else {
            qCCritical(flux::lcApp).noquote()<<message<<"TLS backends found:"<<QSslSocket::availableBackends().join(", ")
                                             <<"OpenSSL:"<<QSslSocket::sslLibraryVersionString();
            // An uninstaller waits for this one, with nobody to answer.
            if (!app.arguments().contains("--quit")) QMessageBox::critical(nullptr,product,message);
        }
        return flux::Log::finish(2);
    }
#ifndef FLUX_LITE
    av_log_set_level(AV_LOG_ERROR);
#endif
    if (!check) {
        qCInfo(flux::lcNet).noquote()<<QSslSocket::sslLibraryVersionString()<<"through Qt's"<<QSslSocket::activeBackend()<<"backend.";
#ifdef FLUX_LITE
        qCInfo(flux::lcVideo)<<"Lossless codecs only, as in every Lite build.";
#else
        const auto yes=[](bool b){return b?"yes":"no";};
        qCInfo(flux::lcVideo).noquote()<<"FFmpeg"<<av_version_info()<<"· decodes H.264"<<yes(flux::Decoder::supportsAvc())
            <<"· HEVC"<<yes(flux::Decoder::supportsDeep())<<"· HEVC 4:4:4"<<yes(flux::Decoder::supportsHevc444())
            <<"· encodes HEVC 4:4:4"<<yes(flux::Encoder::supportsHevc444());
#endif
        flux::Log::environment();
    }
    if (check) {
        // No invitation, capture, hardware enumeration or saved settings.
        QImage art(":/ui/alpine.png");
        QBuffer buffer;
        if (art.isNull() || !buffer.open(QIODevice::WriteOnly) ||
            !art.scaled(64,64).save(&buffer,"JPEG") || QImage::fromData(buffer.data()).size()!=QSize(64,64)) {
            qCritical().noquote()<<product<<"needs Qt PNG and JPEG support.";
            return 3;
        }
        qInfo().noquote()<<app.applicationName()<<app.applicationVersion()<<QSysInfo::buildCpuArchitecture()
                         <<"Qt"<<qVersion()<<app.platformName()<<QSslSocket::sslLibraryVersionString()
                         <<"H.264 decoder"<<flux::Decoder::supportsAvc();
        return 0;
    }
#ifdef Q_OS_WIN
    if (argc==4 && !qstrcmp(argv[1],"--companion")) {
        const auto host=app.arguments().at(3).toULong();
        return flux::Log::finish(host?flux::runCompanion(app,app.arguments().at(2),host):1);
    }
#endif
    // Ends last, once everything below has let go of the profile. See update.h.
    flux::Handover handover;
    // One owner per user profile and edition. A second process would
    // contend for the saved UDP port and displace the relay identity. It hands
    // an invitation or saved computer from its command line to the first.
    const auto request=flux::Launch::parse(app.arguments());
    // Started at sign-in, see startup.h.
    const bool background=app.arguments().contains(QString::fromLatin1(flux::Startup::background)) && request.empty() && !request.rejected;
    // Asked for by an installer or uninstaller: the launch that runs ends, and this one starts nothing.
    const bool quitting=app.arguments().contains("--quit");
    if (quitting) flux::endConnectors();
    QLocalServer activation,leaving;
    const auto profile=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const auto name=flux::Commands::instance();
    QLockFile owner(QDir(profile).filePath("instance.lock"));
    flux::TakeOver::Other earlier;
    if (!app.arguments().contains("--ui-check") && !profile.isEmpty() && QDir().mkpath(profile)) {
        bool mine=owner.tryLock(0);
        // An earlier version in the background gives way to this one.
        if (!mine && !quitting && owner.error()==QLockFile::LockFailedError)
            if (const auto other=flux::TakeOver::running(owner,profile);flux::TakeOver::due(other,app.arguments().contains("--replace")))
                if ((mine=flux::TakeOver::end(owner,name,other))) earlier=other;
        if (mine) {
            if (quitting) return flux::Log::finish(0);
            flux::TakeOver::note(profile);
            activation.setSocketOptions(QLocalServer::UserAccessOption);
            QLocalServer::removeServer(name);
            if (activation.listen(name)) {
                flux::Log::claim();
                leaving.setSocketOptions(QLocalServer::UserAccessOption);
                QLocalServer::removeServer(name+"-quit");
                if (!leaving.listen(name+"-quit")) qCWarning(flux::lcApp).noquote()<<"Setup can't close this launch:"<<leaving.errorString();
            } else {
                qCWarning(flux::lcApp).noquote()<<"Later launches can't reach this one:"<<activation.errorString();
                owner.unlock();
            }
        } else if (owner.error()==QLockFile::LockFailedError) {
            if (quitting) {
                QLocalSocket client;
                client.connectToServer(name+"-quit");
                const bool ended=client.waitForConnected(2000) && owner.tryLock(20000);
                if (!ended) qCWarning(flux::lcApp)<<"The launch that runs did not end when asked to.";
                return flux::Log::finish(ended?0:1);
            }
            // The one that runs already answers allowed devices. Its window stays as it is.
            if (background) {
                qCInfo(flux::lcApp)<<"Opened at sign-in while another launch already runs, so this one ends.";
                return flux::Log::finish(0);
            }
            QLocalSocket client;
            client.connectToServer(name);
            if (client.waitForConnected(1000)) {
                client.write(request.arguments().join('\n').toUtf8());
                if (client.bytesToWrite()) client.waitForBytesWritten(1000);
                client.disconnectFromServer();
                qCInfo(flux::lcApp)<<"Handed this launch to the one that already runs.";
                return flux::Log::finish(0);
            }
            qint64 pid=0;QString host,running;
            owner.getLockInfo(&pid,&host,&running);
            qCWarning(flux::lcApp).noquote()<<"Another launch holds the profile, process"<<pid<<"on"<<host+", but did not answer:"
                                            <<client.errorString();
            QMessageBox::warning(nullptr,product,flux::tr("%1 is already running. Open it from the system tray or taskbar.").arg(product));
            return flux::Log::finish(1);
        } else qCWarning(flux::lcApp)<<"Running without the single-instance lock, error"<<owner.error();
    }
    // Only the owner of the profile changes files, so nobody else is at it.
    if (!app.arguments().contains("--ui-check") && flux::Handover::recover()) return flux::Log::finish(0);
    if (!app.arguments().contains("--ui-check")) flux::Handover::takeSecrets();
    // A branded build suggests its Teams server until someone enters another.
    if (*flux::brand::workspace && !flux::brand::lockWorkspace && !QSettings().contains("teamOrigin"))
        QSettings().setValue("teamOrigin",QString::fromUtf8(flux::brand::workspace));
    // Relays of a workspace settings profile. No transport runs yet, and it reads them from the environment.
    flux::Managed::startRelays();
    // Every start since the first version wrote the picture settings.
    flux::Relays::settle([]{QSettings prefs;prefs.setFallbacksEnabled(false);return prefs.contains("mode");}());
    flux::Relays::apply();
    // Nobody can come in before these count.
    flux::Guard::enforce({flux::Guard::kept().text()});
    // Printers that an earlier run left behind go before a session can add one.
    flux::cleanUpPrinters();
#ifdef Q_OS_LINUX
    flux::repairCover();
#endif
    // So does a virtual microphone, away from the window, as a sound server can be slow to answer.
    QThreadPool::globalInstance()->start([]{flux::VirtualMicrophone::cleanUp();});
    flux::CopiedFolder::sweep();
    flux::styleApp();
    flux::AgentSetup::allowed=true; // Turning AI agents on tells Claude Code here.
    auto home=std::make_unique<flux::Home>();
    auto &window=*home;
    QObject::connect(&leaving,&QLocalServer::newConnection,&app,[]{
        qCInfo(flux::lcApp)<<"Another launch asked this one to end.";
        QCoreApplication::exit(0);
    });
    QObject::connect(&activation,&QLocalServer::newConnection,&window,[&]{
        while (auto *client=activation.nextPendingConnection()) {
            // Read what the other launch sends until it hangs up. Never wait for it.
            auto text=std::make_shared<QByteArray>();
            QObject::connect(client,&QLocalSocket::readyRead,&window,[client,text]{
                *text+=client->readAll();
                if (text->size()>2048) client->abort();
            });
            QObject::connect(client,&QLocalSocket::disconnected,&window,[&window,client,text]{
                client->deleteLater();
                if (text->size()<=2048) window.open(flux::Launch::parse(QStringList{{}}+QString::fromUtf8(*text).split('\n')));
            });
            QTimer::singleShot(5000,client,[client]{client->abort();});
        }
        window.showNormal();window.raise();window.activateWindow();
    });
    auto door=std::make_unique<flux::Commands::Door>([&window](const QJsonObject &question){return window.obey(question);});
    if (activation.isListening()) door->listen();
#ifdef Q_OS_WIN
    // Visits through the service have windows in programs of their own, which bring their visitors here.
    // Not before this one answers, as they wait for it.
    if (!app.arguments().contains("--ui-check")) QTimer::singleShot(0,&window,[&window]{new flux::DocDesk(&flux::SharedDocs::here(),true,&window);});
#endif
    LinkEvents links(window);
    app.installEventFilter(&links);
    // Opens at sign-in unless the person turned that off. Not for the screenshots of a UI check,
    // and not without a screen, as tests and offscreen runs are.
    const bool offscreen=app.platformName()=="offscreen" || app.platformName()=="minimal";
    if (!app.arguments().contains("--ui-check") && !offscreen) flux::Startup::applyDefault();
    if (background && !app.arguments().contains("--ui-check")) window.startInBackground();
    else window.show();
    if (!request.empty() || request.rejected) window.open(request);
    if (!app.arguments().contains("--ui-check") && !offscreen) window.startStatistics();
    if (!app.arguments().contains("--ui-check")) window.startUpdates();
    if (!app.arguments().contains("--ui-check") && !offscreen) window.startHands();
    // Nobody needs the earlier copy in Downloads any more, once this one has stayed for a while.
    if (!earlier.program.isEmpty()) QTimer::singleShot(20000,&app,[program=earlier.program]{QThreadPool::globalInstance()->start([program]{flux::TakeOver::tidy(program);});});
    if (!app.arguments().contains("--ui-check") && !offscreen) {
        if (flux::Log::stumbled()) qCWarning(flux::lcApp)<<"The sessions of the last run stay closed, as it ended within a minute.";
        else window.reopenSessions();
        // The sandbox of Flatpak ends with this process, and all in it.
        if (!QFile::exists("/.flatpak-info")) flux::Revive::enable(flux::Startup::program(),crashes);
        if (crashes) qCInfo(flux::lcApp)<<"Started again by itself after a crash, number"<<crashes<<"in a row.";
    }
    if (app.arguments().contains("--ui-check")) {
        QTimer shots;shots.setInterval(180);
        QObject::connect(&shots,&QTimer::timeout,&window,[&window,i=0]() mutable {
            if (!window.grab().save(QString("ui-%1.png").arg(i))) {qApp->exit(2);return;}
            if (++i==3) qApp->quit();else window.showPage(i);
        });
        shots.start();return flux::Log::finish(app.exec());
    }
    const int result=app.exec();
    if (result==flux::Language::changed) {
        app.removeEventFilter(&links);door.reset();home.reset();
        activation.close();owner.unlock();
        flux::Startup::reopen();
        return flux::Log::finish(0);
    }
    return flux::Log::finish(result);
}
