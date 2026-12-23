#pragma once
#include "model.h"
#include <QWidget>

namespace flux {
// What a phone's keyboard lacks, in the menu behind the app icon: copy and
// paste, the keys that programs ask for most, and a place to write longer text
// with everything the phone's own keyboard can do.
class QuickKeys final : public QWidget {
    Q_OBJECT
public:
    // `types`: the other computer takes text as such.
    QuickKeys(KeyboardHost host,bool security,bool types,QWidget *parent=nullptr);
    void compose();
signals:
    // Pressed in this order, and let go in reverse.
    void chord(QList<int> keys);
    void text(QString text);
    void writing(); // The place for longer text opens.
    void securityRequested();
protected:
    void paintEvent(QPaintEvent *) override;
private:
    void paste();
    const bool types;
};
}
