#include "mcp.h"
#include "mcptools.h"
#include "home.h"
#include "agentsetup.h"
#include "brandinfo.h"
#include "log.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUuid>

// MCP over Streamable HTTP, answered with plain JSON. Requests of the
// 2026-07-28 revision carry their version in `_meta` and in headers, and need
// no handshake. Earlier revisions begin with initialize, and this server gives
// them no session, which they allow. Nothing is pushed to agents, so GET and
// DELETE are refused as those revisions allow.
namespace flux {
namespace {
const QString newest=QStringLiteral("2026-07-28");
// The latest revision that negotiates in initialize.
const QString handshake=QStringLiteral("2025-11-25");
bool stateless(const QString &version) {return version>=newest;}
constexpr qsizetype maxHead=32*1024,maxBody=8*1024*1024;
constexpr int maxPeers=32;
const char *const versionKey="io.modelcontextprotocol/protocolVersion";
const char *const clientKey="io.modelcontextprotocol/clientInfo";
const char *const serverKey="io.modelcontextprotocol/serverInfo";

QString makeKey() {
    QByteArray bytes(32,Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(bytes.data()),bytes.size()/4);
    return "fdk_"+QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
}
// Takes as long for a wrong key as for a right one. Every key has one length.
bool sameKey(QByteArrayView given,QByteArrayView expected) {
    if (expected.isEmpty() || given.size()!=expected.size()) return false;
    unsigned difference=0;
    for (qsizetype i=0;i<expected.size();++i) difference|=unsigned(quint8(given[i])^quint8(expected[i]));
    return !difference;
}
QByteArray reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Content Too Large";
    case 415: return "Unsupported Media Type";
    case 431: return "Request Header Fields Too Large";
    case 501: return "Not Implemented";
    default: return "Error";
    }
}
QJsonObject rpcError(const QJsonValue &id,int code,const QString &message,const QJsonValue &data={}) {
    QJsonObject error{{"code",code},{"message",message}};
    if (!data.isUndefined() && !data.isNull()) error.insert("data",data);
    QJsonObject reply{{"jsonrpc","2.0"},{"error",error}};
    // A reply to something unreadable has a null id.
    reply.insert("id",id.isUndefined()?QJsonValue():id);
    return reply;
}
QByteArray json(const QJsonValue &value) {
    return value.isArray()?QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact)
                          :QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact);
}
bool loopbackHost(QString host) {
    host=host.toLower();
    if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
    return host=="127.0.0.1" || host=="localhost" || host=="::1";
}
}

struct McpServer::Request {
    QByteArray method,target;
    QHash<QByteArray,QByteArray> headers; // Names in lower case.
    QByteArray body;
    bool close=false;
    QByteArray origin; // Allowed to read the answer: a page of this computer.
    QByteArray header(const char *name) const {return headers.value(name);}
};
struct McpServer::Peer {
    QByteArray buffer;
    bool busy=false;
    QTimer *idle=nullptr;
};

McpServer::McpServer(Home *home):QObject(home),setup(new AgentSetup(this)),home(home),toolbox(std::make_unique<McpTools>(home)) {
    connect(setup,&AgentSetup::changed,this,&McpServer::changed);
}
bool McpServer::introduced() {return enabled() && AgentSetup::known();}
QByteArray McpServer::proof(const QByteArray &question,const QByteArray &instance,const QString &key) {
    return QMessageAuthenticationCode::hash("FluxDesk connector v1\n"+question+'\n'+instance,key.toLatin1(),QCryptographicHash::Sha256).toHex();
}
const QByteArray &McpServer::instance() {
    static const auto id=QUuid::createUuid().toByteArray(QUuid::WithoutBraces);
    return id;
}
McpServer::~McpServer() {stop();}
bool McpServer::enabled() {return QSettings().value("agents/enabled",false).toBool();}
quint16 McpServer::port() {
    const int value=QSettings().value("agents/port",defaultPort).toInt();
    return value>=1024 && value<=65535?quint16(value):defaultPort;
}
QString McpServer::key() {return QSettings().value("agents/key").toString();}
QString McpServer::endpoint(quint16 port) {return QString("http://127.0.0.1:%1/mcp").arg(port);}
const QStringList &McpServer::versions() {
    static const QStringList list{newest,handshake,"2025-06-18","2025-03-26","2024-11-05"};
    return list;
}
QJsonObject McpServer::serverInfo() {
    return {{"name",QString::fromUtf8(brand::id).section('.',-1).toLower()},{"title",QCoreApplication::applicationName()},
            {"version",QCoreApplication::applicationVersion()}};
}
QJsonObject McpServer::capabilities() {return {{"tools",QJsonObject{{"listChanged",false}}}};}
bool McpServer::listening() const {return server && server->isListening();}

void McpServer::start() {
    // Also while it is off, as taking the entry back may have failed last time.
    QTimer::singleShot(3000,this,[this]{setup->settle(enabled(),false);});
    if (!enabled()) return;
    if (const auto error=listen(false);!error.isEmpty())
        qCWarning(lcApp).noquote()<<"AI agents can't connect:"<<error;
}
QString McpServer::setEnabled(bool on) {
    QSettings().setValue("agents/enabled",on);
    if (!on) {
        if (listening()) qCInfo(lcApp)<<"AI agents are turned off.";
        // What agents began on other computers ends as well.
        stop();failure.clear();toolbox->halt();setup->settle(false,false);emit changed();return {};
    }
    setup->settle(true,true);
    if (key().isEmpty()) QSettings().setValue("agents/key",makeKey());
    // Before anyone set up an agent, a busy port is simply skipped.
    return listen(!QSettings().contains("agents/port"));
}
QString McpServer::setPort(quint16 value) {
    if (value<1024) return "Choose a port from 1024 to 65535.";
    QSettings().setValue("agents/port",value);
    QSettings().setValue("agents/key",makeKey());
    stop();
    if (!enabled()) {emit changed();return {};}
    return listen(false);
}
void McpServer::renewKey() {
    QSettings().setValue("agents/key",makeKey());
    // Agents that still use the old key are turned away from now on.
    for (auto it=peers.begin();it!=peers.end();++it) if (!it.value()->busy) it.key()->disconnectFromHost();
    qCInfo(lcApp)<<"AI agents have a new key. Agents set up before need the new setup command.";
    toolbox->halt();
    // An entry in Claude Code that was made by hand has the old one.
    if (enabled()) setup->settle(true,false);
    emit changed();
}
QString McpServer::listen(bool firstTime) {
    stop();
    server=new QTcpServer(this);
    server->setMaxPendingConnections(maxPeers);
    connect(server,&QTcpServer::pendingConnectionAvailable,this,&McpServer::accept);
    quint16 chosen=port();
    bool ok=server->listen(QHostAddress::LocalHost,chosen);
    // The next free port, remembered before any agent was told of one.
    for (int step=1;!ok && firstTime && step<=10 && chosen+step<=65535;++step) {
        if (!server->listen(QHostAddress::LocalHost,quint16(chosen+step))) continue;
        chosen=quint16(chosen+step);ok=true;
    }
    if (!ok) {
        failure=server->serverError()==QAbstractSocket::AddressInUseError
            ? QString("Port %1 is in use by another program. Choose another port.").arg(chosen)
            : QString("Could not listen on port %1: %2").arg(chosen).arg(server->errorString());
        delete std::exchange(server,nullptr);
        emit changed();
        return failure;
    }
    QSettings().setValue("agents/port",chosen);
    failure.clear();
    qCInfo(lcApp).noquote()<<"AI agents can connect at"<<endpoint(chosen);
    emit changed();
    return {};
}
void McpServer::stop() {
    for (auto it=peers.begin();it!=peers.end();++it) {
        it.key()->disconnect(this);it.key()->abort();it.key()->deleteLater();
    }
    peers.clear();
    if (server) {server->close();server->deleteLater();server=nullptr;}
}
void McpServer::accept() {
    while (server && server->hasPendingConnections()) {
        auto *socket=server->nextPendingConnection();
        if (!socket) break;
        if (peers.size()>=maxPeers) {socket->abort();socket->deleteLater();continue;}
        auto peer=std::make_shared<Peer>();
        peers.insert(socket,peer);
        // A quiet connection goes after two minutes, unless an answer is on its way.
        peer->idle=new QTimer(socket);peer->idle->setSingleShot(true);peer->idle->setInterval(120000);
        connect(peer->idle,&QTimer::timeout,socket,[socket]{socket->disconnectFromHost();});
        peer->idle->start();
        connect(socket,&QTcpSocket::readyRead,this,[this,socket]{read(socket);});
        connect(socket,&QTcpSocket::disconnected,this,[this,socket]{
            peers.remove(socket);socket->deleteLater();
        });
    }
}
void McpServer::read(QTcpSocket *socket) {
    const auto peer=peers.value(socket);
    if (!peer) return;
    peer->buffer+=socket->readAll();
    if (peer->buffer.size()>maxHead+maxBody+64) {socket->abort();return;}
    process(socket);
}
// Reads requests one at a time. The next waits until the previous is answered.
void McpServer::process(QTcpSocket *socket) {
    const auto peer=peers.value(socket);
    while (peer && !peer->busy) {
        auto &buffer=peer->buffer;
        const auto end=buffer.indexOf("\r\n\r\n");
        int status=0;
        Request request;
        if (end<0) {
            if (buffer.size()>maxHead) status=431;
            else return;
        } else if (end>maxHead) status=431;
        qsizetype consumed=0;
        if (!status) {
            const auto lines=buffer.left(end).split('\n');
            const auto first=lines.value(0).trimmed().split(' ');
            if (first.size()!=3 || !first[2].startsWith("HTTP/1.")) status=400;
            else {
                request.method=first[0];request.target=first[1];
                for (qsizetype i=1;i<lines.size() && !status;++i) {
                    const auto line=lines[i].trimmed();
                    if (line.isEmpty()) continue;
                    const auto colon=line.indexOf(':');
                    if (colon<=0) {status=400;break;}
                    const auto name=line.left(colon).trimmed().toLower(),value=line.mid(colon+1).trimmed();
                    if (request.headers.contains(name)) {
                        // Two of these could mean different things to different readers.
                        if (name=="host" || name=="content-length" || name=="transfer-encoding" || name=="authorization") status=400;
                        else request.headers[name]+=", "+value;
                    } else request.headers.insert(name,value);
                }
                const auto connection=request.header("connection").toLower();
                request.close=first[2]=="HTTP/1.0"?!connection.contains("keep-alive"):connection.contains("close");
            }
            qsizetype at=end+4;
            const auto encoding=request.header("transfer-encoding").toLower();
            if (!status && !encoding.isEmpty()) {
                if (encoding!="chunked" || request.headers.contains("content-length")) status=encoding=="chunked"?400:501;
                for (bool more=!status;more;) {
                    const auto lineEnd=buffer.indexOf("\r\n",at);
                    if (lineEnd<0) {if (buffer.size()-at>1024) status=400;else return;break;}
                    auto size=buffer.mid(at,lineEnd-at);
                    if (const auto semicolon=size.indexOf(';');semicolon>=0) size.truncate(semicolon);
                    bool ok=false;
                    const qint64 length=size.trimmed().toLongLong(&ok,16);
                    if (!ok || length<0) {status=400;break;}
                    if (request.body.size()+length>maxBody) {status=413;break;}
                    if (!length) {
                        // Trailers, if any, end with an empty line.
                        const auto close=buffer.indexOf("\r\n",lineEnd+2)==lineEnd+2?lineEnd+4:buffer.indexOf("\r\n\r\n",lineEnd+2)+4;
                        if (close<4) return;
                        consumed=close;more=false;break;
                    }
                    if (buffer.size()<lineEnd+2+length+2) return;
                    request.body+=buffer.mid(lineEnd+2,length);
                    at=lineEnd+2+length+2;
                }
            } else if (!status) {
                bool ok=true;
                const auto length=request.headers.contains("content-length")?request.header("content-length").toLongLong(&ok):0;
                if (!ok || length<0) status=400;
                else if (length>maxBody) status=413;
                else if (buffer.size()<at+length) return;
                else {request.body=buffer.mid(at,length);consumed=at+length;}
            }
        }
        if (status) {
            // The rest of this connection can't be read reliably.
            request.close=true;buffer.clear();peer->busy=true;
            answer(socket,request,status,json(rpcError({},-32600,"The HTTP request could not be read.")));
            return;
        }
        buffer.remove(0,consumed);
        peer->busy=true;peer->idle->stop();
        handle(socket,request);
    }
}
void McpServer::answer(QTcpSocket *socket,const Request &request,int status,const QByteArray &body,
                       const QList<std::pair<QByteArray,QByteArray>> &headers) {
    const auto peer=peers.value(socket);
    if (!peer) return;
    QByteArray head="HTTP/1.1 "+QByteArray::number(status)+' '+reason(status)+"\r\n";
    if (!body.isEmpty()) head+="Content-Type: application/json\r\n";
    head+="Content-Length: "+QByteArray::number(body.size())+"\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";
    if (const auto question=request.header("flux-ask");question.size()>=32 && question.size()<=128)
        head+="Flux-Instance: "+instance()+"\r\nFlux-Proof: "+proof(question,instance(),key())+"\r\n";
    if (!request.origin.isEmpty()) head+="Access-Control-Allow-Origin: "+request.origin+"\r\nVary: Origin\r\n";
    for (const auto &[name,value]:headers) head+=name+": "+value+"\r\n";
    if (request.close) head+="Connection: close\r\n";
    socket->write(head+"\r\n"+body);
    peer->busy=false;
    if (request.close) {socket->disconnectFromHost();return;}
    peer->idle->start();
    if (!peer->buffer.isEmpty()) QTimer::singleShot(0,this,[this,s=QPointer(socket)]{if (s) process(s);});
}
void McpServer::handle(QTcpSocket *socket,const Request &incoming) {
    auto request=incoming;
    // DNS rebinding: a page elsewhere that points its own name at this
    // computer still sends that name as the Host.
    const auto host=QString::fromLatin1(request.header("host"));
    const auto colon=host.lastIndexOf(':');
    const bool hasPort=colon>0 && !host.endsWith(']');
    const auto name=hasPort?host.left(colon):host;
    const quint16 local=server?server->serverPort():0;
    if (!loopbackHost(name) || (hasPort && host.mid(colon+1).toUInt()!=local))
        return answer(socket,request,403,json(rpcError({},-32600,"This server only answers requests addressed to 127.0.0.1.")));
    if (const auto origin=request.header("origin");!origin.isEmpty()) {
        const QUrl from(QString::fromLatin1(origin));
        if (!from.isValid() || !loopbackHost(from.host()) || (from.scheme()!="http" && from.scheme()!="https"))
            return answer(socket,request,403,json(rpcError({},-32600,"Web pages may not use this server.")));
        request.origin=origin;
    }
    const auto path=request.target.split('?').value(0);
    if (path!="/mcp" && path!="/mcp/") return answer(socket,request,404,json(rpcError({},-32601,"The MCP endpoint is /mcp.")));
    if (request.method=="OPTIONS") {
        // A local tool in a browser, such as the MCP Inspector, asks first.
        if (request.origin.isEmpty()) return answer(socket,request,405,{},{{"Allow","POST"}});
        return answer(socket,request,204,{},{{"Access-Control-Allow-Methods","POST"},
            {"Access-Control-Allow-Headers","Authorization, Content-Type, Accept, MCP-Protocol-Version, Mcp-Method, Mcp-Name, Mcp-Session-Id, Last-Event-ID"},
            {"Access-Control-Max-Age","600"}});
    }
    if (request.method!="POST") return answer(socket,request,405,{},{{"Allow","POST"}});
    const auto authorization=request.header("authorization");
    const bool bearer=authorization.size()>7 && authorization.left(7).toLower()=="bearer ";
    if (!bearer || !sameKey(QByteArrayView(authorization).mid(7).trimmed(),key().toLatin1())) {
        return answer(socket,request,401,json(rpcError({},-32001,QString("%1 needs its key. Copy the setup command again from %1, "
            "Settings, AI agents.").arg(QCoreApplication::applicationName()))),{{"WWW-Authenticate","Bearer realm=\"FluxDesk\""}});
    }
    QJsonParseError error{};
    const auto document=QJsonDocument::fromJson(request.body,&error);
    if (error.error!=QJsonParseError::NoError || (!document.isObject() && !document.isArray()))
        return answer(socket,request,400,json(rpcError({},-32700,"The body is not valid JSON.")));
    const QPointer<QTcpSocket> guard(socket);
    if (document.isObject()) {
        message(document.object(),request,[this,guard,request](int status,QJsonObject reply){
            if (!guard) return;
            if (reply.isEmpty()) answer(guard,request,status==200?202:status,{});
            else answer(guard,request,status,json(reply));
        });
        return;
    }
    // A batch, as the 2025-03-26 revision allows. Each part is answered in place.
    const auto batch=document.array();
    if (batch.isEmpty()) return answer(socket,request,400,json(rpcError({},-32600,"The batch is empty.")));
    auto replies=std::make_shared<QList<QJsonObject>>(batch.size());
    auto open=std::make_shared<int>(int(batch.size()));
    for (int i=0;i<batch.size();++i) {
        message(batch[i].toObject(),request,[this,guard,request,replies,open,i](int,QJsonObject reply){
            (*replies)[i]=reply;
            if (--*open || !guard) return;
            QJsonArray list;
            for (const auto &item:*replies) if (!item.isEmpty()) list.append(item);
            if (list.isEmpty()) answer(guard,request,202,{});
            else answer(guard,request,200,json(list));
        });
    }
}
void McpServer::noteAgent(const QJsonObject &info) {
    auto name=info.value("title").toString(info.value("name").toString()).simplified().left(60);
    if (name.isEmpty() || name==agentName) return;
    agentName=name;
    qCInfo(lcApp).noquote()<<"An AI agent connected:"<<name;
    emit changed();
}
void McpServer::message(const QJsonObject &message,const Request &request,Done done) {
    const auto id=message.value("id");
    const auto method=message.value("method").toString();
    const auto params=message.value("params").toObject();
    const auto meta=params.value("_meta").toObject();
    // Answers from the agent to questions this server never asks.
    if (!message.contains("method")) return done(202,{});
    const bool notification=!message.contains("id");
    const auto given=meta.value(versionKey).toString();
    const auto header=QString::fromLatin1(request.header("mcp-protocol-version"));
    auto reject=[&](int status,int code,const QString &text,const QJsonValue &data={}){
        // A notification gets no JSON-RPC answer, only the status.
        done(status,notification?QJsonObject():rpcError(id,code,text,data));
    };
    QString version;
    if (!given.isEmpty()) {
        if (!header.isEmpty() && header!=given)
            return reject(400,-32020,"Header mismatch: MCP-Protocol-Version "+header+" does not match _meta "+given+".");
        version=given;
    } else if (method=="initialize") version=handshake;
    else version=header.isEmpty()?QStringLiteral("2025-03-26"):header;
    if (!versions().contains(version))
        return reject(400,-32022,"Unsupported protocol version",QJsonObject{{"supported",QJsonArray::fromStringList(versions())},
                                                                            {"requested",version}});
    const bool modern=stateless(version);
    if (modern) {
        // Headers that routers may read must say what the body says.
        if (const auto said=request.header("mcp-method");!said.isEmpty() && QString::fromUtf8(said)!=method)
            return reject(400,-32020,"Header mismatch: Mcp-Method does not match the method of the request.");
        if (const auto said=request.header("mcp-name");!said.isEmpty() && method=="tools/call" &&
            QString::fromUtf8(said)!=params.value("name").toString())
            return reject(400,-32020,"Header mismatch: Mcp-Name does not match the tool of the request.");
        noteAgent(meta.value(clientKey).toObject());
    }
    if (notification) return done(202,{});
    auto finish=[id,modern,done](QJsonObject result,bool list=false){
        if (modern) {
            result.insert("resultType","complete");
            auto resultMeta=result.value("_meta").toObject();
            resultMeta.insert(serverKey,serverInfo());
            result.insert("_meta",resultMeta);
            if (list) {result.insert("ttlMs",3600000);result.insert("cacheScope","public");}
        }
        done(200,QJsonObject{{"jsonrpc","2.0"},{"id",id},{"result",result}});
    };
    if (method=="initialize") {
        noteAgent(params.value("clientInfo").toObject());
        const auto asked=params.value("protocolVersion").toString();
        // An agent asking for a version this server does not speak gets the latest it does, and decides.
        const auto agreed=versions().contains(asked) && !stateless(asked)?asked:handshake;
        return done(200,QJsonObject{{"jsonrpc","2.0"},{"id",id},{"result",QJsonObject{{"protocolVersion",agreed},
            {"capabilities",capabilities()},{"serverInfo",serverInfo()},{"instructions",McpTools::instructions()}}}});
    }
    if (method=="server/discover")
        return finish({{"supportedVersions",QJsonArray::fromStringList(versions())},{"capabilities",capabilities()},
                       {"instructions",McpTools::instructions()}},true);
    if (method=="ping") return finish({});
    if (method=="tools/list") return finish({{"tools",McpTools::definitions()}},true);
    if (method=="tools/call") {
        if (const auto meant=request.header("flux-instance");!meant.isEmpty() && meant!=instance())
            return done(409,rpcError(id,-32000,"This call was meant for an earlier start of the app. It was not carried out here."));
        const auto tool=params.value("name").toString();
        if (!McpTools::exists(tool)) return done(200,rpcError(id,-32602,"Unknown tool: "+tool));
        const auto arguments=params.value("arguments");
        if (!arguments.isUndefined() && !arguments.isNull() && !arguments.isObject())
            return done(200,rpcError(id,-32602,"The arguments must be an object."));
        lastUse=QDateTime::currentMSecsSinceEpoch();
        emit used(tool);
        toolbox->call(tool,arguments.toObject(),[finish](QJsonObject result){finish(std::move(result));});
        return;
    }
    // The 2026-07-28 revision says so with 404, the earlier ones with 200.
    done(modern?404:200,rpcError(id,-32601,"Method not found: "+method));
}
}
