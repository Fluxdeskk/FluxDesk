// A standalone two-PC check. No native capture, file, microphone or input
// device is used. Never put a one-use secret on a command line.
#include "link.h"
#include <QApplication>
#include <QProcess>
#include <QTextStream>
#include <cstdio>

using namespace flux;
namespace {
class Pattern final : public Capture {
    QImage image{320,180,QImage::Format_RGB32};
    int n=0;
public:
    Pattern() {image.fill(qRgb(10,20,30));}
    bool acquire(int) override {image.setPixel(0,0,qRgb(++n%256,50,90));return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
QByteArray message(int kind,char value,int length) {return char(kind)+QByteArray(length,value);}
int endpoint(bool host,bool relay) {
    QEventLoop loop;
    bool accepted=false,frames=false,grant=false,reply=false,closed=false;
    QString route;
    Link link([](const flux::Display &,int,Sound)->std::unique_ptr<Capture>{return std::make_unique<Pattern>();},
              {},[](const flux::Display &,Input){});
    auto send=[&](QString s){QTextStream(stdout)<<s<<Qt::endl;};
    QObject::connect(&link,&Link::invitation,&loop,send);
    QObject::connect(&link,&Link::verification,&loop,[&](QString code){send("Code "+code);});
    QObject::connect(&link,&Link::route,&loop,[&](QString path){route=path;qInfo()<<"Path"<<route;});
    QObject::connect(&link,&Link::pending,&loop,[&]{accepted=true;link.approve();});
    QObject::connect(&link,&Link::frame,&loop,[&](int i,Picture p){
        auto img=p.image();
        if (i || img.size()!=QSize(320,180) || img.pixel(2,2)!=qRgb(10,20,30)) return loop.quit();
        link.presented(i,p.sequence);
        if (p.sequence>=5 && !frames && grant) {
            frames=true;link.sendTool(message(Files,'D',32777));
        }
    });
    QObject::connect(&link,&Link::toolsChanged,&loop,[&](int mask){
        if (mask) grant=mask==(Chat|Files);
        else if (!host && reply) {closed=true;loop.quit();}
    });
    QObject::connect(&link,&Link::toolReceived,&loop,[&](QByteArray data){
        link.toolConsumed();
        if (host && data==message(Files,'D',32777)) {
            frames=true;link.sendTool(message(Chat,'r',512));
        } else if (!host && data==message(Chat,'r',512)) {
            reply=true;link.sendTool(message(Chat,'k',1));
        } else if (host && data==message(Chat,'k',1)) {
            reply=true;link.revokeTools();
        } else loop.quit();
    });
    QObject::connect(&link,&Link::finished,&loop,[&](QString reason){
        if (host && reply) closed=true;
        else if (!reason.isEmpty()) qWarning()<<reason;
        loop.quit();
    });
    QTimer::singleShot(120000,&loop,&QEventLoop::quit);
    if (host) {
        Config cfg;cfg.mode=Mode::Weave;cfg.fps=15;cfg.options.invitationSeconds=90;cfg.automaticNetwork=true;
        cfg.screens.append({"pattern","Test",{},{320,180}});cfg.options.tools=Chat|Files;
        QTimer::singleShot(0,&loop,[&]{link.hostInternet(cfg);});
        loop.exec();
    } else {
        auto invite=QTextStream(stdin).readLine(150).trimmed();
        if (Invite::parse(invite).internet.isEmpty()) return 2;
        QTimer::singleShot(0,&loop,[&]{link.join(invite);});
        loop.exec();
    }
    link.stop();
    bool ok=(!host || accepted) && frames && grant && reply && closed && !route.isEmpty() && (!relay || route=="Via server");
    qInfo()<<(host?"Host":"Viewer")<<(ok?"passed":"failed");
    return ok?0:1;
}
int pair(QString viewer,bool relay) {
    QProcess host,client;
    QStringList flags;
    if (relay) flags<<"--relay";
    for (auto *p:{&host,&client}) p->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    host.start(QCoreApplication::applicationFilePath(),flags+QStringList{"--host"});
    if (!host.waitForReadyRead(30000)) return 1;
    auto ticket=host.readLine();
    if (Invite::parse(QString::fromLatin1(ticket)).internet.isEmpty()) return 1;
    client.start(viewer,flags+QStringList{"--viewer"});
    if (!client.waitForStarted(10000)) return 1;
    client.write(ticket);client.closeWriteChannel();
    auto success=[](QProcess &p){
        if (p.state()!=QProcess::NotRunning && !p.waitForFinished(70000)) return false;
        return p.exitStatus()==QProcess::NormalExit && !p.exitCode();
    };
    if (!success(client) || !success(host)) return 1;
    auto code=host.readAllStandardOutput().trimmed();
    if (code.size()!=11 || code!=client.readAllStandardOutput().trimmed()) return 1;
    qInfo()<<"Independent processes verified matching codes, video, large messages, replies and revocation";
    return 0;
}
}
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
    auto args=app.arguments();
    const bool relay=args.contains("--relay");
    if (args.contains("--public-relays")) qputenv("FLUXDESK_PUBLIC_RELAYS","1");
    if (relay && !qEnvironmentVariableIsSet("FLUXDESK_RELAY_URL") && qgetenv("FLUXDESK_PUBLIC_RELAYS")!="1") {
        qWarning()<<"--relay requires FLUXDESK_RELAY_URL or explicit --public-relays consent.";
        return 2;
    }
    if (relay) qputenv("FLUXDESK_RELAY_ONLY","1");
    if (args.contains("--pair")) {
        auto path=args.value(args.indexOf("--pair")+1);
        return pair(path.isEmpty() || path.startsWith("--")?app.applicationFilePath():path,relay);
    }
    if (args.contains("--host")) return endpoint(true,relay);
    if (args.contains("--viewer")) return endpoint(false,relay);
    qInfo()<<"Choose --host, --viewer or --pair [other executable]. Configure FLUXDESK_RELAY_URL or opt in with --public-relays. Add --relay to disable direct UDP.";
    return 2;
}
