// AI agents over MCP, as an agent sees them: the server's guards, both protocol
// revisions, the tools on the window, and a whole remote session with a
// synthetic host on this computer. Offscreen, with settings of its own.
#include "home.h"
#include "mcp.h"
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <stdexcept>

using namespace flux;
namespace {
void check(bool ok,const char *why) {if (!ok) throw std::runtime_error(why);}
bool until(int ms,const std::function<bool()> &ready) {
    QElapsedTimer clock;clock.start();
    while (!ready()) {
        if (clock.elapsed()>ms) return false;
        QEventLoop loop;QTimer::singleShot(20,&loop,&QEventLoop::quit);loop.exec();
    }
    return true;
}
quint16 port=0;
QString key;
struct Response {
    int status=0;
    QByteArray head,body;
    QJsonObject json() const {return QJsonDocument::fromJson(body).object();}
};
// One request on its own connection. The server runs in this thread, so the
// answer is awaited in an event loop.
Response exchange(const QByteArray &raw) {
    QTcpSocket socket;
    QByteArray data;
    QEventLoop loop;
    auto complete=[&]{
        const auto end=data.indexOf("\r\n\r\n");
        if (end<0) return false;
        int length=0;
        for (const auto &line:data.left(end).split('\n'))
            if (line.toLower().startsWith("content-length:")) length=line.mid(15).trimmed().toInt();
        return data.size()>=end+4+length;
    };
    QObject::connect(&socket,&QTcpSocket::connected,&socket,[&]{socket.write(raw);});
    QObject::connect(&socket,&QTcpSocket::readyRead,&socket,[&]{data+=socket.readAll();if (complete()) loop.quit();});
    QObject::connect(&socket,&QTcpSocket::disconnected,&loop,&QEventLoop::quit);
    QObject::connect(&socket,&QTcpSocket::errorOccurred,&loop,&QEventLoop::quit);
    QTimer::singleShot(90000,&loop,&QEventLoop::quit);
    socket.connectToHost(QHostAddress::LocalHost,port);
    loop.exec();
    Response response;
    const auto end=data.indexOf("\r\n\r\n");
    response.head=data.left(end);response.body=end<0?QByteArray():data.mid(end+4);
    response.status=response.head.split(' ').value(1).toInt();
    return response;
}
QByteArray post(const QByteArray &body,const QList<QByteArray> &headers={},bool withKey=true,const QByteArray &host={}) {
    QByteArray raw="POST /mcp HTTP/1.1\r\nHost: "+(host.isEmpty()?"127.0.0.1:"+QByteArray::number(port):host)+
                   "\r\nContent-Type: application/json\r\nAccept: application/json, text/event-stream\r\n";
    if (withKey) raw+="Authorization: Bearer "+key.toLatin1()+"\r\n";
    for (const auto &header:headers) raw+=header+"\r\n";
    return raw+"Content-Length: "+QByteArray::number(body.size())+"\r\n\r\n"+body;
}
int nextId=1;
QByteArray message(const QString &method,const QJsonObject &params={}) {
    return QJsonDocument(QJsonObject{{"jsonrpc","2.0"},{"id",nextId++},{"method",method},{"params",params}}).toJson(QJsonDocument::Compact);
}
// The 2025-06-18 revision, after initialize.
QJsonObject rpc(const QString &method,const QJsonObject &params={},int *status=nullptr) {
    const auto response=exchange(post(message(method,params),{"MCP-Protocol-Version: 2025-06-18"}));
    if (status) *status=response.status;
    return response.json();
}
QJsonObject call(const QString &tool,const QJsonObject &arguments={}) {
    return rpc("tools/call",{{"name",tool},{"arguments",arguments}}).value("result").toObject();
}
QString words(const QJsonObject &result) {
    QString text;
    for (const auto &part:result.value("content").toArray()) if (part.toObject().value("type")=="text") text+=part.toObject().value("text").toString();
    return text;
}
QString refOf(const QString &snapshot,const QString &needle) {
    for (const auto &line:snapshot.split('\n')) if (line.contains(needle)) {
        const auto open=line.indexOf('['),close=line.indexOf(']',open);
        if (open>=0 && close>open) return line.mid(open+1,close-open-1);
    }
    return {};
}
struct Pattern final : Capture {
    QImage image;
    explicit Pattern(const flux::Display &d):image(d.pixels,QImage::Format_RGB32) {image.fill(qRgb(30,120,200));}
    bool acquire(int) override {return true;}
    QImage pixels() override {return image;}
    void release() override {}
};
std::unique_ptr<Capture> pattern(const flux::Display &d,int,Sound) {return std::make_unique<Pattern>(d);}
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    // Never the real settings, clipboard or screen.
    if (app.platformName()!="offscreen") return 2;
    QTemporaryDir temp;
    if (!temp.isValid()) return 2;
    QStandardPaths::setTestModeEnabled(true);
#ifdef Q_OS_LINUX
    qputenv("XDG_DATA_HOME",temp.path().toUtf8());
#endif
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("FluxDesk");app.setApplicationName("AgentsTest");app.setApplicationVersion(FLUX_VERSION);
    QSslSocket::setActiveBackend("openssl");
    styleApp();
    try {
        {QTcpServer probe;check(probe.listen(QHostAddress::LocalHost,0),"no free port");port=probe.serverPort();}
        QSettings().setValue("agents/port",port);
        Home home;home.show();
        auto *server=home.findChild<McpServer *>();
        auto *badge=home.findChild<QPushButton *>("agents");
        check(server && !server->listening() && !McpServer::enabled(),"AI agents were on before anyone turned them on");
        check(badge && badge->isHidden(),"the toolbar shows AI agents while they are off");
        check(exchange(post(message("ping"))).status==0,"something answered while AI agents were off");

        // The person here turns them on in Settings, AI agents.
        home.showPage(2);
        home.findChild<QPushButton *>("agentSettings")->click();
        auto *panel=home.findChild<QDialog *>("agentsPanel");
        check(panel && panel->isVisible(),"the AI agents window did not open");
        panel->findChild<QCheckBox *>("agentsSwitch")->click();
        check(server->listening() && server->problem().isEmpty() && McpServer::port()==port,"AI agents did not start on the chosen port");
        key=McpServer::key();
        check(key.startsWith("fdk_") && key.size()>=47,"the key is too short");
        check(badge->isVisible(),"the toolbar does not show that AI agents are on");
        const auto setup=panel->findChild<QPlainTextEdit *>("agentSetup")->toPlainText();
        check(setup.contains("claude mcp add --transport http") && setup.contains(QString::number(port)) && setup.contains(key),
              "the setup command lacks the address or key");
        panel->close();
        qInfo()<<"Listening on port"<<port;

        // Only programs here, with the key.
        const auto ping=message("ping");
        check(exchange(post(ping,{},false)).status==401,"a request without the key was answered");
        check(exchange(post(ping,{"Authorization: Bearer fdk_wrong"},false)).status==401,"a wrong key was accepted");
        check(exchange(post(ping,{},true,"attacker.example:"+QByteArray::number(port))).status==403,"another host name was accepted");
        check(exchange(post(ping,{"Origin: https://attacker.example"})).status==403,"a web page was answered");
        const auto local=exchange(post(ping,{"Origin: http://localhost:6274"}));
        check(local.status==200 && local.head.contains("Access-Control-Allow-Origin: http://localhost:6274"),"a local inspector was refused");
        check(exchange("GET /mcp HTTP/1.1\r\nHost: 127.0.0.1:"+QByteArray::number(port)+"\r\n\r\n").status==405,"GET is not refused");
        check(exchange(post("{nope")).status==400,"broken JSON was not refused");

        // Revisions up to 2025-11-25 begin with initialize.
        int status=0;
        const auto init=rpc("initialize",{{"protocolVersion","2025-06-18"},{"capabilities",QJsonObject{}},
                                          {"clientInfo",QJsonObject{{"name","test-agent"},{"version","1.0"}}}},&status);
        const auto info=init.value("result").toObject();
        check(status==200 && info.value("protocolVersion")=="2025-06-18" && info.value("capabilities").toObject().contains("tools") &&
              info.value("instructions").toString().contains("get_status"),"initialize did not negotiate");
        check(server->agent()=="test-agent","the agent's name was not kept");
        check(exchange(post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})",{"MCP-Protocol-Version: 2025-06-18"})).status==202,
              "a notification was not accepted");
        const auto tools=rpc("tools/list").value("result").toObject().value("tools").toArray();
        QStringList names;
        for (const auto &tool:tools) names<<tool.toObject().value("name").toString();
        check(tools.size()==22 && names.contains("screenshot") && names.contains("ui_act") && names.contains("wait_for"),"tools are missing");

        // 2026-07-28: stateless, and headers must say what the body says.
        const QByteArray meta=R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientInfo":{"name":"stateless-agent","version":"2"}})";
        const auto listed=exchange(post(R"({"jsonrpc":"2.0","id":"a","method":"tools/list","params":{)"+meta+"}}",
                                        {"MCP-Protocol-Version: 2026-07-28","Mcp-Method: tools/list"})).json().value("result").toObject();
        check(listed.value("resultType")=="complete" && listed.value("ttlMs").toInt()>0 && listed.value("tools").toArray().size()==22,
              "a 2026-07-28 tool list is incomplete");
        const auto mismatch=exchange(post(R"({"jsonrpc":"2.0","id":"b","method":"tools/list","params":{)"+meta+"}}",
                                          {"MCP-Protocol-Version: 2025-06-18","Mcp-Method: tools/list"}));
        check(mismatch.status==400 && mismatch.json().value("error").toObject().value("code").toInt()==-32020,"a header mismatch was accepted");
        const auto unknown=exchange(post(R"({"jsonrpc":"2.0","id":"c","method":"tools/list","params":{"_meta":{"io.modelcontextprotocol/protocolVersion":"1900-01-01"}}})"));
        check(unknown.status==400 && unknown.json().value("error").toObject().value("code").toInt()==-32022,"an unknown version was accepted");
        const auto missing=exchange(post(R"({"jsonrpc":"2.0","id":"d","method":"nothing/here","params":{)"+meta+"}}",{"MCP-Protocol-Version: 2026-07-28"}));
        check(missing.status==404 && missing.json().value("error").toObject().value("code").toInt()==-32601,"an unknown method was not 404");
        const auto discovered=exchange(post(R"({"jsonrpc":"2.0","id":"e","method":"server/discover","params":{)"+meta+"}}",
                                            {"MCP-Protocol-Version: 2026-07-28"})).json().value("result").toObject();
        check(discovered.value("supportedVersions").toArray().contains("2026-07-28") && server->agent()=="stateless-agent","discovery failed");

        // Tools on the window.
        check(words(call("get_status")).contains("This computer: not shared."),"the status is wrong");
        const auto changed=words(call("settings",{{"values",QJsonObject{{"frame_rate",60},{"theme","dark"}}}}));
        check(changed.contains("frame_rate: 60") && QSettings().value("rate").toInt()==1 && ui::darkMode(),"settings did not change");
        check(call("settings",{{"values",QJsonObject{{"frame_rate",7}}}}).value("isError").toBool(),"a bad setting was accepted");
        auto snapshot=words(call("ui_snapshot"));
        check(snapshot.contains("## Main window") && snapshot.contains("page Settings"),"the snapshot does not show the window");
        const auto share=refOf(snapshot,"toggle \"Share\"");
        check(!share.isEmpty(),"the Share tab has no ref");
        const auto acted=words(call("ui_act",{{"ref",share}}));
        check(home.findChild<QStackedWidget *>()->currentIndex()==1 && acted.contains("Clicked"),"ui_act did not open Share");
        snapshot=words(call("ui_snapshot",{{"window","main"}}));
        const auto connectTab=refOf(snapshot,"toggle \"Home\"");
        call("ui_act",{{"steps",QJsonArray{QJsonObject{{"ref",connectTab}}}}});
        snapshot=words(call("ui_snapshot"));
        const auto field=refOf(snapshot,"text field \"Code from the other computer\"");
        call("ui_act",{{"ref",field},{"action","set_text"},{"value","flux://typed"}});
        check(home.findChild<QLineEdit *>()->text()=="flux://typed" || words(call("ui_snapshot")).contains("flux://typed"),"set_text did not write");
        call("ui_act",{{"ref",field},{"action","set_text"},{"value",""}});
        check(call("screenshot").value("isError").toBool(),"a screenshot without a session did not fail");
        check(call("ui_screenshot",{{"window","main"}}).value("content").toArray().last().toObject().value("type")=="image",
              "ui_screenshot has no picture");
        check(words(call("search_help",{{"query","invitation"}})).size()>40,"the guides were not searched");

        // A whole session with a synthetic host on this computer.
        QList<Input> received;
        Link host{&pattern,{},[&](const flux::Display &,Input e){received.append(e);}};
        QObject::connect(&host,&Link::pending,&host,&Link::approve);
        QString invitation;
        QObject::connect(&host,&Link::invitation,&host,[&](const QString &text){invitation=text;});
        Config cfg;cfg.mode=Mode::Weave;cfg.control=true;cfg.fps=30;
        cfg.screens.append({"one","Display",{0,0,640,360},{640,360}});
        host.host(cfg,QHostAddress::LocalHost,0);
        check(until(6000,[&]{return !invitation.isEmpty();}),"the host made no invitation");
        const auto connected=words(call("connect",{{"invitation",invitation},{"wait_seconds",30}}));
        qInfo().noquote()<<connected;
        check(connected.startsWith("Connected.") && connected.contains("keyboard and mouse"),"connect did not open the session");
        QJsonObject shot;
        check(until(8000,[&]{shot=call("screenshot",{{"format","png"}});return !shot.value("isError").toBool();}),"no screenshot of the session");
        const auto picture=QImage::fromData(QByteArray::fromBase64(shot.value("content").toArray().last().toObject().value("data").toString().toLatin1()));
        check(picture.size()==QSize(640,360) && picture.pixel(320,180)==qRgb(30,120,200),"the screenshot shows something else");
        received.clear();
        check(words(call("mouse",{{"action","click"},{"x",320},{"y",180}}))=="Clicked.","click failed");
        check(until(4000,[&]{return std::count_if(received.begin(),received.end(),[](const Input &e){return e.action==Action::Up;})>=1;}),
              "the click did not arrive");
        const auto down=*std::find_if(received.begin(),received.end(),[](const Input &e){return e.action==Action::Down;});
        check(down.code==1 && qAbs(int(down.x)-32794)<200 && qAbs(int(down.y)-32858)<200,"the click arrived elsewhere");
        received.clear();
        call("type_text",{{"text","Hi!"}});
        check(until(4000,[&]{return received.size()>=3;}),"typed text did not arrive");
        received.clear();
        call("press_keys",{{"keys","ctrl+c"}});
        check(until(4000,[&]{return received.size()>=4;}),"keys did not arrive");
#ifdef Q_OS_MACOS
        const int control=Qt::Key_Meta; // A Mac host takes Control there as Meta.
#else
        const int control=Qt::Key_Control;
#endif
        check(received[0].action==Action::KeyDown && received[0].code==control && received[1].code==Qt::Key_C,"ctrl+c arrived as other keys");
        check(call("mouse",{{"action","click"},{"x",5000},{"y",5}}).value("isError").toBool(),"a click outside the picture was sent");
        check(words(call("get_status")).contains("Session 1"),"the status lacks the session");
        check(words(call("disconnect")).startsWith("Ended 1 session"),"disconnect failed");
        check(until(8000,[&]{return words(call("get_status")).contains("Remote sessions: none.");}),"the session stayed");
        host.stop();

        // Off again: nothing answers.
        server->setEnabled(false);
        check(!server->listening() && exchange(post(ping)).status==0,"AI agents kept answering after they were turned off");
        qInfo()<<"AI agents work end to end.";
        return 0;
    } catch (const std::exception &e) {
        qCritical()<<e.what();
        return 1;
    }
}
