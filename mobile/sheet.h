#pragma once
#include "phonewidgets.h"
#include <QPointer>
#include <functional>

class QBoxLayout;
class QVariantAnimation;

namespace flux {
// Choices about one thing, on a panel that comes up from the bottom of the
// window. A tap beside it, Back or a swipe down closes it.
class Sheet final : public QWidget {
    Q_OBJECT
public:
    explicit Sheet(QWidget *over,const QString &title,const QString &note={});
    // Closes the sheet and does something, in this order.
    Row *add(ui::Icon icon,const QString &text,const QString &name={});
    void add(QWidget *part);
    void open();
    void close();
    // The one that Back closes first.
    static Sheet *shown(const QWidget *window);
signals:
    void closed();
protected:
    bool eventFilter(QObject *object,QEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
private:
    void fit();
    void slide(double to);
    void hush(bool on); // Nothing behind it answers, not even to a screen reader.
    void look();        // Takes the picture of what is behind it.
    QFrame *panel;
    QVBoxLayout *column,*rows;
    QBoxLayout *head;
    QLabel *about=nullptr;
    QScrollArea *area; // What does not fit scrolls, such as on a phone held sideways.
    QPixmap behind;
    QList<QPointer<QWidget>> quiet;
    QVariantAnimation *motion;
    double away=1;           // 0 when it is all there, 1 when it is below the window.
    int grip=-1;
    double gripped=0;
    bool leaving=false;
};
// Something that takes a yes first. The buttons are `name` with Yes and No.
// With `also` there is a switch for more of the same, `name` with Also, and
// `done` hears whether it is on.
void askFirst(QWidget *over,const QString &name,const QString &title,const QString &text,const QString &yes,const QString &no,std::function<void(bool also)> done,const QString &also={});
// Puts the cursor there and opens the keyboard of the phone, which comes by
// itself only when a finger touches a field.
void writeIn(QWidget *field);
// One line of text, such as a name. `done` has it once someone says so.
struct TextQuestion {
    QString title,note,text,hint,button;
    int longest=64;
    bool empty=false; // Nothing is an answer as well.
};
void askText(QWidget *over,const TextQuestion &question,std::function<void(const QString &)> done);
// A word about what just happened, that goes away by itself.
void toast(QWidget *over,const QString &text);
}
