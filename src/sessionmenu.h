#pragma once
#ifdef FLUX_MOBILE
#include "phonemenu.h" // The same for fingers, see mobile/.
#else
#include "design.h"
#include "shortcuts.h"
#include <QFrame>
#include <QTimer>
#include <functional>

class QAbstractButton;
class QLabel;
class QMenu;
class QPushButton;
class QVBoxLayout;

namespace flux {
// The handle and the menu are siblings of the video surface. They never
// participate in scaling or change the coordinates sent to the host.
class SessionMenu final : public QFrame {
    Q_OBJECT
public:
    explicit SessionMenu(QWidget *viewer,QWidget *canvas);
    QPushButton *addButton(QString name,QString text,ui::Icon icon,std::optional<Shortcuts::Action> keys={});
    void setNews(const QString &name,bool on); // Something new waits behind this button.
    void addHideButton();
    QMenu *addMenu(QString name,QString text,ui::Icon icon,std::function<void(QMenu *)> prepare={});
    void setStatus(const QString &title,const QString &detail);
    void place();
    void dismiss();
    void open(bool keyboard);
    bool handleKey(QKeyEvent *event,bool down);
    bool isOpen() const;
signals:
    void opened();
    void toggled(); // After it became visible or went away.
protected:
    bool eventFilter(QObject *target,QEvent *event) override;
private:
    class Row;
    void select(int row);
    void showSubmenu(QMenu *menu,QPushButton *button);
    void nameKeys(); // The shortcuts may be others now.
    QWidget *canvas;
    QAbstractButton *handle;
    QLabel *heading,*status,*maker;
    QVBoxLayout *column;
    QList<Row *> rows;
    QTimer reveal,leave;
    QMenu *popup=nullptr;
    QMenu *compact=nullptr;
    Qt::MouseButtons consumed;
    int current=-1;
    bool keyboardMode=false,hoverPreview=false,dragging=false,dockRight=false;
    QPoint dragOrigin,dragOffset;
    double heightFraction=0;
};
}
#endif
