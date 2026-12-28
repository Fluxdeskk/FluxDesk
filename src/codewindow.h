#pragma once
#include "codeeditor.h"
#include <QFrame>
#include <QWidget>

class QAction;
class QHBoxLayout;
class QCheckBox;
class QLabel;
class QLineEdit;
class QListView;
class QMenu;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QVBoxLayout;

namespace flux {
namespace parts {class Elided;}
class DocList;
class PeopleBar;
// Code and text that everyone in a session writes together, in a window of its
// own: the documents of this computer on the left, the chosen one beside them.
// It opens from the menu of a session, and from the main window.
class CodeWindow final : public QWidget {
    Q_OBJECT
public:
    explicit CodeWindow(SharedDocs *docs,QWidget *parent=nullptr);
    ~CodeWindow() override;
    static CodeWindow *now(); // Null while it is closed.
    // Where the person left off with them, or a new document that they get. Something
    // new from them comes first. `with` is null for the viewers of this computer.
    static void open(DocLine *with);
    static void openDoc(const QByteArray &id);
    static void openAll(); // As it was the last time.

    void setDoc(SharedDoc *doc);
    SharedDoc *doc() const {return edit->doc();}
    CodeEditor *editor() const {return edit;}
    SharedDoc *begin(); // A new one, shared with those it was opened for.
    void openFiles(const QStringList &paths);
    // Text from a file, whatever it was written with. False if it is no text.
    static bool decode(const QByteArray &data,QString &text,QString *format=nullptr);
    // In the encoding of its file, or in UTF-8 if that has no place for all of it. `as` says which.
    static QByteArray encode(const SharedDoc *doc,QString *as=nullptr);
    bool saveTo(const QString &path,SharedDoc *which=nullptr); // Without one, what is open.
    void save(bool elsewhere); // Asks where, or before something newer would be lost.
    void findBar(bool on,bool replacing=false);
    void settings();
    void tell(const QString &text,const QString &action={},std::function<void()> run={});
protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
private:
    void present();
    QWidget *sidePane();
    QWidget *header();
    QWidget *searchBar();
    QWidget *statusBar();
    QWidget *nothing();
    void actions();
    void refresh();       // All that says something about the document.
    void showPlace();
    void showMatches();
    void showNotice();
    void fit();           // The header and the foot, to the room there is.
    void fitFoot();
    void fitFinder(int room);
    void shareMenu();
    void personMenu(quint64 id,QPoint at);
    void languageMenu();
    void indentMenu();
    void listMenu(QPoint at);
    void chooseFiles();
    void named(); // Someone typed another name.
    void rename();
    void removeDoc(const QByteArray &id);
    void goToLine();
    void keepLook();
    QString withWhom() const;
    SharedDocs *const docs;
    CodeEditor *edit;
    DocList *list;
    QListView *view=nullptr;
    PeopleBar *people;
    QSplitter *split;
    QHBoxLayout *top,*findRow,*startRow;
    QVBoxLayout *findRows;
    QWidget *side,*finder,*foot;
    QStackedWidget *stage;
    QFrame *notice;
    QLabel *noticeText,*place,*state=nullptr,*count;
    parts::Elided *about;
    QPushButton *noticeButton,*refuse,*listButton,*newButton,*shareButton,*look,*more,*language,*indent,*ends,*again,*every;
    QCheckBox *viewOnly;
    QLineEdit *title,*filter,*wanted,*with;
    QPushButton *cases,*words,*pattern;
    QWidget *replacer;
    QMenu *menu,*shares;
    QList<QAction *> writing; // Need the right to write.
    QPointer<DocLine> circle; // Whom it was opened for,
    QString computer;         // by name, which stays after a new connection,
    bool forViewers=false;    // or the viewers of this computer.
    // Pages that go to someone once they are ready. For viewers: to those who were there.
    struct Waiting {QByteArray doc;QList<QPointer<DocLine>> whom;bool viewers=false;}; // By its number, as one that nobody looks at is put away.
    QList<Waiting> waits;
    SharedDoc *waitingFor(const DocLine *with) const;
    // The page that was open last with the same people, and until when they had all of it.
    struct Before {QByteArray doc;qint64 seen=0;};
    QString whose() const;   // The key of those the window is for. Empty when it is for nobody.
    Before before() const;
    void remember();         // The page that is open, and where the person is in it.
    void resume(SharedDoc *doc,qint64 seen);
    SharedDoc *unused() const; // An empty page that nobody ever got.
    bool wasLive=false;
    bool isWaiting(const SharedDoc *doc) const;
    void give(SharedDoc *doc);
    void hand();
    QString told;             // A message that stays until something else happens.
    QString toldAction;
    std::function<void()> toldRun;
    bool narrow=false,late=false;
    // How wide the list is where there is room for it: as it needs, or as someone chose.
    std::function<int()> sideNeeds;
    int sideWidth=0;
    bool sideChosen=false,restyling=false;
    int listTop=-1;      // While the list is made again.
    QByteArray listAt;
    QTimer telling;
};
}
