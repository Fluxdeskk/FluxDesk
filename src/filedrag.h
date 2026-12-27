#pragma once
#include <QElapsedTimer>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QWidget>

namespace flux {
class Collaboration;
class Viewer;
class ViewingSession;

// Files can be dragged out of a session: onto the desktop or into a folder of
// this computer, or into the window of another session. DragCatcher finds out
// on the other computer what is being dragged there.
//
// This is the drag that left the picture of its display. There is one pointer
// here, so there is one such drag in all sessions.
class FileDrag final : public QObject {
    Q_OBJECT
public:
    static FileDrag &here();
    // The left button went down in a window of this session.
    void begin(Collaboration *source);
    // It came up, or the drag is over for another reason.
    void end();
    // The pointer moved with the button down. `outside` says that it is over
    // none of the session's windows, `pushing` that it is still against the
    // edge of the monitor. True means that files are on their way out of the
    // session, so the pointer over there stays where it is.
    bool moved(QPoint global,bool outside,bool pushing);
    // Whether another program lies over the session's window at this point. Qt
    // knows only its own windows on a Mac. Asks not too often unless `now`.
    bool covered(QPoint global,bool now);
    // The pointer was held for a moment against the edge of a monitor that the
    // session fills, with no other monitor beside it. Files can leave there too.
    void pushed(QPoint global);
    // The button came up. No: the drag ends in the session as always. Yes: the
    // files go, and nothing there takes them when the button comes up there
    // too. Later: released() says which of the two it is.
    enum class Drop { No, Yes, Later };
    Drop dropped(QPoint global,bool outside);
    // The session has ended, or the permission for files or control.
    void withdraw(const Collaboration *from);
signals:
    void released(bool files);
    // Files were on their way out when that happened. Nothing over there takes
    // them any more, so the drag there has to end.
    void withdrawn(const flux::Collaboration *from);
private:
    FileDrag();
    void ask();
    void show(QPoint global);
    void hide();
    void deliver(QPoint global);
    Viewer *displayAt(QPoint global) const;
    ViewingSession *sessionAt(QPoint global,QPoint spot) const;
    QPointer<Collaboration> source;
    QPointer<QWidget> note;
    enum class State { Idle, Asked, Nothing, Files } state=State::Idle;
    bool caught=false,edge=false,out=false,arrow=false,parting=false,hidden=false;
    QElapsedTimer looked;
    QPoint place,spot;  // Where the button came up, for Qt and for folderAt().
    int count=0;
    QString name;
};
}
