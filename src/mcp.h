#pragma once
// AI agents operate FluxDesk through the Model Context Protocol (MCP).
//
// It is off until the person here turns it on under Settings → AI agents.
// Then a server answers MCP's Streamable HTTP transport at
// http://127.0.0.1:23589/mcp, for agents that present its key as a bearer
// token. It listens on the loopback address only, and it refuses requests
// whose Host or Origin names another computer, so that web pages cannot reach
// it. It speaks the stateless 2026-07-28 revision and the earlier ones that
// begin with initialize.
//
// `FluxDesk --mcp` serves the same tools over stdin and stdout, for agents
// that start a command. It lists the tools itself and hands each call to the
// running app, which it starts when needed. It never turns the server on.
//
// What agents can do is in mcptools.cpp, and how they see and use the windows
// is in mcpui.cpp. The settings window is in mcppanel.cpp.
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QHash>
#include <QPointer>
#include <functional>
#include <memory>

class QTcpServer;
class QTcpSocket;
class QTimer;
namespace flux {
class AgentSetup;
class Home;
class McpTools;
class McpServer final : public QObject {
    Q_OBJECT
public:
    // Outside every system's range of automatically assigned ports, and not
    // registered with IANA or used by common software.
    static constexpr quint16 defaultPort=23589;
    explicit McpServer(Home *home);
    ~McpServer() override;
    // Saved choices, which `--mcp` reads too.
    static bool enabled();
    static quint16 port();
    static QString key();
    static QString endpoint(quint16 port);
    // Starts the server if it is turned on. Call once the window exists.
    void start();
    // Turns it on or off and remembers that. Returns why it could not start.
    QString setEnabled(bool on);
    // Another port, with a new key, as a program waiting on the old port
    // may have seen the old one.
    QString setPort(quint16 port);
    // A new key. Agents need the setup command again.
    void renewKey();
    bool listening() const;
    QString problem() const {return failure;}
    // The last agent that called, by the name it gave, and when it last
    // used a tool, in milliseconds since the epoch.
    QString agent() const {return agentName;}
    qint64 activeAt() const {return lastUse;}
    McpTools &tools() const {return *toolbox;}
    // Claude Code on this computer has an entry that leads here.
    static bool introduced();
    // Which start of the app this is. A call that names another one is refused,
    // so that nothing is done twice when the app ended in the middle of it.
    static const QByteArray &instance();
    // What only this person's app can answer to a random question, so that the
    // key goes to no other program that has the port.
    static QByteArray proof(const QByteArray &question,const QByteArray &instance,const QString &key);
    // What initialize and server/discover tell agents about this server.
    static QJsonObject serverInfo();
    static QJsonObject capabilities();
    static const QStringList &versions();
signals:
    // Turned on or off, failed, or a new key, port or agent.
    void changed();
    // An agent called a tool.
    void used(const QString &tool);
private:
    struct Request;
    struct Peer;
    using Done=std::function<void(int status,QJsonObject reply)>;
    QString listen(bool firstTime);
    void stop();
    void accept();
    void read(QTcpSocket *socket);
    void process(QTcpSocket *socket);
    void handle(QTcpSocket *socket,const Request &request);
    void answer(QTcpSocket *socket,const Request &request,int status,const QByteArray &body,
                const QList<std::pair<QByteArray,QByteArray>> &headers={});
    void message(const QJsonObject &message,const Request &request,Done done);
    void noteAgent(const QJsonObject &info);
    AgentSetup *setup=nullptr; // Claude Code here follows the switch.
    Home *home;
    std::unique_ptr<McpTools> toolbox;
    QTcpServer *server=nullptr;
    QHash<QTcpSocket *,std::shared_ptr<Peer>> peers;
    QString failure,agentName;
    qint64 lastUse=0;
};
// Ends all connectors of this app, for a setup that replaces or removes it.
void endConnectors();
// Relays an agent's stdin and stdout to the running app. Call before any
// QCoreApplication exists, with the names main() sets. Returns the exit code.
int runMcpBridge(int argc,char **argv);
}
