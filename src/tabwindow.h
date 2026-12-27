#pragma once
#include "viewer.h"
#include <QList>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <optional>

class QFrame;
class QStackedWidget;

namespace flux {
class SessionTabs;
// The displays of other computers as tabs of one window. The one in front is
// shown. The others get no pictures, as if their window was hidden. There is one
// such window at most: it opens with the first tab and goes with the last. For
// each display the person decides whether it is a tab or has a window of its own.
//
// A computer that went away leaves a page in its tab that says so, and comes
// back into the same tab.
class TabWindow final : public QWidget {
    Q_OBJECT
public:
    // Whether computers open here, as chosen under Settings.
    static bool wanted();
    static void setWanted(bool on);
    static TabWindow *here(); // The one that is open, or nothing.
    // The one with a tab for this display, or nothing. Works for any part of it.
    static TabWindow *of(const QWidget *part);

    // Makes the display a tab. Without one, the window opens where the display
    // is or would have been, or on that monitor.
    enum Way { Front, Behind };
    static void add(Viewer *view,Way way,QScreen *screen=nullptr);
    // To where it was the last time, and into the tab that waits for it.
    static void restore(Viewer *view,const WindowPlace &place);
    static WindowPlace placeOf(const Viewer *view);
    // In front of everything else here, also if its tab was closed.
    static void showTab(Viewer *view);
    // Only the tab, and only in place of another display of the same computer.
    static void turnTo(Viewer *view);
    // Whether a tab says that a session with this computer is over. The next one
    // opens there, and then none of its tabs says so any more.
    static bool had(const QByteArray &computer);
    static void tidy(const QByteArray &computer);
    static void openOn(Viewer *view,QScreen *screen,bool fullScreen);
    // No longer a tab, and not shown either.
    static void release(Viewer *view);
    void takeOut(Viewer *view,std::optional<QPoint> at={}); // Into a window of its own.
    void shut(Viewer *view);   // Only the tab. It opens there again.
    void sort(const QList<Viewer *> &order);

    int count() const {return int(tabs.size());}
    QList<Viewer *> views() const;        // In the order of the tabs.
    Viewer *front() const;                // Nothing while a page is there that says why.
    bool onlyHas(const QList<Viewer *> &some) const;
    Viewer *pictureAt(QPoint global) const;
    Viewer *tabAt(QPoint global) const;   // The one that this place in the bar stands for.
    void step(int by);
    void toggleFull();
    void moveToMonitor(QScreen *screen);
    void leaveMonitor(QScreen *gone);
    void lookForMonitor();
    void say(Viewer *view,const QString &text,int ms); // At its tab.

    // The connection of this display was lost, and opens again by itself. Its tab
    // waits and says so. Returns what goes into WindowPlace::kept.
    int keep(Viewer *view,const QString &why);
    // A session with these displays is over. One of their tabs stays and says so,
    // if there are tabs of other sessions.
    void keepEnd(const QList<Viewer *> &ended,const QString &why);
    // Only these are still waited for. The others say that it is over.
    void settle(const QList<int> &waiting);
    void drop(int kept);
    bool tells() const; // Someone can see here that a computer is waited for.
    static void quits(); // The app is about to close all windows, which needs no question.
signals:
    void givenUp(int kept);               // Nobody wants to wait for this one any more.
    void reopenWanted(QByteArray computer);
    void left();                          // The last tab is gone.
protected:
    void closeEvent(QCloseEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void changeEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    bool eventFilter(QObject *object,QEvent *event) override;
private:
    TabWindow();
    static TabWindow *make();
    void appear(Qt::WindowStates state);
    struct Tab {
        int id=0,rank=0;       // Never the same one twice. The rank decides the order.
        int session=0;
        QPointer<Viewer> view; // Or a page that says where it is.
        QPointer<QWidget> page;
        QString name,display;
        QByteArray computer;
        bool waits=false,news=false;
        QRect own;             // Where its own window was.
    };
    Tab *find(const QWidget *page);
    const Tab *find(const QWidget *page) const {return const_cast<TabWindow *>(this)->find(page);}
    Tab *find(int id);
    int indexOf(int id) const;
    void insert(Viewer *view,Way way,int rank);
    void fill(Tab &tab,Viewer *view);
    void empty(Tab &tab,const QString &title,const QString &text);
    Viewer *take(int id);      // Out of the window. It keeps its place in it.
    void detach(Viewer *view);
    void number();             // As they are now.
    void turn();               // Another tab came to the front.
    void name(const Tab &tab);
    void note(int id);         // Something happened there.
    void closeTab(int id);
    void closeAll();
    void menu(int index,QPoint global);
    void pulled(int id,QPoint global);
    WindowPlace place() const;
    WindowPlace home() const;
    void arrangeParts();
    int edge() const;          // Where the bar begins in full screen.
    void look(QPoint global,bool pressed);
    void peek(int ms);
    QList<Tab> tabs;           // In no order. The bar has it.
    int next=0;
    SessionTabs *bar;
    QStackedWidget *stage;
    QFrame *strip;             // Around the bar.
    QPointer<QWidget> shown;   // The page in front.
    std::optional<WindowPlace> awaited; // See Viewer.
    WindowPlace stand;
    QTimer reveal,cover;
    bool peeking=false,used=false;
    int menuBar=0;             // Of the system, on a Mac.
    int room() const;          // For a name in the bar.
    int named=0;
};
}
