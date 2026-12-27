#pragma once
#include <QObject>
#include <functional>
class QLabel;
class QPushButton;
class QVBoxLayout;

namespace flux {
// The topic "Camera" of the settings: whether people who come may use
// theirs in programs here, and what this computer needs for it once.
class MediaPage final : public QObject {
    Q_OBJECT
public:
    explicit MediaPage(QVBoxLayout *c);
    QWidget *first=nullptr;   // For the search.
signals:
    void lendingChanged();
private:
    struct Row {QLabel *state=nullptr;QPushButton *change=nullptr;bool ready=false,busy=false;};
    void look();              // Asks the system, beside the interface.
    void work(Row &row,std::function<bool(QString *)> what,const QString &failed);
    Row camera,microphone;
    QString input;            // What programs here choose to hear a viewer.
};
}
