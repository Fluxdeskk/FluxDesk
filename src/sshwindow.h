#pragma once
#include "sshhosts.h"
#include "ssh.h"
#include <QPointer>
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
// Files of the other computer: look through them, and copy both ways.
class SshFiles final : public QWidget {
    Q_OBJECT
public:
    explicit SshFiles(SshSession *session,QWidget *parent=nullptr);
    void open(const QString &path={}); // Empty means the home folder.
    void reload() {open(path);}
    bool busy() const {return copying;}
    QString folder() const {return path;}
    void upload(const QStringList &files,QString folder={});
    void setOnline(bool on);
    static QString join(const QString &folder,const QString &name);
    static QString modeText(int mode);
signals:
    void copied(int files);
protected:
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragMoveEvent(QDragMoveEvent *) override;
    void dropEvent(QDropEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    bool eventFilter(QObject *,QEvent *) override;
private:
    struct Row {QString name,kind,owner;qint64 size=-1,time=0;int mode=-1;bool folder() const {return kind=="folder" || kind=="folder-link";}};
    void fill();
    void activate(int row);
    void run(const QJsonObject &request,const QString &doing);
    void download(bool choose=false); // To the folder used last, or another.
    void fetch(const QJsonArray &items,const QString &folder);
    void dropping(bool on);
    void removeChosen();
    void renameChosen();
    void newFolder();
    void changeMode();
    QList<Row> chosen() const;
    QStringList paths(const QList<Row> &rows) const;
    void menu(QPoint at);
    void done(quint32 id,const QJsonObject &reply);
    QPointer<SshSession> link;
    QLineEdit *place,*filter;
    QTableWidget *table;
    QLabel *status;
    QProgressBar *bar;
    QPushButton *up,*home,*refresh,*get,*put,*make,*stop,*reveal;
    QCheckBox *hidden;
    QString path,target,after;
    QList<Row> rows;
    quint32 listing=0,copying=0,acting=0;
    bool online=false,sending=false;
};
// The tunnels of a connection. They open again when it comes back.
class SshTunnels final : public QWidget {
    Q_OBJECT
public:
    explicit SshTunnels(SshSession *session,QWidget *parent=nullptr);
    void add(const QJsonObject &tunnel);
    void again(); // All of them, on a new connection.
    int count() const {return int(entries.size());}
    QString describe(int row) const;
signals:
    void changed();
private:
    struct Entry {quint32 id=0;QJsonObject what;int port=0,visitors=0;QString error,warning;};
    void ask();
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
    explicit SshWindow(const SshHost &host,QWidget *parent=nullptr);
    ~SshWindow() override;
    // Deletes itself when closed. Null if the settings do not allow it, with
    // the reason shown on `parent`.
    static SshWindow *open(const SshHost &host,QWidget *parent=nullptr,bool files=false);
    static QList<SshWindow *> windows();
    // For Home: what the person decided to keep.
    const SshHost &host() const {return what;}
    SshSession *session() const {return link;}
    TerminalView *terminal() const;
    void newTerminal(const QString &command={});
    void showFiles(bool on);
    void showTunnels(bool on);
    void share(QWidget *panel);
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
    bool online=false,ever=false,ended=false,filesFirst=false,mute=false;
};
}
