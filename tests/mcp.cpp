// AI agents over MCP, as an agent sees them: the server's guards, both protocol
// revisions, the tools on the window, and a whole remote session with a
// synthetic host on this computer. Offscreen, with settings of its own.
#include "agentsetup.h"
#include "home.h"
#include "tabwindow.h"
#include "mcp.h"
#include "mcptools.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <memory>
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

// Claude Code on this computer follows the switch. A stand-in changes a file of
// this test, as nobody's real settings may change here.
void setup(const QString &folder) {
#ifndef Q_OS_WIN
    const auto told=folder+"/told.txt",file=folder+"/claude.json",broken=folder+"/broken",name=AgentSetup::name();
    const auto way=AgentSetup::connector();
    auto text=[](const QString &path){QFile f(path);return f.open(QIODevice::ReadOnly)?QString::fromUtf8(f.readAll()):QString();};
    auto put=[](const QString &path,const QString &value){QFile f(path);check(f.open(QIODevice::WriteOnly|QIODevice::Truncate),"no file");f.write(value.toUtf8());};
    put(folder+"/claude","#!/bin/sh\nprintf '%s|' \"$@\" >> '"+told+"'\necho >> '"+told+"'\n[ -e '"+broken+"' ] && exit 1\n"
        "if [ \"$2\" = add ]; then printf '{\"projects\":{},\"mcpServers\":{\"%s\":{\"type\":\"stdio\",\"command\":\"%s\",\"args\":[\"%s\"]}}}' \"$5\" \"$7\" \"$8\" > '"+file+"'\n"
        "else echo '{\"projects\":{},\"mcpServers\":{}}' > '"+file+"'; fi\n");
    QFile::setPermissions(folder+"/claude",QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
    const auto gone="mcp|remove|--scope|user|"+name+"|\n",added="mcp|add|--scope|user|"+name+"|--|"+way.join('|')+"|\n";
    AgentSetup agent;
    // What it is told, once that is done.
    const auto settle=[&](bool on,bool asked){
        agent.settle(on,asked);
        QElapsedTimer clock;clock.start();
        while (agent.working() && clock.elapsed()<30000) QCoreApplication::processEvents(QEventLoop::AllEvents,20);
        const auto all=text(told);
        QFile::remove(told);
        return all;
    };
    AgentSetup::program=folder+"/claude";AgentSetup::settings=file;
    check(way.last()=="--mcp" && settle(true,true).isEmpty() && !AgentSetup::known(),"a test changed the settings of another program");
    AgentSetup::allowed=true;
    check(settle(true,true)==added && AgentSetup::known(),"Claude Code does not hear of the server");
    check(!added.contains("fdk_") && !added.contains("Bearer"),"the key is on a command line, where others can read it");
    check(settle(true,true).isEmpty() && settle(true,false).isEmpty(),"it hears the same again");
    // Whoever takes it out of Claude Code keeps it out until the switch is used again.
    put(file,"{\"mcpServers\":{}}");
    check(!AgentSetup::known() && settle(true,false).isEmpty(),"an entry that somebody removed comes back by itself");
    check(settle(true,true)==added,"turning AI agents on again does not bring it back");
    check(settle(false,false)==gone && !AgentSetup::known(),"it keeps an entry after AI agents were turned off");
    check(settle(false,false).isEmpty(),"it is told twice to forget");
    // What failed is tried again, and is not taken for done.
    settle(true,true);put(broken,{});
    check(settle(false,false)==gone && AgentSetup::known(),"the stand-in is not broken");
    QFile::remove(broken);
    check(settle(false,false)==gone && !AgentSetup::known(),"an entry that could not be removed stays for good");
    put(broken,{});settle(true,true);check(!AgentSetup::known(),"a setup that failed counts as done");
    QFile::remove(broken);
    check(settle(true,false)==added && AgentSetup::known(),"it is not tried again");
    // One that was made by hand is as good, and is not this app's to remove.
    settle(false,false);
    QSettings().setValue("agents/key","fdk_now");
    const auto http=[&](const QString &title,const QString &key){
        put(file,"{\"mcpServers\":{\""+title+"\":{\"type\":\"http\",\"url\":\""+McpServer::endpoint(McpServer::port())+
                 "\",\"headers\":{\"Authorization\":\"Bearer "+key+"\"}}}}");
    };
    http("mine","fdk_now");
    check(AgentSetup::known() && settle(true,true).isEmpty() && settle(false,false).isEmpty(),"an entry made by hand is not left alone");
    // With an old key it leads nowhere, so it does not count, and one of this name is replaced.
    http(name,"fdk_old");
    check(!AgentSetup::known() && settle(true,false)==gone+added && AgentSetup::known(),"an entry with an old key counts as set up");
    settle(false,false);
    // Something else of this name is the person's own: not replaced, and not removed.
    const auto own="{\"mcpServers\":{\""+name+"\":{\"command\":\"ssh\",\"args\":[\"office\",\"FluxDesk\",\"--mcp\"]}}}";
    put(file,own);
    check(settle(true,true).isEmpty() && settle(false,false).isEmpty() && text(file)==own,"the person's own entry was changed");
    put(file,"{}");check(settle(true,true)==added,"no entry although there is room");
    put(file,own);check(settle(false,false).isEmpty() && text(file)==own,"the person's own entry was removed when AI agents were turned off");
    // Claude Code can have its settings elsewhere.
    AgentSetup::settings.clear();qputenv("CLAUDE_CONFIG_DIR",folder.toUtf8());
    put(folder+"/.claude.json","{\"mcpServers\":{\"x\":{\"command\":\""+way.first()+"\",\"args\":[\"--mcp\"]}}}");
    check(AgentSetup::known(),"the settings of Claude Code are looked for in the wrong place");
    qunsetenv("CLAUDE_CONFIG_DIR");AgentSetup::settings=file;
    QSettings().remove("agents/key");
    // An old one of this name leads to another port, so it is replaced.
    put(file,"{\"mcpServers\":{\""+name+"\":{\"type\":\"http\",\"url\":\"http://127.0.0.1:1/mcp\"}}}");
    check(settle(true,true)==gone+added && AgentSetup::known(),"an entry that leads nowhere stays");
    settle(false,false);
    AgentSetup::allowed=false;AgentSetup::program.clear();AgentSetup::settings.clear();
    qInfo()<<"Claude Code here follows the switch";
#else
    Q_UNUSED(folder);
#endif
}

// `FluxDesk --mcp` between an agent and the app: whatever happens to the app in
// the middle of a call, the call is carried out once or not at all.
void bridge(const QString &folder) {
    // A stand-in for the app: it notes calls and ends the connection when told.
    struct App {
        QTcpServer server;
        QByteArray instance="first";
        QString key="fdk_test";     // What it knows. Someone else's program does not.
        int calls=0,strangers=0,leaks=0;
        bool dies=false;
    } app;
    check(app.server.listen(QHostAddress::LocalHost,0),"no free port");
    QObject::connect(&app.server,&QTcpServer::newConnection,&app.server,[&app]{
        while (auto *socket=app.server.nextPendingConnection()) {
            auto text=std::make_shared<QByteArray>();
            QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
            QObject::connect(socket,&QTcpSocket::readyRead,socket,[&app,socket,text]{
                *text+=socket->readAll();
                const auto end=text->indexOf("\r\n\r\n");
                if (end<0) return;
                const auto head=text->left(end).toLower();
                const auto question=QRegularExpression("flux-ask: ([0-9a-f]+)").match(QString::fromLatin1(head)).captured(1).toLatin1();
                const auto size=QRegularExpression("content-length: (\\d+)").match(QString::fromLatin1(head)).captured(1).toInt();
                if (text->size()<end+4+size) return;
                const auto body=QJsonDocument::fromJson(text->mid(end+4,size)).object();
                text->clear();
                QJsonObject reply{{"jsonrpc","2.0"},{"id",body["id"]},{"result",QJsonObject{}}};
                int status=200,late=0;
                QByteArray more;
                if (body["method"]=="ping") {
                    if (head.contains("fdk_test")) ++app.leaks;
                    status=401;
                    more="Flux-Instance: "+app.instance+"\r\nFlux-Proof: "+McpServer::proof(question,app.instance,app.key)+"\r\n";
                } else {
                    late=body["params"].toObject()["arguments"].toObject()["late"].toInt();
                    if (!head.contains("flux-instance: "+app.instance)) {++app.strangers;status=409;}
                    else {
                        ++app.calls;
                        if (app.dies) {app.instance="second";socket->abort();return;} // And another start of it answers.
                        reply["result"]=McpTools::text("done");
                    }
                }
                const auto bytes=QJsonDocument(reply).toJson(QJsonDocument::Compact);
                QTimer::singleShot(late,socket,[socket,bytes,more,status]{
                    socket->write("HTTP/1.1 "+QByteArray::number(status)+" X\r\nContent-Type: application/json\r\n"+more+
                                  "Content-Length: "+QByteArray::number(bytes.size())+"\r\n\r\n"+bytes);
                });
            });
        }
    });
    {
        QSettings mine(QSettings::IniFormat,QSettings::UserScope,"FluxDesk","AgentsBridge");
        mine.setValue("agents/enabled",true);mine.setValue("agents/key","fdk_test");mine.setValue("agents/port",app.server.serverPort());
    }
    QProcess agent;
    auto place=QProcessEnvironment::systemEnvironment();
    place.insert("FLUXDESK_NO_LAUNCH","1"); // Or it would start this test as if it were the app.
    agent.setProcessEnvironment(place);
    agent.start(QCoreApplication::applicationFilePath(),{"--mcp",folder});
    check(agent.waitForStarted(10000),"the connector does not start");
    QByteArray heard;
    QHash<int,QJsonObject> replies; // Those of several calls at once come in any order.
    const auto ask=[&](int id,int late=0){
        agent.write(QJsonDocument(QJsonObject{{"jsonrpc","2.0"},{"id",id},{"method","tools/call"},{"params",QJsonObject{{"name","run_command"},
            {"arguments",QJsonObject{{"command","x"},{"late",late}}}}}}).toJson(QJsonDocument::Compact)+'\n');
    };
    const auto call=[&](int id,bool asked=false){
        if (!asked) ask(id);
        QElapsedTimer clock;clock.start();
        while (!replies.contains(id) && clock.elapsed()<20000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents,20);
            heard+=agent.readAllStandardOutput();
            while (heard.contains('\n')) {
                const auto line=heard.left(heard.indexOf('\n'));heard.remove(0,line.size()+1);
                const auto reply=QJsonDocument::fromJson(line).object();
                replies[reply["id"].toInt()]=reply["result"].toObject();
            }
        }
        check(replies.contains(id),"the connector gives no answer");
        return replies.take(id);
    };
    const auto words=[](const QJsonObject &result){return result["content"].toArray().at(0).toObject()["text"].toString();};
    check(words(call(1))=="done" && app.calls==1,"a call does not arrive");
    app.dies=true;
    const auto lost=call(2);
    check(lost["isError"].toBool() && words(lost).contains("may have been carried out or not"),"the agent does not hear that nobody knows");
    check(app.calls==2 && app.strangers<=1,"a call was carried out twice");
    app.dies=false;
    check(words(call(3))=="done" && app.calls==3,"the next start of the app is not used");
    // Many that take long do not hold up another one, such as the one that stops them.
    for (int id=10;id<20;++id) ask(id,2500);
    QElapsedTimer clock;clock.start();
    ask(20);
    check(words(call(20,true))=="done" && clock.elapsed()<2000,"a call waits for ten others");
    for (int id=10;id<20;++id) check(words(call(id,true))=="done","a call that took long is lost");
    // Someone else's program has the port: it gets neither the call nor the key.
    app.key="unknown";
    const int before=app.calls;
    const auto wrong=call(30);
    check(wrong["isError"].toBool() && words(wrong).contains("Another program answers on port") && app.calls==before && !app.leaks,"another program on this port got the key");
    app.key="fdk_test";
    agent.closeWriteChannel();
    check(agent.waitForFinished(5000),"the connector stays after its agent has gone");
    qInfo()<<"The connector carries out a call once";
}

int main(int argc,char **argv) {
    // The connector as an agent starts it, with the settings of bridge().
    if (argc==3 && !qstrcmp(argv[1],"--mcp")) {
        QCoreApplication::setOrganizationName("FluxDesk");QCoreApplication::setApplicationName("AgentsBridge");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,QString::fromLocal8Bit(argv[2]));
        return runMcpBridge(argc,argv);
    }
    if (qEnvironmentVariableIsSet("FLUXDESK_NO_LAUNCH")) return 0; // Started as if it were the app.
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
        setup(temp.path());bridge(temp.path());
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
        check(setup.contains("claude mcp add --scope user") && setup.endsWith("--mcp") && !setup.contains(key),"the setup command for Claude Code is not the connector");
        auto *choice=panel->findChild<QComboBox *>();
        choice->setCurrentIndex(int(choice->findText("Gemini CLI")));
        const auto other=panel->findChild<QPlainTextEdit *>("agentSetup")->toPlainText();
        check(other.contains(QString::number(port)) && other.contains(key),"the setup command lacks the address or key");
        choice->setCurrentIndex(0);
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
        check(tools.size()==27 && names.contains("screenshot") && names.contains("ui_act") && names.contains("wait_for"),"tools are missing");
        // Claude Code gives up on a request after a minute, and the answer would be lost.
        for (const auto &tool:tools) {
            const auto asked=tool.toObject().value("inputSchema").toObject().value("properties").toObject();
            for (const char *wait:{"wait_seconds","seconds"})
                check(!asked.contains(wait) || asked.value(wait).toObject().value("maximum").toInt(1000)<=50,"a tool may wait too long");
        }

        // 2026-07-28: stateless, and headers must say what the body says.
        const QByteArray meta=R"("_meta":{"io.modelcontextprotocol/protocolVersion":"2026-07-28","io.modelcontextprotocol/clientInfo":{"name":"stateless-agent","version":"2"}})";
        const auto listed=exchange(post(R"({"jsonrpc":"2.0","id":"a","method":"tools/list","params":{)"+meta+"}}",
                                        {"MCP-Protocol-Version: 2026-07-28","Mcp-Method: tools/list"})).json().value("result").toObject();
        check(listed.value("resultType")=="complete" && listed.value("ttlMs").toInt()>0 && listed.value("tools").toArray().size()==27,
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
        // The same as a tab of the window that sessions share.
        check(words(call("session_control",{{"action","as_tab"}})).contains("is a tab") && TabWindow::here() && TabWindow::here()->count()==1,"the display did not become a tab");
        check(words(call("get_status")).contains("(tab in front)"),"the status does not know the tab");
        const auto withTabs=words(call("ui_snapshot"));
        check(withTabs.contains("Window with sessions in tabs") && withTabs.contains("tabs: ") && withTabs.contains("session 1, display 1"),"the window with the tabs reads like something else");
        received.clear();
        check(words(call("mouse",{{"action","click"},{"x",10},{"y",10}}))=="Clicked.","a click in a tab failed");
        check(until(4000,[&]{return std::count_if(received.begin(),received.end(),[](const Input &e){return e.action==Action::Up;})>=1;}),"a click in a tab did not arrive");
        check(!call("screenshot").value("isError").toBool(),"no screenshot of a tab");
        call("session_control",{{"action","full_screen"}});
        check(until(3000,[]{return TabWindow::here()->isFullScreen();}),"the window with the tabs has no full screen");
        call("session_control",{{"action","window"}});
        check(words(call("session_control",{{"action","own_window"}})).contains("window of its own") && until(3000,[]{return !TabWindow::here();}),"the tab did not become a window");
        check(!words(call("get_status")).contains("(tab"),"the status still calls it a tab");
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
