#pragma once
#include "arrange.h"
#include "viewload.h"
#include <QDialog>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>

class QCheckBox;
class QLabel;
class QPushButton;
namespace flux {
class ArrangeBoard;
class Viewer;
class ViewingSession;
// The displays of all computers that are open here, next to each other on one
// board, whatever systems they run. The pointer goes from one to the next as
// they lie there, also from one computer to another. Computers that can be told
// arrange their own displays to match.
class ScreenMap final : public QObject {
    Q_OBJECT
public:
    struct Screen {
        QPointer<ViewingSession> session;
        int display=-1;             // Or none if that one is not shared.
        QString name,detail;
        QRect area;                 // On the board.
        bool main=false;
    };
    static ScreenMap &here();
    void add(ViewingSession *session);
    // Session after session, each with its displays in their order.
    QVector<Screen> screens() const;
    QVector<ViewingSession *> sessions() const;
    // As chosen on the board, in the order of screens(). Says how many
    // computers were asked to follow.
    int arrange(const QVector<QRect> &areas);
    // Where the windows are on the monitors here, or side by side.
    QVector<QRect> likeWindows() const;
    QVector<QRect> sideBySide() const;
    bool crossing() const {return roams;}
    void setCrossing(bool on);
    // The mouse moved over a window, or it is time to look again.
    void moved(Viewer *from,QPoint global,bool pressed);
    // It does something else now, or left the window.
    void stay() {waiting.stop();at.clear();pushed={};}
    // A window came to the front, or went away. Those that it covers completely
    // rest, and cost neither computer anything.
    void settle();
    void raised(Viewer *window);
    // In the window with the tabs `to` took the place of `from`, wherever that is.
    void turned(Viewer *from,Viewer *to);
    static void open(QWidget *origin);
signals:
    void changed();
    void answered(flux::ViewingSession *session,int answer);
private:
    ScreenMap();
    struct Group {
        QPointer<ViewingSession> session;
        QVector<Arrange::Spot> spots;   // As the computer said last, or made up.
        QVector<QRect> areas;           // On the board.
        bool told=false;                // It said where they are, and can change it.
        int main=0;
    };
    void refresh(ViewingSession *session);
    void remember(const Group &group) const;
    QVector<QRect> recall(const Group &group) const;
    static QString key(const ViewingSession *session);
    void go(Viewer *from,QPoint push,QPointF part);
    // Fewer pictures of what nobody uses, if this computer cannot keep up.
    void measure();
    void limit();
    // The window that the pointer would get to, and where along its edge.
    std::pair<QPointer<Viewer>,double> behind(Viewer *from,QPoint push,double part) const;
    QVector<Group> groups;
    bool roams=true;
    QTimer waiting;                 // The pointer rests at an edge.
    QPointer<Viewer> at;
    QPoint pushed,last;
    QPointF partly;
    QElapsedTimer moment,since;
    QVector<QPointer<Viewer>> order; // The one that came to the front last is last.
    ViewLoad load;
    QTimer pulse;
    QElapsedTimer beat;
    double worked=0;
};
class ScreenBoard final : public QDialog {
    Q_OBJECT
public:
    explicit ScreenBoard(QWidget *parent);
private:
    void fill();
    void refresh();
    ArrangeBoard *board;
    QLabel *note;
    QPushButton *save;
    QCheckBox *cross;
    bool applying=false;
    int open=0;                     // Computers that have not answered yet.
};
}
