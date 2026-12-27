#pragma once
// The tools that MCP agents call. Each acts as a person would here: through
// the same buttons, menus and session windows, so that the window always
// shows what an agent did. See mcp.h.
#include "model.h"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <functional>
#include <memory>
#include <optional>

class QAbstractButton;
class QAbstractItemView;
class QAction;
class QMenu;
class QWidget;
namespace flux {
class Errands;
class Home;
class Viewer;
struct SshHost;
class ViewingSession;
class McpTools final : public QObject {
    Q_OBJECT
public:
    explicit McpTools(Home *home);
    ~McpTools() override;
    // In seconds. Claude Code gives up on a request over HTTP after 60, and what
    // the tool had to say would be lost. Whatever takes longer is asked for again.
    static constexpr int longestWait=50;
    // A CallToolResult: content blocks, and isError when the tool failed.
    using Reply=std::function<void(QJsonObject)>;
    // What tools/list returns. It needs no window, so `--mcp` lists it too.
    static QJsonArray definitions();
    static bool exists(const QString &name);
    // How to use the tools, for initialize and server/discover.
    static QString instructions();
    // Runs a tool. The reply may come at once or after a wait.
    void call(const QString &name,const QJsonObject &arguments,Reply reply);
    // Ends what agents do on other computers. See errands.h.
    void halt();
    // Whether something goes on there, or its end was not told yet.
    bool working() const;
signals:
    void jobsOver(); // Again and again while it does not.
public:

    // Results, also for the server's own errors.
    static QJsonObject text(const QString &text,bool error=false);
    static QJsonObject image(const QString &caption,const QImage &picture,const QByteArray &format,int quality=80);

    // Keys by name, such as "ctrl", "enter", "f5" or "a". -1 if unknown.
    static int keyCode(QString name);
    // "ctrl+shift+t" as key codes in the order they go down. Empty if unknown.
    static QList<int> combination(const QString &text,QString *unknown=nullptr);
private:
    Home *home;
    // Tools that answer at once return their result. Others take the reply.
    QJsonObject status();
    QJsonObject computers(const QJsonObject &args,Reply reply);
    void connectTo(const QJsonObject &args,Reply reply);
    void share(const QJsonObject &args,Reply reply);
    void approve(const QJsonObject &args,Reply reply);
    void stopSharing(Reply reply);
    void disconnect(const QJsonObject &args,Reply reply);
    QJsonObject screenshot(const QJsonObject &args);
    void mouse(const QJsonObject &args,Reply reply);
    void typeText(const QJsonObject &args,Reply reply);
    void pressKeys(const QJsonObject &args,Reply reply);
    QJsonObject sendFiles(const QJsonObject &args);
    QJsonObject clipboard(const QJsonObject &args);
    void sessionControl(const QJsonObject &args,Reply reply);
    QJsonObject settings(const QJsonObject &args);
    QJsonObject allowedDevices(const QJsonObject &args);
    QJsonObject helpSearch(const QJsonObject &args);
    QJsonObject log(const QJsonObject &args);
    void waitFor(const QJsonObject &args,Reply reply);

    // On other computers without a window. See mcperrands.cpp.
    static QStringList reachable();
    std::optional<SshHost> elsewhere(const QJsonObject &args,QString &error);
    QJsonObject report(int number);
    void await(int number,const QString &why,int waitSeconds,Reply reply);
    void runCommand(const QJsonObject &args,Reply reply);
    void jobs(const QJsonObject &args,Reply reply);
    void copyFiles(const QJsonObject &args,Reply reply);
    void listFolder(const QJsonObject &args,Reply reply);
    void askAgent(const QJsonObject &args,Reply reply);
    std::unique_ptr<Errands> errands;

    // The windows, as text with refs, and acting on refs. See mcpui.cpp.
    QJsonObject uiSnapshot(const QJsonObject &args);
    void uiAct(const QJsonObject &args,Reply reply);
    QJsonObject uiScreenshot(const QJsonObject &args);
    QString snapshot(const QList<QWidget *> &windows);
    QStringList snapshotLines(const QList<QWidget *> &windows);
    QList<QWidget *> windows(const QString &filter={}) const;
    void walk(QWidget *widget,QStringList &lines,int depth);
    void describeMenu(QMenu *menu,QStringList &lines,int depth);
    void describeItems(QAbstractItemView *view,const QString &head,QStringList &lines,int depth);
    QString windowLine(QWidget *window);
    QString ref(QObject *object);
    QObject *resolve(const QString &ref,int *row=nullptr) const;
    // Runs one step of ui_act. Returns an error, or empty once it is on its way.
    QString act(const QString &ref,const QString &action,const QString &value,QString &done);
    void runSteps(QJsonArray steps,QStringList before,QStringList log,Reply reply);
    QString prompts();

    // Sessions and displays an agent names, or the one in front.
    ViewingSession *session(const QJsonObject &args,QString &error) const;
    ViewingSession *choose(const QJsonObject &args,QString &error) const;
    mutable bool rested=false;  // Its windows got no pictures until now.
    Viewer *display(ViewingSession *session,const QJsonObject &args,int &index,QString &error) const;
    QString sessionLine(ViewingSession *session) const;
    // From screenshot pixels to the 0 to 65535 of the wire.
    bool place(ViewingSession *session,int index,double x,double y,quint16 &wx,quint16 &wy) const;
    QSize shotSize(ViewingSession *session,int index) const;
    QSize sourceSize(ViewingSession *session,int index) const;
    void send(ViewingSession *session,int index,const QList<Input> &events,int spacingMs,std::function<void()> done);
    QList<int> modifiers(ViewingSession *session,const QString &text,QString &error) const;
    int mapKey(ViewingSession *session,int code) const;
    // Replies after the session had time to draw, with a screenshot if asked.
    void settle(const QJsonObject &args,ViewingSession *session,int index,const QString &said,Reply reply);
    // Waits until `ready` says so, `seconds` pass or `gone` returns true.
    void poll(int timeoutMs,std::function<bool()> ready,std::function<void(bool)> done);
    QString shareSummary() const;
    QString connectionSummary() const;

    QHash<const QObject *,int> ids;
    QHash<int,QPointer<QObject>> objects;
    int nextId=1;
    // The size of the latest screenshot of each display, for mouse coordinates.
    struct Shot {QPointer<ViewingSession> session;int index=0;QSize size;};
    QList<Shot> shots;
    // Sessions that started after the last connect, for wait_for.
    int sessionsBefore=0;
};
}
