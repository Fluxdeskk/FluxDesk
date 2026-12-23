#include "mcp.h"
#include "mcptools.h"
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QSettings>
#include <QTimer>
#include <cstdio>
#include <string>
#include <thread>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

// `FluxDesk --mcp`: MCP over stdin and stdout for agents that start a command.
// One JSON-RPC message per line. The handshake, discovery and the tool list are
// answered here, so that an agent can start before FluxDesk does. Each tool
// call goes to the running app's server with the key from this account's
// settings, and starts the app first if it isn't running. If AI agents are
// turned off, calls say so. Nothing but MCP messages goes to stdout.
namespace flux {
namespace {
const char *const versionKey="io.modelcontextprotocol/protocolVersion";
QByteArray idKey(const QJsonValue &id) {
    return id.isString()?"s"+id.toString().toUtf8():"n"+QByteArray::number(id.toDouble(),'g',17);
}
#ifdef Q_OS_WIN
// A GUI program's C runtime may not be tied to the pipes an agent hands over.
bool readLine(std::string &line) {
    static std::string pending;
    const auto input=GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        if (const auto end=pending.find('\n');end!=std::string::npos) {
            line=pending.substr(0,end);pending.erase(0,end+1);
            return true;
        }
        char chunk[65536];
        DWORD got=0;
        if (!ReadFile(input,chunk,sizeof chunk,&got,nullptr) || !got) {
            if (pending.empty()) return false;
            line=std::exchange(pending,{});
            return true;
        }
        pending.append(chunk,got);
    }
}
void writeOut(const QByteArray &bytes) {
    const auto output=GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written=0;
    for (qsizetype at=0;at<bytes.size();at+=written) {
        if (!WriteFile(output,bytes.constData()+at,DWORD(bytes.size()-at),&written,nullptr) || !written) return;
    }
}
#else
bool readLine(std::string &line) {
    line.clear();
    for (int c;(c=std::fgetc(stdin))!=EOF;) {
        if (c=='\n') return true;
        line.push_back(char(c));
    }
    return !line.empty();
}
void writeOut(const QByteArray &bytes) {
    std::fwrite(bytes.constData(),1,size_t(bytes.size()),stdout);
    std::fflush(stdout);
}
#endif

class Bridge final : public QObject {
public:
    Bridge() {
        // A proxy of this account has no business with a connection to this computer.
        network.setProxy(QNetworkProxy::NoProxy);
    }
    void received(const QByteArray &text);
    void closed() {
        ended=true;
        if (!open) QCoreApplication::quit();
    }
private:
    void forward(const QJsonObject &message,const QString &version,int attempt);
    void answer(const QJsonObject &message,const QString &version,QJsonObject result,bool list=false);
    void fail(const QJsonObject &message,const QString &version,const QString &why);
    void write(const QJsonObject &reply) {writeOut(QJsonDocument(reply).toJson(QJsonDocument::Compact)+'\n');}
    void finished() {if (!--open && ended) QCoreApplication::quit();}
    void launch();
    QNetworkAccessManager network;
    QString negotiated;          // From initialize, for revisions that negotiate once.
    QSet<QByteArray> cancelled;
    bool launched=false,ended=false;
    int open=0;
};

void Bridge::answer(const QJsonObject &message,const QString &version,QJsonObject result,bool list) {
    if (version>=QLatin1String("2026-07-28")) {
        result.insert("resultType","complete");
        auto meta=result.value("_meta").toObject();
        meta.insert("io.modelcontextprotocol/serverInfo",McpServer::serverInfo());
        result.insert("_meta",meta);
        if (list) {result.insert("ttlMs",3600000);result.insert("cacheScope","public");}
    }
    write({{"jsonrpc","2.0"},{"id",message.value("id")},{"result",result}});
}
// A failed call is a tool result, so that the model reads why and can tell the person.
void Bridge::fail(const QJsonObject &message,const QString &version,const QString &why) {
    if (cancelled.remove(idKey(message.value("id")))) return;
    answer(message,version,McpTools::text(why,true));
}
void Bridge::received(const QByteArray &line) {
    const auto text=line.trimmed();
    if (text.isEmpty()) return;
    QJsonParseError error{};
    const auto document=QJsonDocument::fromJson(text,&error);
    if (error.error!=QJsonParseError::NoError || !document.isObject()) {
        write({{"jsonrpc","2.0"},{"id",QJsonValue()},{"error",QJsonObject{{"code",-32700},{"message","Each line must be one JSON-RPC message."}}}});
        return;
    }
    const auto message=document.object();
    const auto method=message.value("method").toString();
    const auto params=message.value("params").toObject();
    if (method=="notifications/cancelled") {
        cancelled.insert(idKey(params.value("requestId")));
        return;
    }
    if (!message.contains("id") || !message.contains("method")) return;
    auto version=params.value("_meta").toObject().value(versionKey).toString();
    if (version.isEmpty()) version=negotiated.isEmpty()?QStringLiteral("2025-03-26"):negotiated;
    if (!McpServer::versions().contains(version)) {
        const QJsonObject data{{"supported",QJsonArray::fromStringList(McpServer::versions())},{"requested",version}};
        const QJsonObject error{{"code",-32022},{"message","Unsupported protocol version"},{"data",data}};
        write({{"jsonrpc","2.0"},{"id",message.value("id")},{"error",error}});
        return;
    }
    if (method=="initialize") {
        const auto asked=params.value("protocolVersion").toString();
        negotiated=McpServer::versions().contains(asked) && asked<QLatin1String("2026-07-28")?asked:QStringLiteral("2025-11-25");
        const QJsonObject result{{"protocolVersion",negotiated},{"capabilities",McpServer::capabilities()},
                                 {"serverInfo",McpServer::serverInfo()},{"instructions",McpTools::instructions()}};
        write({{"jsonrpc","2.0"},{"id",message.value("id")},{"result",result}});
        return;
    }
    if (method=="server/discover")
        return answer(message,version,{{"supportedVersions",QJsonArray::fromStringList(McpServer::versions())},
            {"capabilities",McpServer::capabilities()},{"instructions",McpTools::instructions()}},true);
    if (method=="ping") return answer(message,version,{});
    if (method=="tools/list") return answer(message,version,{{"tools",McpTools::definitions()}},true);
    if (method!="tools/call") {
        const QJsonObject error{{"code",-32601},{"message","Method not found: "+method}};
        write({{"jsonrpc","2.0"},{"id",message.value("id")},{"error",error}});
        return;
    }
    ++open;
    forward(message,version,0);
}
void Bridge::forward(const QJsonObject &message,const QString &version,int attempt) {
    QSettings settings;
    settings.sync();
    const auto product=QCoreApplication::applicationName();
    if (!settings.value("agents/enabled",false).toBool()) {
        fail(message,version,"AI agents are turned off in "+product+". The person at this computer can turn them on in "+product+
                             ", Settings, AI agents. Then try again.");
        return finished();
    }
    const auto port=McpServer::port();
    QNetworkRequest request(QUrl(McpServer::endpoint(port)));
    request.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
    request.setRawHeader("Accept","application/json, text/event-stream");
    request.setRawHeader("Authorization","Bearer "+settings.value("agents/key").toString().toLatin1());
    request.setRawHeader("MCP-Protocol-Version",version.toLatin1());
    request.setRawHeader("Mcp-Method","tools/call");
    request.setRawHeader("Mcp-Name",message.value("params").toObject().value("name").toString().toUtf8());
    request.setTransferTimeout(150000);
    auto *reply=network.post(request,QJsonDocument(message).toJson(QJsonDocument::Compact));
    connect(reply,&QNetworkReply::finished,this,[this,reply,message,version,attempt,port,product]{
        reply->deleteLater();
        const int status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto body=reply->readAll();
        const auto key=idKey(message.value("id"));
        if (status) {
            const auto document=QJsonDocument::fromJson(body);
            if (cancelled.remove(key)) return finished();
            if (status==401) fail(message,version,product+" turned the key away. Copy the setup command again from "+product+", Settings, AI agents.");
            else if (document.isObject()) write(document.object());
            else fail(message,version,QString("%1 answered with HTTP %2.").arg(product).arg(status));
            return finished();
        }
        // Nothing listens yet: start the app once, and keep asking for half a minute.
        const bool refused=reply->error()==QNetworkReply::ConnectionRefusedError || reply->error()==QNetworkReply::HostNotFoundError ||
                           reply->error()==QNetworkReply::RemoteHostClosedError;
        if (refused && attempt<60 && !cancelled.contains(key)) {
            if (!launched) launch();
            QTimer::singleShot(500,this,[this,message,version,attempt]{forward(message,version,attempt+1);});
            return;
        }
        fail(message,version,QString("%1 is not answering on port %2: %3. Open %1, Settings, AI agents, to see why.")
             .arg(product).arg(port).arg(reply->errorString()));
        finished();
    });
}
void Bridge::launch() {
    launched=true;
    const auto program=QCoreApplication::applicationFilePath();
#ifdef Q_OS_MACOS
    // Through Launch Services, so that the app has its own permissions and not the agent's.
    const auto bundle=QFileInfo(QCoreApplication::applicationDirPath()+"/../..").canonicalFilePath();
    if (bundle.endsWith(".app")) {
        QProcess::startDetached("/usr/bin/open",{"-g","-a",bundle});
        return;
    }
#endif
    QProcess process;
    process.setProgram(program);
    // The app must never write into this agent's pipes.
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.startDetached();
}
}

int runMcpBridge(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    Bridge bridge;
    std::thread([&bridge]{
        std::string line;
        while (readLine(line)) {
            auto bytes=QByteArray::fromStdString(line);
            QMetaObject::invokeMethod(&bridge,[&bridge,bytes]{bridge.received(bytes);},Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(&bridge,[&bridge]{bridge.closed();},Qt::QueuedConnection);
    }).detach();
    return app.exec();
}
}
