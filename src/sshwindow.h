#pragma once
#include "parts.h"
#include "sshhosts.h"
#include "ssh.h"
#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QWidget>

class QAction;
class QCheckBox;
class QDialog;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTabWidget;
class QStackedWidget;
class QFrame;
class QToolButton;
class QTreeWidget;

namespace flux {
class TerminalView;
// One side of the file manager: a folder with its path, a filter and a list.
// It only shows what it is given and says what the person wants.
class FilePane final : public QWidget {
    Q_OBJECT
public:
    struct Row {QString name,kind,owner;qint64 size=-1,time=0;int mode=-1;bool folder() const {return kind=="folder" || kind=="folder-link";}};
    enum class Wish { Copy, Remove, Rename, Make, Mode, CopyTo, Add };
    FilePane(bool there,const QString &title,QWidget *parent=nullptr);
    void fill(const QString &path,const QList<Row> &rows);
    void say(const QString &text);
    void setOnline(bool on);
    void setCopies(bool on,const QString &why={}); // Whether anything may be copied.
    QString path() const {return where;}
    const QList<Row> &all() const {return rows;}
    QList<Row> chosen() const;
    QStringList paths(const QList<Row> &rows) const;
    QString above() const; // Empty at the top.
    void enter(); // The keyboard goes here.
    static const char *mime(); // Rows of one side on their way to the other.
    static const char *whose(); // And which computer they are on.
    QByteArray computer() const; // The other one of this window. Two can have the same title.
signals:
    void wanted(QString path); // Empty for home.
    void wish(FilePane::Wish what);
    void dropped(QStringList paths,bool rows);
    void across(); // The keyboard goes to the other side.
protected:
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dropEvent(QDropEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    bool eventFilter(QObject *,QEvent *) override;
private:
    bool takes(const QMimeData *data) const;
    void refill();
    void build(); // The rows anew, with `picked` chosen.
    QSet<QString> names() const; // What is chosen.
    void sift(); // Shows what matches the filter.
    void activate(int row);
    void dropping(bool on);
    void menu(QPoint at);
    const bool there;
    QLineEdit *place,*filter;
    QTableWidget *table;
    QLabel *status;
    QPushButton *up,*home,*refresh,*copy,*make,*add;
    QCheckBox *hidden;
    QString where;
    QList<Row> rows;
    QSet<QString> picked;
    bool online=false,copies=true;
};
// The files of both computers beside each other, and a queue of copies that
// go on after a lost connection. See net/src/ssh/files.rs.
class SshFiles final : public QWidget {
    Q_OBJECT
public:
    explicit SshFiles(SshSession *session,const QString &title={},QWidget *parent=nullptr);
    void open(const QString &path={}); // There. Empty means the home folder.
    void openHere(const QString &path={});
    void reload() {open(theirs->path());}
    bool busy() const; // Something is copied, or waits for it.
    bool replacing() const; // Ending the connection now would leave half a file there.
    QString folder() const {return theirs->path();}
    QString folderHere() const {return ours->path();}
    void upload(const QStringList &files,QString folder={});
    void download(const QStringList &paths,QString folder={});
    void setOnline(bool on);
    // "Already there": from an earlier answer for this copy, or one to keep.
    bool answer(const QJsonObject &question);
    void decided(const QJsonObject &question,const QString &choice,bool all);
    static QString join(const QString &folder,const QString &name);
    static QString modeText(int mode);
signals:
    void copied(int files);
protected:
    void resizeEvent(QResizeEvent *) override;
private:
    struct Job {
        enum State { Waiting, Running, Done, Failed, Stopped } state=Waiting;
        quint32 id=0; // The order it is part of, while that lasts, and its place in it.
        int item=0;
        bool up=false,again=false,stop=false;
        QString from,folder,text,now,rule,ownRule; // The second for names this copy took itself.
        int batch=0,files=0,inPlace=0; // Files that are being written over the old ones.
        qint64 done=0,total=0,moved=0,before=0;
        double speed=0;
        QElapsedTimer clock;
        QHash<QString,QString> answers;
    };
    void add(const QStringList &paths,const QString &folder,bool up);
    void next(); // The first that waits, with all that belong to it.
    void progress(quint32 id,const QJsonObject &news);
    void done(quint32 id,const QJsonObject &reply);
    void ended(const QJsonObject &reply); // The order that runs.
    void finished(Job &job,const QJsonObject &reply);
    void wish(FilePane *pane,FilePane::Wish what);
    void removeChosen(FilePane *pane);
    void name(const QString &title,const QString &label,const QString &text,std::function<void(const QString &)> then);
    void run(const QJsonObject &request,const QString &doing);
    void paint(int row); // One copy in the queue.
    void refill();
    void act(bool again); // Stop or repeat what is chosen in the queue.
    void turn(bool there); // In a narrow window, the side to show.
    QPointer<SshSession> link;
    FilePane *ours,*theirs;
    QSplitter *split;
    parts::Segments *side;
    QWidget *queue;
    QTableWidget *list;
    QPushButton *stop,*repeat,*clear;
    QList<Job> jobs;
    QHash<quint32,QString> acting; // Requests there, with what they do.
    quint32 listing=0,running=0;
    QString target; // Where the order that runs copies to.
    bool upward=false;
    int batches=0,looking=0;
    bool online=false,narrow=false,theirSide=true;
    QString after;
};
// The tunnels of a connection. They open again when it comes back.
class SshTunnels final : public QWidget {
    Q_OBJECT
public:
    explicit SshTunnels(SshSession *session,QWidget *parent=nullptr);
    void add(const QJsonObject &tunnel);
    void ask(); // For another one.
    void again(); // All of them, on a new connection.
    int count() const {return int(entries.size());}
    QString describe(int row) const;
signals:
    void changed();
private:
    struct Entry {quint32 id=0;QJsonObject what;int port=0,visitors=0;QString error,warning;};
    void refill();
    QPointer<SshSession> link;
    QList<Entry> entries;
    QTableWidget *table;
    QPushButton *remove,*browse;
};
// One connection: terminals in tabs, its files and its tunnels.
class SshWindow final : public QWidget {
    Q_OBJECT
public:
    enum class First { Terminal, Files, Ports }; // What it is opened for.
    explicit SshWindow(const SshHost &host,QWidget *parent=nullptr,First first=First::Terminal);
    ~SshWindow() override;
    // Deletes itself when closed. Null if the settings do not allow it, with
    // the reason shown on `parent`.
    static SshWindow *open(const SshHost &host,QWidget *parent=nullptr,First first=First::Terminal);
    static QList<SshWindow *> windows();
    // For Home: what the person decided to keep.
    const SshHost &host() const {return what;}
    SshSession *session() const {return link;}
    TerminalView *terminal() const;
    void newTerminal(const QString &command={});
    void showFiles(bool on);
    void showTunnels(bool on);
    void share(QWidget *panel);
    void leave(); // Nothing is left to see here.
    bool ready() const {return online;}
protected:
    void closeEvent(QCloseEvent *) override;
    void resizeEvent(QResizeEvent *) override;
private:
    enum class Light { Off, Busy, On, Trouble };
    void light(Light color,const QString &text);
    void tell(const QString &text);
    void card(const QString &title,const QString &text,bool failed);
    void change(); // The settings of this connection, then once more.
    void begin();
    bool about(const QJsonObject &q) const; // A question of the computer itself, not of one on the way.
    bool occupied() const;
    void state(const QString &state,const QString &text,const QJsonObject &facts);
    void question(const QJsonObject &q);
    void hostKey(const QJsonObject &q);
    void secret(const QJsonObject &q);
    void exists(const QJsonObject &q);
    void closeTab(int index);
    void say(const QString &text,bool problem=false,bool actions=false);
    void install();
    void details();
    void findBar(bool on);
    void updateTabs();
    void link_(const QString &url);
    SshHost what;
    SshSession *link;
    QTabWidget *tabs;
    QSplitter *split;
    SshFiles *files;
    SshTunnels *tunnels;
    QStackedWidget *stage;
    QFrame *notice;
    QWidget *search;
    QProgressBar *busy;
    QLabel *heading,*sub,*dot,*status,*noticeText,*cardTitle,*cardText;
    QPushButton *retry,*edit,*giveUp;
    QLineEdit *searchText;
    QPushButton *again,*wait,*add,*filesButton,*tunnelsButton,*more;
    QAction *copies;
    QJsonObject facts;
    QString storedFor,pendingSecret; // The credential store entry in use, and one to keep once it worked.
    QHash<QString,QString> pendingKeys;
    QHash<quint32,qint64> begun; // When each shell started, for one that ends at once.
    QString bannerText;
    QPointer<QDialog> asking;
    QTimer quiet;
    QList<QJsonObject> waiting;
    bool online=false,ever=false,ended=false,mute=false;
    const First first;
};
}
