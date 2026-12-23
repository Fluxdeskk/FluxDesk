#pragma once
#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QPoint>
class QWidget;

namespace flux {
// Keeps this computer's pointer in one place and reports how far the mouse
// travels, without the acceleration of the desktop. Programs on the other
// computer that turn a view with the mouse need the distance, not a position.
class PointerLock final : public QObject, QAbstractNativeEventFilter {
    Q_OBJECT
public:
    explicit PointerLock(QWidget *area);
    ~PointerLock() override;
    bool active() const {return on;}
    void engage();
    // Show the pointer again, at this place in the widget if there is one.
    void release(QPoint at={-1,-1});
    // The widget moved or changed its size.
    void follow();
signals:
    void moved(QPoint distance);
private:
    bool eventFilter(QObject *object,QEvent *event) override;
    bool nativeEventFilter(const QByteArray &type,void *message,qintptr *result) override;
    QPoint middle() const;
    QWidget *area;
    bool on=false,raw=false;
    bool placed=false;       // `last` is valid for a mouse that reports positions.
    QPoint last;
};
}
