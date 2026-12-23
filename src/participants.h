#pragma once
#include "team.h"
#include "sharedinput.h"
#include <QDialog>
#include <QTimer>
class QComboBox;
class QVBoxLayout;
class QLabel;
class QCheckBox;

namespace flux {
// Every recipient keeps their own approval, transport, watermark and lease.
class Participants final : public QDialog {
    Q_OBJECT
public:
    Participants(Team *workspace,Config base,QHostAddress address,int primary,QWidget *parent,
                 CaptureFactory captureSource=&capture,std::shared_ptr<SharedInput> input={});
    ~Participants() override;
    int count() const {return guests.size();}
    // Viewers after the first who came with the first viewer's invitation.
    static constexpr int maxGuests=3;
    void adopt(quint64 guest,QString invitation);
    // Until the first viewer is approved, those who came with the link wait.
    void holdGuests(bool hold);
    // The first viewer may no longer control, and neither may those who came
    // with the link, now or later.
    void revokeLinkControl();
    bool handedOff() const {return lead!=nullptr;}
signals:
    void changed(int additional);
    void handoff(QString name);
    void leadEnded();
    void guestJoined(QString who);
private:
    class Guest;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
    bool eventFilter(QObject *,QEvent *) override;
    QTimer unattended;
    void updateInput();
    void invite();
    void updateList();
    Team *team;
    Config config;
    QHostAddress address;
    CaptureFactory source;
    std::shared_ptr<SharedInput> input;
    Guest *lead=nullptr;
    int first;
    QList<Guest *> guests;
    QComboBox *people;
    QCheckBox *control,*files,*gamepads;
    int nextViewer=2;
    bool linkControl=false;
    bool holding=false;
    QPushButton *add;
    QLabel *status;
    QVBoxLayout *list;
};
}
