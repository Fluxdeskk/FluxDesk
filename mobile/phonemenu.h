#pragma once
#include "phonewidgets.h"
#include "../src/shortcuts.h"
#include <QPointer>
#include <functional>

class QGridLayout;
class QHBoxLayout;
class QKeyEvent;
class QMenu;
class QPropertyAnimation;
class QStackedWidget;

namespace flux {
// The menu of a session on a phone, with the interface of src/sessionmenu.h.
// A button floats over the picture and opens a panel: at the bottom when the
// phone is upright, and at the side when it is not. A submenu takes the place
// of the panel's contents, so nothing small ever pops up over the picture.
class SessionMenu final : public QFrame {
    Q_OBJECT
public:
    explicit SessionMenu(QWidget *viewer,QWidget *canvas);
    QPushButton *addButton(QString name,QString text,ui::Icon icon,std::optional<Shortcuts::Action> keys={});
    // What people use most, as larger squares in the first line.
    QPushButton *addTile(const QString &name,const QString &text,const Drawing &draw);
    void addPanel(QWidget *panel); // Below that line.
    QMenu *addMenu(QString name,QString text,ui::Icon icon,std::function<void(QMenu *)> prepare={});
    void setStatus(const QString &title,const QString &detail);
    void place();
    void dismiss();
    void open(bool keyboard);
    // From a submenu to what is above it, or closes the menu. False if it is closed.
    bool back();
    bool handleKey(QKeyEvent *event,bool down);
    bool isOpen() const {return isVisible();}
signals:
    void opened();
    void toggled(); // After it became visible or went away.
protected:
    bool eventFilter(QObject *target,QEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
private:
    class Handle;
    class Tile;
    class Line;
    void enter(QMenu *menu); // As a page of the panel.
    void fill(QMenu *menu);
    void settlePath();       // After a menu that was open went away.
    bool upright() const;
    Handle *handle;
    QWidget *shade;
    QFrame *grabber;
    QLabel *heading,*status,*title;
    QHBoxLayout *top;
    QStackedWidget *pages;
    QGridLayout *tiles;
    QVBoxLayout *column,*choices;
    QWidget *main,*body;
    Group *rows;
    QPropertyAnimation *motion;
    QList<QPointer<QMenu>> path; // The submenus that are open, the innermost last.
    bool dragging=false,dockRight=false,stale=false;
    QPoint dragOrigin,dragOffset;
    double heightFraction=0;
    int pull=-1;
};
}
