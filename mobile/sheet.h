#pragma once
#include "phonewidgets.h"
#include <QPointer>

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
    QVBoxLayout *column;
    QPixmap behind;
    QList<QPointer<QWidget>> quiet;
    QVariantAnimation *motion;
    double away=1;           // 0 when it is all there, 1 when it is below the window.
    int grip=-1;
    double gripped=0;
    bool leaving=false;
};
// A word about what just happened, that goes away by itself.
void toast(QWidget *over,const QString &text);
}
