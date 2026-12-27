#pragma once
#include <QObject>
class QComboBox;
class QFrame;
class QLabel;
class QProgressBar;
class QPushButton;
class QVBoxLayout;

namespace flux {
class HandControl;
namespace ui {class Switch;}
// Fills its topic of the settings and keeps it up to date.
class HandPage final : public QObject {
    Q_OBJECT
public:
    HandPage(HandControl *hands,QVBoxLayout *c);
private:
    void tell(); // What happens right now.
    void fillCameras();
    HandControl *hands;
    ui::Switch *power;
    QFrame *card;
    QLabel *title,*detail;
    QPushButton *action,*remove;
    QProgressBar *bar;
    QComboBox *cameras;
};
}
