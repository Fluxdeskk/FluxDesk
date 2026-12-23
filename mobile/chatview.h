#pragma once
#include <QWidget>

class QVBoxLayout;

namespace flux {
// The messages of a session: ours on the right, theirs on the left. One held
// for a moment is copied.
class ChatView final : public QWidget {
    Q_OBJECT
public:
    explicit ChatView(QWidget *parent=nullptr);
    void add(const QString &text,bool mine);
    QStringList messages() const {return said;}
signals:
    void added();
    void copied();
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    class Bubble;
    QVBoxLayout *column;
    QWidget *nothing;
    QList<Bubble *> bubbles;
    QStringList said;
};
}
