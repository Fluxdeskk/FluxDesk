#include "home.h"
#include "language.h"
#include "mcp.h"
#include "agentsetup.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

// Settings, AI agents: the switch that lets agents in, and the one command
// each kind of agent needs to connect. See mcp.h.
namespace flux {
namespace {
struct Setup {
    QString url,key;
    QStringList command; // `--mcp` and how this copy of the app starts.
};
struct Agent {
    QString name;
    std::function<QString(const Setup &)> text;
    QString hint;
    std::function<QString(const Setup &)> link; // A one-click install, where the agent has one.
    QString linkLabel;
};
QString shellQuote(const QString &value) {
#ifdef Q_OS_WIN
    return value.contains(' ')?"\""+value+"\"":value;
#else
    static const QRegularExpression plain("^[A-Za-z0-9_@%+=:,./-]+$");
    if (plain.match(value).hasMatch()) return value;
    return "'"+QString(value).replace("'","'\\''")+"'";
#endif
}
QString pretty(const QJsonObject &value) {return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Indented)).trimmed();}
QString compact(const QJsonObject &value) {return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));}
QJsonObject http(const Setup &s) {return {{"url",s.url},{"headers",QJsonObject{{"Authorization","Bearer "+s.key}}}};}
QJsonObject stdio(const Setup &s) {
    QJsonArray arguments;
    for (const auto &argument:s.command.mid(1)) arguments.append(argument);
    return {{"command",s.command.value(0)},{"args",arguments}};
}
QString commandLine(const Setup &s) {
    QStringList parts;
    for (const auto &part:s.command) parts<<shellQuote(part);
    return parts.join(' ');
}
QList<Agent> agentList() {
    const auto server=AgentSetup::name();
    const QString product=QCoreApplication::applicationName();
    const QString terminal=tr("Run it once in a terminal.");
    QList<Agent> list;
    list.append({tr("Claude Code"),[server](const Setup &s){
        return "claude mcp add --scope user "+server+" -- "+commandLine(s); // No key, also not in the history of the terminal.
    },tr("%1 New Claude Code sessions connect by themselves. Start an open one again.").arg(terminal),{},{}});
    list.append({"Codex",[server](const Setup &s){return QString("codex mcp add %1 -- %2").arg(server,commandLine(s));},
        tr("%1 Codex starts %2's connector itself and needs no key.").arg(terminal,product),{},{}});
    list.append({tr("Gemini CLI"),[server](const Setup &s){
        return "gemini mcp add --scope user --transport http --header \"Authorization: Bearer "+s.key+"\" "+server+" "+s.url;
    },terminal,{},{}});
    list.append({"VS Code",[server](const Setup &s){
        auto entry=http(s);entry.insert("type","http");
#ifdef Q_OS_WIN
        return pretty(QJsonObject{{"servers",QJsonObject{{server,entry}}}});
#else
        entry.insert("name",server);
        return "code --add-mcp '"+compact(entry)+"'";
#endif
    },
#ifdef Q_OS_WIN
        tr("Choose Install in VS Code, or add this to mcp.json (MCP: Open User Configuration)."),
#else
        tr("Choose Install in VS Code, or run this in a terminal."),
#endif
        [server](const Setup &s){
        auto entry=http(s);entry.insert("type","http");entry.insert("name",server);
        return "vscode:mcp/install?"+QString::fromLatin1(QUrl::toPercentEncoding(compact(entry)));
    },tr("Install in VS Code")});
    list.append({"Cursor",[server](const Setup &s){return pretty(QJsonObject{{"mcpServers",QJsonObject{{server,http(s)}}}});},
        tr("Choose Install in Cursor, or add this to ~/.cursor/mcp.json."),[server](const Setup &s){
        const auto config=compact(http(s)).toUtf8().toBase64();
        return "cursor://anysphere.cursor-deeplink/mcp/install?name="+server+"&config="+QString::fromLatin1(QUrl::toPercentEncoding(QString::fromLatin1(config)));
    },tr("Install in Cursor")});
#if defined(Q_OS_MACOS)
    const QString desktopConfig=tr("~/Library/Application Support/Claude/claude_desktop_config.json");
#elif defined(Q_OS_WIN)
    const QString desktopConfig="%APPDATA%\\Claude\\claude_desktop_config.json";
#else
    const QString desktopConfig="~/.config/Claude/claude_desktop_config.json";
#endif
    list.append({tr("Claude Desktop"),[server](const Setup &s){return pretty(QJsonObject{{"mcpServers",QJsonObject{{server,stdio(s)}}}});},
        tr("Add this to %1 (Settings, Developer, Edit Config), then quit Claude and open it again.").arg(desktopConfig),{},{}});
    list.append({tr("GitHub Copilot CLI"),[server](const Setup &s){
        auto entry=http(s);entry.insert("type","http");entry.insert("tools",QJsonArray{"*"});
        return pretty(QJsonObject{{"mcpServers",QJsonObject{{server,entry}}}});
    },tr("Add this to ~/.copilot/mcp-config.json."),{},{}});
    list.append({"Windsurf",[server](const Setup &s){
        return pretty(QJsonObject{{"mcpServers",QJsonObject{{server,QJsonObject{{"serverUrl",s.url},
            {"headers",QJsonObject{{"Authorization","Bearer "+s.key}}}}}}}});
    },tr("Add this to Windsurf's MCP configuration (Cascade, MCP servers, View raw config), then refresh."),{},{}});
    list.append({"Zed",[server](const Setup &s){return pretty(QJsonObject{{"context_servers",QJsonObject{{server,http(s)}}}});},
        tr("Add this to Zed's settings file (zed: open settings file)."),{},{}});
    list.append({"opencode",[server](const Setup &s){return QString("opencode mcp add %1 --global -- %2").arg(server,commandLine(s));},
        tr("%1 opencode starts %2's connector itself and needs no key.").arg(terminal,product),{},{}});
    list.append({tr("Cline"),[server](const Setup &s){
        return QString("cline mcp add %1 %2 --transport http --header \"Authorization: Bearer %3\" --yes").arg(server,s.url,s.key);
    },terminal,{},{}});
    list.append({tr("Other agent · HTTP"),[](const Setup &s){
        auto entry=http(s);entry.insert("type","http");
        return "URL: "+s.url+"\nHeader: Authorization: Bearer "+s.key+"\n\n"+pretty(entry);
    },tr("For agents that connect to a URL (Streamable HTTP). The key goes in the Authorization header."),{},{}});
    list.append({tr("Other agent · command"),[](const Setup &s){return commandLine(s)+"\n\n"+pretty(stdio(s));},
        tr("For agents that start a command (stdio). It starts %1 when needed and needs no key.").arg(product),{},{}});
    return list;
}
QLabel *text(const QString &value,const QString &id) {
    auto *label=new QLabel(value);label->setObjectName(id);label->setWordWrap(true);label->setTextFormat(Qt::PlainText);
    return label;
}
QString ago(qint64 at) {
    const qint64 seconds=(QDateTime::currentMSecsSinceEpoch()-at)/1000;
    if (seconds<60) return tr("just now");
    if (seconds<3600) return seconds<120?tr("1 minute ago"):tr("%1 minutes ago").arg(seconds/60);
    return tr("at %1").arg(QLocale().toString(QDateTime::fromMSecsSinceEpoch(at).time(),QLocale::ShortFormat));
}

class AgentsPanel final : public QDialog {
public:
    AgentsPanel(McpServer *server,QWidget *parent):QDialog(parent),server(server),agents(agentList()) {
        const auto product=QCoreApplication::applicationName();
        setObjectName("agentsPanel");setWindowTitle(tr("%1 · AI agents").arg(product));
        setMinimumWidth(560);resize(640,620);
        auto *v=new QVBoxLayout(this);v->setContentsMargins(24,22,24,20);v->setSpacing(10);
        auto *top=new QHBoxLayout;v->addLayout(top);
        top->addWidget(text(tr("AI agents"),"heading"),1);
        toggle=new ui::Switch(tr("Allow AI agents"));toggle->setObjectName("agentsSwitch");
        top->addWidget(toggle);
        v->addWidget(text(tr("Agents such as Claude Code, Codex, Cursor or VS Code can operate %1 on this computer through MCP: connect to computers, see and control their screens, share this one and change settings, as you can. It stays off until you turn it on, and only programs on this computer with the key can connect.").arg(product),"body"));
        v->addWidget(text(tr("On computers that let this one use a terminal, they can also run commands, copy files both ways and give a task to Claude Code there."),"note"));
        state=text({},"note");v->addWidget(state);
        activity=text({},"subtle");v->addWidget(activity);
        setup=new QWidget;v->addWidget(setup,1);
        auto *s=new QVBoxLayout(setup);s->setContentsMargins(0,8,0,0);s->setSpacing(8);
        auto *rule=new QFrame;rule->setObjectName("rule");rule->setFixedHeight(1);s->addWidget(rule);
        auto *pick=new QHBoxLayout;s->addLayout(pick);
        auto *heading=text(tr("Connect an agent"),"field");heading->setWordWrap(false);pick->addWidget(heading);
        choice=new ui::Combo;choice->setAccessibleName(tr("Agent"));
        for (const auto &agent:agents) choice->addItem(agent.name);
        choice->setCurrentIndex(qBound(0,QSettings().value("agents/lastSetup",0).toInt(),int(agents.size())-1));
        pick->addWidget(choice,1);
        command=new QPlainTextEdit;command->setReadOnly(true);command->setObjectName("agentSetup");
        command->setAccessibleName(tr("Setup for this agent"));command->setMinimumHeight(118);
        command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        command->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        s->addWidget(command,1);
        hint=text({},"note");s->addWidget(hint);
        auto *actions=new QHBoxLayout;s->addLayout(actions);
        install=new QPushButton;install->setObjectName("link");install->setAutoDefault(false);
        actions->addWidget(install);actions->addStretch();
        copy=new QPushButton(tr("Copy"));copy->setObjectName("primary");copy->setAutoDefault(false);copy->setMinimumWidth(110);
        actions->addWidget(copy);
        auto *rule2=new QFrame;rule2->setObjectName("rule");rule2->setFixedHeight(1);s->addWidget(rule2);
        auto *advanced=new QHBoxLayout;s->addLayout(advanced);
        auto *portLabel=text(tr("Port"),"field");portLabel->setWordWrap(false);advanced->addWidget(portLabel);
        port=new QSpinBox;port->setRange(1024,65535);port->setAccessibleName(tr("Port"));port->setValue(McpServer::port());port->setButtonSymbols(QAbstractSpinBox::NoButtons);
        advanced->addWidget(port);
        usePort=new QPushButton(tr("Use this port"));usePort->setAutoDefault(false);advanced->addWidget(usePort);
        advanced->addStretch();
        renew=new QPushButton(tr("New key"));renew->setAutoDefault(false);
        renew->setToolTip(tr("Agents set up before can't connect until they get the new setup."));
        advanced->addWidget(renew);
        s->addWidget(text(tr("The key in a setup lets a program operate %1. Keep it private. New key shuts out every agent that was set up with the old one.").arg(product),"subtle"));
        auto *bottom=new QHBoxLayout;v->addLayout(bottom);bottom->addStretch();
        auto *done=new QPushButton(tr("Done"));done->setAutoDefault(false);bottom->addWidget(done);
        connect(done,&QPushButton::clicked,this,&QDialog::accept);
        connect(toggle,&QCheckBox::toggled,this,[this](bool on){this->server->setEnabled(on);refresh();});
        connect(choice,&QComboBox::currentIndexChanged,this,[this](int index){QSettings().setValue("agents/lastSetup",index);refresh();});
        connect(copy,&QPushButton::clicked,this,[this]{
            QApplication::clipboard()->setText(command->toPlainText());
            copy->setText(tr("Copied"));
            QTimer::singleShot(1800,copy,[button=copy]{button->setText(tr("Copy"));});
        });
        connect(install,&QPushButton::clicked,this,[this]{
            const auto &agent=agents.value(choice->currentIndex());
            if (agent.link && !QDesktopServices::openUrl(QUrl::fromEncoded(agent.link(current()).toLatin1())))
                hint->setText(tr("%1 did not open. Copy the setup instead.").arg(agent.name));
        });
        connect(usePort,&QPushButton::clicked,this,[this]{
            if (const auto error=this->server->setPort(quint16(port->value()));!error.isEmpty()) state->setText(error);
            refresh();
        });
        connect(renew,&QPushButton::clicked,this,[this]{this->server->renewKey();refresh();});
        connect(server,&McpServer::changed,this,&AgentsPanel::refresh);
        connect(server,&McpServer::used,this,&AgentsPanel::showActivity);
        auto *clock=new QTimer(this);clock->setInterval(30000);
        connect(clock,&QTimer::timeout,this,&AgentsPanel::showActivity);clock->start();
        refresh();
    }
private:
    Setup current() const {return {McpServer::endpoint(McpServer::port()),McpServer::key(),AgentSetup::connector()};}
    void showActivity() {
        const auto who=server->agent();
        activity->setText(!server->activeAt()?(who.isEmpty()?QString():tr("%1 is connected.").arg(who)):
                          tr("%1 last used a tool %2.").arg(who.isEmpty()?tr("An agent"):who,ago(server->activeAt())));
        activity->setVisible(!activity->text().isEmpty() && McpServer::enabled());
    }
    void refresh() {
        const bool on=McpServer::enabled();
        {const QSignalBlocker block(toggle);toggle->setChecked(on);}
        const auto product=QCoreApplication::applicationName();
        if (!on) state->setText(tr("Off. No agent can operate %1.").arg(product));
        else if (server->listening()) state->setText(tr("On. Agents connect at %1.").arg(McpServer::endpoint(McpServer::port())));
        else state->setText(tr("On, but agents can't connect: %1").arg(server->problem()));
        state->setObjectName(on && !server->listening()?"warning":"note");
        state->style()->unpolish(state);state->style()->polish(state);
        setup->setVisible(on);
        {const QSignalBlocker block(port);port->setValue(McpServer::port());}
        const auto &agent=agents.value(choice->currentIndex());
        if (on && agent.text) command->setPlainText(agent.text(current()));
        hint->setText(!choice->currentIndex() && McpServer::introduced()?
            tr("Claude Code on this computer is set up already. New sessions connect by themselves. Start an open one again."):agent.hint);
        install->setVisible(bool(agent.link));
        install->setText(agent.linkLabel);
        showActivity();
        ui::fitHeight(this,height()); // The words of another agent or a problem can need more lines.
    }
    McpServer *server;
    QList<Agent> agents;
    ui::Switch *toggle;
    QLabel *state,*activity,*hint;
    QWidget *setup;
    ui::Combo *choice;
    QPlainTextEdit *command;
    QPushButton *install,*copy,*usePort,*renew;
    QSpinBox *port;
};
}

void Home::openAgents() {
    if (!agents) return;
    if (agentsDialog) {agentsDialog->showNormal();agentsDialog->raise();agentsDialog->activateWindow();return;}
    auto *dialog=new AgentsPanel(agents,this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    agentsDialog=dialog;
    dialog->open();
}
void Home::showAgents() {
    if (!agentsBadge || !agents) return;
    const bool on=McpServer::enabled();
    agentsBadge->setVisible(on);
    if (!on) return;
    const bool working=agents->listening() && agents->activeAt() && QDateTime::currentMSecsSinceEpoch()-agents->activeAt()<15000;
    const auto who=agents->agent().isEmpty()?tr("AI agent"):agents->agent();
    agentsBadge->setText(!agents->listening()?tr("AI agents can't connect"):working?tr("%1 at work").arg(who):tr("AI agents on"));
    agentsBadge->setIcon(ui::glyph(ui::Icon::Link,agents->listening()?ui::Tone::Positive:ui::Tone::Danger));
    agentsBadge->setToolTip(agents->listening()?tr("AI agents can operate %1 through MCP. Click to change that.").arg(qApp->applicationName())
                                               :agents->problem());
}
}
